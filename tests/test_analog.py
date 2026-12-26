# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for the N3 5.8 GHz Sparrow2 Analog FPV module."""

from __future__ import annotations

import pytest

from openn3display.analog import FPV_BANDS, channel_freq_mhz, verify_analog_bundle


def test_channel_freq_mhz() -> None:
    assert channel_freq_mhz("R", 1) == 5658
    assert channel_freq_mhz("r", 5) == 5806
    assert channel_freq_mhz("F", 4) == 5800
    assert len(FPV_BANDS) == 5
    with pytest.raises(ValueError):
        channel_freq_mhz("Z", 1)
    with pytest.raises(ValueError):
        channel_freq_mhz("R", 9)


def test_verify_analog_bundle_sha256() -> None:
    ok, msg = verify_analog_bundle()
    assert ok, msg
    assert "verified" in msg


def test_uninstall_bundle_aborts_if_stop_fails(monkeypatch: pytest.MonkeyPatch) -> None:
    from openn3display.analog import AnalogController
    from openn3display.config import StreamConfig

    ctrl = AnalogController(StreamConfig())
    monkeypatch.setattr(ctrl, "_ensure_adb", lambda: (True, "ok"))
    monkeypatch.setattr(ctrl, "stop_analog", lambda: (False, "restore timed out"))
    shell_called = False

    def fake_shell(*_a, **_kw):
        nonlocal shell_called
        shell_called = True
        raise AssertionError("rm -rf should not run when stop_analog fails")

    monkeypatch.setattr(ctrl.dev, "shell", fake_shell)
    ok, msg = ctrl.uninstall_bundle()
    assert not ok
    assert "restore timed out" in msg
    assert not shell_called


def test_cli_stream_preserves_saved_settings(monkeypatch: pytest.MonkeyPatch) -> None:
    from openn3display import cli
    from openn3display.config import StreamConfig

    saved = StreamConfig(fps=120, bitrate="20M", bufsize="600K", duration_sec=15.0)
    captured: dict[str, StreamConfig] = {}

    monkeypatch.setattr(cli, "load_settings", lambda: saved)

    class DummyWorker:
        def __init__(self, cfg: StreamConfig, **_kw) -> None:
            captured["cfg"] = cfg

        def run(self) -> None:
            return None

    monkeypatch.setattr(cli, "StreamWorker", DummyWorker)
    rc = cli.main(["stream", "--dry-run-enc", "--no-device-launch"])
    assert rc == 0
    assert captured["cfg"].fps == 120
    assert captured["cfg"].bitrate == "20M"
    assert captured["cfg"].bufsize == "600K"
    assert captured["cfg"].duration_sec == 15.0


def test_sync_video0_binary_fails_closed_without_manifest(tmp_path, monkeypatch: pytest.MonkeyPatch) -> None:
    import openn3display.device as dev_mod
    from openn3display.config import StreamConfig
    from openn3display.device import DeviceController

    fake_bin = tmp_path / "n3_video0_rx"
    fake_bin.write_bytes(b"fake")
    monkeypatch.setattr(dev_mod, "bundled_video0_rx", lambda: fake_bin)
    monkeypatch.setattr(dev_mod, "validate_executable", lambda _p: None)

    dc = DeviceController(StreamConfig())
    ok, msg = dc.sync_video0_binary()
    assert not ok
    assert "manifest missing" in msg.lower()


def test_analog_dvr_controls_and_clip_listing(tmp_path, monkeypatch: pytest.MonkeyPatch) -> None:
    from types import SimpleNamespace
    from openn3display.analog import AnalogController
    from openn3display.config import StreamConfig

    ctrl = AnalogController(StreamConfig())
    monkeypatch.setattr(ctrl, "_has_adb", lambda: True)

    monkeypatch.setattr(ctrl.dev, "shell", lambda *_a, **_kw: SimpleNamespace(returncode=0, stdout="NO_DAEMON\n", stderr=""))
    ok, msg = ctrl.set_dvr("start")
    assert not ok
    assert "not running" in msg.lower()

    monkeypatch.setattr(
        ctrl.dev,
        "shell",
        lambda *_a, **_kw: SimpleNamespace(
            returncode=0,
            stdout="recording=1\ndvr_frames=120\ndvr_file=/data/local/tmp/odji/dvr/N3_0001.avi\n",
            stderr="",
        ),
    )
    ok, msg = ctrl.set_dvr("start")
    assert ok
    assert "N3_0001.avi" in msg and "120" in msg

    monkeypatch.setattr(
        ctrl.dev,
        "shell",
        lambda *_a, **_kw: SimpleNamespace(
            returncode=0,
            stdout="1048576 /data/local/tmp/odji/dvr/N3_0001.avi\n2048 /sdcard/DCIM/OpenN3Display/N3_0002.avi\n",
            stderr="",
        ),
    )
    ok, clips, _ = ctrl.list_dvr_clips()
    assert ok and len(clips) == 2
    assert clips[0]["name"] == "N3_0001.avi" and clips[0]["size_bytes"] == 1048576

    ok_bad, _, msg_bad = ctrl.pull_dvr_clip("../etc/passwd")
    assert not ok_bad and "invalid" in msg_bad.lower()

    def fake_adb(*args, **_kw):
        if args[0] == "pull":
            from pathlib import Path
            Path(args[2]).write_bytes(b"RIFF....AVI ")
            return SimpleNamespace(returncode=0, stdout="", stderr="")
        return SimpleNamespace(returncode=0, stdout="", stderr="")

    monkeypatch.setattr(ctrl.dev, "adb", fake_adb)
    ok_p, dest, _ = ctrl.pull_dvr_clip("/data/local/tmp/odji/dvr/N3_0001.avi", local_dir=tmp_path)
    assert ok_p and dest is not None and dest.exists()


