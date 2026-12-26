# SPDX-License-Identifier: GPL-3.0-or-later
"""Regressions for the 2026-12-21 audit of the analog shell scripts and the w32 address guard.

1. n3_menu_supervisor.sh: a UI start refused by wait_radio_reset gives the launch lock back.
2. n3_analog_launcher.sh: a guard that does not release is a WARN, not an ERROR the PC app
   reads as a failed start (old audit S8).
3. n3_analog_launcher.sh: scan and status use USB3_CTL, never a fixed /data/local/tmp path.
4. s2_rf_switch.sh: hex values in the optional .conf files follow lk_hex_value() (1..8 digits).
5. s2_rf_switch.sh: an N3 firmware version that cannot be read is refused (old audit S10).

All shell logic runs in a real POSIX shell with stubs; nothing here touches hardware.
The w32 rule for the CP control page is tested in sdr/test_n3_mem_guard.c (test_analog_native)."""

from __future__ import annotations

import re
from pathlib import Path

import pytest

from test_wave4_lifecycle import ROOT, _func, _read, _run_sh

PREBUILT = ROOT.parent / "prebuilt" / "analog"


# ------------------------------------------------------------------ 1) supervisor launch lock


def _launch_once(tmp: Path, radio_free: bool) -> tuple[int, str]:
    sup = _read("n3_menu_supervisor.sh")
    script = f"""
RUN_DIR=.
LAUNCH_LOCK=./glasses_launch.lock
log() {{ echo "$*" >> log.txt; }}
sleep() {{ :; }}
setprop() {{ echo "setprop $*" >> log.txt; }}
note_glasses_bound() {{ echo bound >> log.txt; }}
grep() {{ echo 1; }}
wait_radio_reset() {{ [ -e lock_seen ] || {{ [ -e glasses_launch.lock ] && : > lock_seen; }}; return {0 if radio_free else 1}; }}
launch_glasses_with_menu() {{ echo launched >> log.txt; }}
""" + _func(sup, "claim_once") + _func(sup, "launch_glasses_with_menu_once") + """
launch_glasses_with_menu_once
echo "RC=$?"
"""
    res = _run_sh(script, tmp)
    out = res.stdout.decode()
    assert "RC=" in out, res.stderr.decode()
    log = (tmp / "log.txt").read_text() if (tmp / "log.txt").exists() else ""
    return int(out.split("RC=")[1].split()[0]), log


@pytest.mark.parametrize("radio_free", [False, True])
def test_supervisor_gives_the_launch_lock_back(tmp_path: Path, radio_free: bool) -> None:
    rc, log = _launch_once(tmp_path, radio_free)
    # The lock was held while wait_radio_reset ran ...
    assert (tmp_path / "lock_seen").exists()
    # ... and is gone afterwards on both paths. Before the fix a refused start kept it, and the
    # launcher's glasses_up_menu (no age rule for this file) failed to start the UI after that.
    assert not (tmp_path / "glasses_launch.lock").exists()
    assert rc == (0 if radio_free else 1)
    assert ("launched" in log) == radio_free


def test_supervisor_lock_release_keeps_the_wait_before_the_launch() -> None:
    once = _func(_read("n3_menu_supervisor.sh"), "launch_glasses_with_menu_once")
    assert 'wait_radio_reset || { rm -f "$LAUNCH_LOCK"; return 1; }' in once
    assert once.index("wait_radio_reset") < once.index("\n    launch_glasses_with_menu\n")


# ------------------------------------------------------------------ 2) guard_leave (S8)


def test_guard_not_released_is_a_warning_the_pc_app_does_not_read_as_failure(tmp_path: Path) -> None:
    launcher = _read("n3_analog_launcher.sh")
    (tmp_path / "lease").write_text("boot:1\n")
    (tmp_path / "ack").write_text("boot:1\n")
    script = """
LEASE=./lease
ACK=./ack
N3_GUARDED=1
sleep() { :; }
wait_glasses_stopped() { echo stopped >> log.txt; return 0; }
""" + _func(launcher, "guard_leave") + """
guard_leave
echo "RC=$?"
"""
    res = _run_sh(script, tmp_path)
    out, err = res.stdout.decode(), res.stderr.decode()
    assert "RC=0" in out, err
    assert "WARN: guard did not release" in err
    # The PC app's start probe (analog.py start_analog) fails a start on any ERROR:/ABORT: line.
    assert not re.search(r"\b(?:ERROR|ABORT):", out + err)
    assert (tmp_path / "log.txt").read_text().split() == ["stopped"]
    assert not (tmp_path / "lease").exists() and not (tmp_path / "ack").exists()


# ------------------------------------------------------------------ 3) scan / status use USB3_CTL


def _case_branch(src: str, name: str) -> str:
    start = src.index(f"\n    {name})\n") + 1
    return src[start:src.index("\n        ;;\n", start) + 12]


