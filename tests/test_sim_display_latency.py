# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/overnight/sim_display_latency.py: the analog capture-to-scanout model keeps its conclusions."""

from __future__ import annotations

import importlib.util
import sys
from pathlib import Path

import pytest

SIM = Path(__file__).resolve().parents[1] / "tools" / "overnight" / "sim_display_latency.py"


@pytest.fixture(scope="module")
def sim():
    spec = importlib.util.spec_from_file_location("sim_display_latency", SIM)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod   # dataclasses look their module up while the file runs
    spec.loader.exec_module(mod)
    return mod


@pytest.fixture(scope="module")
def results(sim):
    return {vop: sim.main(["--seconds", "30", "--seeds", "3", "--vop", vop, "--json"]) for vop in ("fifo", "mailbox")}


def test_rule_matches_n3_disp_policy(sim) -> None:
    d = sim.dp_decide
    assert d(0, 5, True, 1e9, 0) == sim.PUSH                  # off
    assert d(2, 1, True, 0, 0) == sim.PUSH                    # room in VOP
    assert d(2, 2, True, 0, 0) == sim.DROP                    # newer field: latest only
    assert d(2, 2, False, 1999, 0) == sim.WAIT                # grace for a late recycle callback
    assert d(2, 2, False, 2000, 0) == sim.DROP
    assert d(2, 3, True, 0, 1) == sim.PUSH                    # never two drops in a row


def test_whole_field_policies_never_tear(results) -> None:
    for r in results.values():
        for p in ("FIELD_UNBOUNDED", "DISP_LATEST", "LATE_LATCH", "LATE_LATCH_UNCAPPED"):
            assert r[p]["tear_pct"] == 0.0
        assert r["SHM3_PRESENT_STRIP"]["tear_pct"] > 50.0     # strips latch mid-field most refreshes


def test_queue_rule_helps_only_a_fifo_vop(results) -> None:
    fifo, mbox = results["fifo"], results["mailbox"]
    assert fifo["DISP_LATEST"]["mean_ms"] < fifo["FIELD_UNBOUNDED"]["mean_ms"] - 1.0
    assert mbox["DISP_LATEST"]["mean_ms"] > mbox["FIELD_UNBOUNDED"]["mean_ms"]
    assert fifo["DISP_LATEST"]["inflight_window_range"][1] <= 2.01
    assert fifo["FIELD_UNBOUNDED"]["inflight_window_range"][1] > 2.5


def test_earlier_push_helps_either_way(results) -> None:
    for r in results.values():
        assert r["LATE_LATCH_UNCAPPED"]["mean_ms"] < r["FIELD_UNBOUNDED"]["mean_ms"] - 0.8


def test_recycle_minimum_tells_fifo_from_latest_wins(results) -> None:
    """The renderer's recyc_min_us= decides on the goggles which model holds (threshold ~16.9 ms)."""
    assert results["fifo"]["FIELD_UNBOUNDED"]["recyc_us_min"] > 16900
    assert results["mailbox"]["FIELD_UNBOUNDED"]["recyc_us_min"] < 16900
