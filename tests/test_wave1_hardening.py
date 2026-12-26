# SPDX-License-Identifier: GPL-3.0-or-later
"""Wave 1 regressions: /vendor transaction recovery, adb-restart gating, stream start race,
stock-UI restore on a failed start, and critical-task shutdown (2026-12-14 audit P0-1..P0-3)."""

from __future__ import annotations

import os
import shutil
import subprocess
import threading
import time
from pathlib import Path
from typing import Any
from unittest.mock import MagicMock, patch

import pytest

from openn3display import analog as analog_mod
from openn3display import app as app_mod
from openn3display.analog import (
    MENU_IDLE_CHECK,
    MENU_VERIFIED_MARK,
    AnalogController,
    _VENDOR_GUARD,
)
from openn3display.config import StreamConfig
from openn3display.device import DeviceController
from openn3display.state import AppState, DeviceTaskRunner, StateMachine


def _posix_shell() -> str:
    shell = shutil.which("sh")
    if os.name == "nt":
        git_sh = Path(os.environ.get("ProgramFiles", "C:/Program Files")) / "Git/bin/sh.exe"
        if git_sh.exists():
            shell = str(git_sh)
    if not shell:
        pytest.skip("No POSIX shell available")
    return shell


# --------------------------------------------------------------- device-side /vendor guard

FAKE_MOUNT = r"""
mount() {
    echo "$2" >> mount.log
    echo "x /vendor ext4 ${2#remount,},seclabel 0 0" > mounts
}
"""


def _guard_script(tmp: Path) -> Path:
    body = _VENDOR_GUARD.replace(analog_mod.VENDOR_TXN_LOCK, "./lock")
    body = body.replace("/proc/sys/kernel/random/boot_id", "./boot_id").replace("/proc/mounts", "./mounts")
    body = body.replace("#!/system/bin/sh\n", "#!/bin/sh\n" + FAKE_MOUNT, 1)
    path = tmp / "guard.sh"
    path.write_bytes(body.encode())
    (tmp / "boot_id").write_text("boot-a\n")
    (tmp / "mounts").write_text("x /vendor ext4 ro,seclabel 0 0\n")
    return path


def _run(tmp: Path, script: str, timeout: float = 20.0) -> subprocess.CompletedProcess:
    return subprocess.run(
        [_posix_shell(), "-c", script], cwd=tmp, capture_output=True, text=True, timeout=timeout
    )


def test_vendor_guard_owns_rw_window_and_remounts_ro_on_done(tmp_path: Path) -> None:
    _guard_script(tmp_path)
    r = _run(
        tmp_path,
        "sh guard.sh 20 & g=$!; i=0; while [ ! -e lock/ready ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i+1)); done; "
        "grep -q ' rw,' mounts && echo RW_OPEN; : > lock/done; wait $g; echo rc=$?",
    )
    assert "RW_OPEN" in r.stdout and "rc=0" in r.stdout, r.stdout + r.stderr
    assert (tmp_path / "mount.log").read_text().split() == ["remount,rw", "remount,ro"]
    assert " ro," in (tmp_path / "mounts").read_text()
    assert not (tmp_path / "lock").exists()


def test_vendor_guard_remounts_ro_at_deadline_and_ignores_hangup(tmp_path: Path) -> None:
    # No host ever says "done" (USB unplugged): /vendor must still go back to ro.
    _guard_script(tmp_path)
    r = _run(tmp_path, "sh guard.sh 1 & g=$!; sleep 0.3; kill -HUP $g 2>/dev/null; wait $g; echo rc=$?")
    assert "rc=0" in r.stdout, r.stdout + r.stderr
    assert (tmp_path / "mount.log").read_text().split() == ["remount,rw", "remount,ro"]
    assert not (tmp_path / "lock").exists()


def test_vendor_guard_refuses_a_live_lock_and_reclaims_a_stale_one(tmp_path: Path) -> None:
    _guard_script(tmp_path)
    r = _run(
        tmp_path,
        "sleep 30 & sp=$!; mkdir lock; echo boot-a > lock/boot_id; echo $sp > lock/pid; "
        "sh guard.sh 1; echo rc=$?; kill $sp",
    )
    assert "BUSY" in r.stdout and "rc=3" in r.stdout, r.stdout + r.stderr
    assert not (tmp_path / "mount.log").exists()
    assert (tmp_path / "lock").is_dir()  # someone else's lock is left alone

    # A lock from before a reboot (other boot_id) is stale and reclaimed.
    (tmp_path / "lock" / "boot_id").write_text("boot-old\n")
    r = _run(tmp_path, "sh guard.sh 1; echo rc=$?")
    assert "rc=0" in r.stdout, r.stdout + r.stderr
    assert (tmp_path / "mount.log").read_text().split() == ["remount,rw", "remount,ro"]
    assert not (tmp_path / "lock").exists()


