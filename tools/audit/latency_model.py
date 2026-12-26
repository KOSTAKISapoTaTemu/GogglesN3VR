# SPDX-License-Identifier: GPL-3.0-or-later
"""Antenna-to-photon latency budget of the analog path, NTSC and PAL, stage by stage (audit 2026-12-20).

An offline timing model, not a measurement, written independently of tools/overnight/sim_display_latency.py so
the two can check each other. Fields arrive at 59.94 Hz (NTSC) or 50 Hz (PAL); the N3's LCD refreshes at
60.00 Hz with a phase that drifts against the fields. Each field goes through:

  capture      the field's lines leave the VTX; a field can close only after its last line (structural)
  radio        M7 epoch lag (m7lag_us) plus the 16 KiB USB read quantum (1.07 ms at 15.36 MSPS)
  decode       4 strips per field; strip k starts once its last row plus the comb / look-ahead lines are in
  commit       last strip's native rows + overlay + shm3_commit
  render       renderer rows below PRESTAGE_ROWS after the commit, then duss_hal_display_push_frame
  queue        until a refresh latches it (VOP: fifo = one queued frame per refresh, mailbox = newest wins)
  scanout      the refresh draws rows top to bottom (1125-line 1080p60 timing)

Latency of a refresh = mean over 8 display rows of (row scanned out) - (VTX sent that picture line), the same
metric as the overnight simulator. Camera, VTX, LCD response and the photon rise time are not included.

Policies: FIELD (shipped), DISP_LATEST (exp_disp_latest, cap 2, 2 ms), LATE_LATCH (push when the last strip's
rows are scaled, before the commit tail), LL_DL (both), STRIP (push per strip: tears), FLOOR (zero receiver and renderer time:
what is left is physics: field capture, queue phase and scanout).

    python tools/audit/latency_model.py [--seconds 60] [--seeds 6] [--json]
"""

from __future__ import annotations

import argparse
import json
import random
import statistics
from dataclasses import dataclass

VSYNC_US = 1e6 / 60.0
DISP_LINE_US = VSYNC_US / 1125.0
SCAN_START_US = 41 * DISP_LINE_US
SAMPLE_ROWS = [int(67.5 + 135 * j) for j in range(8)]
LATCH_US = 300.0
CB_LAG_US = 200.0
NBUFS = 4


@dataclass(frozen=True)
class Std:
    name: str
    field_us: float
    lines: float          # lines per field
    first: int            # first active line
    rows: int             # active rows per field
    close: int            # line after which the field closes


NTSC = Std("NTSC", 1e6 / 59.94, 262.5, 21, 240, 262)
PAL = Std("PAL", 1e6 / 50.0, 312.5, 23, 288, 312)

# receiver / renderer timing, docs/ANALOG_RESEARCH.md 36.3 (W2/W6: every quality option, L2 pipelining)
M7LAG_US = (250.0, 1000.0)
USB_QUANT_US = 16384 / 15.36          # one 16 KiB read of int8 FM samples
LOOKAHEAD_LINES = 3.0                 # cvbs_need(): comb_d lines + 1.03 line + 16 samples past the strip's last row
DEC_US = {"NTSC": 8400.0, "PAL": 8400.0 * 288 / 240}
DEC_SD_US = 250.0
TAIL_US = 750.0                       # last strip's native rows + overlay + commit
POST_US, POST_SD_US = 1200.0, 150.0   # renderer after the commit (shm3: post-commit 1.1-1.4 ms)
LL_TAIL_US = 350.0
STRIP_REN_US = 400.0
SPIKE_P, SPIKE_US = 0.02, 4000.0
DP_CAP, DP_WAIT_US = 2, 2000.0

POLICIES = ("FIELD", "DISP_LATEST", "LATE_LATCH", "LL_DL", "STRIP", "FLOOR")


@dataclass
class Fld:
    start: float
    arrival: float        # last samples in at the receiver (lat_us origin)
    strips: list
    commit: float

    def captured(self, s: Std, row: int) -> float:
        return self.start + (s.first + row) * (s.field_us / s.lines)


