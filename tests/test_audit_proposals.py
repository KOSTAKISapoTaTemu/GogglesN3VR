# SPDX-License-Identifier: GPL-3.0-or-later
"""Model tests for the audit findings that are proposals, not fixes (docs/audit/2026-12-20-analog-audit.md).

Each test describes the behaviour the proposal wants and is marked xfail(strict=True): it fails on today's code,
and the suite reports it as XPASS (a failure) the day the fix lands, so the marker has to go with the fix. The
fixes are not applied here because they touch device/analog-sdr/*.sh (which must equal the prebuilt copies) or
radio ordering (the antenna and bandwidth request), which the audit only proposes.
"""
import shutil
import subprocess
from pathlib import Path

import pytest

from test_analog_native import ROOT, _posix_shell


def test_no_gpio_reset_after_ui_binds_during_setup(tmp_path: Path) -> None:
    # stage_radio: the native loader failed and dji_glasses bound 0x1c00 while the radio sat in LK. The script
    # logs "no second radio reset", then fail_and_revert -> do_hw_revert pulses gpio0 anyway (CLAUDE.md 2.6).
    rf = (ROOT / "s2_rf_switch.sh").read_text(encoding="utf-8")
    fns = rf[rf.index("pulse_gpio0_reset() {"):rf.index("\nuart_log_size() {")]
    fns += rf[rf.index("do_hw_revert() {"):rf.index("cmd_status() {")]
    fns += rf[rf.index("ui_bound() {"):rf.index("cmd_revert() {")]
    fns += rf[rf.index("fail_and_revert() {"):rf.index("cmd_setup() {")]
    fns += rf[rf.index("NATIVE_USED=0\nstage_radio() {"):rf.index("# The compiled loader")]
    # The script's own pulse_gpio0_reset with the gpio files moved into tmp_path: a guard added to it still runs.
    for real, fake in (("/sys/class/gpio/gpio0/value", "./gpio_value"), ("/sys/class/gpio/gpio0/direction", "./gpio_dir"),
                       ("/sys/class/gpio/export", "./gpio_export")):
        fns = fns.replace(real, fake)
    script = r"""
set -u
log_msg() { echo "$1" >> log.txt; }
popup_set() { :; }; popup_clear() { :; }; popup_dwell() { :; }; stop_uart_reader() { :; }
setprop() { :; }; usleep() { :; }; wait_svc_stopped() { :; }
find_usb_devnode() { echo /dev/bus/usb/001/002; }
enter_lk() { :; }
native_loader_wanted() { return 0; }
lk_stage_native() { return 1; }
native_lk_mark_failed() { :; }
lk_stage_shell() { exit 8; }
grep() { if [ "$*" = "-c 0x1c00 /proc/net/unix" ]; then echo 1; else command grep "$@"; fi; }
""" + fns + r"""
: > gpio_value
stage_radio
echo "gpio0 value file after setup: '$(cat gpio_value)'"
[ ! -s gpio_value ]
"""
    r = subprocess.run([_posix_shell(), "-s"], input=script.encode(), cwd=tmp_path, capture_output=True, timeout=20)
    log = (tmp_path / "log.txt").read_text() if (tmp_path / "log.txt").exists() else ""
    assert r.returncode == 0, f"gpio0 pulsed while dji_glasses was bound\n{r.stdout.decode()}{r.stderr.decode()}{log}"


def test_after_exit_stop_does_not_end_a_newer_session(tmp_path: Path) -> None:
    # A PC stop S1 holds start.lock with its stop mark and kills renderer A; A's wrapper runs `stop --after-exit`
    # (S2), which checks the lock once, then waits for it. S1 releases, start B takes the lock and launches; S2 then
    # gets the lock and its do_stop ends B.
    launcher = (ROOT / "n3_analog_launcher.sh").read_text(encoding="utf-8")
    fns = launcher[launcher.index("lockdir_stale() {"):launcher.index("wait_rf_switch_lock() {")]
    fns += launcher[launcher.index('START_LOCK="$RUN_DIR/start.lock"'):launcher.index("# The daemon creates sdr_daemon.ready")]
    stop_case = launcher[launcher.index("    stop)\n"):launcher.index("    recover)\n")]
    script = r"""
set -u
RUN_DIR=.
MENU_SESSION=./menu_session
mark_is_ours() { return 1; }
do_stop() { echo "do_stop ran; new_session=$(cat new_session 2>/dev/null)" >> events.txt; }
""" + fns + r"""
run_stop() { case "$cmd" in
""" + stop_case + r"""
esac; }
echo A > session.gen   # renderer A's session (the proposal: each start writes its own token)
sleep 30 & HOLDER=$!
mkdir start.lock; echo $HOLDER > start.lock/pid; : > start.lock/stop
( cmd=stop; run_stop --after-exit A ) > s2.out 2>&1 &
S2=$!
sleep 1
rm -f start.lock/stop
echo 1 > new_session; echo B > session.gen
sleep 1
rm -rf start.lock
wait $S2
kill $HOLDER 2>/dev/null
cat s2.out; cat events.txt 2>/dev/null
! grep -q "new_session=1" events.txt 2>/dev/null
"""
    r = subprocess.run([_posix_shell(), "-s"], input=script.encode(), cwd=tmp_path, capture_output=True, timeout=90)
    assert r.returncode == 0, f"stop --after-exit stopped the newer session\n{r.stdout.decode()}{r.stderr.decode()}"


