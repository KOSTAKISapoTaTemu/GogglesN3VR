# SPDX-License-Identifier: GPL-3.0-or-later
"""Regressions for GitHub issue #25 (four gaps in the menu / recovery paths).

1. n3_menu_supervisor.sh: a menu UI that never binds 0x1c00 falls back to the stock UI.
2. persist.sh (device.PERSIST_SCRIPT): the 3-boot fallback also covers a boot that ends
   while the menu attaches, and skips /data/dji/on_boot.sh once it trips.
3. n3_analog_launcher.sh: a PC start/synth/scan refuses to run while a session started
   from Settings > Analog is live, instead of recovering (resetting the radio) under it.
4. n3_analog_launcher.sh: a signal during do_recover cannot re-enter it and block on the
   flock this same shell already holds.

All shell logic runs in a real POSIX shell with stubs; nothing here touches hardware."""

from __future__ import annotations

from pathlib import Path

import pytest

from test_device_and_mod import _boot
from test_wave4_lifecycle import ROOT, _func, _read, _run_sh

BOOT = "11111111-2222-3333-4444-555555555555"


# ------------------------------------------------------------------ 1) supervisor fallback


def _launch_once(tmp: Path, *, ctx: str, binds: bool, menu_installed: bool = True) -> tuple[str, str]:
    """Run launch_glasses_with_menu_once with the real launch_glasses_with_menu. Returns (stdout, log)."""
    src = _read("n3_menu_supervisor.sh")
    funcs = _func(src, "launch_glasses_with_menu") + _func(src, "launch_glasses_with_menu_once")
    for real, fake in (("/proc/net/unix", "./unix"), ("/proc/self/attr/current", "./ctx"),
                       ("/proc/sys/kernel/random/boot_id", "./boot_id"),
                       ("/vendor/mod_n3_menu.so", "./menu.so"),
                       ("/system/bin/dji_glasses", "fake_glasses"),
                       ("/data/dji/glasses_menu.log", "./glasses_menu.log")):
        funcs = funcs.replace(real, fake)
    (tmp / "ctx").write_text(ctx)
    (tmp / "boot_id").write_text(BOOT + "\n")
    # A UI that binds is already on the socket list: the background launch is not waited for.
    (tmp / "unix").write_text("@/duss/mb/0x1c00\n" if binds else "")
    if menu_installed:
        (tmp / "menu.so").write_text("x")
    script = f"""set -u
LAUNCH_LOCK=./glasses_launch.lock
NO_MENU=./no_menu
log() {{ echo "$1" >> ./sup.log; }}
sleep() {{ :; }}
claim_once() {{ (set -C; echo "$2" > "$1") 2>/dev/null; }}
wait_radio_reset() {{ return 0; }}
stop_glasses_clean() {{ echo STOP_CLEAN; }}
note_glasses_bound() {{ echo NOTE_BOUND; }}
fake_glasses() {{ echo "LAUNCH LD_PRELOAD=$LD_PRELOAD $*" >> ./launch; }}
pkill() {{ echo "PKILL $*"; }}
pgrep() {{ return 1; }}
setprop() {{ echo "SETPROP $* lock=$([ -e ./glasses_launch.lock ] && echo held || echo gone)"; }}
""" + funcs + "launch_glasses_with_menu_once\nwait\necho RC=$?\n"
    res = _run_sh(script, tmp)
    assert res.returncode == 0, res.stderr.decode()
    log = (tmp / "sup.log").read_text() if (tmp / "sup.log").exists() else ""
    return res.stdout.decode(), log


def test_menu_ui_that_never_binds_falls_back_to_stock_ui(tmp_path: Path) -> None:
    out, log = _launch_once(tmp_path, ctx="u:r:dji_services:s0", binds=False)
    assert "did not bind 0x1c00 in 10 s" in log
    assert "PKILL -x dji_glasses" in out and "PKILL -9 -x dji_glasses" in out
    # The stock UI is requested while the launch lock is still held, then the lock goes.
    assert "SETPROP dji.glasses_service 1 lock=held" in out
    assert out.index("PKILL -x dji_glasses") < out.index("SETPROP dji.glasses_service 1")
    assert "NOTE_BOUND" not in out
    assert not (tmp_path / "glasses_launch.lock").exists()
    assert "LD_PRELOAD=./menu.so -g -f" in (tmp_path / "launch").read_text()


