# SPDX-License-Identifier: GPL-3.0-or-later
"""conftest.py keeps every test away from real goggles. These tests prove the stand-ins hold."""

from __future__ import annotations

from pathlib import Path
import subprocess
import sys

import pytest

from openn3display import device, update
from openn3display.config import StreamConfig
from openn3display.device import DeviceController


REPO = Path(__file__).resolve().parents[1]
# Where a real adb could be: outside pytest's temp folder. The folder does not exist, so if the guard
# ever failed, the start would fail with Windows' own "file not found", not with "blocked in tests".
ELSEWHERE = REPO / "no-such-folder" / "platform-tools" / "adb.exe"


@pytest.mark.parametrize("command", [
    lambda exe: [str(exe), "devices"],
    lambda exe: [exe, "shell", "id"],
    lambda exe: (str(exe).upper(), "devices"),
    lambda exe: f'"{exe}" shell id',
    lambda exe: "adb shell id",
    lambda exe: iter(["adb", "devices"]),
    lambda exe: ["ADB.EXE", "devices"],
])
def test_no_command_named_adb_is_started(command) -> None:  # noqa: ANN001
    with pytest.raises(FileNotFoundError, match="blocked in tests"):
        subprocess.run(command(ELSEWHERE), capture_output=True, timeout=5)
    with pytest.raises(FileNotFoundError, match="blocked in tests"):
        subprocess.Popen([sys.executable], executable=str(ELSEWHERE))


def test_a_configured_adb_path_does_not_reach_adb() -> None:
    """find_adb's stand-in hands a configured path straight through; the Popen guard still stops it."""
    dev = DeviceController(StreamConfig(adb_path=str(ELSEWHERE)))
    assert dev.adb_exe == str(ELSEWHERE)
    with pytest.raises(FileNotFoundError, match="blocked in tests"):
        dev.adb("devices")
    with pytest.raises(FileNotFoundError, match="blocked in tests"):
        dev.shell("getprop ro.product.device")


def test_the_apps_own_adb_server_is_not_stopped(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(device, "bundled_adb", lambda: ELSEWHERE)
    assert device.stop_bundled_adb_server(images=lambda _n: [str(ELSEWHERE)], wait_sec=0.0) is False


@pytest.mark.skipif(sys.platform != "win32", reason="copies a Windows program")
def test_a_stand_in_named_adb_in_the_tests_own_folder_still_runs(tmp_path: Path) -> None:
    """test_update_swap.py runs a copy of ping.exe called adb.exe to stand for an adb server."""
    import os
    import shutil

    exe = tmp_path / "bin" / "adb.exe"
    exe.parent.mkdir()
    shutil.copyfile(Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32" / "PING.EXE", exe)
    r = subprocess.run([str(exe), "-n", "1", "127.0.0.1"], capture_output=True, timeout=30)
    assert r.returncode == 0
    with pytest.raises(FileNotFoundError, match="blocked in tests"):  # the name alone still means the real one
        subprocess.run(["adb.exe", "-n", "1", "127.0.0.1"], capture_output=True, timeout=30, cwd=exe.parent)


def test_other_programs_still_run() -> None:
    r = subprocess.run([sys.executable, "-c", "print('ok')"], capture_output=True, text=True, timeout=30)
    assert r.returncode == 0 and r.stdout.strip() == "ok"


def test_the_default_adb_and_the_helpers_are_blocked() -> None:
    dev = DeviceController(StreamConfig())
    assert dev.adb_exe == "adb-is-blocked-in-tests"
    assert device.run_as_admin("netsh.exe", ["interface", "show", "interface"]) == (False, "blocked in tests")
    assert device.find_opendji_root("") == ""
    with pytest.raises(OSError, match="blocked in tests"):
        update._urlopen("https://example.invalid/")


def test_the_usb_driver_helper_cannot_download_or_start_anything(tmp_path: Path) -> None:
    import urllib.request

    with pytest.raises(OSError, match="blocked in tests"):
        urllib.request.urlretrieve("https://example.invalid/zadig.exe", tmp_path / "z.exe")
    assert not (tmp_path / "z.exe").exists()
    if sys.platform == "win32":
        import ctypes

        assert ctypes.windll.shell32.ShellExecuteW(None, "runas", str(tmp_path / "z.exe"), None, None, 1) <= 32


def test_the_users_own_settings_and_log_are_not_used() -> None:
    from openn3display import config, diagnostics

    home = Path.home() / ".openn3display"
    for path in (config.settings_file_path(), diagnostics.settings_file_path(), diagnostics.log_file_path()):
        assert home not in path.parents, path
    assert config.load_settings() == StreamConfig()
