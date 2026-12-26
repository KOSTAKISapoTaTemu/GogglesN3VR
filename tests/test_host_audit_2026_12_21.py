# SPDX-License-Identifier: GPL-3.0-or-later
"""Desktop app review of 2026-12-21: stop races, settings types, CLI edge cases, menu checks.

Every test here failed before its fix. None of them reaches the goggles: the device side is a
stand-in (MagicMock) and conftest.py blocks adb.
"""

from __future__ import annotations

import json
from pathlib import Path
import threading
import time
from unittest.mock import MagicMock, patch

import pytest

from openn3display import cli
from openn3display.analog import AnalogController
from openn3display.config import StreamConfig, load_settings
from openn3display.streamer import StreamWorker

# ------------------------------------------------------------------ Stop before the sender runs


class _QuietSender:
    """A sender that prints nothing until it is ended, like one still waiting for the goggles."""

    def __init__(self) -> None:
        self.ended = threading.Event()
        self.returncode: int | None = None
        self.stderr = None
        self.stdout = self._lines()

    def _lines(self):  # noqa: ANN202
        self.ended.wait(5.0)
        yield from ()

    def poll(self) -> int | None:
        return self.returncode

    def terminate(self) -> None:
        self.returncode = 1
        self.ended.set()

    kill = terminate

    def wait(self, timeout: float | None = None) -> int | None:
        return self.returncode


def test_native_sender_is_not_started_after_an_early_stop() -> None:
    """Stop pressed before run() got to the sender: nothing may be started at all."""
    worker = StreamWorker(StreamConfig(encoder_mode="dxgi-nvenc"))
    worker.stop()
    with patch("openn3display.streamer.find_dxgi_nvenc", return_value="sender.exe"), patch(
        "openn3display.streamer.subprocess.Popen"
    ) as popen:
        stats = worker.run()
    popen.assert_not_called()
    assert stats.frames == 0


def test_native_sender_stopped_while_it_starts_is_ended_at_once() -> None:
    """stop() between Popen and the worker publishing the process found no process to end."""
    proc = _QuietSender()
    worker = StreamWorker(StreamConfig(encoder_mode="dxgi-nvenc"))
    with patch("openn3display.streamer.find_dxgi_nvenc", return_value="sender.exe"), patch(
        "openn3display.streamer.subprocess.Popen", return_value=proc
    ), patch("openn3display.streamer.end_with_app", side_effect=lambda _p: worker.stop()):
        t0 = time.monotonic()
        worker.run()
        took = time.monotonic() - t0
    assert proc.ended.is_set()
    assert took < 2.0, f"the worker waited {took:.1f} s for a sender that was already told to stop"


# ------------------------------------------------------------------ Settings file


def test_settings_of_the_wrong_type_are_reset_with_a_warning(tmp_path: Path) -> None:
    """A hand-edited file: 5572.0 broke the port format on the goggles, 1.0 the monitor list,
    null the adb path. All of them used to load without a word."""
    p = tmp_path / "settings.json"
    p.write_text(json.dumps({
        "port": 5572.0, "output_idx": 1.0, "adb_path": None, "show_hud": "no", "fps": 59.94,
        "host": 5, "backup_dir": ["C:/n3-backup"], "gop": True, "bitrate": 12, "omx": {"in_buf": 4.5},
        "width": 1280,
    }), encoding="utf-8")
    warnings: list[str] = []
    cfg = load_settings(p, on_warn=warnings.append)
    defaults = StreamConfig()
    assert (cfg.port, cfg.output_idx, cfg.adb_path, cfg.show_hud, cfg.fps) == (
        defaults.port, defaults.output_idx, defaults.adb_path, defaults.show_hud, defaults.fps)
    assert (cfg.host, cfg.backup_dir, cfg.gop, cfg.bitrate, cfg.omx) == (
        defaults.host, defaults.backup_dir, defaults.gop, defaults.bitrate, defaults.omx)
    assert cfg.width == 1280  # a good value next to bad ones is kept
    assert f"{cfg.port:04X}" == "15C4"
    assert len(warnings) == 1
    for name in ("port", "output_idx", "adb_path", "show_hud", "fps", "host", "backup_dir", "gop", "bitrate", "omx"):
        assert name in warnings[0]