def test_menu_ui_that_binds_is_left_alone(tmp_path: Path) -> None:
    out, log = _launch_once(tmp_path, ctx="u:r:start_dji_system:s0", binds=True)
    assert "NOTE_BOUND" in out and "PKILL" not in out and "SETPROP" not in out
    assert "did not bind" not in log
    assert not (tmp_path / "glasses_launch.lock").exists()


def test_stock_ui_start_that_is_slow_is_never_killed(tmp_path: Path) -> None:
    # No /vendor menu: launch_glasses_with_menu only asks init for the stock UI. If that is slow
    # to bind, killing it would leave no UI (the property is already 1, so init does not restart it).
    out, log = _launch_once(tmp_path, ctx="u:r:dji_services:s0", binds=False, menu_installed=False)
    assert "did not bind" in log
    assert "PKILL" not in out
    assert out.count("SETPROP dji.glasses_service 1") == 2


# ------------------------------------------------------------------ 2) persist.sh boot guard


def _early(tmp: Path) -> str:
    f = tmp / "up" / "early_boots"
    return f.read_text().strip() if f.exists() else ""


def test_boot_that_ends_during_menu_attach_counts_as_early(tmp_path: Path) -> None:
    # Issue #25: the count used to be cleared at 20 s, so a crash at 15-30 s (menu attach)
    # never added up to the stock-boot fallback.
    assert [_boot(tmp_path, ends_after=30) for _ in range(3)] == [True, True, True]
    assert _early(tmp_path) == "3"
    assert not _boot(tmp_path, ends_after=3)


def test_early_boot_count_is_cleared_only_after_60_s(tmp_path: Path) -> None:
    assert _boot(tmp_path, ends_after=59) and _early(tmp_path) == "1"
    assert _boot(tmp_path) and _early(tmp_path) == "0"
    # With the 8 s delayed re-arm the clear still lands at 60 s total.
    for _ in range(3):
        _boot(tmp_path, ends_after=30)
    assert _boot(tmp_path, ends_after=59) and _early(tmp_path) == "4"
    assert _boot(tmp_path) and _early(tmp_path) == "0"


def test_early_boot_count_is_not_recreated_after_an_uninstall(tmp_path: Path) -> None:
    assert not _boot(tmp_path, uninstall_at=45)
    assert not (tmp_path / "up" / "early_boots").exists()


def _on_boot(tmp: Path, early: int) -> str:
    from openn3display.device import PERSIST_SCRIPT

    up = tmp / "up"
    up.mkdir(exist_ok=True)
    (up / "early_boots").write_text(f"{early}\n")
    (tmp / "on_boot.sh").write_text("echo ON_BOOT_RAN >> ./ran\n")
    s = PERSIST_SCRIPT
    part = s[s.index("# 0)"):s.index("# 1)")] + s[s.index("# 3)"):]
    part = (part.replace("/cache/upgrade_test/", "./up/").replace("/system/bin/sh /data/dji/on_boot.sh", "sh ./on_boot.sh")
            .replace("/data/dji/on_boot.sh", "./on_boot.sh")
            .replace('>> "$LOG"', ">> ./out").replace(">/dev/null 2>&1 </dev/null &", ""))
    script = """BOOT=7
log() { echo "$1" >> ./log; }
sleep() { :; }
""" + part
    res = _run_sh(script, tmp)
    assert res.returncode == 0, res.stderr.decode()
    return (tmp / "log").read_text()


def test_on_boot_hook_runs_on_a_normal_boot(tmp_path: Path) -> None:
    log = _on_boot(tmp_path, 2)
    assert "on_boot_start_boot_7" in log and (tmp_path / "ran").exists()


def test_on_boot_hook_is_skipped_after_three_early_boots(tmp_path: Path) -> None:
    log = _on_boot(tmp_path, 3)
    assert "on_boot_skipped_boot_7 early_boots=3" in log
    assert not (tmp_path / "ran").exists()


def test_persist_reads_early_boots_once_before_counting() -> None:
    from openn3display.device import PERSIST_SCRIPT

    s = PERSIST_SCRIPT
    read = s.index("EARLY=$(cat /cache/upgrade_test/early_boots")
    assert s.count("EARLY=$(cat") == 1
    # Issue #26: the boot is counted in section 0, in the foreground, exactly once.
    assert s.count("echo $((EARLY + 1))") == 1
    assert read < s.index("echo $((EARLY + 1))") < s.index("# 1)")


# ------------------------------------------------------------------ 3) launcher start gate


