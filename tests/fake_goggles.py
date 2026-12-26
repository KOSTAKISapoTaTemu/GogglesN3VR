# SPDX-License-Identifier: GPL-3.0-or-later
"""Goggles in a temp folder: adb push copies, adb shell runs the real scripts in a POSIX sh."""

from __future__ import annotations

import os
from pathlib import Path
import re
import shutil
import subprocess
from typing import Callable

import pytest


def posix_shell() -> str:
    shell = shutil.which("sh")
    if os.name == "nt":
        git_sh = Path(os.environ.get("ProgramFiles", "C:/Program Files")) / "Git/bin/sh.exe"
        if git_sh.exists():
            shell = str(git_sh)
    if not shell:
        pytest.skip("No POSIX shell available")
    return shell


_TOOLS = """getprop() { case "$1" in
ro.product.device) echo "$MODEL" ;; ro.dji.version) echo "$FW" ;; esac; }
pgrep() { return 1; }
df() { echo "fs 400000 1000 399000 1% /data"; }
"""


class FakeGoggles:
    """Maps /data and /vendor into ``root``. ``cut_on`` drops the cable at the first matching command."""

    def __init__(self, root: Path) -> None:
        self.root = root
        self.cut_on: Callable[[str], bool] = lambda _c: False
        self.online = True
        self.pushed: list[str] = []
        self.model, self.firmware = "e3t_zv300", "01.00.0900"
        for d in ("data/dji", "data/local/tmp/odji", "vendor", "blackbox/system"):
            (root / d).mkdir(parents=True)
        self.boot("boot-1")
        self.set_battery(78)

    def boot(self, boot_id: str) -> None:
        (self.root / "boot_id").write_bytes(boot_id.encode() + b"\n")

    def set_battery(self, percent: int) -> None:
        self.path("/blackbox/system/system.log").write_bytes(f"cur_vol:7800 capacity:{percent}\n".encode())

    def path(self, device_path: str) -> Path:
        return self.root / device_path.lstrip("/")

    def _result(self, cmd: str, rc: int, out: str = "", err: str = "") -> subprocess.CompletedProcess[str]:
        return subprocess.CompletedProcess(cmd, rc, out, err)

    def _map(self, text: str) -> str:
        base = self.root.as_posix()
        text = text.replace("/proc/sys/kernel/random/boot_id", f"{base}/boot_id")
        for d in ("/data/", "/vendor", "/blackbox/"):
            text = re.sub(rf"(?<![\w]){d}", f"{base}{d}", text)
        return text

    def _alive(self, cmd: str) -> bool:
        if self.online and self.cut_on(cmd):
            self.online = False
        return self.online

    def shell(self, cmd: str, timeout: float = 20.0) -> subprocess.CompletedProcess[str]:
        if not self._alive(cmd):
            return self._result(cmd, 1, "", "error: no devices/emulators found")
        base = self.root.as_posix()
        # Text written through a heredoc stays as it is; only the commands around it are mapped.
        parts = re.split(r"(<< 'EOF'\n.*?\nEOF\n)", cmd, flags=re.S)
        script = "".join(
            p if p.startswith("<< 'EOF'") else self._map(p)
            for p in parts
        )
        script = f"MODEL='{self.model}'; FW='{self.firmware}'\n{_TOOLS}{script}"
        r = subprocess.run([posix_shell(), "-s"], input=script.encode(), capture_output=True, timeout=60)
        if os.name == "nt" and r.returncode == 0xC0000142:
            pytest.skip("Git Bash could not start in this Windows environment")
        return self._result(cmd, r.returncode, r.stdout.decode().replace(base, ""), r.stderr.decode())

    def ensure_scratch(self) -> tuple[bool, str]:
        return True, ""

    def adb(self, *args: str, timeout: float = 20.0) -> subprocess.CompletedProcess[str]:
        if not self._alive(" ".join(args)):
            return self._result("adb", 1, "", "error: no devices/emulators found")
        if args[0] == "push":
            self.pushed.append(args[2])
            shutil.copyfile(args[1], self.path(args[2]))
        return self._result("adb", 0, "device" if args[0] == "get-state" else "")
