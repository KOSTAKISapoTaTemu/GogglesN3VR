# SPDX-License-Identifier: GPL-3.0-or-later
"""The USB driver helper (DeviceController.check_mi04_driver / launch_mi04_driver_installer).

It starts Zadig with administrator rights, so it must only ever start the one file whose SHA-256 is
pinned, whether that file came with the app or was downloaded. conftest.py blocks the download and
the elevated start; these tests replace them with stand-ins and look at what would have happened.
"""

from __future__ import annotations

import hashlib
from pathlib import Path
import subprocess
import sys
from types import SimpleNamespace
from typing import Any

import pytest

from openn3display import device
from openn3display.config import StreamConfig
from openn3display.device import DeviceController

pytestmark = pytest.mark.skipif(sys.platform != "win32", reason="the driver helper is for Windows")


def _ps(out: str) -> Any:
    return lambda *_a, **_k: subprocess.CompletedProcess(["powershell"], 0, out, "")


@pytest.mark.parametrize(("out", "state"), [
    ("", "disconnected"),
    ("DISCONNECTED", "disconnected"),
    ("FOUND|WinUSB|Microsoft|OK", "ok"),
    ("FOUND|winusb||OK", "ok"),
    ("FOUND|usbccgp|Microsoft|OK", "needs_driver"),
    ("FOUND|||Error", "needs_driver"),
    ("something unexpected", "needs_driver"),
])
def test_the_driver_check_reads_windows_answer(monkeypatch: pytest.MonkeyPatch, out: str, state: str) -> None:
    dev = DeviceController(StreamConfig())
    monkeypatch.setattr(dev, "_run", _ps(out))
    assert dev.check_mi04_driver()[0] == state


def test_a_failed_driver_check_is_not_taken_for_ready(monkeypatch: pytest.MonkeyPatch) -> None:
    dev = DeviceController(StreamConfig())

    def boom(*_a: object, **_k: object) -> None:
        raise subprocess.TimeoutExpired("powershell", 8.0)

    monkeypatch.setattr(dev, "_run", boom)
    state, detail = dev.check_mi04_driver()
    assert state == "needs_driver" and "Check failed" in detail


class _Launch:
    def __init__(self) -> None:
        self.started: list[str] = []

    def __call__(self, _hwnd: object, verb: str, exe: str, *_a: object) -> int:
        assert verb == "runas"
        self.started.append(exe)
        return 42  # > 32: started


@pytest.fixture
def launch(monkeypatch: pytest.MonkeyPatch) -> _Launch:
    import ctypes

    spy = _Launch()
    monkeypatch.setattr(ctypes.windll.shell32, "ShellExecuteW", spy)
    return spy


@pytest.mark.parametrize(("state", "ok"), [("ok", True), ("disconnected", False), ("unsupported", False)])
def test_nothing_is_started_unless_the_driver_is_needed(monkeypatch: pytest.MonkeyPatch, launch: _Launch,
                                                        state: str, ok: bool) -> None:
    dev = DeviceController(StreamConfig())
    monkeypatch.setattr(dev, "check_mi04_driver", lambda: (state, "detail"))
    monkeypatch.setattr(device, "find_zadig", lambda: pytest.fail("Zadig looked up"))
    assert dev.launch_mi04_driver_installer()[0] is ok
    assert launch.started == []


def test_a_bundled_zadig_with_the_wrong_checksum_is_not_started(tmp_path: Path, monkeypatch: pytest.MonkeyPatch,
                                                                 launch: _Launch) -> None:
    fake = tmp_path / "zadig-2.9.exe"
    fake.write_bytes(b"MZ not the real zadig")
    dev = DeviceController(StreamConfig())
    monkeypatch.setattr(dev, "check_mi04_driver", lambda: ("needs_driver", "usbccgp"))
    monkeypatch.setattr(device, "find_zadig", lambda: str(fake))
    ok, msg = dev.launch_mi04_driver_installer()
    assert not ok and "mismatch" in msg
    assert launch.started == []


def test_a_bad_download_is_thrown_away_and_not_started(tmp_path: Path, monkeypatch: pytest.MonkeyPatch,
                                                       launch: _Launch) -> None:
    import urllib.request

    got: list[str] = []

    def download(url: str, dst: Path) -> None:
        got.append(url)
        Path(dst).write_bytes(b"MZ tampered")

    monkeypatch.setattr(Path, "home", classmethod(lambda _cls: tmp_path))
    monkeypatch.setattr(urllib.request, "urlretrieve", download)
    dev = DeviceController(StreamConfig())
    monkeypatch.setattr(dev, "check_mi04_driver", lambda: ("needs_driver", "usbccgp"))
    monkeypatch.setattr(device, "find_zadig", lambda: "")
    ok, msg = dev.launch_mi04_driver_installer()
    assert not ok and "mismatch" in msg
    assert got and got[0].startswith("https://")
    tools = tmp_path / ".openn3display" / "tools"
    assert sorted(p.name for p in tools.iterdir()) == []  # neither the download nor a renamed copy stays
    assert launch.started == []


def test_the_pinned_zadig_is_started_after_a_last_check(tmp_path: Path, monkeypatch: pytest.MonkeyPatch,
                                                        launch: _Launch) -> None:
    """With the right file the elevated start happens once, on that file. The pinned hash is the
    one in the source; a stand-in file gets it through a hashlib stand-in in device.py only."""
    fake = tmp_path / "zadig-2.9.exe"
    fake.write_bytes(b"MZ pretend")
    pinned = "4ecaa95df3da3621486a043aef8b3050b8bafe7c901402871e816229ef82039b"
    assert pinned in Path(device.__file__).read_text(encoding="utf-8")

    class Pretend:
        def __init__(self, data: bytes) -> None:
            self.data = data

        def hexdigest(self) -> str:
            return pinned if self.data == b"MZ pretend" else hashlib.sha256(self.data).hexdigest()

    dev = DeviceController(StreamConfig())
    monkeypatch.setattr(dev, "check_mi04_driver", lambda: ("needs_driver", "usbccgp"))
    monkeypatch.setattr(device, "find_zadig", lambda: str(fake))
    monkeypatch.setattr(device, "hashlib", SimpleNamespace(sha256=Pretend))
    ok, msg = dev.launch_mi04_driver_installer()
    assert ok and "Zadig 2.9" in msg
    assert launch.started == [str(fake)]
    # Changed between the first check and the start: refused.
    launch.started.clear()
    calls = iter([b"MZ pretend", b"MZ swapped"])
    monkeypatch.setattr(Path, "read_bytes", lambda _self: next(calls))
    ok, msg = dev.launch_mi04_driver_installer()
    assert not ok and "right before launch" in msg
    assert launch.started == []
