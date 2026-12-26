# SPDX-License-Identifier: GPL-3.0-or-later
"""The app's folder on the goggles, on goggles whose security policy blocks it.

There /data/local/tmp has the label shell_data_file. The N3 policy gives root over
ADB no rights on that label, so even `mkdir` fails. dji_services may change it.
"""

from __future__ import annotations

import subprocess
from typing import Any

import pytest

from openn3display.config import StreamConfig
from openn3display.device import DEVICE_SCRATCH, DeviceController

DENIED = f"mkdir: '{DEVICE_SCRATCH}': Permission denied"


class Folder:
    """Stands in for ADB and the USB helper. ``locked`` is the wrong label."""

    def __init__(self, dev: DeviceController, monkeypatch: pytest.MonkeyPatch) -> None:
        self.locked = True
        self.error = DENIED
        self.uid = "uid=0(root) gid=0(root) context=u:r:su:s0"
        self.model = "e3t_zv300"
        self.repair: Any = (0, "")  # or an exception
        self.repair_works = True
        self.helper: list[str] = []
        self.tried = 0
        monkeypatch.setattr(dev, "shell", self.shell)
        monkeypatch.setattr(dev, "run_in_dji_services", self.run_in_dji_services)

    def shell(self, cmd: str, timeout: float = 20.0) -> subprocess.CompletedProcess[str]:
        rc, out, err = 0, "", ""
        if cmd.startswith(f"mkdir -p {DEVICE_SCRATCH}"):
            self.tried += 1
            if self.locked:
                rc, err = 1, self.error
        elif cmd == "id":
            out = self.uid
        elif "getprop ro.product.device" in cmd:
            out = f"DEV={self.model}\nFW1=01.00.0900\n"
        return subprocess.CompletedProcess(cmd, rc, out, err)

    def run_in_dji_services(self, cmd: str, timeout: float = 45.0) -> tuple[int, str]:
        self.helper.append(cmd)
        if isinstance(self.repair, Exception):
            raise self.repair
        if self.repair[0] == 0 and self.repair_works:
            self.locked = False
        return self.repair


@pytest.fixture
def dev() -> DeviceController:
    return DeviceController(StreamConfig())


@pytest.fixture
def folder(dev: DeviceController, monkeypatch: pytest.MonkeyPatch) -> Folder:
    return Folder(dev, monkeypatch)


def test_a_working_folder_is_left_alone(dev: DeviceController, folder: Folder) -> None:
    folder.locked = False
    assert dev.ensure_scratch()[0]
    assert folder.helper == [] and folder.tried == 1


@pytest.mark.parametrize("error", [DENIED, ""])  # "": the folder is there, but root may not write to it
def test_a_blocked_folder_is_unlocked_once(dev: DeviceController, folder: Folder, error: str) -> None:
    folder.error = error
    ok, msg = dev.ensure_scratch()
    assert ok, msg
    assert folder.tried == 2 and len(folder.helper) == 1
    cmd = folder.helper[0]
    assert "u:object_r:system_data_file:s0" in cmd
    assert "-hR" in cmd  # never follow a link out of the folder
    assert "/vendor" not in cmd and "/system" not in cmd
    assert len(cmd) < 200  # dji_mb_ctrl takes short commands only
    assert dev.ensure_scratch()[0] and len(folder.helper) == 1


def test_other_errors_do_not_change_the_label(dev: DeviceController, folder: Folder) -> None:
    folder.error = "mkdir: No space left on device"
    ok, msg = dev.ensure_scratch()
    assert not ok and "No space left" in msg and folder.helper == []


def test_without_root_the_label_stays(dev: DeviceController, folder: Folder) -> None:
    # The usual label is the right one for ADB without root.
    folder.uid = "uid=2000(shell) context=u:r:shell:s0"
    ok, msg = dev.ensure_scratch()
    assert not ok and "Permission denied" in msg and folder.helper == []


def test_unknown_goggles_are_not_changed(dev: DeviceController, folder: Folder) -> None:
    folder.model = "e3t_zv902"
    ok, msg = dev.ensure_scratch()
    assert not ok and "e3t_zv902" in msg and folder.helper == []


@pytest.mark.parametrize("repair", [(4, "no USB driver"), RuntimeError("no USB driver")])
def test_a_failed_unlock_says_why(dev: DeviceController, folder: Folder, repair: Any) -> None:
    folder.repair = repair
    ok, msg = dev.ensure_scratch()
    assert not ok and DEVICE_SCRATCH in msg and "no USB driver" in msg


def test_an_unlock_without_effect_is_not_called_success(dev: DeviceController, folder: Folder) -> None:
    folder.repair_works = False
    ok, msg = dev.ensure_scratch()
    assert not ok and "Permission denied" in msg and len(folder.helper) == 1


def test_stream_and_persistent_root_unlock_it(
    dev: DeviceController, folder: Folder, monkeypatch: pytest.MonkeyPatch
) -> None:
    pushed: list[str] = []

    def adb(*args: str, timeout: float = 20.0) -> subprocess.CompletedProcess[str]:
        pushed.append(args[0])
        return subprocess.CompletedProcess(args, 1, "", "stop here")

    monkeypatch.setattr(dev, "adb", adb)
    monkeypatch.setattr(dev, "enable_adb_session", lambda: (True, ""))
    monkeypatch.setattr(dev, "backup_persistent_root_state", lambda: "backup")
    for start in (dev.sync_video0_binary, dev.sync_launcher_script, dev.install_persistent_root):
        folder.locked = True
        folder.helper.clear()
        pushed.clear()
        _ok, msg = start()
        assert "stop here" in msg, msg  # it got past the folder
        assert len(folder.helper) == 1 and pushed == ["push"]


def test_analog_install_and_start_unlock_it(ctl: Any, goggles: Any, monkeypatch: pytest.MonkeyPatch) -> None:
    calls: list[int] = []
    monkeypatch.setattr(ctl.dev, "ensure_scratch", lambda: (calls.append(1), (False, "still blocked"))[1])
    assert ctl.install_bundle() == (False, "still blocked")
    assert ctl.refresh_bundle() == (False, "still blocked")
    assert ctl._open_vendor_window() == (False, "still blocked")
    assert len(calls) == 3 and goggles.pushed == []