def test_mixed_dvr_media_and_safe_pull(tmp_path):
    from pathlib import Path
    from unittest.mock import MagicMock

    from openn3display.analog import AnalogController, DVR_ROOTS
    from openn3display.config import StreamConfig

    ctl = AnalogController(StreamConfig())
    ctl._has_adb = MagicMock(return_value=True)
    ctl.dev = MagicMock()
    result = ctl.dev.shell.return_value
    result.returncode = 0
    first = f"{DVR_ROOTS[0]}/DJI_0051.Mp4"
    result.stdout = (
        f"101 456 {DVR_ROOTS[4]}/N3_0001.AVI\n"
        f"103 571 {first}\n103 571 {first}\n"
        f"102 222 {DVR_ROOTS[1]}/N3_0002.Mov\n"
        f"110 0 {DVR_ROOTS[1]}/N3_0003.mp4\n"
        "111 99 /elsewhere/N3_0011.mp4\n"
    )
    ok, clips, _ = ctl.list_dvr_clips()
    assert ok and [c["name"] for c in clips] == ["DJI_0051.Mp4", "N3_0002.Mov", "N3_0001.AVI"]
    assert "OpenN3Display" in ctl.dev.shell.call_args.args[0]
    for path in ("/private/DJI_0051.mp4", first + ";echo", first + "/../N3_1234.avi"):
        assert not ctl.pull_dvr_clip(path, tmp_path)[0]
    ctl.dev.adb.assert_not_called()

    def pull(action, remote, local, **kwargs):
        assert action == "pull" and remote == first
        Path(local).write_bytes(bytes(571))
        return MagicMock(returncode=0)

    ctl.dev.adb.side_effect = pull
    original = tmp_path / "DJI_0051.Mp4"
    original.write_bytes(b"keep")
    ok, dest, _ = ctl.pull_dvr_clip(local_dir=tmp_path)
    assert ok and dest != original and original.read_bytes() == b"keep"
    result.stdout = f"DISP=1\nrecording=1\ndvr_frames=522\ndvr_file={first}\nrecording=0\n"
    assert ctl.set_dvr("start", "mp4-osd")[0]
    assert "start mp4-osd" in ctl.dev.shell.call_args.args[0]
    assert not ctl.set_dvr("stop")[0]
    assert not ctl.set_dvr("start", "bad;exit")[0]
    st = ctl.query_analog_status(persist_armed=False)
    assert st["recording"] and st["dvr_file"] == first and st["dvr_frames"] == 522
    result.stdout = result.stdout.replace("DISP=1", "DISP=0")
    assert not ctl.query_analog_status(persist_armed=False)["recording"]


def test_cli_dvr_format_and_clip(monkeypatch, tmp_path):
    from unittest.mock import MagicMock
    from openn3display import cli

    ctor = MagicMock()
    monkeypatch.setattr(cli, "AnalogController", ctor)
    monkeypatch.setattr(cli, "load_settings", MagicMock())
    ctor.return_value.set_dvr.return_value = (True, "OK")
    assert cli.main(["analog-dvr", "start", "--format", "mp4-osd"]) == 0
    ctor.return_value.set_dvr.assert_called_once_with("start", "mp4-osd")
    clip = "/data/local/tmp/odji/dvr/N3_0003.MP4"
    ctor.return_value.pull_dvr_clip.return_value = (True, tmp_path, "OK")
    assert cli.main(["analog-dvr", "pull", "--clip", clip, "--out-dir", str(tmp_path)]) == 0
    ctor.return_value.pull_dvr_clip.assert_called_once_with(clip, local_dir=tmp_path)


def test_menu_phase_retries_ro_and_fails_closed():
    from unittest.mock import MagicMock
    from openn3display.analog import AnalogController, MENU_COMMIT_SCRIPT
    from openn3display.config import StreamConfig

    ctl = AnalogController(StreamConfig())
    ctl.dev = MagicMock()
    ctl._open_vendor_window = MagicMock(return_value=(True, ""))
    ctl._close_vendor_window = MagicMock(return_value=True)
    ctl._vendor_is_ro = MagicMock(return_value=True)
    ctl.dev.run_in_dji_services.side_effect = RuntimeError("interrupted")
    ok, detail = ctl._menu_phase("apply")
    assert not ok and "interrupted" in detail
    ctl._close_vendor_window.assert_called_once()
    # The read-only close runs even when the commit raises, and a failed
    # verification fails the phase.
    ctl.dev.run_in_dji_services.side_effect = None
    ctl.dev.run_in_dji_services.return_value = (0, "")
    ctl._close_vendor_window = MagicMock(return_value=False)
    ok, detail = ctl._menu_phase("finish")
    assert not ok and "Could not verify /vendor read-only" in detail
    assert ctl.dev.run_in_dji_services.call_args.args[0] == f"/system/bin/sh {MENU_COMMIT_SCRIPT} finish"
    # Never start a phase on a writable /vendor, and never run the commit if the
    # device guard could not open the rw window.
    ctl._vendor_is_ro = MagicMock(return_value=False)
    assert not ctl._menu_phase("finish")[0]
    ctl._vendor_is_ro = MagicMock(return_value=True)
    ctl._open_vendor_window = MagicMock(return_value=(False, "Another /vendor transaction is still active"))
    ctl._close_vendor_window = MagicMock(return_value=True)
    ctl.dev.run_in_dji_services.reset_mock()
    ok, detail = ctl._menu_phase("rollback")
    assert not ok and "still active" in detail
    ctl.dev.run_in_dji_services.assert_not_called()