def make_fields(s: Std, rng: random.Random, n: int, floor: bool) -> list:
    line_us = s.field_us / s.lines
    per = s.rows // 4
    out = []
    for i in range(n):
        st = i * s.field_us
        lag = 0.0 if floor else rng.uniform(*M7LAG_US) + rng.uniform(0.0, USB_QUANT_US)
        t, done = 0.0, []
        for k in range(4):
            last = s.first + per * (k + 1) + LOOKAHEAD_LINES if k < 3 else s.close
            ready = st + last * line_us + lag
            t = max(ready, t) + (0.0 if floor else max(500.0, rng.gauss(DEC_US[s.name] / 4, DEC_SD_US)))
            done.append(t)
        out.append(Fld(st, st + s.close * line_us + lag, done, done[-1] + (0.0 if floor else TAIL_US)))
    return out


@dataclass
class Frame:
    field: int
    strips: int
    push: float
    recycled: float = -1.0


class Vop:
    def __init__(self, mode: str, phase: float):
        self.mode, self.next_v = mode, phase
        self.queue, self.scan, self.retiring = [], None, []
        self.refreshes, self.repeats, self.tears = 0, 0, 0
        self.recyc, self.samples, self.shown = [], [], []

    def _retire(self, f: Frame, at: float) -> None:
        f.recycled = at + CB_LAG_US
        self.recyc.append(f.recycled - f.push)
        self.retiring.append(f)

    def advance(self, t: float, sample) -> None:
        while self.next_v <= t:
            v = self.next_v
            ready = [f for f in self.queue if f.push <= v - LATCH_US]
            if ready:
                nxt = ready[0] if self.mode == "fifo" else ready[-1]
                for f in (ready[:-1] if self.mode != "fifo" else []):
                    self.queue.remove(f)
                    self._retire(f, v)
                self.queue.remove(nxt)
                if self.scan is not None:
                    self._retire(self.scan, v)
                self.scan = nxt
            elif self.scan is not None:
                self.repeats += 1
            if self.scan is not None:
                sample(v, self.scan)
            self.next_v += VSYNC_US

    def depth(self, t: float) -> int:
        self.retiring = [f for f in self.retiring if f.recycled > t]
        return len(self.queue) + (self.scan is not None) + len(self.retiring)

    def next_event(self, t: float) -> float:
        c = [self.next_v] + [f.recycled for f in self.retiring if f.recycled > t]
        return min(x for x in c if x > t)


def run(s: Std, policy: str, seed: int, seconds: float, vop_mode: str) -> dict:
    rng = random.Random(seed)
    n = int(seconds * 1e6 / s.field_us)
    floor = policy == "FLOOR"
    fields = make_fields(s, rng, n + 2, floor)
    vop = Vop("mailbox" if policy == "STRIP" else vop_mode, rng.uniform(0.0, VSYNC_US))
    t_lo, t_hi = fields[3].start, fields[n - 1].start
    stage = {"capture": [], "radio": [], "decode": [], "render": [], "queue": [], "scanout": []}
    pushes = {}

    def sample(v: float, f: Frame) -> None:
        if not t_lo <= v < t_hi:
            return
        vop.refreshes += 1
        per = s.rows // 4
        if f.strips < 4:
            vop.tears += 1
        lat = []
        fd = fields[f.field]
        for y in SAMPLE_ROWS:
            row = int(y * s.rows / 1080)
            src = fd if row // per < f.strips else fields[max(0, f.field - 1)]
            lat.append(v + SCAN_START_US + y * DISP_LINE_US - src.captured(s, row))
        vop.samples.append(sum(lat) / len(lat))
        if f.strips == 4:
            line_us = s.field_us / s.lines
            mean_cap = statistics.fmean(fd.captured(s, int(y * s.rows / 1080)) for y in SAMPLE_ROWS)
            close = fd.start + s.close * line_us
            stage["capture"].append(close - mean_cap)
            stage["radio"].append(fd.arrival - close)
            stage["decode"].append(fd.commit - fd.arrival)
            stage["render"].append(max(0.0, f.push - fd.commit))
            stage["queue"].append(v - f.push)
            stage["scanout"].append(SCAN_START_US + statistics.fmean(SAMPLE_ROWS) * DISP_LINE_US)

    t_free, consec, drops, inflight, lat_us = 0.0, 0, 0, [], []
    for i in range(n):
        fd = fields[i]
        spike = 0.0 if floor or rng.random() >= SPIKE_P else SPIKE_US
        if policy == "STRIP":
            for k in range(4):
                t = max(fd.strips[k] + STRIP_REN_US + (spike if k == 3 else 0.0), t_free)
                vop.advance(t, sample)
                vop.queue.append(Frame(i, k + 1, t))
                inflight.append(vop.depth(t))
                t_free = t
            lat_us.append(t_free - fd.arrival)
            continue
        if policy == "FLOOR":
            ready = fd.commit
        elif policy in ("LATE_LATCH", "LL_DL"):
            ready = fd.strips[-1] + LL_TAIL_US + spike
        else:
            ready = fd.commit + max(300.0, rng.gauss(POST_US, POST_SD_US)) + spike
        ready = max(ready, t_free)
        vop.advance(ready, sample)
        while vop.depth(ready) >= NBUFS:   # next_surface(): no free surface until a recycle
            ready = max(ready, vop.next_event(ready))
            vop.advance(ready, sample)
        if policy in ("DISP_LATEST", "LL_DL"):
            t = ready
            while True:
                vop.advance(t, sample)
                newer = i + 1 < len(fields) and fields[i + 1].commit + POST_US <= t
                d = vop.depth(t)
                if d < DP_CAP or consec >= 1:
                    act = "push"
                elif newer or t - ready >= DP_WAIT_US:
                    act = "drop"
                else:
                    act = "wait"
                if act != "wait":
                    break
                t = max(t + 1.0, min(ready + DP_WAIT_US, vop.next_event(t)))
            if act == "drop":
                drops, consec, t_free = drops + 1, consec + 1, t
                continue
            consec, ready = 0, t
        vop.queue.append(Frame(i, 4, ready))
        pushes[i] = ready
        inflight.append(vop.depth(ready))
        lat_us.append(ready - fd.arrival)
        t_free = ready
    vop.advance(fields[n - 1].commit + 3 * VSYNC_US, sample)
    return {"samples": vop.samples, "refreshes": vop.refreshes, "tears": vop.tears, "repeats": vop.repeats,
            "drops": drops, "fields": n, "inflight": inflight, "recyc": vop.recyc, "lat_us": lat_us, "stage": stage}


