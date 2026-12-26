# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/overnight/sim_bw5_ring.py: the 20 MHz ring model matches the goggles data and keeps its conclusions,
and its constants match s2_ring_snap.h / s2_bw5_v2.h and the opt-in wiring in the hook and the daemon."""

from __future__ import annotations

import importlib.util
import re
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
SIM = ROOT / "tools" / "overnight" / "sim_bw5_ring.py"
SDR = ROOT / "device" / "analog-sdr"


@pytest.fixture(scope="module")
def sim():
    spec = importlib.util.spec_from_file_location("sim_bw5_ring", SIM)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod   # dataclasses look their module up while the file runs
    spec.loader.exec_module(mod)
    return mod


def run(sim, **kw):
    return sim.mean_rates(sim.Params(seconds=kw.pop("seconds", 4.0), **kw), 1)


def test_constants_match_headers(sim) -> None:
    v2 = (SDR / "s2_bw5_v2.h").read_text(encoding="utf-8")
    snap = (SDR / "s2_ring_snap.h").read_text(encoding="utf-8")
    hook = (SDR / "s2_ap_hook.c").read_text(encoding="utf-8")
    assert "#define RING_SHORT_CHUNK 4096u" in snap and sim.RING_SHORT_CHUNK == 4096
    assert "#define IQ_BW5_MAX         0x0008a000u" in hook and sim.RING_LEN == 0x8A000
    assert sim.SNAP_V1 == 253952 and sim.SNAP_V2 == 311296 and sim.YIELD_GUARD == 188416
    for name, val in (("BW5V2_YIELD_LOW", sim.YIELD_LOW), ("BW5V2_YIELD_EARLY", sim.YIELD_EARLY),
                      ("BW5V2_TICK_B", 245760), ("BW5V2_YIELD_EVERY", 25), ("BW5V2_FM_FLAG", 0x10000)):
        m = re.search(rf"#define {name}\s+(0x[0-9a-f]+|\d+)u", v2)
        assert m and int(m.group(1), 0) == val, name


def test_model_reproduces_goggles_job_shape(sim) -> None:
    """Section 34.6: jobs of 4..2,004 outputs, 25.9 cycles per output over all jobs, CP ~64 %."""
    r = run(sim)
    assert 22.5 < r["cyc_per_out"] < 27.5
    assert 400 < r["mean_job"] < 700
    assert 0.55 < r["cp_load"] < 0.70


def test_doc_table_split(sim) -> None:
    per_s, per_req = sim.doc_fit()
    assert 3.5 < per_s < 4.8 and 0.3 < per_req < 0.5


def test_shipped_loop_loses_blocks_inside_long_requests(sim) -> None:
    """The cause that longer requests cannot remove: snaps right after the 25-tick yield."""
    r = run(sim, policy="v1", mult=8, lag_hi_us=1250.0, seconds=6.0)
    assert r["yield"] > 2.0 and r["yield"] > 4 * r["start"]
    assert r["laps"] == 0.0


def test_longer_requests_roughly_halve_losses(sim) -> None:
    x1 = run(sim, policy="v1", mult=1, seconds=6.0)["loss"]
    x8 = run(sim, policy="v1", mult=8, seconds=6.0)["loss"]
    assert 6.0 < x1 < 12.5 and 2.5 < x8 < 6.0 and 1.6 < x1 / x8 < 3.5


def test_v2_removes_losses_without_laps(sim) -> None:
    for mult in (1, 8):
        r = run(sim, policy="v2", mult=mult, lag_hi_us=1250.0, seconds=6.0)
        assert r["loss"] == 0.0 and r["laps"] == 0.0
        assert r["yields"] >= 36.0   # never fewer yields than the shipped loop


def test_v2_tolerates_four_times_the_fitted_wake_latency(sim) -> None:
    r = run(sim, policy="v2", mult=8, lag_hi_us=1250.0, wake_us=50.0, seconds=6.0)
    assert r["loss"] < 0.2 and r["laps"] == 0.0


def test_sweep_spread_removes_pipelined_start_snaps(sim) -> None:
    v1 = run(sim, policy="v1", mult=1, lag_hi_us=1250.0, seconds=6.0)
    so = run(sim, policy="sweep_only", mult=1, lag_hi_us=1250.0, seconds=6.0)
    assert v1["start"] > 1.0 and so["start"] < 0.3


def test_opt_in_wiring() -> None:
    hook = (SDR / "s2_ap_hook.c").read_text(encoding="utf-8")
    daemon = (SDR / "s2_sdr_daemon_n3.c").read_text(encoding="utf-8")
    offload = (SDR / "sdr" / "s2_cp_offload.h").read_text(encoding="utf-8")
    assert "#define ODJI_CAP_BW5_V2     (1u << 3)" in offload
    assert "#define ODJI_CAP_BW5_V2      (1u << 3)" in daemon
    # the hook acts only on the flag, and only on the short ring (20 MHz, or the QUAD4R ring at 16 B a sample)
    assert "const int      v2_req     = (flags & BW5V2_FM_FLAG) != 0u;" in hook
    assert "const int      bw5v2      = v2_req && short_ring;" in hook
    # the daemon: on by default since v0.6.0 (off with no_bw5_v2 or set-bw5-v2 0), sent at 20 MHz or for QUAD,
    # only to a hook that reports the bit
    assert "static volatile u32 g_bw5_v2 = 1u;" in daemon
    assert "g_bw5_v2 = path_exists(PATH_NO_BW5_V2) ? 0u : 1u;" in daemon
    assert "return g_bw5_v2 && (g_hook_caps & ODJI_CAP_BW5_V2) && g_rf_bw == 5u ? 1 : 0;" in daemon
    assert ("if (cp_on && (bw5_v2_on() || (g_bw5_v2 && (g_hook_caps & ODJI_CAP_BW5_V2) && sel_ant == ANT_QUAD)))"
            " fm_flags |= FM_FLAG_BW5_V2;") in daemon
    assert 'PATH_NO_BW5_V2 ODJI_DIR "/no_bw5_v2"' in daemon and 'starts_with(line, "set-bw5-v2 ")' in daemon
    assert "exp_bw5_v2" not in daemon
    # shipped yield path unchanged for everything else
    assert "} else if (XTASK_GET_TICK() - last_yield_tick >= 25u) {" in hook
    # rule 5: a wait for a TX slot sends the v2 loop back to the poll and snap before it reads
    wait = hook[hook.index("while ((tx_slot_seq - g_tx_rd) >= TX_RING_SLOTS) {"):]
    wait = wait[:wait.index("uint32_t slot = tx_slot_seq & TX_RING_MASK;")]
    assert "if (bw5v2 && tw != 0u) continue;" in wait
    assert wait.index("if (g_tx_err || tw > 1500u) break;") < wait.index("if (bw5v2 && tw != 0u) continue;")


def test_ap_linker_guard() -> None:
    ld = (SDR / "s2_ap_hook.ld").read_text(encoding="utf-8")
    assert "HOOK_RAM  (rw) : ORIGIN = 0x61180000, LENGTH = 504K" in ld
    assert "ASSERT(__bss_end <= 0x611fe000" in ld
    cp_ld = (SDR / "s2_cp_hook_n3.ld").read_text(encoding="utf-8")
    assert "CP_RAM  (rw) : ORIGIN = 0x611fe000" in cp_ld
