# SPDX-License-Identifier: GPL-3.0-or-later
"""The DC tracker is on by default, but only with a radio hook that has the new fit.

The circle fit of older hooks breaks V-sync (docs/ANALOG_RESEARCH.md 11.5)."""

from __future__ import annotations

import hashlib
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "device" / "analog-sdr"
PREBUILT = ROOT / "device" / "prebuilt" / "analog"


def _daemon() -> str:
    return (SRC / "s2_sdr_daemon_n3.c").read_text(encoding="utf-8")


def test_tracker_needs_the_hooks_capability() -> None:
    d = _daemon()
    assert re.search(r"static volatile u32 g_dcfit = 1u;", d)
    gate = d[d.index("static int dcfit_on(void)"):]
    gate = gate[:gate.index("\n}\n")]
    assert "g_dcfit" in gate and "g_hook_caps & ODJI_CAP_DCFIT" in gate
    # The stream request goes through the gate, never through the bare setting.
    requests = [line for line in d.splitlines() if "fm_flags |= FM_FLAG_DC_FIT" in line]
    assert len(requests) == 1 and "cp_on && dcfit_on()" in requests[0]


def test_tracker_can_be_turned_off_for_good() -> None:
    d = _daemon()
    assert '#define PATH_NO_DCFIT ODJI_DIR "/no_dcfit"' in d
    entry = d[d.index('starts_with(line, "set-mode analog")'):]
    fresh = entry.index("if (!was_analog) {\n                                pick_startup_bw();")
    assert fresh < entry.index("g_dcfit = path_exists(PATH_NO_DCFIT) ? 0u : 1u;") < entry.index("CMD_SET_BW, g_rf_bw")


def test_log_shows_whether_the_tracker_runs() -> None:
    assert 'buf_str(pp, " dcfit="); pp = buf_u64(pp, (u64)dcfit_on())' in _daemon()


def test_shipped_hook_is_the_new_one_and_fits() -> None:
    blob = (PREBUILT / "s2_ap_hook.bin").read_bytes()
    assert len(blob) <= 24 * 1024
    sha = hashlib.sha256(blob).hexdigest()
    assert not sha.startswith("68266268"), "this hook has the old circle fit"
    sums = (PREBUILT / "SHA256SUMS.txt").read_text(encoding="ascii")
    assert f"{sha}  s2_ap_hook.bin" in sums


def test_one_hook_can_be_installed_without_the_other() -> None:
    ps = (SRC / "build_hooks.ps1").read_text(encoding="utf-8")
    assert "[ValidateSet('s2_ap_hook', 's2_cp_hook_n3')]" in ps and "[string[]]$Install" in ps
