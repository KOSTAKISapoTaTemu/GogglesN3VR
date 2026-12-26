# SPDX-License-Identifier: GPL-3.0-or-later
from __future__ import annotations

from dataclasses import dataclass
import os
from pathlib import Path
import shutil
import subprocess
import zipfile

import pytest

from openn3display.diagnostics import RotatingLogWriter, export_support_bundle, sdruart_command


@dataclass
class _FakeResult:
    returncode: int
    stdout: str
    stderr: str = ""


class _FakeDevice:
    def __init__(self, connected: bool = True) -> None:
        self.connected = connected

    def shell(self, command: str, timeout: float = 20.0) -> _FakeResult:
        if command == "id":
            return _FakeResult(0 if self.connected else 1, "uid=0(root)\n" if self.connected else "")
        if "=== PROPS ===" in command:
            return _FakeResult(0, "=== PROPS ===\ne3t_zv300\n")
        if "sdr_daemon.log" in command:
            return _FakeResult(0, "sdr daemon v10 ok\n")
        if "analog_disp.log" in command:
            return _FakeResult(0, "shm3 connected\n")
        if command == sdruart_command():
            return _FakeResult(0, "=== /blackbox/flight0095/sdrs/SDRUART-005.log\n"
                                  "<2.205>{hdvt clie}INFO:ssfn=434\x00\x00\n")
        return _FakeResult(0, "")


def test_rotating_log_writer_rotates_on_size(tmp_path: Path) -> None:
    log_p = tmp_path / "openn3display.log"
    writer = RotatingLogWriter(path=log_p, max_bytes=1024)
    for i in range(40):
        writer.write(f"line-{i:03d} " + "x" * 60)

    assert log_p.is_file()
    assert writer.backup_path.is_file()
    assert "line-039" in log_p.read_text(encoding="utf-8")


def test_export_support_bundle_offline(tmp_path: Path) -> None:
    log_p = tmp_path / "openn3display.log"
    log_p.write_text("[2026-12-11 12:00:00] hello\n", encoding="utf-8")
    cfg_p = tmp_path / "settings.json"
    cfg_p.write_text('{"fps": 60}\n', encoding="utf-8")

    zip_path, included = export_support_bundle(
        _FakeDevice(connected=False),
        status_text="ADB: disconnected",
        out_dir=tmp_path,
        log_path=log_p,
        settings_path=cfg_p,
    )

    assert zip_path.is_file()
    assert "summary.txt" in included
    assert "pc/openn3display.log" in included
    assert "pc/settings.json" in included
    with zipfile.ZipFile(zip_path) as zf:
        names = set(zf.namelist())
        assert {"summary.txt", "pc/openn3display.log", "pc/settings.json"} <= names
        summary = zf.read("summary.txt").decode("utf-8")
        assert "Goggles ADB Connected: False" in summary
        assert "ADB: disconnected" in summary


def test_export_support_bundle_with_goggles(tmp_path: Path) -> None:
    log_p = tmp_path / "openn3display.log"
    log_p.write_text("pc log\n", encoding="utf-8")

    zip_path, included = export_support_bundle(
        _FakeDevice(connected=True),
        status_text="ADB: connected",
        out_dir=tmp_path,
        log_path=log_p,
        settings_path=tmp_path / "missing.json",
    )

    assert zip_path.is_file()
    with zipfile.ZipFile(zip_path) as zf:
        names = set(zf.namelist())
        assert "goggles/system_info.txt" in names
        assert "goggles/sdr_daemon.log" in names
        assert "goggles/analog_disp.log" in names
        assert "sdr daemon v10 ok" in zf.read("goggles/sdr_daemon.log").decode("utf-8")
        assert "Goggles ADB Connected: True" in zf.read("summary.txt").decode("utf-8")


def test_support_bundle_has_djis_radio_log(tmp_path: Path) -> None:
    """Where L1C stopped is only in DJI's own radio log (issues 14-16): the report brings it."""
    zip_path, _ = export_support_bundle(_FakeDevice(connected=True), out_dir=tmp_path,
                                        log_path=tmp_path / "none.log", settings_path=tmp_path / "none.json")
    with zipfile.ZipFile(zip_path) as zf:
        text = zf.read("goggles/sdruart.log").decode("utf-8")
    assert "=== /blackbox/flight0095/sdrs/SDRUART-005.log" in text and "ssfn=434" in text
    assert "\x00" not in text


def _posix_shell() -> str:
    shell = shutil.which("sh")
    if os.name == "nt":
        git_sh = Path(os.environ.get("ProgramFiles", "C:/Program Files")) / "Git/bin/sh.exe"
        if git_sh.exists():
            shell = str(git_sh)
    if not shell:
        pytest.skip("No POSIX shell available")
    return shell


def test_radio_log_command_reads_the_newest_three_and_writes_nothing(tmp_path: Path) -> None:
    root = tmp_path / "blackbox"
    for n, (flight, name) in enumerate([("flight0093", "SDRUART-001.log"), ("flight0094", "SDRUART-002.log"),
                                         ("flight0095", "SDRUART-004.log"), ("flight0095", "SDRUART-005.log")]):
        d = root / flight / "sdrs"
        d.mkdir(parents=True, exist_ok=True)
        f = d / name
        f.write_bytes(b"head " + bytes([65 + n]) * 300000 + b" tail" + name.encode())
        os.utime(f, (1_000_000 + n, 1_000_000 + n))
    (root / "flight0095" / "sdrs" / "S2Whole-000.log").write_bytes(b"x" * 1000)
    before = sorted(p.name for p in tmp_path.rglob("*"))
    cmd = sdruart_command(root.as_posix())
    assert "cp " not in cmd and ">" not in cmd.replace("2>/dev/null", "")   # streamed, never copied on /data
    out = subprocess.run([_posix_shell(), "-c", cmd], capture_output=True, timeout=30).stdout.decode()
    heads = [ln for ln in out.splitlines() if ln.startswith("=== ")]
    assert [h.rsplit("/", 1)[1] for h in heads] == ["SDRUART-005.log", "SDRUART-004.log", "SDRUART-002.log"]
    assert out.count("tailSDRUART") == 3 and "head " not in out        # the last 256 KiB of each
    assert "S2Whole" not in out
    assert sorted(p.name for p in tmp_path.rglob("*")) == before
