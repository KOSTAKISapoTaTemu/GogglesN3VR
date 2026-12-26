# SPDX-License-Identifier: GPL-3.0-or-later
"""DUAL antenna: both antennas in the radio's 8-byte format (sdr/n3_path_align.h)."""
from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"


def _func(src: str, head: str) -> str:
    body = src[src.rindex(head):]
    return body[: body.index("\n}\n") + 2]


def test_native(tmp_path: Path) -> None:
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    exe = tmp_path / "path_align.exe"
    subprocess.run([compiler, "-O2", "-Wall", "-Wextra", "-Werror", "-D_USE_MATH_DEFINES",
                    ROOT / "sdr" / "test_n3_path_align.c", "-lm", "-o", exe], check=True, timeout=90)
    subprocess.run([exe], check=True, timeout=30)


def test_hook_arms_only_on_the_16_byte_format() -> None:
    hook = (ROOT / "s2_ap_hook.c").read_text(encoding="utf-8")
    # the shipped arm on the 16-byte format, and the opt-in exp_pa_prearm one (CMD_TUNE_5G a1, tests/test_pa_prearm.py)
    assert hook.count("path_align_arm(") == 2
    stream = hook[hook.rindex("run_iq_field_fm(void *dev"):]
    probe = stream.index("dup2 = detect_dual_dup2(psrc);")
    assert "if (dup2) path_align_arm(&g_path_align);" in stream[probe:probe + 400]
    assert hook.count("if (req->a1 & ODJI_TUNE_PA_PREARM) path_align_arm(&g_path_align);") == 1


def test_hook_moves_before_the_switch_and_puts_back_before_dji() -> None:
    hook = (ROOT / "s2_ap_hook.c").read_text(encoding="utf-8")
    tune = _func(hook, "static uint32_t tune_5g_sync(")
    n3 = tune[tune.index("#else"):]
    # The radio takes the path modes when it prepares the new channel.
    assert n3.index("path_align_apply(&g_path_align);") < n3.index("REG32(L1C_SCAN_SLOT0) = w0;")
    restore = _func(hook, "static void restore_digital_stock(void)")
    n3 = restore[restore.index("#else"):]
    assert n3.index("path_align_restore(&g_path_align);") < n3.index("set_bw_code(5u);")


def test_daemon_retunes_once_when_dual_is_slow() -> None:
    """The fix needs this: the move takes effect at the daemon's one retune."""
    daemon = (ROOT / "s2_sdr_daemon_n3.c").read_text(encoding="utf-8")
    heal = daemon[daemon.index("if (asel == 4u && cur_dup != 0u) {"):]
    heal = heal[: heal.index("dup_streak = 0u;\n                    }\n")]
    assert "n3_tune_and_clock(fd, last_tuned_nf)" in heal
    assert heal.index("n3_tune_and_clock(fd, last_tuned_nf)") < heal.index("g_dual_fallback = 1;")
