# SPDX-License-Identifier: GPL-3.0-or-later
"""20 MHz (30.72 MSPS) capture ring: discrete-event model of the AP read loop of s2_ap_hook.c.

Offline model, not a measurement. It replays the single-antenna x2 path of run_iq_field_fm() (bw=5, CP mode 6,
RING_SHORT_CHUNK) against an RXDFE writer at 245,760 B/ms into the 0x8a000-byte ring, with the FreeRTOS 1 ms
tick, the 25-tick yield, the higher-priority odji_tx task and the pause between two stream requests, and counts
ring overruns (snaps: one lost block each) and silent laps (the writer passing the reader; never allowed).

What is taken from the code / the goggles (docs/ANALOG_RESEARCH.md):
  ring 0x8a000 B, snap_at = ring_snap_short() = 253,952 B, chunks <= 4096 outputs (16 ring B each)    [code]
  wait while avail < 512 outputs; VTASK_DELAY(1) only after 512 empty polls                          [code]
  25-tick yield after a chunk, whatever the backlog; last_yield_tick restarts with every request     [code]
  CP mode 6: 2,161 + 21.65 cycles per output at 624 MHz (fit over 70 jobs, section 34.6)             [from-docs]
  jobs of 4..2,004 outputs, 25.9 cycles per output over all jobs (section 34.6)                      [from-docs]
  start lag (m7lag_us) 0.25-1.75 ms before epoch pipelining (34.6), 0.25-1.0 ms with it (36)        [from-docs]
  PAL request 1,261,568 outputs (82.13 ms); x8 is cut to 8 MiB by the hook (6.65x)                   [code]
  lost blocks per second at x1/x2/x4/x8: 8.8 / 6.9 / 5.9 / 4.2 (AUTO, no VTX, 34.7)                 [from-docs]

Not known and therefore fitted (calibrate()): the time between the tick edge that ends the yield and the reader's
first poll (`wake`: tick ISR, the odji_tx task, which has the higher priority 0x1b, any other task above 0x1a), and
the upper end of the unpipelined start lag. Both are fitted to the 34.7 table only.

Policies:
  v1         the shipped loop
  snap_only  the later snap threshold (ring_snap_short_v2, 311,296 B) with the shipped yield
  gate_only  the yield gate (sleep only at <= BW5V2_YIELD_LOW from tick 20 on, due at 25 behind a guard snap)
             with the shipped threshold
  sweep_only the shipped loop with the 512-word gain sweep run in 64-word pieces inside the request
  v2_core    gate + later threshold
  v2         gate + later threshold + sweep in pieces: what s2_ap_hook.c does with FM flag 0x10000 (s2_bw5_v2.h)

    python tools/overnight/sim_bw5_ring.py [--seconds 20] [--seeds 4] [--json]
"""

from __future__ import annotations

import argparse
import json
import math
import random
from dataclasses import dataclass, replace

# ---- ring and stream (s2_ap_hook.c, s2_ring_snap.h) -----------------------------------------------------------
RATE_B_PER_US = 245.76            # 30.72 MSPS x 8 B
RING_LEN = 0x8A000                # 565,248 B, 2.300 ms
SAMP_B = 16                       # ring bytes per 15.36 MSPS output
RING_SHORT_CHUNK = 4096
CHUNK_B = RING_SHORT_CHUNK * SAMP_B
TICK_US = 1000.0
CPU_HZ_PER_US = 624.0
SNAP_V1 = RING_LEN - CHUNK_B - 245760            # ring_snap_short(): 253,952 B, 1.033 ms
SNAP_V2 = RING_LEN - 2 * CHUNK_B - 122880        # ring_snap_short_v2(): 311,296 B, 1.267 ms
YIELD_LOW = 16384                                # BW5V2_YIELD_LOW: 1,024 outputs, 0.067 ms
YIELD_GUARD = RING_LEN - 245760 - 2 * CHUNK_B    # bw5v2_yield_guard(): 188,416 B
YIELD_EARLY = 5                                  # BW5V2_YIELD_EARLY: window opens at tick 20
SEIZE_B = 737280                                 # RING_SNAP_SEIZE_BYTES
SNAP_ALIGN = 768
WAIT_OUT = 512                                   # avail_samps < 512 -> wait
STALL_POLLS = 512                                # polls before a VTASK_DELAY(1)
TX_SLOT = 8192                                   # output bytes per TX slot
PAL_EPOCH = 1261568                              # FM_EPOCH_PAL_B
HOOK_MAX_OUT = 0x00800000                        # total_out_bytes cap
GAIN_TPL_SLICE = 512