@pytest.mark.parametrize("field,value", [
    ("port", 5572.0), ("port", True), ("output_idx", 1.0), ("output_idx", False), ("fps", 60.5),
    ("width", 1920.0), ("height", "1080"), ("gop", 120.0), ("video0_max_queued", 3.0),
    ("show_hud", "false"), ("dup_frames", 1), ("auto_enable_adb", None), ("use_experimental_mod", 0),
    ("auto_start_device", "yes"),
    ("adb_path", None), ("ffmpeg_path", 0), ("opendji_root", []), ("backup_dir", None), ("csv_log_path", 1),
    ("host", 5), ("bitrate", 12), ("bufsize", None),
])
def test_validate_refuses_values_of_the_wrong_type(field: str, value: object) -> None:
    with pytest.raises(ValueError):
        StreamConfig(**{field: value}).validate()  # type: ignore[arg-type]


@pytest.mark.parametrize("field,value", [("in_buf", 4.0), ("main_buf", True), ("disable_reorder", "no"),
                                         ("skip_sub", 1), ("tcp_nodelay", None)])
def test_validate_refuses_omx_values_of_the_wrong_type(field: str, value: object) -> None:
    from openn3display.config import OmxConfig

    with pytest.raises(ValueError):
        StreamConfig(omx=OmxConfig(**{field: value})).validate()  # type: ignore[arg-type]


def test_defaults_and_plain_numbers_still_validate() -> None:
    StreamConfig().validate()
    StreamConfig(duration_sec=3, reconnect_sec=2, listen_timeout_sec=30).validate()  # int for float fields


def test_settings_saved_with_a_byte_order_mark_still_load(tmp_path: Path) -> None:
    """Notepad and PowerShell 5.1 (Set-Content -Encoding UTF8) write one; all settings used to reset."""
    p = tmp_path / "settings.json"
    p.write_bytes(b"\xef\xbb\xbf" + json.dumps({"fps": 90, "bitrate": "16M"}).encode("utf-8"))
    warnings: list[str] = []
    cfg = load_settings(p, on_warn=warnings.append)
    assert (cfg.fps, cfg.bitrate) == (90, "16M")
    assert warnings == []
    assert not (tmp_path / "settings.json.bad").exists()


# ------------------------------------------------------------------ Command line


@pytest.fixture
def analog_cli(monkeypatch: pytest.MonkeyPatch) -> MagicMock:
    ctor = MagicMock()
    ctor.return_value.start_analog.return_value = (True, "ok")
    ctor.return_value.tune.return_value = (True, "ok")
    ctor.return_value.run_synth_test.return_value = (True, "ok")
    monkeypatch.setattr(cli, "AnalogController", ctor)
    monkeypatch.setattr(cli, "load_settings", lambda: StreamConfig())
    return ctor


@pytest.mark.parametrize("argv", [
    ["analog-start", "--band", "X"], ["analog-start", "--ch", "9"], ["analog-start", "--ch", "0"],
    ["analog-tune", "--band", "RR"], ["analog-tune", "--ch", "-1"],
    ["analog-synth", "--duration", "0"], ["analog-synth", "--duration", "-5"],
    ["analog-synth", "--duration", "100000"],
])
def test_cli_refuses_bad_band_channel_and_duration_before_any_work(argv: list[str], analog_cli: MagicMock) -> None:
    """These used to end in a Python traceback, and --duration 0 left colour bars on with no end."""
    with pytest.raises(SystemExit) as stop:
        cli.main(argv)
    assert stop.value.code == 2
    analog_cli.assert_not_called()


