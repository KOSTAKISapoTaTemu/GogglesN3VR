# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/audit/latency_model.py: the stage budget is consistent and agrees with the overnight simulator."""
from __future__ import annotations

import importlib.util
from pathlib import Path
import sys

import pytest

REPO = Path(__file__).resolve().parents[1]


def _load(rel: str, name: str):
    spec = importlib.util.spec_from_file_location(name, REPO / rel)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod  # dataclasses look their module up there
    spec.loader.exec_module(mod)
    return mod


@pytest.fixture(scope="module")
def m():
    return _load("tools/audit/latency_model.py", "audit_latency_model").model(seconds=60.0, seeds=4)


def test_floor_is_below_every_policy(m) -> None:
    for std in ("NTSC", "PAL"):
        floor = m[f"{std}/fifo/FLOOR"]["mean_ms"]
        for k, r in m.items():
            if k.startswith(std) and not k.endswith("FLOOR") and not k.endswith("STRIP"):
                assert r["mean_ms"] > floor, k


def test_stage_budget_adds_up(m) -> None:
    # The stage means of complete fields add up to the per-refresh latency, less repeats of an older frame.
    for k, r in m.items():
        if k.endswith("STRIP"):
            continue
        total = sum(r["stage_ms"].values())
        assert abs(total - r["mean_ms"]) < 0.6 + 0.2 * r["repeat_pct"], (k, total, r["mean_ms"])


def test_policy_ranking(m) -> None:
    n = {k.split("/", 1)[1]: v["mean_ms"] for k, v in m.items() if k.startswith("NTSC/")}
    # FIFO VOP: dropping stacked frames helps; latest-wins VOP: it does not (the overnight report's two readings)
    assert n["fifo/DISP_LATEST"] < n["fifo/FIELD"] - 1.0
    assert n["mailbox/DISP_LATEST"] > n["mailbox/FIELD"]
    # the earlier push helps under either VOP, and STRIP is fastest only because it tears
    assert n["fifo/LATE_LATCH"] < n["fifo/FIELD"] - 1.0 and n["mailbox/LATE_LATCH"] < n["mailbox/FIELD"] - 1.0
    assert m["NTSC/mailbox/STRIP"]["tear_pct"] > 50.0
    # PAL fields (20 ms) never stack in a 60 Hz VOP: exp_disp_latest changes nothing there
    assert abs(m["PAL/fifo/DISP_LATEST"]["mean_ms"] - m["PAL/fifo/FIELD"]["mean_ms"]) < 0.1
    assert m["PAL/fifo/DISP_LATEST"]["drop_pct"] == 0.0


def test_exp_disp_latest_hides_the_latest_wins_signature(m) -> None:
    # recyc_min_us decides FIFO against latest-wins only with exp_disp_latest off: with it on, both read FIFO.
    assert m["NTSC/mailbox/FIELD"]["recyc_min_us"] < 16900
    assert m["NTSC/fifo/FIELD"]["recyc_min_us"] >= 17100
    assert m["NTSC/mailbox/DISP_LATEST"]["recyc_min_us"] >= 17100


def test_agrees_with_the_overnight_simulator(m) -> None:
    sim = _load("tools/overnight/sim_display_latency.py", "overnight_sim")
    for vop, mine in (("fifo", "FIELD"), ("mailbox", "FIELD")):
        theirs = sim.summarize([sim.run("FIELD_UNBOUNDED", 1000 + k, 60.0, vop) for k in range(4)])
        assert abs(theirs["mean_ms"] - m[f"NTSC/{vop}/{mine}"]["mean_ms"]) < 1.5, vop
