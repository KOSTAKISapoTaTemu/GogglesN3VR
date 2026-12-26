# SPDX-License-Identifier: GPL-3.0-or-later
"""Analog capture-to-scanout timing model: NTSC fields into the N3's 60 Hz VIDEO0 plane.

Offline model, not a measurement. It replays 59.94 Hz NTSC fields through the receiver's 4-strip decode,
the renderer's pre-staging and a 60.00 Hz panel whose phase drifts against the fields (one full cycle every
~16.7 s, 3.6 cycles in 60 s), and compares four ways of presenting:

  FIELD_UNBOUNDED     today: every committed field pushed at once (NBUFS 4, up to 4 surfaces in VOP)
  DISP_LATEST         exp_disp_latest (n3_disp_policy.h): cap 2 in VOP, 2 ms grace, drop instead of stacking
  SHM3_PRESENT_STRIP  push after every strip (needs a latest-wins VOP; tears when a refresh latches a partial field)
  LATE_LATCH          DISP_LATEST, but the push happens when the last strip's rows are scaled, before the
                      commit/overlay tail (pre-stage down to the last row instead of stopping at PRESTAGE_ROWS)
  LATE_LATCH_UNCAPPED (supplementary) LATE_LATCH's earlier push with today's unbounded queue: separates the
                      gain of the earlier push from that of the queue rule

Latency here is the age of the picture on the panel: for each 60 Hz refresh, the mean over 8 display rows of
(time the row is scanned out) - (time the VTX sent that picture line). Camera, VTX and LCD response are not
included. VOP is modelled as a FIFO (one queued frame per refresh); --vop mailbox models latest-wins instead.

    python tools/overnight/sim_display_latency.py [--seconds 60] [--seeds 8] [--vop fifo|mailbox] [--json]
"""

from __future__ import annotations

import argparse
import json
import random
import statistics
from dataclasses import dataclass, field

# ---- video timing -------------------------------------------------------------------------------------------
FIELD_US = 1e6 / 59.94            # 16683.35 us, NTSC field
VSYNC_US = 1e6 / 60.0             # 16666.67 us, N3 panel refresh
LINE_US = FIELD_US / 262.5        # 63.556 us, NTSC line
ACTIVE_FIRST_LINE = 21            # first active line of a field
FIELD_ROWS = 240                  # active rows per field
CLOSE_LINE = 262                  # the field closes once this line has arrived (conservative)
DISP_ROWS = 1080
DISP_LINE_US = VSYNC_US / 1125.0  # CEA 1080p60: 1125 total lines
SCAN_START_US = 41 * DISP_LINE_US # vsync + back porch before the first active row
SAMPLE_ROWS = [int(67.5 + 135 * j) for j in range(8)]

# ---- receiver / renderer timing (docs/ANALOG_RESEARCH.md section 36, W0/W2/W6) ----------------------------------
N_STRIPS = 4
DEC_US = 8400.0                   # dec_us per field (W2: 8332-8488), 4 strips on 3 cores
DEC_STRIP_SD_US = 250.0
REN_TAIL_US = 750.0               # last strip's native rows (ADAPTIVE di_us ~3 ms / 4) + overlay + commit
POST_COMMIT_US = 1200.0           # renderer finishes rows below PRESTAGE_ROWS=1010 after the commit
POST_COMMIT_SD_US = 150.0
LL_TAIL_US = 350.0                # LATE_LATCH: last strip's rows scaled straight into the back buffer
STRIP_REN_US = 400.0              # SHM3_PRESENT_STRIP: per-strip scale + push
FULL_RENDER_US = 8000.0           # a field rendered with nothing pre-staged (work_us ~8-9 ms)
SPIKE_P, SPIKE_US = 0.02, 4000.0  # CFS preemption, DVR, menu redraw
M7LAG_US = (250.0, 1000.0)        # W6 m7lag_us
USB_QUANT_US = 1070.0             # 16 KiB stream reads
LATCH_US = 300.0                  # a push must be in VOP this long before the refresh to make it
CB_LAG_US = 200.0                 # recycle callback after the refresh