def test_scan_and_status_use_the_dispatched_usb3_ctl() -> None:
    launcher = _read("n3_analog_launcher.sh")
    for name in ("scan", "status"):
        branch = _case_branch(launcher, name)
        assert "/data/local/tmp/s2_usb3_ctl" not in branch, name
        assert '"$USB3_CTL"' in branch, name
    # The fixed path only remains as the last fallback of the CUR_CTX dispatch at the top.
    head = launcher[:launcher.index("\nesac\n") + 6]
    assert launcher.count("/data/local/tmp/s2_usb3_ctl") == head.count("/data/local/tmp/s2_usb3_ctl") == 2


@pytest.mark.parametrize("pings", [True, False])
def test_status_reports_the_hook_through_usb3_ctl(tmp_path: Path, pings: bool) -> None:
    launcher = _read("n3_analog_launcher.sh")
    ctl = tmp_path / "ctl"
    ctl.write_text(f"#!/bin/sh\necho \"$*\" >> calls.txt\nexit {0 if pings else 1}\n")
    ctl.chmod(0o755)
    script = """
RUN_DIR=./run
USB3_CTL=./ctl
disp_running() { return 1; }
vendor_stamp_state() { echo none; }
case "$1" in
""" + _case_branch(launcher, "status") + """
esac
"""
    res = _run_sh(script, tmp_path, "status")
    out = res.stdout.decode()
    assert f"sparrow2_hook={'YES' if pings else 'NO'}" in out, res.stderr.decode()
    assert (tmp_path / "calls.txt").read_text().split() == ["ping"]


# ------------------------------------------------------------------ 4) is_hex_token


@pytest.mark.parametrize("token, ok", [
    ("0x7006e500", True), ("0X1", True), ("1", True), ("deadBEEF", True), ("00000000", True),
    ("", False), ("x", False), ("0x", False), ("12x34", False), ("0x0x1", False), ("xx", False),
    ("123456789", False), ("0x123456789", False), ("0xg", False), ("-1", False), ("0x 1", False),
    ("$(id)", False),
])
def test_conf_hex_values_follow_the_native_loader_rule(tmp_path: Path, token: str, ok: bool) -> None:
    script = _func(_read("s2_rf_switch.sh"), "is_hex_token") + 'is_hex_token "$1" && echo OK || echo NO\n'
    res = _run_sh(script, tmp_path, token)
    assert res.stdout.decode().split() == ["OK" if ok else "NO"], res.stderr.decode()


# ------------------------------------------------------------------ 5) firmware gate (S10)


@pytest.mark.parametrize("ext, allow, passes", [
    ("01.00.09.00", "", True),
    ("", "", False),            # unreadable version: refused, as the compiled loader does
    ("garbage", "", False),
    ("01.00.10.00", "", False),
    ("", "1", True),            # the documented opt-out flag still works
    ("01.00.10.00", "1", True),
])
def test_n3_setup_refuses_an_unreadable_firmware_version(tmp_path: Path, ext: str, allow: str, passes: bool) -> None:
    rf = _read("s2_rf_switch.sh")
    script = f"""
ALLOW_UNVERIFIED_FW={allow}
EXT='{ext}'
ANALOG_HOME=. VENDOR_ODJI=. ODJI_DIR=. DIE_PROBE=./no_probe USB3_CTL=./no_ctl
acquire_lock() {{ return 0; }}
log_msg() {{ echo "$1" >> log.txt; }}
hook_mark_state() {{ echo other; }}
refuse_if_ui_bound() {{ return 1; }}
popup_set() {{ echo "popup $*" >> log.txt; }}
popup_dwell() {{ :; }}
popup_clear() {{ :; }}
fail_and_revert() {{ echo "PAST_FW_CHECK $1" >> log.txt; }}
getprop() {{ case "$1" in ro.product.device) echo e3t_zv300 ;; dji.prop.external_version) printf '%s' "$EXT" ;; esac; }}
""" + _func(rf, "cmd_setup") + """
cmd_setup
echo "RC=$?"
"""
    res = _run_sh(script, tmp_path)
    out = res.stdout.decode()
    log = (tmp_path / "log.txt").read_text()
    assert "RC=1" in out, res.stderr.decode()
    assert ("PAST_FW_CHECK" in log) == passes, log
    assert ("ABORT: unsupported N3 firmware" in log) == (not passes), log
    if not passes and not ext:
        assert "'unknown'" in log and "UNSUPPORTED FIRMWARE (UNKNOWN)" in log


# ------------------------------------------------------------------ prebuilt copies


@pytest.mark.parametrize("name", ["n3_analog_launcher.sh", "n3_menu_supervisor.sh", "s2_rf_switch.sh"])
def test_prebuilt_script_matches_source(name: str) -> None:
    src = (ROOT / name).read_bytes()
    assert b"\r" not in src
    assert (PREBUILT / name).read_bytes() == src