def _daemon_quad_requests() -> tuple[str, str]:
    """The daemon's ant_in_use (verbatim) and its stream-request flags, plus the hook's QUAD refusal (verbatim)."""
    daemon = (ROOT / "s2_sdr_daemon_n3.c").read_text(encoding="utf-8")
    hook = (ROOT / "s2_ap_hook.c").read_text(encoding="utf-8")
    ant = daemon[daemon.index("static u32 ant_in_use(u32 ant)"):daemon.index("/* QUAD at 10 MHz asks for L1C's 4 RX chains.")]
    flags = daemon[daemon.index("            if (cur_vmode == 1) {\n"):daemon.index("#ifdef N3_FAST_GAIN_BENCH\n            if (!is_probe")]
    # rate_bad: the cold-start ring rate check (a radio state, not the request; the daemon retunes on it)
    refuse = "if (rate_bad || (quad_mrc && (bw5 || !use_cp || decim2_bw || !(hook_caps() & ODJI_CAP_QUAD))) ||"
    assert refuse in hook and "const int decim2_bw     = (flags & 2u) ? 1 : 0;" in hook
    return ant, flags


def test_quad_request_is_never_refused_at_10_mhz(tmp_path: Path) -> None:
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    ant, flags = _daemon_quad_requests()
    src = r"""
#include <stdio.h>
typedef unsigned int u32;
#define ODJI_CAP_QUAD (1u << 5)
#define ODJI_CAP_IQ_MRC (1u << 6)   /* not read by ant_in_use: 20 MHz is always AUTO */
#define ANT_DUAL 5u
#define ANT_QUAD 6u
static int g_dual_fallback, g_video_mode, g_quad_pa_fallback;
static u32 g_rf_bw = 4u, g_hook_caps = ODJI_CAP_QUAD, g_cp_ready;
static int g_locked_ntsc = 1;
#define FM_FIELD_NTSC_B 1u
#define FM_FIELD_PAL_B 1u
""" + ant + r"""
int main(void)
{
    int refused_n = 0;
    for (u32 cp_on = 0; cp_on <= 1; cp_on++)
        for (int cur_vmode = 0; cur_vmode <= 1; cur_vmode++) {
            g_cp_ready = cp_on; g_video_mode = cur_vmode;
            const u32 sel_ant = ant_in_use(ANT_QUAD);
            u32 probe_bytes = 0, epoch_bytes = 0, fm_flags = 4u | 8u;
""" + flags + r"""
            (void)probe_bytes; (void)epoch_bytes;
            /* hook, 10 MHz: quad_mrc && (bw5 || !use_cp || decim2_bw || !QUAD cap) -> 0xe0000006 */
            const int use_cp = (fm_flags & 64u) && cp_on, decim2_bw = (fm_flags & 2u) != 0;
            const int refused = sel_ant == ANT_QUAD && (!use_cp || decim2_bw);
            printf("cp=%u vmode=%d ant=%u flags=0x%02x %s\n", cp_on, cur_vmode, sel_ant, fm_flags,
                   refused ? "REFUSED 0xe0000006" : "streams");
            refused_n += refused;
        }
    return refused_n != 0;
}
"""
    (tmp_path / "quad.c").write_text(src, encoding="utf-8")
    exe = tmp_path / "quad.exe"
    subprocess.run([compiler, "-O1", "-Wall", str(tmp_path / "quad.c"), "-o", str(exe)], check=True, timeout=60)
    r = subprocess.run([str(exe)], capture_output=True, timeout=20)
    assert r.returncode == 0, r.stdout.decode()
