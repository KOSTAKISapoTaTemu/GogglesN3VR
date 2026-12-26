# SPDX-License-Identifier: GPL-3.0-or-later
"""DUAL starts in the 16 B/sample format (dup=1): what arming the path alignment before the first tune would save,
and whether it fits the start-up ordering rules (Goal 2.2b, design only; nothing here is built into the hooks).

Shipped order (s2_ap_hook.c, s2_sdr_daemon_n3.c):
    setup -> first_tune_gate (waits for a gap after DJI's phy_arg_1, AR 35.4) -> release hold -> CMD_SET_BW ->
    ONE hop to nf (tune_5g_sync; path_align_apply runs here but is not armed) -> re-hold after ms > 0 ->
    first stream request: detect_dual_dup2 -> dup=1 -> path_align_arm -> two more requests in dup=1 (M7 overruns,
    blocks lost) -> dup_streak >= 2 -> n3_tune_and_clock: release, hop nf+-1, hop nf (path_align_apply MOVES the
    mode-3 antenna at this switch), re-hold -> dup=0.

Pre-arm design:
    the daemon asks for the alignment with the first tune (a flag in CMD_TUNE_5G a1, only to a hook that reports a
    new cap bit, only when the antenna in use is DUAL at 10 MHz); the hook calls path_align_arm() before
    tune_5g_sync(). path_align_apply() already runs inside tune_5g_sync() after the hold is released and before the
    slot words are written, so the table is read at the FIRST switch and the first stream is already dup=0.

What this module models (all times in ms on the radio clock):
    - DJI's phy_arg_1 every 640 ms (AR 35.4/35.5; this unit 1995/2635/3275/3915, issue #15 2032/2672/3312),
      L1C2's own slot schedule every 480 ms with a random phase, a hop = next slot change + 35 ms
      (tune_5g_sync's settle) + command time.
    - the gate opens 45 ms after a phy_arg_1 (FIRST_TUNE_AT_MS) and the hold is open for one hop.
    - path_align_apply: 8 reads + 8 writes + 8 read-backs of SHARERAM at ~80 AP cycles each (AR 33.4) = ~3 us.
    - dup=1 at a DUAL start in 6 of 8 starts (AR 34.10; 10 of 16 different modes in AR 28), blocks lost before the
      heal 72/98/86/94/95/94 (AR 34.10), heal retune ~40 fields (AR 28).
    - q: probability that the radio's measured result is already valid at the first tune (unknown offline; the
      refusal path writes nothing and the shipped heal still runs, tools/overnight/path_prearm_check.c).

Run:  python tools/overnight/sim_dup1_prearm.py
"""
from __future__ import annotations

import random
from dataclasses import dataclass

PHY_ARG1_MS = (1995, 2635, 3275, 3915, 4555, 5195)   # this unit (AR 35.5); period 640
PHY_PERIOD = 640.0
SLOT_PERIOD = 480.0
SETTLE_MS = 35.0          # tune_5g_sync returns 35 ms after CUR_NF reaches nf
CMD_MS = 1.0              # one USB command round trip (start trace: ~6 commands are a few ms)
GATE_AT_MS = 45.0         # FIRST_TUNE_AT_MS
PA_APPLY_US = 24 * 80 / 624.0   # 24 uncached SHARERAM accesses at ~80 AP cycles (AR 33.4) at 624 MHz
LOST_BLOCKS = (72, 98, 86, 94, 95, 94)    # AR 34.10, the six dup=1 starts
P_DUP = 6.0 / 8.0
HEAL_FIELDS = 40.0        # AR 28: "the retune itself costs about 40 fields, once"
EPOCH_MS = 4 * 1000.0 / 59.94   # one NTSC stream request (4 fields)


@dataclass
class Start:
    lost_blocks: float
    hold_windows: int          # times the slot hold was released in the start
    open_ms: float             # total time with the hold released
    first_open_ms: float       # the first tune's window
    first_margin_ms: float     # time from the first tune's re-hold to the next phy_arg_1
    heal_overlaps_phy: bool    # a heal window contains a phy_arg_1 (AR 35.2 exposure, not proven hazardous)
    dual_clean_ms: float       # radio time of the first clean (dup=0) DUAL field
    pa_writes_at: str          # "none" | "first" | "heal"
    pa_apply_in_window: bool   # every path_align_apply ran with the hold released, before the slot write


