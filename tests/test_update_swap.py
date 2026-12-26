# SPDX-License-Identifier: GPL-3.0-or-later
"""update_swap.ps1 itself, run by Windows PowerShell 5.1 on stand-in app folders.

The stand-in apps are .cmd files: the new one writes the "healthy" file the way the real app
does once its window is drawn, a broken one ends at once, and the old one leaves a mark when
it is started again.
"""

from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import threading
import time
from typing import Any, Iterator

import pytest

from openn3display import update

pytestmark = pytest.mark.skipif(sys.platform != "win32", reason="the swap helper is for Windows")

SCRIPT = Path(__file__).resolve().parents[1] / "src" / "openn3display" / "update_swap.ps1"
NEW = "9.0.0"
NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)


class Bench:
    def __init__(self, base: Path) -> None:
        self.base = base
        self.state = base / "state"
        self.state.mkdir(parents=True)
        self.target = base / "OpenN3Display"
        self.new = base / "OpenN3Display.new"
        self.prev = base / "OpenN3Display.prev"
        self.failed = base / "OpenN3Display.failed"
        self.old_mark = base / "old_started.txt"
        self.procs: list[subprocess.Popen[bytes]] = []

    def folders(self, *, new_app: str = "healthy") -> None:
        self.target.mkdir()
        (self.target / "old.txt").write_text("old")
        (self.target / "OpenN3Display.cmd").write_bytes(f'@echo off\r\n(echo old)> "{self.old_mark}"\r\n'.encode())
        self.new.mkdir()
        (self.new / "new.txt").write_text("new")
        body = {"healthy": f'(echo {NEW})> "{self.state / "healthy"}"', "broken": "exit /b 3"}[new_app]
        (self.new / "OpenN3Display.cmd").write_bytes(f"@echo off\r\n{body}\r\n".encode())

    def old_app(self, seconds: float = 1.0) -> int:
        p = subprocess.Popen([sys.executable, "-c", f"import time; time.sleep({seconds})"], creationflags=NO_WINDOW)
        self.procs.append(p)
        return p.pid

    def run(self, **job: Any) -> subprocess.CompletedProcess[str]:
        exe = str(self.target / "OpenN3Display.cmd")
        full = {
            "mode": "update", "kind": "portable", "target": str(self.target), "new": str(self.new),
            "prev": str(self.prev), "failed": str(self.failed), "exe": exe, "old_exe": exe,
            "version": NEW, "old_version": "0.4.2", "state_dir": str(self.state), "pids": [], "pid_names": [],
            "wait_timeout": 20, "health_timeout": 20, "retries": 20, "retry_ms": 200, **job,
        }
        path = self.state / "job.json"
        path.write_text(json.dumps(full), encoding="utf-8")
        return subprocess.run(
            [update.powershell_exe(), "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
             "-File", str(SCRIPT), "-Job", str(path)],
            capture_output=True, text=True, timeout=120, creationflags=NO_WINDOW,
        )

    def result(self) -> dict[str, Any]:
        return json.loads((self.state / "result.json").read_text(encoding="utf-8-sig"))

    def log(self) -> str:
        p = self.state / "swap.log"
        return p.read_text(encoding="utf-8") if p.exists() else ""

    def wait_old_started(self) -> bool:
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline and not self.old_mark.exists():
            time.sleep(0.1)
        return self.old_mark.exists()


@pytest.fixture
def bench(tmp_path: Path) -> Iterator[Bench]:
    b = Bench(tmp_path / "apps")
    yield b
    for p in b.procs:
        if p.poll() is None:
            p.kill()


def test_normal_swap_starts_the_new_app_and_keeps_the_old_one(bench: Bench) -> None:
    bench.folders()
    r = bench.run(pids=[bench.old_app(1.0)])
    assert r.returncode == 0, bench.log() + r.stderr
    assert (bench.target / "new.txt").exists() and not (bench.target / "old.txt").exists()
    assert (bench.prev / "old.txt").exists() and not bench.new.exists()
    res = bench.result()
    assert res["status"] == "updated" and res["version"] == NEW and res["old_version"] == "0.4.2"
    assert (bench.state / "ready").exists() and not (bench.state / "job.json").exists()
    assert not bench.old_mark.exists()


def test_a_new_app_that_closes_without_its_window_is_rolled_back(bench: Bench) -> None:
    bench.folders(new_app="broken")
    r = bench.run()
    assert r.returncode == 1, bench.log() + r.stderr
    assert (bench.target / "old.txt").exists() and (bench.failed / "new.txt").exists()
    assert not bench.prev.exists() and not bench.new.exists()
    res = bench.result()
    assert res["status"] == "rolled_back" and "closed before its window opened" in res["message"]
    assert bench.wait_old_started()


def test_a_new_app_that_never_answers_is_stopped_and_rolled_back(bench: Bench) -> None:
    bench.folders()
    (bench.new / "OpenN3Display.cmd").write_bytes(b"@echo off\r\nping -n 30 127.0.0.1 >nul\r\n")
    r = bench.run(health_timeout=2)
    assert r.returncode == 1, bench.log() + r.stderr
    assert bench.result()["status"] == "rolled_back" and (bench.target / "old.txt").exists()
    assert (bench.failed / "new.txt").exists()


