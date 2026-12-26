# SPDX-License-Identifier: GPL-3.0-or-later
"""After a PC stream the DJI screen comes back with Settings > Analog when that menu is installed."""

from __future__ import annotations

import ast
from pathlib import Path
import re
import subprocess
from typing import Any

import pytest

from fake_goggles import posix_shell
from openn3display import device
from openn3display.config import StreamConfig
from openn3display.device import MENU_UI_SH, DeviceController

RX_SRC = (Path(__file__).parents[1] / "device/video0-rx/n3_video0_rx.c").read_text(encoding="utf-8")

# What the menu supervisor does with a request. $UNIX stands in for /proc/net/unix.
ANSWERS = "rm -f glasses_start; echo 0x1c00 > $UNIX"
CRASHES = "rm -f glasses_start; echo 0x1c00 > $UNIX; sleep 0.5; : > $UNIX"


class Bench:
    def __init__(self, root: Path) -> None:
        self.run_dir = root / "data/local/tmp/odji"
        self.run_dir.mkdir(parents=True)
        (root / "vendor").mkdir()
        self.root, self.lib, self.unix = root, root / "vendor/mod_n3_menu.so", root / "unix"
        self.lib.touch()
        self.unix.touch()
        (root / "boot_id").write_bytes(b"boot-1\n")
        (self.run_dir / "menu_supervisor.pid").write_bytes(b"1972\n")
        (self.run_dir / "boot_boot-1.done").mkdir()

    def menu_ui(self, helper: str = "", init: str = "stopped") -> tuple[bool, bool]:
        """Run the real function. Returns (screen with the menu is up, it was asked for)."""
        base = self.root.as_posix()
        text = MENU_UI_SH.replace("/proc/sys/kernel/random/boot_id", f"{base}/boot_id")
        text = text.replace("/proc/net/unix", f"{base}/unix")
        text = re.sub(r"(?<!\w)/(data|vendor)/", rf"{base}/\1/", text)
        text = text.replace("-lt 110", "-lt 8")  # give up sooner than on the goggles
        watch = (
            f"(cd {self.run_dir.as_posix()}; UNIX={base}/unix; i=0; while [ $i -lt 30 ]; do "
            f"[ ! -e glasses_start ] || {{ : > ../asked; {helper or ':'}; }}; sleep 0.1; i=$((i+1)); done) &\n"
        )
        script = f"getprop() {{ echo {init}; }}\n{watch}{text}\nmenu_ui && echo UP\nkill $! 2>/dev/null; true\n"
        r = subprocess.run([posix_shell(), "-s"], input=script.encode(), capture_output=True, timeout=60)
        return "UP" in r.stdout.decode(), (self.run_dir.parent / "asked").exists()


@pytest.fixture
def bench(tmp_path: Path) -> Bench:
    return Bench(tmp_path)


def test_the_menu_supervisor_is_asked_for_the_screen(bench: Bench) -> None:
    assert bench.menu_ui(ANSWERS) == (True, True)


def test_a_helper_of_this_boot_is_asked_too(bench: Bench) -> None:
    (bench.run_dir / "menu_supervisor.pid").unlink()
    (bench.run_dir / "menu_helper.pid").write_bytes(b"4271\n")
    (bench.run_dir / "menu_helper.lock").write_bytes(b"boot-1 4271\n")
    assert bench.menu_ui(ANSWERS) == (True, True)


@pytest.mark.parametrize("why", ["no menu", "switched off", "no supervisor", "another boot", "plain screen runs"])
def test_without_a_working_menu_nothing_is_asked(bench: Bench, why: str) -> None:
    if why == "no menu":
        bench.lib.unlink()
    elif why == "switched off":
        (bench.run_dir / "no_menu").touch()
    elif why == "no supervisor":
        (bench.run_dir / "menu_supervisor.pid").unlink()
    elif why == "another boot":
        (bench.root / "boot_id").write_bytes(b"boot-2\n")
    assert bench.menu_ui(ANSWERS, "running" if why == "plain screen runs" else "stopped") == (False, False)


def test_a_request_nobody_answers_is_taken_back(bench: Bench) -> None:
    assert bench.menu_ui() == (False, True)
    assert not (bench.run_dir / "glasses_start").exists()  # or a later helper would start a second screen


def test_a_screen_that_crashes_at_once_does_not_count(bench: Bench) -> None:
    assert bench.menu_ui(CRASHES) == (False, True)


def test_a_start_already_under_way_is_not_asked_for_twice(bench: Bench) -> None:
    (bench.run_dir / "glasses_launch.lock").write_bytes(b"boot-1 1\n")
    _, asked = bench.menu_ui()
    assert not asked


def _restore(monkeypatch: pytest.MonkeyPatch, menu: str) -> tuple[tuple[bool, str], list[str]]:
    dev = DeviceController(StreamConfig())
    sent: list[str] = []

    def shell(cmd: str, timeout: float = 20.0) -> subprocess.CompletedProcess[str]:
        sent.append(cmd)
        if "menu_ui()" in cmd:
            if menu == "timeout":
                raise subprocess.TimeoutExpired(cmd, timeout)
            return subprocess.CompletedProcess(cmd, 0, menu, "")
        out = "1\n" if "getprop dji.glasses_service" in cmd else "running\n" if "getprop init" in cmd else ""
        return subprocess.CompletedProcess(cmd, 0, "" if "echo MENU_UI" in cmd else out, "")

    monkeypatch.setattr(device.time, "sleep", lambda _s: None)
    monkeypatch.setattr(dev, "shell", shell)
    monkeypatch.setattr(dev, "_stop_video0_receiver", lambda: True)
    return dev.restore_stock_ui(stability_sec=0), sent


def test_restore_brings_back_the_menu_or_the_plain_screen(monkeypatch: pytest.MonkeyPatch) -> None:
    (ok, msg), sent = _restore(monkeypatch, "MENU_BACK\n")
    assert ok and "Settings > Analog" in msg and "setprop dji.glasses_service 1" not in sent
    for menu in ("", "timeout"):
        (ok, _), sent = _restore(monkeypatch, menu)
        assert ok and "setprop dji.glasses_service 1" in sent


def test_a_new_stream_cancels_a_waiting_request(monkeypatch: pytest.MonkeyPatch) -> None:
    """Otherwise the menu supervisor would open the DJI screen on top of the stream."""
    dev = DeviceController(StreamConfig())
    sent: list[str] = []

    def shell(cmd: str, *_a: Any, **_k: Any) -> subprocess.CompletedProcess[str]:
        sent.append(cmd)
        return subprocess.CompletedProcess(cmd, 0, "stopped\n" if "getprop init" in cmd else "0\n", "")

    monkeypatch.setattr(device.time, "sleep", lambda _s: None)
    monkeypatch.setattr(dev, "shell", shell)
    assert dev.stop_stock_ui()[0]
    assert sent[0].index("rm -f /data/local/tmp/odji/glasses_start") < sent[0].index("> /data/local/tmp/odji/glasses_stop")


def test_the_receiver_uses_the_same_steps_when_the_pc_is_gone() -> None:
    block = re.search(r"#define MENU_UI_SH((?:[^\n]*\\\n)*[^\n]*\n)", RX_SRC)
    assert block
    assert "".join(ast.literal_eval(s) for s in re.findall(r'"(?:[^"\\]|\\.)*"', block[1])) == MENU_UI_SH
    assert 'MENU_UI_SH "menu_ui || setprop dji.glasses_service 1"' in RX_SRC
