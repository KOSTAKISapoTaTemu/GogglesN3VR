# SPDX-License-Identifier: GPL-3.0-or-later
"""Keep every test away from real goggles.

A test that forgets a stand-in must fail here. It must never reach adb or the USB
helper: with goggles plugged in, it could install something on them.
"""

from __future__ import annotations

import ctypes
import errno
import os
from pathlib import PureWindowsPath
import subprocess
import sys
import urllib.request

import pytest

from openn3display import config, device, diagnostics, update

_REAL_POPEN = subprocess.Popen
_TEST_TEMP = {"root": ""}  # pytest's base temp folder, set for each test by no_real_goggles


def _program(args: object) -> str:
    """The program a Popen call would start, as written (folder included)."""
    if isinstance(args, (str, bytes, os.PathLike)):
        text = os.fsdecode(args).strip()
        return text[1:text.find('"', 1)] if text.startswith('"') else (text.split() or [""])[0]
    seq = list(args)  # type: ignore[call-overload]
    return os.fsdecode(seq[0]) if seq else ""


def _is_real_adb(program: str) -> bool:
    """A program called adb, unless it is a stand-in a test made in its own temp folder."""
    if PureWindowsPath(program).name.lower() not in ("adb", "adb.exe"):  # splits on / and \ alike
        return False
    if not _TEST_TEMP["root"] or not PureWindowsPath(program).parent.parts:
        return True  # a bare "adb" is looked up on PATH
    full = os.path.normcase(os.path.abspath(program))
    return not full.startswith(os.path.normcase(_TEST_TEMP["root"]) + os.sep)


class _NoAdbPopen(_REAL_POPEN):  # type: ignore[misc, valid-type]
    """subprocess.Popen that refuses any program called adb outside pytest's temp folder.

    find_adb() below only covers DeviceController's default path. A cfg.adb_path, the app's own
    bin\\adb.exe (stop_bundled_adb_server) or a hand-built command would still reach a real adb.
    The error is the one a missing adb.exe gives, so the code under test takes its usual path.
    A copy of another program named adb.exe in a test's tmp_path (test_update_swap.py) still runs.
    """

    def __init__(self, args, *a, **k):  # noqa: ANN001, ANN002, ANN003
        if not isinstance(args, (str, bytes, os.PathLike)):
            args = list(args)  # a generator would be used up by the check
        for program in (_program(args), os.fsdecode(k.get("executable") or "")):
            if _is_real_adb(program):
                raise FileNotFoundError(errno.ENOENT, "adb is blocked in tests", program)
        super().__init__(args, *a, **k)


@pytest.fixture(autouse=True)
def no_real_goggles(monkeypatch: pytest.MonkeyPatch, tmp_path_factory: pytest.TempPathFactory) -> None:
    monkeypatch.setitem(_TEST_TEMP, "root", os.path.abspath(tmp_path_factory.getbasetemp()))
    monkeypatch.setattr(device, "find_adb", lambda preferred="": preferred or "adb-is-blocked-in-tests")
    monkeypatch.setattr(device, "find_opendji_root", lambda preferred="": preferred)
    monkeypatch.setattr(device, "run_as_admin", lambda *_a, **_k: (False, "blocked in tests"))
    # subprocess.run, check_output and call all go through this name.
    monkeypatch.setattr(subprocess, "Popen", _NoAdbPopen)
    # The USB driver helper: Zadig is downloaded with urlretrieve and started elevated with ShellExecuteW.
    monkeypatch.setattr(urllib.request, "urlretrieve", _no_download)
    if sys.platform == "win32":
        monkeypatch.setattr(ctypes.windll.shell32, "ShellExecuteW", lambda *_a: 2)  # ERROR_FILE_NOT_FOUND


def _no_download(*_a: object, **_k: object) -> None:
    raise OSError("the network is blocked in tests")


@pytest.fixture(autouse=True)
def no_real_app_update(monkeypatch: pytest.MonkeyPatch, tmp_path_factory: pytest.TempPathFactory) -> None:
    """No test asks GitHub, starts the swap helper, or touches ~/.openn3display/update."""

    def blocked(*_a: object, **_k: object) -> None:
        raise OSError("the network is blocked in tests")

    monkeypatch.setattr(update, "_urlopen", blocked)
    monkeypatch.setattr(update, "_launch", blocked)
    folder = tmp_path_factory.mktemp("update_state")
    monkeypatch.setattr(update, "state_dir", lambda: folder)


@pytest.fixture(autouse=True)
def no_real_settings(monkeypatch: pytest.MonkeyPatch, tmp_path_factory: pytest.TempPathFactory) -> None:
    """No test reads the user's own ~/.openn3display (settings, log) or creates that folder.

    cli.main() and the window load the saved settings; a saved adb_path or opendji_root would
    otherwise reach the code under test, and a bad file would be copied to settings.json.bad.
    """
    folder = tmp_path_factory.mktemp("openn3display_home")
    monkeypatch.setattr(config, "settings_file_path", lambda: folder / "settings.json")
    monkeypatch.setattr(diagnostics, "settings_file_path", lambda: folder / "settings.json")
    monkeypatch.setattr(diagnostics, "app_data_dir", lambda: folder)


@pytest.fixture
def goggles(tmp_path):
    from fake_goggles import FakeGoggles

    return FakeGoggles(tmp_path / "goggles")


@pytest.fixture
def ctl(goggles, monkeypatch: pytest.MonkeyPatch):
    """An AnalogController connected to the fake goggles."""
    from openn3display.analog import AnalogController
    from openn3display.config import StreamConfig

    c = AnalogController(StreamConfig())
    monkeypatch.setattr(c.dev, "shell", goggles.shell)
    monkeypatch.setattr(c.dev, "adb", goggles.adb)
    return c