def test_vendor_guard_treats_a_fresh_pidless_lock_as_busy(tmp_path: Path) -> None:
    # mkdir happens before the pid write: a lock seen in that gap is not stale.
    _guard_script(tmp_path)
    (tmp_path / "lock").mkdir()
    (tmp_path / "lock" / "boot_id").write_text("boot-a\n")
    r = _run(tmp_path, "sh guard.sh 1; echo rc=$?")
    assert "BUSY" in r.stdout and "rc=3" in r.stdout


# ------------------------------------------------------------------------ idle check

def _idle(tmp: Path) -> bool:
    script = "pgrep() { return 1; }\n" + MENU_IDLE_CHECK.replace("cd /data/local/tmp/odji", f"cd '{tmp.as_posix()}'")
    return _run(tmp, script).stdout.strip() == "IDLE"


def test_menu_idle_check_sees_menu_sessions_pgrep_cannot(tmp_path: Path) -> None:
    assert _idle(tmp_path)
    (tmp_path / "analog-on").touch()
    assert not _idle(tmp_path)
    (tmp_path / "analog-on").unlink()
    # A /vendor/odji_* session under dji_services: invisible to pgrep, but the
    # daemon keeps refreshing analog.status.
    (tmp_path / "analog.status").write_text("frames=10\n")
    assert not _idle(tmp_path)
    old = time.time() - 120
    os.utime(tmp_path / "analog.status", (old, old))
    assert _idle(tmp_path)
    (tmp_path / "disp.pid").write_text("999999\n")
    assert _idle(tmp_path)  # stale pid file


def test_menu_idle_check_matches_flat_vendor_names() -> None:
    assert "pgrep -x n3_analog_disp" not in MENU_IDLE_CHECK
    assert "[n]3_analog_disp" in MENU_IDLE_CHECK  # also matches /vendor/odji_n3_analog_disp


# ------------------------------------------------------------------ transaction recovery

def _ctl() -> Any:
    ctl = AnalogController(StreamConfig())
    ctl.dev = MagicMock()
    ctl.dev.shell.return_value = MagicMock(returncode=0, stdout="", stderr="")
    ctl._stop_glasses_clean = MagicMock()  # type: ignore[method-assign]
    ctl._menu_phase = MagicMock(return_value=(True, ""))  # type: ignore[method-assign]
    return ctl


@pytest.mark.parametrize(
    ("probe", "phase"),
    [("TXN_PENDING\nTXN_VERIFIED\n", "finish"), ("TXN_PENDING\n", "rollback"), ("", None)],
)
def test_recover_finishes_verified_and_rolls_back_unverified(probe: str, phase: str | None) -> None:
    ctl = _ctl()
    ctl.dev.shell.return_value = MagicMock(returncode=0, stdout=probe, stderr="")
    ok, _msg = ctl._recover_menu_transaction()
    assert ok
    if phase is None:
        ctl._menu_phase.assert_not_called()
        return
    ctl._menu_phase.assert_called_once_with(phase)
    # A finish only deletes backups: the running UI keeps its (verified) files.
    assert ctl._stop_glasses_clean.called == (phase == "rollback")
    assert ctl.dev.restore_stock_ui.called == (phase == "rollback")
    assert any(MENU_VERIFIED_MARK in c.args[0] and c.args[0].startswith("rm -f") for c in ctl.dev.shell.call_args_list)


def test_recover_reports_a_failed_phase() -> None:
    ctl = _ctl()
    ctl.dev.shell.return_value = MagicMock(returncode=0, stdout="TXN_PENDING\n", stderr="")
    ctl._menu_phase = MagicMock(return_value=(False, "rc=1"))  # type: ignore[method-assign]
    ok, msg = ctl._recover_menu_transaction()
    assert not ok and "rolled back" not in msg and "rc=1" in msg