# ---- costs ----------------------------------------------------------------------------------------------------
CP_FIX_CYC = 2161.0               # section 34.6 fit
CP_PER_OUT_CYC = 21.65
AP_JOB_US = 2.5                   # submit + cp_wait spin + loop bookkeeping per job (assumed; ~1,560 cycles)
POLL_US = 0.25                    # one empty pass: L1C ctl word, DMA pointer, tick, diag (assumed; ~156 cycles)
EDGE_US = 1.5                     # tick ISR + odji_tx check at an edge where it finds nothing (assumed)

DOC_LOSS = {1: 8.8, 2: 6.9, 4: 5.9, 8: 4.2}      # section 34.7, AUTO


@dataclass(frozen=True)
class Params:
    policy: str = "v1"
    mult: int = 1                 # request length, x PAL_EPOCH outputs
    seconds: float = 20.0
    lag_lo_us: float = 250.0      # start lag of a request (reader behind the writer), uniform
    lag_hi_us: float = 1650.0     # unpipelined, fitted (calibrate(): rms 0.86/s); 34.6 read 0.25-1.75 ms
    wake_us: float = 12.0         # mean extra latency after the tick edge that ends a yield, fitted (calibrate())
    wake_shape: str = "exp"       # exp: EDGE_US + Exp(wake_us - EDGE_US); fixed: wake_us
    tx_us: float = 6.0            # odji_tx preemption at an edge where a slot is ready (assumed, mostly harmless)
    sweep_us: float = 214.0       # 512-word template sweep before the header (fitted to 34.6's +2/s, see report)
    sweep_on: bool = True
    seed: int = 1


@dataclass
class Result:
    snaps: int = 0
    snaps_start: int = 0          # at the first poll of a request (per-request cause)
    snaps_yield: int = 0          # at the first poll after the 25-tick yield
    snaps_other: int = 0
    laps: int = 0                 # silent: writer passed the oldest unread byte
    yields: int = 0
    forced_yields: int = 0
    guard_snaps: int = 0
    jobs: int = 0
    job_outputs: int = 0
    cp_cyc: float = 0.0
    seconds: float = 0.0
    requests: int = 0
    max_backlog: int = 0

    def per_s(self, n: int) -> float:
        return n / self.seconds if self.seconds else 0.0


def ring_snap_skip(avail: int, keep: int) -> int:
    skip = avail - keep if avail > keep else 0
    skip = min(skip, SEIZE_B)
    return skip - skip % SNAP_ALIGN


