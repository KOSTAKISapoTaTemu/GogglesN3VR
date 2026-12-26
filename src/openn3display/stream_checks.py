# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks before a stream. They all run while the DJI screen is still on."""

from __future__ import annotations

import threading
import time
from typing import Any, Callable

from .analog import MENU_IDLE_CHECK
from .compat import check_device_compatibility
from .gpu_probe import detect_best_encoder
from .usb_state import goggles_on_usb

# Key and title, in the order they run. "switch" is the start itself.
CHECKS = (
    ("usb", "Goggles connected"),
    ("adb", "Developer access (ADB) is on"),
    ("compat", "Right goggles and firmware"),
    ("analog", "Analog is off"),
    ("encoder", "Graphics card can encode"),
    ("network", "Connection answers"),
    ("switch", "Switch the goggles to your PC"),
)
ANALOG_IS_ON = "Analog is running on the goggles."
_PROBED_AS = {"nvenc-cpu": "d3d11-nvenc"}  # both use FFmpeg's h264_nvenc


def check_usb(dev: Any) -> tuple[bool, str]:
    if dev.wait_for_adb_ready(timeout=0.5):
        return True, ""  # ADB answers, so cable and goggles are fine
    state = goggles_on_usb()
    if state == "absent":
        return False, "The goggles aren't plugged in, or aren't switched on yet."
    if state == "no_interface":
        return False, "Turn off OTG Wired Connection on the goggles, in Settings > About."
    if state == "needs_driver":
        return False, "This PC still needs the USB driver. Install it on the Device page."
    return True, ""


def check_adb(dev: Any) -> tuple[bool, str]:
    if dev.cfg.auto_enable_adb:
        return dev.enable_adb_session()
    return (True, "") if dev.wait_for_adb_ready(timeout=2.0) else (False, "ADB is off on the goggles.")


def check_compat(dev: Any) -> tuple[bool, str]:
    r = check_device_compatibility(dev)
    return r.ok, r.reason


def check_analog(dev: Any, cancel: threading.Event | None = None) -> tuple[bool, str]:
    """Analog counts as off once nothing runs and its status file stops changing.

    The file stays recent for 10 s after a stop, so wait that long before deciding.
    A file that changes again while waiting means a live session.
    """
    cmd = f"({MENU_IDLE_CHECK}); echo AT=$(stat -c %Y /data/local/tmp/odji/analog.status 2>/dev/null)"
    first: str | None = None
    deadline = time.monotonic() + 12.0
    while True:
        r = dev.shell(cmd, timeout=8.0)
        if r.returncode:
            return False, f"Could not ask the goggles: {(r.stderr or r.stdout or '').strip()}"
        words = (r.stdout or "").split()
        if "IDLE" in words:
            return True, ""
        stamp = next((w for w in words if w.startswith("AT=")), "AT=")
        if first is None:
            first = stamp
        if stamp != first or stamp == "AT=" or time.monotonic() >= deadline:
            return False, ANALOG_IS_ON
        if cancel is not None and cancel.wait(1.0):
            return False, "Cancelled"
        if cancel is None:
            time.sleep(1.0)


def check_encoder(dev: Any, cancel: threading.Event | None = None) -> tuple[bool, str]:
    """Test the chosen encoder, or look for the first that works. The app tested all of them at its start."""
    mode = dev.cfg.encoder_mode
    if mode == "testsrc2":
        return True, ""
    only = "" if mode == "auto" else _PROBED_AS.get(mode, mode)
    found = detect_best_encoder(dev.cfg.ffmpeg_path, only=only, first=True, cancel=cancel)
    if cancel is not None and cancel.is_set():
        return False, "Cancelled"
    if mode == "auto":
        if not found.available_modes:
            return False, "No video encoder found. Update your graphics card's driver."
        dev.encoder = found.selected_mode
        return True, ""
    if only in found.available_modes:
        return True, ""
    return False, f"The chosen encoder ({mode}) doesn't work on this PC. Set Encoder to Automatic."


def check_network(dev: Any, cancel: threading.Event | None = None) -> tuple[bool, str]:
    if dev.cfg.transport_mode == "usb-adb":
        return True, ""
    # Turning ADB on re-plugs the USB network too, which takes a few seconds to return.
    for attempt in range(8):
        if dev.ping_host():
            return True, ""
        if cancel is not None and cancel.is_set():
            return False, "Cancelled"
        if attempt < 7:
            time.sleep(0.5)
    return False, f"No answer from {dev.cfg.host}."


def run_checks(
    dev: Any,
    cancel: threading.Event | None = None,
    on_check: Callable[[str, str, str], None] | None = None,
) -> tuple[bool, str]:
    """Run the checks in order and stop at the first that fails.

    ``on_check`` gets (key, "run" | "done" | "fail", text). "switch" is reported
    as running at the end; the caller knows when the receiver is up.
    """
    tell = on_check or (lambda *_: None)
    todo: tuple[tuple[str, Callable[[], tuple[bool, str]]], ...] = (
        ("usb", lambda: check_usb(dev)),
        ("adb", lambda: check_adb(dev)),
        ("compat", lambda: check_compat(dev)),
        ("analog", lambda: check_analog(dev, cancel)),
        ("encoder", lambda: check_encoder(dev, cancel)),
        ("network", lambda: check_network(dev, cancel)),
    )
    for key, check in todo:
        if cancel is not None and cancel.is_set():
            return False, "Cancelled before start"
        tell(key, "run", "")
        try:
            ok, msg = check()
        except Exception as exc:
            ok, msg = False, str(exc) or type(exc).__name__
        if not ok:
            tell(key, "fail", msg)
            return False, msg
        tell(key, "done", "")
    tell("switch", "run", "")
    return True, ""