def _menu_change_controller(finish_ok: bool) -> tuple[Any, list[str]]:
    ctl = AnalogController(StreamConfig())
    commands: list[str] = []

    def shell(cmd: str, *_a, **_k):
        commands.append(cmd)
        if "echo IDLE" in cmd:
            return MagicMock(returncode=0, stdout="IDLE\n", stderr="")
        if cmd.startswith("sha256sum /vendor/"):
            lines = [
                f"{analog_mod.hashlib.sha256((analog_mod.bundled_analog_dir() / s).read_bytes()).hexdigest()}  /vendor/{d}"
                for s, d in analog_mod.MENU_FILES.items()
            ]
            return MagicMock(returncode=0, stdout="\n".join(lines) + "\n", stderr="")
        return MagicMock(returncode=0, stdout="DEV=e3t_zv300\nFW1=01.00.0900\n", stderr="")

    ctl.dev.shell = MagicMock(side_effect=shell)  # type: ignore[method-assign]
    ctl.dev.query_status = MagicMock(return_value=MagicMock(battery_percent=80))  # type: ignore[method-assign]
    ctl.dev.find_mapped_pids = MagicMock(return_value=(True, [], ""))  # type: ignore[method-assign]
    ctl.dev.restore_stock_ui = MagicMock(return_value=(True, "restored"))  # type: ignore[method-assign]
    ctl._vendor_is_ro = MagicMock(return_value=True)  # type: ignore[method-assign]
    ctl._stop_glasses_clean = MagicMock()  # type: ignore[method-assign]
    ctl._start_single_menu_ui = MagicMock()  # type: ignore[method-assign]
    ctl._menu_phase = MagicMock(side_effect=lambda p: (True, "") if p != "finish" or finish_ok else (False, "rc=1"))  # type: ignore[method-assign]
    return ctl, commands


def test_failed_cleanup_keeps_the_verified_state_and_marks_it_for_finish() -> None:
    ctl, commands = _menu_change_controller(finish_ok=False)
    with patch("openn3display.analog.check_device_compatibility", return_value=MagicMock(ok=True)), \
         patch("openn3display.mod_manager.verify_vendor_backups", return_value=(True, "ok")):
        ok, msg = ctl._change_menu(False)
    assert not ok and "finished automatically" in msg
    phases = [c.args[0] for c in ctl._menu_phase.call_args_list]
    assert phases == ["apply", "finish"]  # never rolled back once verified
    ctl.dev.restore_stock_ui.assert_not_called()  # the new menu UI stays up
    mark_writes = [c for c in commands if c == f": > {MENU_VERIFIED_MARK}"]
    mark_removals = [c for c in commands if c == f"rm -f {MENU_VERIFIED_MARK}"]
    assert len(mark_writes) == 1
    # Only the pre-apply clear; the mark must survive so the next change finishes.
    assert commands.index(mark_removals[-1]) < commands.index(mark_writes[0])


def test_successful_change_clears_the_mark() -> None:
    ctl, commands = _menu_change_controller(finish_ok=True)
    with patch("openn3display.analog.check_device_compatibility", return_value=MagicMock(ok=True)), \
         patch("openn3display.mod_manager.verify_vendor_backups", return_value=(True, "ok")):
        ok, msg = ctl._change_menu(False)
    assert ok, msg
    assert commands.index(f"rm -f {MENU_VERIFIED_MARK}", commands.index(f": > {MENU_VERIFIED_MARK}")) > 0


def test_pending_transaction_runs_before_a_new_change() -> None:
    ctl, _commands = _menu_change_controller(finish_ok=True)
    ctl._recover_menu_transaction = MagicMock(return_value=(False, "Interrupted menu transaction could not be rolled back."))  # type: ignore[method-assign]
    with patch("openn3display.analog.check_device_compatibility", return_value=MagicMock(ok=True)):
        ok, msg = ctl._change_menu(True)
    assert not ok and "could not be rolled back" in msg
    ctl._menu_phase.assert_not_called()


# --------------------------------------------------------------- critical tasks, close

def test_critical_task_is_non_daemon_and_shutdown_waits_for_it() -> None:
    fsm = StateMachine()
    runner = DeviceTaskRunner(fsm)
    release = threading.Event()
    seen: dict[str, bool] = {}

    def work(_ev: threading.Event) -> None:
        seen["daemon"] = threading.current_thread().daemon
        release.wait(5.0)

    assert runner.submit_exclusive(AppState.DEVICE_OP, "MENU", work, critical=True)
    time.sleep(0.05)
    assert runner.has_active_critical and seen["daemon"] is False
    threading.Timer(0.3, release.set).start()
    t0 = time.monotonic()
    assert runner.shutdown(timeout=0.01)  # the timeout does not apply to critical work
    assert time.monotonic() - t0 >= 0.2
    assert not runner.has_active_critical