# ---- exp_disp_latest rule, as in n3_disp_policy.h ---------------------------------------------------------------
DP_CAP, DP_WAIT_US, DP_MAX_CONSEC = 2, 2000.0, 1
PUSH, WAIT, DROP = 0, 1, 2

POLICIES = ("FIELD_UNBOUNDED", "DISP_LATEST", "SHM3_PRESENT_STRIP", "LATE_LATCH", "LATE_LATCH_UNCAPPED")


def dp_decide(cap: int, depth: int, newer: bool, waited_us: float, consec: int) -> int:
    if cap == 0 or depth < cap or consec >= DP_MAX_CONSEC:
        return PUSH
    if newer:
        return DROP
    return WAIT if waited_us < DP_WAIT_US else DROP


@dataclass
class Field:
    start: float                      # first line of the field leaves the VTX
    strip_done: list[float]           # each strip decoded
    commit: float                     # SHM3 commit
    arrival: float                    # last samples in (lat_us origin)

    def captured(self, row: int) -> float:
        return self.start + (ACTIVE_FIRST_LINE + row) * LINE_US


def make_fields(rng: random.Random, n: int, t0: float) -> list[Field]:
    out = []
    strip_rows = FIELD_ROWS // N_STRIPS
    for i in range(n):
        start = t0 + i * FIELD_US
        lag = rng.uniform(*M7LAG_US) + rng.uniform(0.0, USB_QUANT_US)
        done, t = [], 0.0
        for s in range(N_STRIPS):
            last_line = ACTIVE_FIRST_LINE + strip_rows * (s + 1) if s < N_STRIPS - 1 else CLOSE_LINE
            in_at = start + last_line * LINE_US + lag
            t = max(in_at, t) + max(500.0, rng.gauss(DEC_US / N_STRIPS, DEC_STRIP_SD_US))
            done.append(t)
        out.append(Field(start, done, done[-1] + REN_TAIL_US, start + CLOSE_LINE * LINE_US + lag))
    return out


@dataclass
class Frame:
    field: int
    strips: int                       # strips of `field` it holds (4: complete)
    push: float
    recycled: float = -1.0


@dataclass
class Vop:
    mode: str
    next_vsync: float
    fields: list[Field]
    queue: list[Frame] = field(default_factory=list)
    scanning: Frame | None = None
    retiring: list[Frame] = field(default_factory=list)   # replaced, callback not yet delivered
    samples: list[float] = field(default_factory=list)
    tears: int = 0
    repeats: int = 0
    refreshes: int = 0
    recyc: list[float] = field(default_factory=list)
    begin: float = 0.0                # refreshes sampled in [begin, end): no start-up or end-of-run repeats
    end: float = float("inf")

    def _retire(self, f: Frame, at: float) -> None:
        f.recycled = at + CB_LAG_US
        self.recyc.append(f.recycled - f.push)
        self.retiring.append(f)

    def advance(self, t: float) -> None:
        while self.next_vsync <= t:
            v = self.next_vsync
            ready = [f for f in self.queue if f.push <= v - LATCH_US]
            prev = self.scanning
            if ready:
                if self.mode == "fifo":
                    nxt = ready[0]
                    self.queue.remove(nxt)
                else:   # latest-wins: the newest replaces every older queued frame
                    nxt = ready[-1]
                    for f in ready[:-1]:
                        self.queue.remove(f)
                        self._retire(f, v)
                    self.queue.remove(nxt)
                if prev is not None:
                    self._retire(prev, v)
                self.scanning = nxt
            elif prev is not None:
                self.repeats += 1
            if self.scanning is not None and self.begin <= v < self.end:
                self._sample(v, self.scanning)
            self.next_vsync += VSYNC_US

    def _sample(self, v: float, f: Frame) -> None:
        self.refreshes += 1
        strip_rows = FIELD_ROWS // N_STRIPS
        if f.strips < N_STRIPS:
            self.tears += 1
        lat = []
        for y in SAMPLE_ROWS:
            row = int(y * FIELD_ROWS / DISP_ROWS)
            fi = f.field if row // strip_rows < f.strips else f.field - 1
            fi = max(fi, 0)
            lat.append(v + SCAN_START_US + y * DISP_LINE_US - self.fields[fi].captured(row))
        self.samples.append(sum(lat) / len(lat))

    def depth(self, t: float) -> int:
        """Frames the renderer counts as in VOP (pushed_seq - recycled) at t."""
        self.retiring = [f for f in self.retiring if f.recycled > t]
        return len(self.queue) + (self.scanning is not None) + len(self.retiring)

    def next_event(self, t: float) -> float:
        cands = [self.next_vsync] + [f.recycled for f in self.retiring if f.recycled > t]
        return min(c for c in cands if c > t)

    def push(self, f: Frame) -> int:
        self.queue.append(f)
        return self.depth(f.push)