def hop_ms(t: float, slot_phase: float) -> float:
    """Time from t until tune_5g_sync returns: the next L1C2 slot change, then the 35 ms settle."""
    k = int((t - slot_phase) // SLOT_PERIOD) + 1
    return slot_phase + k * SLOT_PERIOD - t + SETTLE_MS + CMD_MS


def next_phy(t: float) -> float:
    for a in PHY_ARG1_MS:
        if a > t:
            return float(a)
    return PHY_ARG1_MS[-1] + PHY_PERIOD * (int((t - PHY_ARG1_MS[-1]) // PHY_PERIOD) + 1)


def one_start(policy: str, rng: random.Random, q_valid: float = 1.0, ready_ms: float | None = None,
              dual: bool = True) -> Start:
    slot_phase = rng.uniform(0.0, SLOT_PERIOD)
    ready = ready_ms if ready_ms is not None else rng.uniform(1700.0, 3600.0)   # radio time the daemon reaches the gate
    # first_tune_gate: open at 45 ms after the next phy_arg_1 whose window [40, 70] is not over yet
    prev = max([a for a in PHY_ARG1_MS if a <= ready] or [PHY_ARG1_MS[0] - PHY_PERIOD])
    t_open = ready if prev + 40.0 <= ready <= prev + 70.0 else next_phy(ready - 70.0) + GATE_AT_MS
    if t_open < ready:
        t_open = next_phy(ready) + GATE_AT_MS
    t = t_open + 2 * CMD_MS                  # release + CMD_SET_BW
    modes_differ = rng.random() < P_DUP
    valid = rng.random() < q_valid
    armed = policy == "prearm" and dual
    pa_at = "none"
    in_window = True
    if armed:
        if modes_differ and valid:
            pa_at = "first"                  # path_align_apply inside this CMD_TUNE_5G, before the slot write
        t += PA_APPLY_US / 1000.0
    t += hop_ms(t, slot_phase)
    first_close = t + CMD_MS                 # re-hold after ms > 0
    first_open = first_close - t_open
    margin = next_phy(t_open) - first_close
    windows, open_total = 1, first_open
    dup = dual and modes_differ and pa_at != "first"
    lost = 0.0
    heal_overlap = False
    t_stream = first_close + 3 * CMD_MS
    clean = t_stream
    if dup:
        lost = float(rng.choice(LOST_BLOCKS))
        t_heal = t_stream + 2 * EPOCH_MS     # dup_streak >= 2
        if pa_at == "none":
            pa_at = "heal"
        h0 = t_heal + CMD_MS
        h = h0 + 2 * CMD_MS
        h += hop_ms(h, slot_phase)           # aux nf+-1
        h += hop_ms(h, slot_phase)           # nf: the moved table is read here
        h1 = h + CMD_MS
        windows += 1
        open_total += h1 - h0
        heal_overlap = any(h0 <= a <= h1 for a in (*PHY_ARG1_MS, *[PHY_ARG1_MS[-1] + PHY_PERIOD * i for i in range(1, 6)]))
        clean = max(h1, t_heal + HEAL_FIELDS * 1000.0 / 59.94)
    return Start(lost, windows, open_total, first_open, margin, heal_overlap, clean, pa_at, in_window)


def summary(policy: str, n: int = 20000, seed: int = 1, q_valid: float = 1.0, dual: bool = True) -> dict:
    # one generator per start, so that both policies see the same radio, modes and timing (a paired comparison)
    s = [one_start(policy, random.Random(seed * 1000003 + i), q_valid, dual=dual) for i in range(n)]
    return {
        "lost_blocks_per_start": sum(x.lost_blocks for x in s) / n,
        "hold_windows_per_start": sum(x.hold_windows for x in s) / n,
        "open_ms_per_start": sum(x.open_ms for x in s) / n,
        "first_open_ms_max": max(x.first_open_ms for x in s),
        "first_margin_ms_min": min(x.first_margin_ms for x in s),
        "heal_overlap_per_start": sum(x.heal_overlaps_phy for x in s) / n,
        "starts_with_heal": sum(x.hold_windows > 1 for x in s) / n,
        "pa_first": sum(x.pa_writes_at == "first" for x in s) / n,
        "pa_heal": sum(x.pa_writes_at == "heal" for x in s) / n,
        "pa_writes_single_ant": 0 if dual else sum(x.pa_writes_at != "none" for x in s),
    }


def main() -> int:
    for q in (1.0, 0.5, 0.0):
        print(f"\n## measured result valid at the first tune: q = {q:g}")
        for pol in ("shipped", "prearm"):
            r = summary(pol, q_valid=q)
            print(f"{pol:8s} " + "  ".join(f"{k}={v:.3f}" if isinstance(v, float) else f"{k}={v}" for k, v in r.items()))
    print("\n## one antenna (no DUAL): pre-arm never writes")
    print(summary("prearm", dual=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