def pct(v: list, p: float) -> float:
    v = sorted(v)
    k = max(1, -(-int(round(p * len(v))) // 100))
    return v[min(len(v), k) - 1]


def summarize(runs: list) -> dict:
    smp = [x for r in runs for x in r["samples"]]
    ref = sum(r["refreshes"] for r in runs)
    st = {k: statistics.fmean([x for r in runs for x in r["stage"][k]] or [0.0]) / 1000.0
          for k in runs[0]["stage"]}
    lat = [x for r in runs for x in r["lat_us"]]
    return {
        "mean_ms": statistics.fmean(smp) / 1000.0, "p50_ms": pct(smp, 50) / 1000.0, "p95_ms": pct(smp, 95) / 1000.0,
        "max_ms": max(smp) / 1000.0, "tear_pct": 100.0 * sum(r["tears"] for r in runs) / ref,
        "drop_pct": 100.0 * sum(r["drops"] for r in runs) / sum(r["fields"] for r in runs),
        "repeat_pct": 100.0 * sum(r["repeats"] for r in runs) / ref,
        "inflight": statistics.fmean(x for r in runs for x in r["inflight"]),
        "recyc_us": statistics.fmean(x for r in runs for x in r["recyc"]),
        "recyc_min_us": min(x for r in runs for x in r["recyc"]),
        "lat_us_p50_p95": [pct(lat, 50), pct(lat, 95)],
        "stage_ms": st,
    }


def model(seconds: float = 60.0, seeds: int = 6) -> dict:
    out = {}
    for s in (NTSC, PAL):
        for vop in ("fifo", "mailbox"):
            for p in POLICIES:
                if p == "STRIP" and vop == "fifo":
                    continue
                out[f"{s.name}/{vop}/{p}"] = summarize([run(s, p, 2000 + k, seconds, vop) for k in range(seeds)])
    return out


# ---------------------------------------------------------------- vsync-aware present (overnight 2026-12-21)
#
# The policies above push a frame when it is complete and let the refresh pick it up. With the refresh times known
# (the exp_vsync probe: duss_hal_display_wait_sync_signal timestamps) the renderer can do better:
#
#   RACE     push the surface before the refresh latch while its lower strips are still being decoded, when every
#            strip is predicted to be rendered before the scan reaches its first display row ("beam racing"). The
#            VIDEO0 surfaces are uncached ION memory (n3_ui_draw.h), so rows written after the push reach the scan.
#            A strip that is late shows the surface's previous contents (NBUFS fields old): counted as a tear.
#   GENLOCK  the panel refresh locked to the field rate at the best phase (FIELD present). Needs a panel timing
#            change that has never been tried on the N3 (AGENT_KT 4: mode-sets blank the G3 for 20-110 ms).
#   GL_RACE  both.
#
# Prediction: strip k of field i is expected one field period after strip k of field i-1, plus RACE_MARGIN_US.

RACE_WAKE_US = 150.0     # strip published -> its first display row in the surface (renderer wake + first rows)
RACE_DECIDE_US = 200.0   # decision this long before the latch deadline
RACE_MARGIN_US = 1000.0  # added to every predicted strip time
STRIP_ROWS = [int(1080 * k / 4) for k in range(4)]


def _beam(v: float, row: int) -> float:
    return v + SCAN_START_US + row * DISP_LINE_US


def run_race(s: Std, seed: int, seconds: float, policy: str, margin_us: float = RACE_MARGIN_US) -> dict:
    """RACE, GENLOCK, GL_RACE and the FIELD reference under a latest-wins VOP, one seed."""
    rng = random.Random(seed)
    n = int(seconds * 1e6 / s.field_us)
    fields = make_fields(s, rng, n + 2, False)
    race = policy in ("RACE", "GL_RACE")
    spike = [SPIKE_US if rng.random() < SPIKE_P else 0.0 for _ in range(n + 2)]
    ready_field = [fields[i].commit + max(300.0, rng.gauss(POST_US, POST_SD_US)) + spike[i] for i in range(n + 2)]
    # rows of strip k are in the surface once the strip is published (k < 3) or committed (k = 3); a renderer
    # spike delays the last strip
    strip_ready = [[fd.strips[k] + RACE_WAKE_US for k in range(3)] + [fd.commit + RACE_WAKE_US + spike[i]]
                   for i, fd in enumerate(fields)]
    if policy in ("GENLOCK", "GL_RACE"):
        period = s.field_us
        if policy == "GENLOCK":
            need = sorted(ready_field[i] + LATCH_US - fields[i].start for i in range(n))
        else:
            need = sorted(max(strip_ready[i][k] - (SCAN_START_US + STRIP_ROWS[k] * DISP_LINE_US) for k in range(4))
                          + margin_us - fields[i].start for i in range(n))
        phase = need[int(0.99 * (len(need) - 1))]      # refresh this long after a field starts: 99 % make it
    else:
        period, phase = VSYNC_US, rng.uniform(0.0, VSYNC_US)

    def vk(t: float) -> int:       # index of the first refresh at or after t
        return int(-(-(t - phase) // period))

    def vt(k: int) -> float:
        return phase + k * period

    shown = []           # (field, refresh index it is latched at, raced), in push order
    k_prev = -(1 << 60)
    races = late = 0
    for i in range(1, n):
        k_norm = vk(ready_field[i] + LATCH_US)       # latest-wins: the next latch after the frame is complete
        pick = (k_norm, False)
        if race:
            # k_prev itself is allowed: a newer field may replace a complete frame still waiting for that latch
            # (latest-wins), never a raced one (two fields never race into one refresh: they are 16.7 ms apart)
            for k in range(max(vk(fields[i].start), k_prev), k_norm):
                d = vt(k) - LATCH_US - RACE_DECIDE_US
                ok = True
                for q in range(4):
                    known = strip_ready[i][q] if strip_ready[i][q] <= d else (
                        strip_ready[i - 1][q] + s.field_us + margin_us)
                    if known > _beam(vt(k), STRIP_ROWS[q]):
                        ok = False
                        break
                if ok:
                    races += 1
                    late += any(strip_ready[i][q] > _beam(vt(k), STRIP_ROWS[q]) for q in range(4))
                    pick = (k, True)
                    break
        shown.append((i, pick[0], pick[1]))
        k_prev = max(k_prev, pick[0])

    shown.sort(key=lambda e: (e[1], e[0]))
    drops = sum(1 for a, b in zip(shown, shown[1:]) if a[1] == b[1])
    samples, tears, refreshes, repeats = [], 0, 0, 0
    j = -1
    for k in range(vk(fields[3].start), vk(fields[n - 1].start)):
        while j + 1 < len(shown) and shown[j + 1][1] <= k:
            j += 1
        if j < 0:
            continue
        i, k_latch, raced = shown[j]
        first = k_latch == k
        repeats += not first
        refreshes += 1
        v = vt(k)
        lat, torn = [], False
        for y in SAMPLE_ROWS:
            row = int(y * s.rows / 1080)
            q = min(3, y * 4 // 1080)
            src = fields[i]
            if raced and first and strip_ready[i][q] > _beam(v, STRIP_ROWS[q]):
                src, torn = fields[max(0, i - NBUFS)], True
            lat.append(_beam(v, y) - src.captured(s, row))
        tears += torn
        samples.append(sum(lat) / len(lat))
    return {"samples": samples, "refreshes": refreshes, "tears": tears, "repeats": repeats,
            "races": races, "late": late, "drops": drops, "fields": n}


RACE_POLICIES = ("FIELD", "RACE", "GENLOCK", "GL_RACE")


def race_model(seconds: float = 60.0, seeds: int = 6, margin_us: float = RACE_MARGIN_US) -> dict:
    out = {}
    for s in (NTSC, PAL):
        for p in RACE_POLICIES:
            runs = [run_race(s, 3000 + k, seconds, p, margin_us) for k in range(seeds)]
            smp = [x for r in runs for x in r["samples"]]
            ref = sum(r["refreshes"] for r in runs)
            out[f"{s.name}/{p}"] = {
                "mean_ms": statistics.fmean(smp) / 1000.0, "p50_ms": pct(smp, 50) / 1000.0,
                "p95_ms": pct(smp, 95) / 1000.0, "max_ms": max(smp) / 1000.0,
                "tear_pct": 100.0 * sum(r["tears"] for r in runs) / ref,
                "repeat_pct": 100.0 * sum(r["repeats"] for r in runs) / ref,
                "race_pct": 100.0 * sum(r["races"] for r in runs) / sum(r["fields"] for r in runs),
                "drop_pct": 100.0 * sum(r["drops"] for r in runs) / sum(r["fields"] for r in runs),
            }
    return out


def main(argv: list | None = None) -> dict:
    ap = argparse.ArgumentParser(description=(__doc__ or "").splitlines()[0])
    ap.add_argument("--seconds", type=float, default=60.0)
    ap.add_argument("--seeds", type=int, default=6)
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--race", action="store_true", help="vsync-aware present: RACE, GENLOCK, GL_RACE (latest-wins)")
    ap.add_argument("--margin-us", type=float, default=RACE_MARGIN_US)
    a = ap.parse_args(argv)
    if a.race:
        out = race_model(a.seconds, a.seeds, a.margin_us)
        if a.json:
            print(json.dumps(out, indent=1))
            return out
        print(f"race model: {a.seconds:g} s x {a.seeds} seeds, margin {a.margin_us:g} us; ms; latest-wins VOP")
        print(f"{'case':16s} {'mean':>6s} {'p50':>6s} {'p95':>6s} {'max':>6s} {'tear%':>6s} {'rep%':>5s} {'race%':>6s}"
              f" {'drop%':>6s}")
        for k, r in out.items():
            print(f"{k:16s} {r['mean_ms']:6.2f} {r['p50_ms']:6.2f} {r['p95_ms']:6.2f} {r['max_ms']:6.2f} "
                  f"{r['tear_pct']:6.2f} {r['repeat_pct']:5.1f} {r['race_pct']:6.1f} {r['drop_pct']:6.2f}")
        return out
    out = model(a.seconds, a.seeds)
    if a.json:
        print(json.dumps(out, indent=1))
        return out
    print(f"model: {a.seconds:g} s x {a.seeds} seeds; ms; capture->scanout per 60 Hz refresh")
    print(f"{'case':26s} {'mean':>6s} {'p50':>6s} {'p95':>6s} {'max':>6s} {'tear%':>6s} {'drop%':>6s} {'rep%':>5s} "
          f"{'infl':>5s} {'recyc':>6s} {'rmin':>6s} | capture radio decode render queue scan")
    for k, r in out.items():
        st = r["stage_ms"]
        print(f"{k:26s} {r['mean_ms']:6.2f} {r['p50_ms']:6.2f} {r['p95_ms']:6.2f} {r['max_ms']:6.2f} "
              f"{r['tear_pct']:6.2f} {r['drop_pct']:6.2f} {r['repeat_pct']:5.1f} {r['inflight']:5.2f} "
              f"{r['recyc_us']:6.0f} {r['recyc_min_us']:6.0f} | {st['capture']:6.2f} {st['radio']:5.2f} "
              f"{st['decode']:6.2f} {st['render']:6.2f} {st['queue']:5.2f} {st['scanout']:4.2f}")
    return out


if __name__ == "__main__":
    main()