@dataclass
class RunStats:
    samples: list[float]
    tears: int
    refreshes: int
    repeats: int
    drops: int
    fields: int
    inflight: list[float]
    recyc: list[float]
    lat_us: list[float]               # arrival -> push, what the shm3: lat_us= line reports
    windows: list[tuple[float, float]]  # (mean inflight, mean recyc_us) per 2 s window


def run(policy: str, seed: int, seconds: float, vop_mode: str) -> RunStats:
    rng = random.Random(seed)
    n = int(round(seconds * 59.94))
    fields = make_fields(rng, n + 2, t0=0.0)
    vop = Vop(vop_mode if policy != "SHM3_PRESENT_STRIP" else "mailbox", rng.uniform(0.0, VSYNC_US), fields)
    vop.begin, vop.end = fields[2].start, fields[n - 1].start
    t_free, consec, drops, full_after = 0.0, 0, 0, -1.0
    inflight, lat_us, win_marks = [], [], []
    for i in range(n):
        fd = fields[i]
        spike = SPIKE_US if rng.random() < SPIKE_P else 0.0
        if policy == "SHM3_PRESENT_STRIP":
            for s in range(N_STRIPS):
                t = max(fd.strip_done[s] + STRIP_REN_US + (spike if s == N_STRIPS - 1 else 0.0), t_free)
                vop.advance(t)
                inflight.append(vop.push(Frame(i, s + 1, t)))
                t_free = t
            lat_us.append(t_free - fd.arrival)
            win_marks.append((t_free, len(inflight), len(vop.recyc)))
            continue
        if policy in ("LATE_LATCH", "LATE_LATCH_UNCAPPED"):
            ready = fd.strip_done[-1] + LL_TAIL_US + spike
        else:
            ready = fd.commit + max(300.0, rng.gauss(POST_COMMIT_US, POST_COMMIT_SD_US)) + spike
        if full_after >= 0.0:            # the dropped frame's newer field: nothing pre-staged
            ready = max(ready, full_after + FULL_RENDER_US)
            full_after = -1.0
        ready = max(ready, t_free)
        vop.advance(ready)
        while vop.depth(ready) >= 4:      # NBUFS 4: no free surface until a recycle, nothing pre-staged
            t_rec = vop.next_event(ready)
            vop.advance(t_rec)
            ready = max(ready, t_rec + (FULL_RENDER_US if t_rec > fd.commit else 0.0))
            vop.advance(ready)
        if policy in ("DISP_LATEST", "LATE_LATCH"):
            t = ready
            while True:
                vop.advance(t)
                newer = fields[i + 1].commit <= t
                act = dp_decide(DP_CAP, vop.depth(t), newer, t - ready, consec)
                if act != WAIT:
                    break
                t = max(t + 1.0, min(ready + DP_WAIT_US, vop.next_event(t), fields[i + 1].commit))
            if act == DROP:
                drops += 1
                consec += 1
                t_free = t
                if newer:
                    full_after = t
                continue
            consec = 0
            ready = t
        inflight.append(vop.push(Frame(i, N_STRIPS, ready)))
        lat_us.append(ready - fd.arrival)
        t_free = ready
        win_marks.append((ready, len(inflight), len(vop.recyc)))
    vop.advance(fields[n - 1].commit + 3 * VSYNC_US)
    windows, w0, i0, r0 = [], 0.0, 0, 0
    for t, ni, nr in win_marks:
        if t - w0 >= 2e6:
            if ni > i0 and nr > r0:
                windows.append((statistics.fmean(inflight[i0:ni]), statistics.fmean(vop.recyc[r0:nr])))
            w0, i0, r0 = t, ni, nr
    return RunStats(vop.samples, vop.tears, vop.refreshes, vop.repeats, drops, n, inflight, vop.recyc,
                    lat_us, windows)