def _gate(tmp: Path, cmd: str, marker: str | None) -> tuple[int, str]:
    src = _read("n3_analog_launcher.sh")
    start = src.index('case "$cmd" in\n    start|start-menu|synth|synth-menu|scan)')
    gate = src[start:src.index("\nesac\n", start) + 6]
    funcs = _func(src, "mark_is_ours").replace("/proc/sys/kernel/random/boot_id", "./boot_id")
    (tmp / "boot_id").write_text(BOOT + "\n")
    (tmp / "gfsk.saved").write_text("x")
    if marker:
        (tmp / "menu_session").write_text(marker + "\n")
    script = f"""cmd={cmd}
MENU_SESSION=./menu_session
GFSK_MARK=./gfsk.saved; PERF_MARK=./perf; MEDIA_MARK=./media; LEASE=./lease; ACK=./ack
start_lock_wait() {{ return 0; }}
start_lock_release() {{ :; }}
disp_running() {{ return 1; }}
daemon_running() {{ return 1; }}
pgrep() {{ return 1; }}
do_recover() {{ echo RECOVER; }}
check_vendor_stamp() {{ :; }}
""" + funcs + gate + "echo PASSED_GATE\n"
    res = _run_sh(script, tmp)
    return res.returncode, res.stdout.decode()


@pytest.mark.parametrize("cmd", ["start", "synth", "scan"])
def test_pc_start_refuses_while_a_menu_session_is_live(tmp_path: Path, cmd: str) -> None:
    rc, out = _gate(tmp_path, cmd, f"{BOOT}:42")
    assert rc == 3 and "ERROR: Analog session already active" in out
    assert "RECOVER" not in out and "PASSED_GATE" not in out


@pytest.mark.parametrize("cmd", ["start-menu", "synth-menu"])
def test_menu_start_is_not_blocked_by_its_own_session_marker(tmp_path: Path, cmd: str) -> None:
    # n3_menu_supervisor.sh writes MENU_SESSION just before it runs start-menu / synth-menu.
    rc, out = _gate(tmp_path, cmd, f"{BOOT}:42")
    assert rc == 0 and "RECOVER" in out and "PASSED_GATE" in out


@pytest.mark.parametrize("marker", [None, "an-earlier-boot:42"])
def test_pc_start_without_a_live_menu_session_is_unchanged(tmp_path: Path, marker: str | None) -> None:
    rc, out = _gate(tmp_path, "start", marker)
    assert rc == 0 and "RECOVER" in out and "PASSED_GATE" in out


def test_supervisor_writes_the_session_marker_before_the_menu_start() -> None:
    sup = _read("n3_menu_supervisor.sh")
    mark = sup.index('echo "$SUP_BOOT_ID:$$" > "$MENU_SESSION"')
    assert mark < sup.index("n3_analog_launcher.sh\" start-menu") and mark < sup.index("n3_analog_launcher.sh\" synth-menu")


# ------------------------------------------------------------------ 4) do_recover signals


def test_signal_during_recovery_does_not_reenter_it(tmp_path: Path) -> None:
    src = _read("n3_analog_launcher.sh")
    script = """do_recover_locked() {
    echo "IN $*" >> ./calls
    kill -TERM $$
    kill -INT $$
    kill -HUP $$
    echo OUT >> ./calls
    return 4
}
""" + _func(src, "do_recover") + """
trap 'echo TRAP >> ./calls; do_recover --revert; exit 130' INT TERM HUP
do_recover --revert
echo "RC=$?"
echo "TRAPS=[$(trap)]"
"""
    res = _run_sh(script, tmp_path)
    out = res.stdout.decode()
    assert (tmp_path / "calls").read_text().split("\n") == ["IN --revert", "OUT", ""]
    assert "RC=4" in out
    # Default actions are back once recovery is over.
    assert "TRAPS=[]" in out


def test_recovery_body_still_holds_the_lock_on_fd_9() -> None:
    src = _read("n3_analog_launcher.sh")
    wrapper = _func(src, "do_recover")
    assert wrapper.index("trap '' INT TERM HUP") < wrapper.index("do_recover_locked")
    assert "flock" not in wrapper
    body = src[src.index("do_recover_locked() {"):]
    body = body[:body.index('\n} 9< "$RUN_DIR"\n')]
    assert "flock -x 9 || return 1" in body


# ------------------------------------------------------------------ 5) line endings


@pytest.mark.parametrize("name", ["n3_menu_supervisor.sh", "n3_analog_launcher.sh"])
def test_changed_scripts_are_lf_only_and_match_the_bundle(name: str) -> None:
    src = (ROOT / name).read_bytes()
    assert b"\r" not in src
    assert (ROOT.parent / "prebuilt" / "analog" / name).read_bytes() == src