def test_close_is_refused_while_a_vendor_transaction_runs() -> None:
    fake = object.__new__(app_mod.OpenN3DisplayApp)
    fake._tasks = MagicMock(has_active_critical=True)
    fake.destroy = MagicMock()  # type: ignore[method-assign]
    with patch.object(app_mod.messagebox, "showwarning") as warn:
        fake._on_close()
    warn.assert_called_once()
    fake._tasks.begin_shutdown.assert_not_called()
    fake.destroy.assert_not_called()


# ------------------------------------------------------------------ adb restart gating

@pytest.mark.parametrize("state", [AppState.STREAMING, AppState.DEVICE_OP, AppState.IDLE])
def test_status_refresh_never_restarts_adb_under_a_stream_or_task(state: AppState) -> None:
    """Going through the USB helper restarts adb, which breaks a stream. Reading must never do that."""
    from fake_app import headless_app

    fake = headless_app(state)
    dev = MagicMock()
    dev.wait_for_adb_ready.return_value = True
    installer = MagicMock(dev=dev)
    installer.read.side_effect = RuntimeError("not readable")
    installer.analog.dev = dev
    asked = threading.Event()
    fake._forget_goggles = asked.set  # type: ignore[method-assign]
    with patch.object(app_mod, "DeviceController", return_value=dev), \
         patch.object(app_mod, "Installer", return_value=installer), \
         patch.object(app_mod, "goggles_on_usb", return_value="ready"):
        fake._refresh_all_status_async()
        assert asked.wait(5.0 if state == AppState.IDLE else 0.3) == (state == AppState.IDLE)
    dev.check_persistent_root.assert_not_called()
    dev.run_in_dji_services.assert_not_called()
    dev.enable_adb_session.assert_not_called()


# ------------------------------------------------------------------- stream start race

def test_stop_during_start_never_leaves_a_stream_running() -> None:
    from fake_app import headless_app

    fake = headless_app()
    fake._push_stats = lambda _s: None  # type: ignore[method-assign]
    finished = threading.Event()
    fake._on_stream_finished = lambda _e: finished.set()  # type: ignore[method-assign]

    dev = MagicMock()
    dev.start_receiver.return_value = (True, "Receiver ready")
    dev.encoder = "dxgi-nvenc"
    dev.restore_stock_ui.return_value = (True, "restored")
    worker = MagicMock()

    def make_worker(*_a, **_k):
        # Stop pressed in the window between the receiver coming up and LIVE.
        fake._on_stop_stream()
        return worker

    with patch.object(app_mod, "DeviceController", return_value=dev), \
         patch.object(app_mod, "StreamWorker", side_effect=make_worker), \
         patch.object(app_mod, "save_settings"):
        fake._on_start_stream()
        assert finished.wait(5.0)
    worker.run.assert_not_called()
    dev.restore_stock_ui.assert_called_once()
    assert fake._fsm.is_idle


# ----------------------------------------------------------- stock UI after failed start

def test_start_receiver_restores_stock_ui_when_it_raises(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr("openn3display.stream_checks.run_checks", lambda *_a: (True, ""))
    dev = DeviceController(StreamConfig())
    dev._start_receiver_impl = MagicMock(side_effect=subprocess.TimeoutExpired("adb", 10))  # type: ignore[method-assign]
    dev.restore_stock_ui = MagicMock(return_value=(True, "restored"))  # type: ignore[method-assign]
    with pytest.raises(subprocess.TimeoutExpired):
        dev.start_receiver()
    dev.restore_stock_ui.assert_called_once()
    dev._start_receiver_impl = MagicMock(side_effect=KeyboardInterrupt)  # type: ignore[method-assign]
    with pytest.raises(KeyboardInterrupt):
        dev.start_receiver()
    assert dev.restore_stock_ui.call_count == 2


def test_new_start_cancels_an_old_receivers_pending_ui_restore() -> None:
    dev = DeviceController(StreamConfig())
    dev.shell = MagicMock(return_value=MagicMock(returncode=0, stdout="", stderr=""))  # type: ignore[method-assign]
    assert dev._stop_video0_receiver()
    assert "[n]3_v0_restore" in dev.shell.call_args_list[0].args[0]