def pct(sorted_v: list[float], p: float) -> float:
    """Nearest rank, as n3_lat_stats.h."""
    k = max(1, -(-int(round(p * len(sorted_v))) // 100))
    return sorted_v[min(len(sorted_v), k) - 1]


def summarize(runs: list[RunStats]) -> dict:
    s = sorted(x for r in runs for x in r.samples)
    lat = sorted(x for r in runs for x in r.lat_us)
    refreshes = sum(r.refreshes for r in runs)
    fields_n = sum(r.fields for r in runs)
    win = [w for r in runs for w in r.windows]
    return {
        "mean_ms": statistics.fmean(s) / 1000.0,
        "p50_ms": pct(s, 50) / 1000.0,
        "p95_ms": pct(s, 95) / 1000.0,
        "max_ms": s[-1] / 1000.0,
        "tear_pct": 100.0 * sum(r.tears for r in runs) / refreshes,
        "drop_pct": 100.0 * sum(r.drops for r in runs) / fields_n,
        "repeat_pct": 100.0 * sum(r.repeats for r in runs) / refreshes,
        "inflight_mean": statistics.fmean(x for r in runs for x in r.inflight),
        "inflight_window_range": [min(w[0] for w in win), max(w[0] for w in win)] if win else [0, 0],
        "recyc_us_mean": statistics.fmean(x for r in runs for x in r.recyc),
        "recyc_us_min": min(x for r in runs for x in r.recyc),
        "recyc_us_window_range": [min(w[1] for w in win), max(w[1] for w in win)] if win else [0, 0],
        "lat_us_p50_p95": [pct(lat, 50), pct(lat, 95)],
        "windows_inflight_over_2_38_pct": 100.0 * sum(w[0] > 2.38 for w in win) / len(win) if win else 0.0,
        "windows": len(win),
        "refreshes": refreshes,
    }


def main(argv: list[str] | None = None) -> dict:
    ap = argparse.ArgumentParser(description=(__doc__ or "").splitlines()[0])
    ap.add_argument("--seconds", type=float, default=60.0)
    ap.add_argument("--seeds", type=int, default=8)
    ap.add_argument("--vop", choices=("fifo", "mailbox"), default="fifo")
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args(argv)
    out = {p: summarize([run(p, 1000 + k, a.seconds, a.vop) for k in range(a.seeds)]) for p in POLICIES}
    if a.json:
        print(json.dumps(out, indent=2))
    else:
        print(f"VOP={a.vop} seconds={a.seconds:g} seeds={a.seeds} (capture->scanout, ms; per 60 Hz refresh)")
        print(f"{'policy':20s} {'mean':>6s} {'p50':>6s} {'p95':>6s} {'max':>6s} {'tear%':>6s} {'drop%':>6s} "
              f"{'rep%':>5s} {'inflight':>13s} {'recyc_us':>13s} {'rmin':>6s} {'lat_us p50/p95':>15s}")
        for p, r in out.items():
            print(f"{p:20s} {r['mean_ms']:6.2f} {r['p50_ms']:6.2f} {r['p95_ms']:6.2f} {r['max_ms']:6.2f} "
                  f"{r['tear_pct']:6.2f} {r['drop_pct']:6.2f} {r['repeat_pct']:5.2f} "
                  f"{r['inflight_window_range'][0]:5.2f}-{r['inflight_window_range'][1]:5.2f}  "
                  f"{r['recyc_us_window_range'][0]:5.0f}-{r['recyc_us_window_range'][1]:5.0f} "
                  f"{r['recyc_us_min']:6.0f}  "
                  f"{r['lat_us_p50_p95'][0]:6.0f}/{r['lat_us_p50_p95'][1]:6.0f}")
    return out


if __name__ == "__main__":
    main()