class Sim:
    def __init__(self, p: Params):
        self.p = p
        self.rng = random.Random(p.seed)
        self.t = 0.0              # wall clock, us
        self.rd = 0.0             # ring bytes consumed (absolute), writer is at RATE * t
        self.r = Result()
        self.next_edge = TICK_US
        self.slots_ready = 0      # TX slots the odji_tx task will send at the next edge
        self.tx_fill = 0
        self.v2 = p.policy in ("v2", "v2_core", "gate_only")
        self.snap_at = SNAP_V2 if p.policy in ("v2", "v2_core", "snap_only") else SNAP_V1
        self.sweep_split = p.policy in ("v2", "sweep_only") and p.sweep_on

    # -- time --------------------------------------------------------------------------------------------------
    def tick(self) -> int:
        return int(self.t // TICK_US)

    def edge_cost(self) -> float:
        c = EDGE_US
        if self.slots_ready:
            c += self.p.tx_us
            self.slots_ready = 0
        return c

    def run(self, cpu_us: float) -> None:
        """The reader computes for cpu_us; every tick edge on the way costs the edge's preemption."""
        end = self.t + cpu_us
        while self.next_edge <= end:
            end += self.edge_cost()
            self.next_edge += TICK_US
        self.t = end

    def sleep_one_tick(self) -> None:
        """VTASK_DELAY(1): until the next edge, then the wake latency (ISR, odji_tx, others above 0x1a)."""
        self.t = self.next_edge
        self.next_edge += TICK_US
        p = self.p
        if p.wake_shape == "fixed":
            w = p.wake_us
        else:
            w = EDGE_US + self.rng.expovariate(1.0 / max(1e-6, p.wake_us - EDGE_US))
        if self.slots_ready:
            w += p.tx_us
            self.slots_ready = 0
        self.t += w
        while self.next_edge <= self.t:
            self.next_edge += TICK_US

    def backlog(self) -> int:
        b = int(RATE_B_PER_US * self.t - self.rd) & ~31
        if b >= RING_LEN:
            self.r.laps += 1
            self.rd = RATE_B_PER_US * self.t - (RING_LEN - CHUNK_B)   # a lap loses the ring; resync for counting
            b = RING_LEN - CHUNK_B
        return b

    # -- one request -------------------------------------------------------------------------------------------
    def snap(self, avail: int, keep: int) -> int:
        skip = ring_snap_skip(avail, keep)
        self.rd += skip
        self.r.snaps += 1
        return avail - skip

    def request(self, out_total: int, deadline_us: float) -> None:
        p, r = self.p, self.r
        last_yield = self.tick()
        produced = 0
        stalls = 0
        first_poll = True
        after_yield = False
        yield_due = False
        sweep_left = GAIN_TPL_SLICE if self.sweep_split else 0
        while produced < out_total and self.t < deadline_us:
            self.run(POLL_US)
            avail = self.backlog()
            r.max_backlog = max(r.max_backlog, avail)
            snap_lim, keep = self.snap_at, RING_SHORT_CHUNK * SAMP_B
            if yield_due and YIELD_GUARD < snap_lim:
                snap_lim, keep = YIELD_GUARD, YIELD_LOW
            if avail > snap_lim:
                if yield_due:
                    r.guard_snaps += 1
                avail = self.snap(avail, keep)
                if first_poll:
                    r.snaps_start += 1
                elif after_yield:
                    r.snaps_yield += 1
                elif not yield_due:
                    r.snaps_other += 1
            first_poll = after_yield = False
            if yield_due:                       # v2: forced yield at tick 25, after the guard snap above
                yield_due = False
                self.sleep_one_tick()
                r.yields += 1
                r.forced_yields += 1
                last_yield = self.tick()
                after_yield = True
                continue
            avail_out = avail // SAMP_B
            rem = out_total - produced
            if avail_out < WAIT_OUT and avail_out < rem:
                stalls += 1
                if stalls >= STALL_POLLS:
                    self.sleep_one_tick()
                    last_yield = self.tick()
                    after_yield = True
                continue
            stalls = 0
            take = min(avail_out, rem, RING_SHORT_CHUNK, TX_SLOT - self.tx_fill)
            contig = (RING_LEN - int(self.rd) % RING_LEN) // SAMP_B
            take = min(take, contig) & ~3
            if take == 0:
                take = min(4, rem)
            cyc = CP_FIX_CYC + CP_PER_OUT_CYC * take
            self.run(cyc / CPU_HZ_PER_US + AP_JOB_US)
            r.jobs += 1
            r.job_outputs += take
            r.cp_cyc += cyc
            self.rd += take * SAMP_B
            produced += take
            self.tx_fill += take
            if self.tx_fill >= TX_SLOT:
                self.tx_fill = 0
                self.slots_ready += 1
            since = self.tick() - last_yield
            fresh = int(RATE_B_PER_US * self.t - self.rd)
            if not self.v2:
                if since >= 25:
                    self.sleep_one_tick()
                    r.yields += 1
                    last_yield = self.tick()
                    after_yield = True
                elif sweep_left and fresh <= YIELD_LOW:
                    self.run(p.sweep_us * 64 / GAIN_TPL_SLICE)
                    sweep_left -= 64
                continue
            if since >= 25 - YIELD_EARLY and fresh <= YIELD_LOW:
                self.sleep_one_tick()
                r.yields += 1
                last_yield = self.tick()
                after_yield = True
            elif since >= 25:
                yield_due = True
            elif sweep_left and fresh <= YIELD_LOW:
                self.run(p.sweep_us * 64 / GAIN_TPL_SLICE)
                sweep_left -= 64

    def go(self) -> Result:
        p, r = self.p, self.r
        out_total = min(PAL_EPOCH * p.mult, HOOK_MAX_OUT)
        end_us = p.seconds * 1e6
        # warm start: the reader is a typical start lag behind
        self.t = 5 * TICK_US
        self.next_edge = 6 * TICK_US
        self.rd = RATE_B_PER_US * self.t - RATE_B_PER_US * 500.0
        while self.t < end_us:
            r.requests += 1
            self.request(out_total, end_us)
            if self.t >= end_us:
                break
            # pause between requests: the reader stops, the writer goes on. The start lag already contains the
            # sweep for the shipped order (it runs before the warm resume); sweep_only / v2 move it into the request.
            lag = self.rng.uniform(p.lag_lo_us, p.lag_hi_us)
            if self.sweep_split or not p.sweep_on:
                lag = max(p.lag_lo_us, lag - p.sweep_us)
            have = RATE_B_PER_US * self.t - self.rd
            self.t += max(0.0, lag - have / RATE_B_PER_US)
            while self.next_edge <= self.t:
                self.next_edge += TICK_US
            # warm resume (rate_ring_lapped): a lag that may have lapped re-arms at live and counts one overrun
            if RATE_B_PER_US * self.t - self.rd + CHUNK_B >= RING_LEN:
                r.snaps += 1
                r.snaps_start += 1
                self.rd = RATE_B_PER_US * self.t
        r.seconds = p.seconds - 0.005
        return r


def simulate(p: Params) -> Result:
    return Sim(p).go()


def mean_rates(p: Params, seeds: int) -> dict:
    tot = {"loss": 0.0, "start": 0.0, "yield": 0.0, "other": 0.0, "laps": 0.0, "yields": 0.0,
           "forced": 0.0, "guard": 0.0, "cyc_per_out": 0.0, "mean_job": 0.0, "cp_load": 0.0, "max_backlog": 0}
    for s in range(seeds):
        r = simulate(replace(p, seed=p.seed + 1000 * s))
        tot["loss"] += r.per_s(r.snaps)
        tot["start"] += r.per_s(r.snaps_start)
        tot["yield"] += r.per_s(r.snaps_yield)
        tot["other"] += r.per_s(r.snaps_other)
        tot["laps"] += r.per_s(r.laps)
        tot["yields"] += r.per_s(r.yields)
        tot["forced"] += r.per_s(r.forced_yields)
        tot["guard"] += r.per_s(r.guard_snaps)
        tot["cyc_per_out"] += r.cp_cyc / max(1, r.job_outputs)
        tot["mean_job"] += r.job_outputs / max(1, r.jobs)
        tot["cp_load"] += r.cp_cyc / (r.seconds * 624e6)
        tot["max_backlog"] = max(tot["max_backlog"], r.max_backlog)
    return {k: (v / seeds if k != "max_backlog" else v) for k, v in tot.items()}


def calibrate(seconds: float = 20.0, seeds: int = 2) -> tuple[float, float, float]:
    """Grid fit of (wake_us, lag_hi_us) to the 34.7 table. Returns (wake_us, lag_hi_us, rms)."""
    best = (0.0, 0.0, math.inf)
    for wake in (8.0, 10.0, 12.0, 13.0, 14.0, 16.0, 20.0):
        for hi in (1300.0, 1450.0, 1555.0, 1650.0, 1750.0):
            err = 0.0
            for m, doc in DOC_LOSS.items():
                got = mean_rates(Params(mult=m, seconds=seconds, wake_us=wake, lag_hi_us=hi), seeds)["loss"]
                err += (got - doc) ** 2
            rms = math.sqrt(err / len(DOC_LOSS))
            if rms < best[2]:
                best = (wake, hi, rms)
    return best


def doc_fit() -> tuple[float, float]:
    """Least-squares split of the 34.7 table into per-second and per-request losses: loss = a + b * requests/s."""
    xs = [1e6 / (min(PAL_EPOCH * m, HOOK_MAX_OUT) / 15.36) for m in DOC_LOSS]
    ys = list(DOC_LOSS.values())
    mx, my = sum(xs) / len(xs), sum(ys) / len(ys)
    b = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sum((x - mx) ** 2 for x in xs)
    return my - b * mx, b


def main() -> None:
    ap = argparse.ArgumentParser(description=(__doc__ or "").split("\n")[0])
    ap.add_argument("--seconds", type=float, default=20.0)
    ap.add_argument("--seeds", type=int, default=4)
    ap.add_argument("--calibrate", action="store_true", help="refit wake_us / lag_hi_us to section 34.7")
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args()

    out: dict = {}
    fa, fb = doc_fit()
    out["doc_fit"] = {"per_second": round(fa, 2), "per_request": round(fb, 3)}
    base = Params(seconds=a.seconds)
    if a.calibrate:
        w, hi, rms = calibrate(a.seconds, max(1, a.seeds // 2))
        base = replace(base, wake_us=w, lag_hi_us=hi)
        out["calibration"] = {"wake_us": w, "lag_hi_us": hi, "rms": round(rms, 2)}
    rows = []
    scen = [("unpipelined (34.7 era)", base.lag_hi_us), ("pipelined (today, 36)", 1250.0)]
    for label, hi in scen:
        for pol in ("v1", "snap_only", "gate_only", "sweep_only", "v2_core", "v2"):
            for m in (1, 2, 4, 8):
                res = mean_rates(replace(base, policy=pol, mult=m, lag_hi_us=hi), a.seeds)
                rows.append({"scenario": label, "policy": pol, "mult": m,
                             **{k: (round(v, 3) if isinstance(v, float) else v) for k, v in res.items()}})
    out["rows"] = rows
    # wake-latency sensitivity of v1 vs v2 (yield snaps per second, x8 so that requests hardly matter)
    sens = []
    for w in (3.0, 8.0, 12.8, 20.0, 50.0, 100.0, 200.0, 300.0):
        r1 = mean_rates(replace(base, policy="v1", mult=8, wake_us=w, lag_hi_us=1250.0), a.seeds)
        r2 = mean_rates(replace(base, policy="v2", mult=8, wake_us=w, lag_hi_us=1250.0), a.seeds)
        sens.append({"wake_us": w, "v1_loss": round(r1["loss"], 2), "v2_loss": round(r2["loss"], 2),
                     "v1_laps": round(r1["laps"], 3), "v2_laps": round(r2["laps"], 3)})
    out["wake_sensitivity"] = sens
    if a.json:
        print(json.dumps(out, indent=1))
        return
    print(f"34.7 table split: {fa:.2f}/s inside requests + {fb:.3f} per request")
    if "calibration" in out:
        print("calibration:", out["calibration"])
    print(f"{'scenario':24} {'policy':10} {'x':>2} {'loss/s':>7} {'start':>6} {'yield':>6} {'other':>6} "
          f"{'laps/s':>7} {'yields/s':>8} {'guard':>6} {'cyc/out':>7} {'job':>6} {'cp%':>5}")
    for r in rows:
        print(f"{r['scenario']:24} {r['policy']:10} {r['mult']:>2} {r['loss']:7.2f} {r['start']:6.2f} "
              f"{r['yield']:6.2f} {r['other']:6.2f} {r['laps']:7.3f} {r['yields']:8.1f} {r['guard']:6.2f} "
              f"{r['cyc_per_out']:7.2f} {r['mean_job']:6.0f} {100 * r['cp_load']:5.1f}")
    print("\nwake latency sensitivity (x8, pipelined):")
    for s in sens:
        print(f"  wake {s['wake_us']:6.1f} us: v1 {s['v1_loss']:5.2f}/s  v2 {s['v2_loss']:5.2f}/s  "
              f"laps v1 {s['v1_laps']:.3f} v2 {s['v2_laps']:.3f}")


if __name__ == "__main__":
    main()
