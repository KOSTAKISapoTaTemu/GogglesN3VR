# SPDX-License-Identifier: GPL-3.0-or-later
"""Log writes off the video and USB threads, and the freeze counter (docs/ANALOG_RESEARCH.md §30)."""

from __future__ import annotations

import os
import re
import shutil
import subprocess
from pathlib import Path

import pytest

SDR = Path(__file__).resolve().parents[1] / "device" / "analog-sdr" / "sdr"
DAEMON = SDR.parent / "s2_sdr_daemon_n3.c"


@pytest.mark.parametrize("suite", ["log_ring", "freeze"])
def test_native(tmp_path: Path, suite: str) -> None:
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    exe = tmp_path / f"{suite}.exe"
    extra = os.environ.get("N3_TEST_CFLAGS", "").split()
    subprocess.run([compiler, "-O2", "-Wall", "-Wextra", *extra, SDR / f"test_n3_{suite}.c", "-lpthread", "-o", exe],
                   check=True, timeout=90)
    out = subprocess.run([exe], cwd=tmp_path, capture_output=True, text=True, timeout=60)
    assert out.returncode == 0, out.stdout + out.stderr


def _src() -> str:
    return DAEMON.read_text(encoding="utf-8")


def _body(name: str) -> str:
    src = _src()
    start = re.search(rf"^(?:static )?(?:__attribute__\(\(noinline\)\) )?(?:void |int |sdr_shm3_t \*){name}\([^;]*?\)\n\{{", src, re.M)
    assert start, name
    return src[start.start():src.index("\n}\n", start.start())]


def test_log_lines_go_through_one_function() -> None:
    """A direct write to the log can wait for the disk, so only these two may do it."""
    assert re.findall(r"sys_write\([12],", _src()) == re.findall(r"sys_write\([12],", _body("log_drain")) == ["sys_write(1,"]
    assert "sys_write(fd, s, n)" in _body("log_write")


def test_video_and_usb_threads_use_the_rings() -> None:
    demod, main = _body("demod_worker_main"), _body("c_main")
    assert "log_use_ring(&g_log_video)" in demod[:demod.index("for (;;) {")]
    assert main.count("log_use_ring(&g_log_usb)") == 1
    # Until the thread that empties the rings runs, or if it never does, the lines are written directly.
    write = _body("log_write")
    assert write.index("if (__atomic_load_n(&g_aux_ok") < write.index("n3_log_put(") < write.index("sys_write(fd")
    # The background threads write directly: the rings take one writer each.
    for name in ("aux_worker_main", "dvr_worker_main", "par_helper_loop"):
        assert "log_use_ring" not in _body(name), name


def test_background_thread_writes_log_and_status() -> None:
    aux = _body("aux_worker_main")
    assert aux.index("g_aux_seq, __ATOMIC_ACQUIRE") < aux.index("log_drain(&g_log_video)") < aux.index("FUTEX_WAIT_PRIVATE")
    assert "log_drain(&g_log_usb)" in aux and "write_analog_status_now(" in aux


def test_freezes_are_measured_and_reported() -> None:
    demod = _body("demod_worker_main")
    assert demod.count("n3_freeze_shown(&fz,") == 2 and demod.count("n3_freeze_restart(&fz)") == 1
    for part in ("fz.wait", "fz.dec", "fz.file"):
        assert f"n3_freeze_max(&{part}," in demod
    assert demod.count("n3_freeze_max(&fz.file,") == 2      # finished fields and the strips before them
    for key in (" freezes=", " freeze_max_ms=", " restarts=", " poll_ms="):
        assert f'"{key}"' in demod, key
    assert '"freezes="' in _src() and '"freeze_max_ms="' in _src()


def test_memory_lock_leaves_the_recorder_out() -> None:
    src = _src()
    assert "MCL_CURRENT | MCL_ONFAULT" in src and "MCL_FUTURE" not in src
    lock = _body("lock_hot_memory")
    for buf in ("g_dvr_raw", "g_dvr_jpg", "g_dvr_canvas", "g_dvr_idx", "g_canvas", "g_iq_buf"):
        assert f"UNLOCK({buf})" in lock, buf
    assert "SYS_mlock2" in _body("shm_map_file") and "MLOCK_ONFAULT" in _body("shm_map_file")
