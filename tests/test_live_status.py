# SPDX-License-Identifier: GPL-3.0-or-later
"""The short reading the window repeats, and the Windows network setup."""

from __future__ import annotations

import subprocess
from typing import Any
from unittest.mock import MagicMock

import pytest

from openn3display import device
from openn3display.analog import ANALOG_LIVE_CHECK, AnalogController
from openn3display.config import StreamConfig
from openn3display.device import DeviceController

STATUS = "tuned_band=4\ntuned_ch=5\nrssi=-52\nrecording=1\ndvr_frames=522\ndvr_file=/data/local/tmp/odji/dvr/N3_0003.MP4\n"


def answer(out: str, rc: int = 0) -> subprocess.CompletedProcess[str]:
    return subprocess.CompletedProcess("", rc, out, "")


def live(reply: Any) -> tuple[dict[str, object] | None, MagicMock]:
    c = AnalogController(StreamConfig())
    c.dev.shell = shell = MagicMock(side_effect=[reply])  # type: ignore[method-assign]
    return c.read_live(), shell


def test_running_analog_reports_channel_signal_and_recording() -> None:
    res, shell = live(answer("DISP=1\nUI=1\n" + STATUS))
    assert res is not None
    assert (res["analog_running"], res["dji_screen"], res["channel"]) == (True, True, "R5")
    assert (res["freq_mhz"], res["rssi_db"], res["recording"], res["dvr_frames"]) == (5806, -52, True, 522)
    assert shell.call_count == 1  # it runs every few seconds


def test_status_files_left_by_an_old_session_are_not_live() -> None:
    res, _ = live(answer("UI=1\n" + STATUS))
    assert res is not None
    assert res["analog_running"] is False and res["recording"] is False and "channel" not in res


@pytest.mark.parametrize("reply", [answer("", 1), subprocess.TimeoutExpired("adb", 5), OSError("no adb")])
def test_no_answer_is_not_the_same_as_analog_off(reply: Any) -> None:
    assert live(reply)[0] is None


def _network(monkeypatch: pytest.MonkeyPatch, rc: int, admin: bool, granted: tuple[bool, str]):
    dev = DeviceController(StreamConfig())
    asked = MagicMock(return_value=granted)
    monkeypatch.setattr(device.sys, "platform", "win32")
    monkeypatch.setattr(device, "is_admin", lambda: admin)
    monkeypatch.setattr(device, "run_as_admin", asked)
    monkeypatch.setattr(dev, "detect_windows_rndis_adapter", lambda: "Ethernet 7")
    monkeypatch.setattr(dev, "_run", lambda *_a, **_k: subprocess.CompletedProcess("", rc, "denied", ""))
    return dev.assign_windows_rndis_ip(), asked


def test_network_setup_asks_windows_only_when_it_has_to(monkeypatch: pytest.MonkeyPatch) -> None:
    (ok, _), asked = _network(monkeypatch, 0, False, (True, ""))
    assert ok
    asked.assert_not_called()

    (ok, _), asked = _network(monkeypatch, 1, False, (True, ""))
    assert ok
    tool, args = asked.call_args.args
    assert tool == "netsh.exe" and "name=Ethernet 7" in args and "192.168.60.1" in args

    result, asked = _network(monkeypatch, 1, True, (True, ""))  # asking again can't help an administrator
    assert result == (False, "denied")
    asked.assert_not_called()


def test_refused_windows_permission_is_reported(monkeypatch: pytest.MonkeyPatch) -> None:
    result, _ = _network(monkeypatch, 1, False, (False, "Windows permission wasn't given."))
    assert result == (False, "Windows permission wasn't given.")


def test_sessions_started_on_the_goggles_count_as_running(goggles: Any) -> None:
    """After a power-on their processes are hidden from su; only the markers show them."""
    def running() -> bool:
        return "YES" in goggles.shell(f"{ANALOG_LIVE_CHECK} && echo YES; true").stdout

    run = goggles.path("/data/local/tmp/odji")
    assert not running()
    (run / "analog.status").write_text(STATUS)  # fresh for 10 s after a stop
    assert not running()
    (run / "menu_session").write_bytes(b"an-earlier-boot:321\n")
    assert not running()
    (run / "menu_session").write_bytes(b"boot-1:321\n")
    assert running()
    (run / "menu_session").unlink()
    (run / "analog-on").touch()
    assert running()


def test_dji_screen_is_judged_by_its_socket() -> None:
    """With the Analog menu, init calls the UI stopped although it runs."""
    _, shell = live(answer(""))
    cmd = shell.call_args.args[0]
    assert "0x1c00" in cmd and "init.svc" not in cmd


def _restore(monkeypatch: pytest.MonkeyPatch, menu_ui: list[str]) -> tuple[tuple[bool, str], list[str]]:
    dev = DeviceController(StreamConfig())
    sent: list[str] = []

    def shell(cmd: str, timeout: float = 20.0) -> subprocess.CompletedProcess[str]:
        sent.append(cmd)
        if "echo MENU_UI" in cmd:
            return answer(menu_ui.pop(0))
        return answer("1\n" if "getprop dji.glasses_service" in cmd else "running\n" if "getprop init" in cmd else "")

    monkeypatch.setattr(device.time, "sleep", lambda _s: None)
    monkeypatch.setattr(dev, "shell", shell)
    monkeypatch.setattr(dev, "_stop_video0_receiver", lambda: True)
    return dev.restore_stock_ui(stability_sec=0), sent


def test_restore_never_starts_a_second_ui(monkeypatch: pytest.MonkeyPatch) -> None:
    (ok, _), sent = _restore(monkeypatch, ["MENU_UI\n", "MENU_UI\n"])
    assert ok and not any("setprop" in c for c in sent)
    for seen in ([""], ["MENU_UI\n", ""]):  # none, or one that was just going away
        (ok, _), sent = _restore(monkeypatch, seen)
        assert ok and "setprop dji.glasses_service 1" in sent


def test_uninstall_touches_nothing_when_persistent_root_cannot_be_checked(monkeypatch: pytest.MonkeyPatch) -> None:
    c = AnalogController(StreamConfig())
    sent: list[str] = []
    monkeypatch.setattr(c, "_has_adb", lambda: True)
    monkeypatch.setattr(c.dev, "shell", lambda cmd, timeout=20.0: (sent.append(cmd), answer("BUNDLE=1\nSCRATCH=1\n"))[1])
    monkeypatch.setattr(c.dev, "run_in_dji_services", lambda *_a, **_k: (4, "no USB driver"))
    ok, msg = c.uninstall_everything()
    assert not ok and "Nothing was removed" in msg
    assert not any("rm -rf" in cmd for cmd in sent)