class Held:
    """The app folder held open without delete sharing, like a virus scanner or Explorer: it can't be renamed."""

    def __init__(self, folder: Path) -> None:
        import ctypes
        from ctypes import wintypes

        self.k = ctypes.WinDLL("kernel32", use_last_error=True)
        self.k.CreateFileW.restype = wintypes.HANDLE
        self.k.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
                                       wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        self.k.CloseHandle.argtypes = [wintypes.HANDLE]
        # GENERIC_READ, share read+write (not delete), OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS (for a folder)
        self.h = self.k.CreateFileW(str(folder), 0x80000000, 0x3, None, 3, 0x02000000, None)
        assert self.h not in (None, wintypes.HANDLE(-1).value), ctypes.get_last_error()
        self.lock = threading.Lock()

    def close(self) -> None:
        with self.lock:
            if self.h:
                self.k.CloseHandle(self.h)
                self.h = None


def test_files_in_use_for_a_moment_are_waited_for(bench: Bench) -> None:
    bench.folders()
    held = Held(bench.target)
    threading.Timer(1.5, held.close).start()
    r = bench.run(retries=30, retry_ms=200)
    held.close()
    assert r.returncode == 0, bench.log() + r.stderr
    assert "failed (try 1 of 30)" in bench.log()
    assert bench.result()["status"] == "updated" and (bench.target / "new.txt").exists()


def test_files_that_stay_in_use_change_nothing(bench: Bench) -> None:
    bench.folders()
    held = Held(bench.target)
    try:
        r = bench.run(retries=3, retry_ms=100)
    finally:
        held.close()
    assert r.returncode == 1, bench.log() + r.stderr
    res = bench.result()
    assert res["status"] == "failed" and "Nothing was changed" in res["message"]
    assert (bench.target / "old.txt").exists() and (bench.new / "new.txt").exists() and not bench.prev.exists()
    assert bench.wait_old_started()  # the old app comes back


def test_an_app_that_does_not_close_changes_nothing(bench: Bench) -> None:
    bench.folders()
    r = bench.run(pids=[bench.old_app(30)], wait_timeout=2)
    assert r.returncode == 1
    assert bench.result()["status"] == "failed" and "didn't close" in bench.result()["message"]
    assert (bench.target / "old.txt").exists() and bench.new.exists() and not bench.prev.exists()


def test_paths_with_spaces_and_brackets(tmp_path: Path) -> None:
    b = Bench(tmp_path / "My Apps [x64] (portable)")
    try:
        b.folders()
        r = b.run(pids=[b.old_app(0.5)])
        assert r.returncode == 0, b.log() + r.stderr
        assert b.result()["status"] == "updated" and (b.target / "new.txt").exists() and (b.prev / "old.txt").exists()
    finally:
        for p in b.procs:
            if p.poll() is None:
                p.kill()


def test_only_adb_from_the_app_folder_is_stopped(bench: Bench) -> None:
    bench.folders()
    ping = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32" / "PING.EXE"
    ours, other = bench.target / "bin" / "adb.exe", bench.base / "Android SDK" / "adb.exe"
    for exe in (ours, other):
        exe.parent.mkdir(parents=True)
        shutil.copyfile(ping, exe)
        bench.procs.append(subprocess.Popen([str(exe), "-n", "60", "127.0.0.1"], stdout=subprocess.DEVNULL,
                                            creationflags=NO_WINDOW))
    time.sleep(0.5)
    if any(p.poll() is not None for p in bench.procs):
        pytest.skip("a copy of ping.exe doesn't run here")
    r = bench.run()
    assert r.returncode == 0, bench.log() + r.stderr
    ours_proc, other_proc = bench.procs
    assert ours_proc.wait(timeout=10) is not None  # stopped, so its folder could be renamed
    assert other_proc.poll() is None  # Android Studio's adb keeps running
    assert (bench.prev / "bin" / "adb.exe").exists()


def test_a_copy_left_in_prev_is_moved_back(bench: Bench) -> None:
    bench.folders()
    shutil.rmtree(bench.new)
    bench.target.rename(bench.prev)  # as if the PC lost power between the two renames
    exe = str(bench.target / "OpenN3Display.cmd")
    r = bench.run(mode="recover", version="0.4.2", exe=exe, old_exe=exe)
    assert r.returncode == 0, bench.log() + r.stderr
    assert (bench.target / "old.txt").exists() and not bench.prev.exists()
    assert bench.result()["status"] == "recovered"
    assert bench.wait_old_started()


def test_single_exe_is_swapped_as_a_file(bench: Bench) -> None:
    bench.base.mkdir(exist_ok=True)
    exe = bench.base / "OpenN3Display.cmd"
    exe.write_bytes(f'@echo off\r\n(echo old)> "{bench.old_mark}"\r\n'.encode())
    new = bench.base / "OpenN3Display.cmd.new"
    new.write_bytes(f'@echo off\r\n(echo {NEW})> "{bench.state / "healthy"}"\r\n'.encode())
    prev = bench.base / "OpenN3Display.cmd.prev"
    r = bench.run(kind="single", target=str(exe), new=str(new), prev=str(prev),
                  failed=str(bench.base / "OpenN3Display.cmd.failed"), exe=str(exe), old_exe=str(exe),
                  pids=[bench.old_app(0.5), bench.old_app(1.0)])  # the starter and the app
    assert r.returncode == 0, bench.log() + r.stderr
    assert NEW in exe.read_text() and "old" in prev.read_text() and not new.exists()
