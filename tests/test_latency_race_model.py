# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/audit/latency_model.py --race: what beam racing (exp_race) and a locked panel would buy.

FIELD pushes each field when it is whole (today). RACE pushes it early, when every band still to come is
predicted in the surface before the scan beam reaches it (the rule of device/analog-sdr/n3_vsync.h). GENLOCK and
GL_RACE lock the panel's refresh to the source (not built: a panel retime is a mode-set, see the overnight
report). The numbers are a model, to be checked on the goggles with the morning plan."""
from __future__ import annotations

import importlib.util
from pathlib import Path
import sys

import pytest

REPO = Path(__file__).resolve().parents[1]


def _load():
    spec = importlib.util.spec_from_file_location("audit_latency_model_race", REPO / "tools/audit/latency_model.py")
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules["audit_latency_model_race"] = mod  # dataclasses look their module up there
    spec.loader.exec_module(mod)
    return mod


@pytest.fixture(scope="module")
def lm():
    return _load()


@pytest.fixture(scope="module")
def r(lm):
    return lm.race_model(seconds=60.0, seeds=4)


def test_race_reaches_the_sub_30_ms_target(r) -> None:
    ntsc = r["NTSC/RACE"]
    assert ntsc["mean_ms"] < 25.0 and ntsc["p95_ms"] < 30.0
    pal = r["PAL/RACE"]
    assert pal["mean_ms"] < 25.0 and pal["p95_ms"] < 32.0
    for std in ("NTSC", "PAL"):
        assert r[f"{std}/RACE"]["mean_ms"] < r[f"{std}/FIELD"]["mean_ms"] - 10.0, std
        assert r[f"{std}/RACE"]["p95_ms"] < r[f"{std}/FIELD"]["p95_ms"] - 10.0, std


def test_race_tears_rarely(r) -> None:
    for std in ("NTSC", "PAL"):
        assert r[f"{std}/RACE"]["tear_pct"] < 1.0, std
        assert r[f"{std}/FIELD"]["tear_pct"] == 0.0, std
        assert r[f"{std}/RACE"]["race_pct"] > 50.0, std


def test_field_agrees_with_the_stage_model(lm, r) -> None:
    base = lm.model(seconds=60.0, seeds=4)
    for std in ("NTSC", "PAL"):
        assert abs(r[f"{std}/FIELD"]["mean_ms"] - base[f"{std}/mailbox/FIELD"]["mean_ms"]) < 1.5, std
        assert abs(r[f"{std}/FIELD"]["p95_ms"] - base[f"{std}/mailbox/FIELD"]["p95_ms"]) < 1.5, std
        # whole-field present cannot reach the target on an unlocked panel: the floor alone misses p95 < 30
        assert base[f"{std}/fifo/FLOOR"]["p95_ms"] > 30.0, std


def test_genlock_removes_the_phase_spread(r) -> None:
    for std in ("NTSC", "PAL"):
        gl = r[f"{std}/GENLOCK"]
        assert gl["p95_ms"] - gl["p50_ms"] < 1.5, std
        assert gl["p95_ms"] < r[f"{std}/FIELD"]["p95_ms"] - 8.0, std
        assert r[f"{std}/GL_RACE"]["mean_ms"] < r[f"{std}/RACE"]["mean_ms"], std


def test_a_wider_margin_tears_less(lm) -> None:
    tight = lm.race_model(seconds=60.0, seeds=3, margin_us=300.0)["NTSC/RACE"]
    wide = lm.race_model(seconds=60.0, seeds=3, margin_us=3000.0)["NTSC/RACE"]
    assert wide["tear_pct"] <= tight["tear_pct"]
    assert wide["mean_ms"] >= tight["mean_ms"]