def test_cli_band_is_case_insensitive(analog_cli: MagicMock) -> None:
    assert cli.main(["analog-start", "--band", "r", "--ch", "3"]) == 0
    analog_cli.return_value.start_analog.assert_called_once_with(band="R", ch=3)
    assert cli.main(["analog-tune", "--band", " f ", "--ch", "8"]) == 0
    analog_cli.return_value.tune.assert_called_once_with("F", 8)
    assert cli.main(["analog-synth", "--duration", "6"]) == 0
    analog_cli.return_value.run_synth_test.assert_called_once_with(duration_sec=6)


def _controller() -> AnalogController:
    ctl = AnalogController(StreamConfig())
    ctl.dev = MagicMock()
    return ctl


@pytest.mark.parametrize("seconds", [0, -3])
def test_synth_without_an_end_is_refused_before_touching_the_goggles(seconds: int) -> None:
    """n3_analog_disp runs --synth-test forever for a duration of 0 or less."""
    ctl = _controller()
    ctl._ensure_adb = MagicMock(return_value=(True, ""))  # type: ignore[method-assign]
    ok, msg = ctl.run_synth_test(duration_sec=seconds)
    assert not ok and "second" in msg
    ctl._ensure_adb.assert_not_called()
    ctl.dev.shell.assert_not_called()


def test_tune_sends_the_cleaned_band() -> None:
    """The frequency was worked out from the cleaned band, the command got the raw text."""
    ctl = _controller()
    ctl._has_adb = MagicMock(return_value=True)  # type: ignore[method-assign]
    ctl.dev.shell.return_value = MagicMock(stdout="TUNED band=R ch=5 freq=5806\n", stderr="", returncode=0)
    ok, _msg = ctl.tune(" r\n", 5)
    assert ok
    command = ctl.dev.shell.call_args.args[0]
    assert command.endswith(" tune R 5 5806") and "\n" not in command


def test_pull_clip_into_a_folder_that_cannot_be_made_fails_cleanly(tmp_path: Path) -> None:
    ctl = _controller()
    ctl._has_adb = MagicMock(return_value=True)  # type: ignore[method-assign]
    blocker = tmp_path / "a-file"
    blocker.write_text("x", encoding="utf-8")
    ok, dest, msg = ctl.pull_dvr_clip("/data/local/tmp/odji/dvr/N3_0001.mp4", local_dir=blocker / "clips")
    assert (ok, dest) == (False, None)
    assert "clips" in msg
    ctl.dev.adb.assert_not_called()


# ------------------------------------------------------------------ /vendor menu change


def test_menu_change_checks_the_elf_files_itself_before_any_vendor_step() -> None:
    """Both callers check them today; the step that writes /vendor must not depend on that."""
    ctl = _controller()
    ctl.menu_preflight = MagicMock(return_value=(True, ""))  # type: ignore[method-assign]
    ctl._recover_menu_transaction = MagicMock(return_value=(True, ""))  # type: ignore[method-assign]
    ctl._menu_phase = MagicMock(return_value=(True, ""))  # type: ignore[method-assign]
    ctl.validate_menu_binaries = MagicMock(return_value=(False, "ELF64 validation failed before /vendor write: x"))  # type: ignore[method-assign]
    ok, msg = ctl._change_menu(False)
    assert not ok and "ELF64" in msg
    ctl._menu_phase.assert_not_called()
    ctl._recover_menu_transaction.assert_not_called()
    ctl.dev.shell.assert_not_called()
    ctl.dev.run_in_dji_services.assert_not_called()


def test_menu_removal_does_not_need_the_elf_files() -> None:
    """Removal is the way back; a broken bundle on the PC must not block it."""
    ctl = _controller()
    ctl.menu_preflight = MagicMock(return_value=(False, "stop here"))  # type: ignore[method-assign]
    ctl.validate_menu_binaries = MagicMock(return_value=(False, "bad"))  # type: ignore[method-assign]
    assert ctl._change_menu(True) == (False, "stop here")
    ctl.validate_menu_binaries.assert_not_called()
