# SPDX-License-Identifier: GPL-3.0-or-later
"""Wave 2 regressions (2026-12-14 audit): site=5 triggers and slot-hold order (P0-4, P0-5),
N3 ring overrun snap (P0-6), recovery ladder (P0-7), launcher locks and the dji_glasses
settle (P0-8), stale-frame handling (P0-9), guard symbol resolution and lease liveness
(P0-11), HYBRID default (P1-2), the small P0-12 fixes and the 0.8 s set-mode race.

The C changes run on the M7 / goggles only; these tests pin the source contracts and
exercise the shell logic in a real POSIX shell. Ring snap and guard arithmetic run as
host C in tests/test_analog_native.py (test_ring_snap.c, test_n3_media.c)."""

from __future__ import annotations

import os
import re
import shutil
import subprocess
from pathlib import Path

import pytest

from openn3display.bundle import BOOT_HOOK_TEXT

REPO = Path(__file__).resolve().parents[1]
ROOT = REPO / "device" / "analog-sdr"


def _read(name: str) -> str:
    return (ROOT / name).read_text(encoding="utf-8")


def _posix_shell() -> str:
    shell = shutil.which("sh")
    if os.name == "nt":
        git_sh = Path(os.environ.get("ProgramFiles", "C:/Program Files")) / "Git/bin/sh.exe"
        if git_sh.exists():
            shell = str(git_sh)
    if not shell:
        pytest.skip("No POSIX shell available")
    return shell


def _run_sh(script: str, cwd: Path) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run([_posix_shell(), "-s"], input=script.encode(), cwd=cwd,
                          capture_output=True, timeout=30)


def _func(src: str, name: str) -> str:
    start = src.index(f"{name}() {{")
    return src[start:src.index("\n}\n", start) + 3]


def _c_func(src: str, signature: str) -> str:
    start = src.index(signature)
    return src[start:src.index("\n}\n", start) + 3]


# ---------------------------------------------------------------- P0-4 / P0-5 / gap 8

def test_bw_toggle_removed_and_tune_reports_confirmed_switch_only() -> None:
    daemon = _read("s2_sdr_daemon_n3.c")
    # The bw 5->4 toggle on a live radio was a site=5 trigger: gone from every path.
    assert "set_bw4_clean" not in daemon
    tune = _c_func(daemon, "static int n3_tune_and_clock(int fd, u32 nf)")
    # The hold is re-applied only straight after a confirmed switch; otherwise it stays
    # released and the caller is told (-1 USB failure, -2 no confirmed switch).
    assert tune.index("n3_set_slot_hold(fd, 1)") < tune.index("return 0;")
    assert "return trc != 0 ? -1 : -2;" in tune and "slot hold left released" in tune
    # Callers keep the USB fd unless the radio really failed.
    # (the first tune, fine tuning, and the retune into or out of QUAD)
    assert daemon.count("if (trc == -2) trc = 0;") == 3


def test_bw5_bench_flag_stays_unguarded_and_the_menu_choice_is_for_the_next_start() -> None:
    daemon = _read("s2_sdr_daemon_n3.c")
    allowed = _c_func(daemon, "static int bw5_allowed(int request)")
    assert "request == 2 ||" in allowed and "PATH_GUARD_ACK" in allowed   # menu: any session; bench flag: unguarded
    request = _c_func(daemon, "static int bw5_request(void)")
    assert request.index("g_bw_next") < request.index("PATH_BW5_EXPERIMENTAL") < request.index("menu_conf_rf_bw()")
    pick = _c_func(daemon, "static void pick_startup_bw(void)")
    assert "bw5_allowed(request)" in pick and "g_hook_caps & ODJI_CAP_BW5" in pick and "g_bw5_refused" in pick
    # The daemon reads the menu's choice from the renderer's conf, with the same path and version.
    disp = _read("n3_analog_disp.c")
    assert '#define PATH_MENU_CONF        "/data/dji/analog/analog.conf"' in daemon
    assert '#define ANALOG_CONF_PATH  "/data/dji/analog/analog.conf"' in disp
    assert int(re.search(r"^#define MENU_CONF_VERSION     (\d+)", daemon, re.M)[1]) <= \
        int(re.search(r"^#define ANALOG_CONF_VERSION (\d+)", disp, re.M)[1])
    # The renderer saves the choice and sends set-bw only from the menu row, never at its start.
    load = _c_func(disp, "static void load_and_apply_analog_conf(")
    assert "rf_bw=%d" in _c_func(disp, "static void save_analog_conf(")
    assert "set-bw" not in load.replace("Never set-bw here", "")
    setting = _c_func(disp, "static void apply_setting(")
    case = setting[setting.index("case SET_RF_BW:"):]
    case = case[:case.index("break;")]
    assert 'snprintf(cmd, sizeof cmd, "set-bw %d\\n", ic->rf_bw);' in case and "ic->rf_bw = ic->rf_bw == 5 ? 4 : 5;" in case
    assert disp.count("set-bw %d") == 1 and disp.count('"set-bw') == 1
    assert 'ODJI_DIR "/bw5_experimental"' in daemon and 'ODJI_DIR "/bw5_active"' in daemon
    assert '"/data/local/tmp/odji/bw5_active"' in disp and "20 MHz (test)" not in disp
    # The bench flag's guard rule is unchanged: the guard attaches after the stream is up, so the launcher must
    # rule it out up front. A menu choice creates no flag file, so it keeps the guarded UI.
    launcher = _read("n3_analog_launcher.sh")
    eligible = launcher[launcher.index("guard_eligible() {"):]
    assert "bw5_experimental" in eligible[:eligible.index("\n}")]
    assert "rf_bw" not in launcher and "analog.conf" not in eligible[:eligible.index("\n}")]


BW_PICK = r"""
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
typedef int64_t s64; typedef int32_t s32; typedef uint32_t u32;
#define ODJI_CAP_BW5 (1u << 0)
#define PATH_BW5_EXPERIMENTAL "bw5_experimental"
#define PATH_BW5_ACTIVE "bw5_active"
#define PATH_GUARD_ACK "analog-ack"
#define PATH_MENU_CONF "analog.conf"
@VERSION@
static u32 g_rf_bw = 4u;
static s64 sys_open(const char *p, int flags, int mode) { return open(p, flags, mode); }
static s64 sys_read(int fd, void *b, size_t n) { return read(fd, b, (unsigned)n); }
static int sys_close(int fd) { return close(fd); }
static int sys_unlink(const char *p) { return unlink(p); }
static u32 parse_hex(const char *s) { (void)s; return 0u; }
static char said[256];
static void out_str(const char *s) { snprintf(said, sizeof said, "%s", s); }
@STARTS@
@FUNCS@
static void put(const char *path, const char *text)
{
    remove(path);
    if (!text) return;
    FILE *f = fopen(path, "w");
    fputs(text, f);
    fclose(f);
}
static void run(const char *name)
{
    said[0] = 0;
    pick_startup_bw();
    printf("%s=%u%s ", name, g_rf_bw, access(PATH_BW5_ACTIVE, F_OK) == 0 ? "a" : "");
}
int main(void)
{
    g_hook_caps = ODJI_CAP_BW5;
    put(PATH_MENU_CONF, NULL); put(PATH_BW5_EXPERIMENTAL, NULL); put(PATH_GUARD_ACK, NULL);
    run("none");
    put(PATH_MENU_CONF, "conf_v=2\nband=A\nrf_bw=5\n");
    run("menu");
    put(PATH_GUARD_ACK, "lease");                      /* guarded session: the menu's choice still runs */
    run("menu+guard");
    put(PATH_MENU_CONF, "band=A\nrf_bw=5\n");          /* an old conf: the bandwidth of the moment, no choice */
    run("old");
    put(PATH_MENU_CONF, "conf_v=1\nrf_bw=5\n");
    run("v1");
    put(PATH_MENU_CONF, "conf_v=2\nrf_bw=4\n");
    put(PATH_GUARD_ACK, NULL); put(PATH_BW5_EXPERIMENTAL, "");
    run("bench");                                      /* the bench flag wins over a saved 10 MHz, unguarded */
    put(PATH_GUARD_ACK, "lease");
    run("bench+guard");                                /* ... and stays refused in a guarded session */
    g_bw_next = 5u;
    run("cmd5+guard");                                 /* set-bw 5 from the menu row: for this next start */
    g_bw_next = 4u; put(PATH_MENU_CONF, "conf_v=2\nrf_bw=5\n");
    run("cmd4");                                       /* set-bw 4 wins over the conf and the flag */
    g_bw_next = 0u; put(PATH_BW5_EXPERIMENTAL, NULL);
    g_hook_caps = 0u;
    run("nocap");
    printf("[%s] ", said);
    g_hook_caps = ODJI_CAP_BW5; g_bw5_refused = 1;
    run("refused");
    printf("[%s]", said);
    put(PATH_MENU_CONF, NULL); put(PATH_GUARD_ACK, NULL); put(PATH_BW5_ACTIVE, NULL);
    return 0;
}
"""


def test_bw5_startup_pick_follows_the_menu_command_flag_and_hook(tmp_path: Path) -> None:
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    daemon = _read("s2_sdr_daemon_n3.c")
    funcs = "\n".join(_c_func(daemon, sig) for sig in (
        "static s32 parse_dec(const char *s)", "static int path_exists(const char *p)",
        "static u32 menu_conf_rf_bw(void)"))
    globals_ = "\n".join(re.search(rf"^static (?:int|u32) {g};.*$", daemon, re.M)[0]
                          for g in ("g_hook_caps", "g_bw5_refused", "g_bw_next"))
    funcs += "\n" + globals_ + "\n" + "\n".join(_c_func(daemon, sig) for sig in (
        "static int bw5_request(void)", "static int bw5_allowed(int request)", "static void pick_startup_bw(void)"))
    starts = re.search(r"^static int starts_with\(.*$", daemon, re.M)[0]
    version = re.search(r"^#define MENU_CONF_VERSION .*$", daemon, re.M)[0]
    src = tmp_path / "bw.c"
    src.write_text(BW_PICK.replace("@VERSION@", version).replace("@STARTS@", starts).replace("@FUNCS@", funcs),
                   encoding="utf-8")
    exe = tmp_path / "bw.exe"
    subprocess.run([compiler, "-std=gnu11", "-Wall", "-Werror", "-Wno-unused-function", str(src), "-o", str(exe)],
                   check=True, timeout=90)
    out = subprocess.run([str(exe)], cwd=tmp_path, capture_output=True, text=True, check=True, timeout=30).stdout
    assert out == ("none=4 menu=5a menu+guard=5a old=4 v1=4 bench=5a bench+guard=4 cmd5+guard=5a cmd4=4 "
                   "nocap=4 [[sdr] RF bandwidth: 10 MHz (these radio hooks have no 20 MHz support)\n] "
                   "refused=4 [[sdr] RF bandwidth: 10 MHz (the hook could not decode the 20 MHz rate)\n]")


def test_hook_rehold_only_after_confirmed_switch_and_settle() -> None:
    hook = _read("s2_ap_hook.c")
    assert "if (n3_hold_orig == 0x7320e040u && cur == nf && ms > 0u) {" in hook
    arm = _c_func(hook, "static __attribute__((noinline)) uint32_t rxdfe_arm_dma_nowait(")
    stop = arm.index("rxdfe_stop_dma(base);")
    assert arm.index("VTASK_DELAY(2);", stop) < arm.index("REG32(base + 0x38u) = 0u;")


# ---------------------------------------------------------------- P0-6 / P0-12

def test_hook_overrun_snap_uses_ring_helper() -> None:
    hook = _read("s2_ap_hook.c")
    assert '#include "s2_ring_snap.h"' in hook
    assert "rd_off += 737280u" not in hook.split("run_iq_field_fm(void *dev")[-1]
    # a snap keeps 4096 samples unread; only the opt-in 20 MHz forced yield (s2_bw5_v2.h) keeps BW5V2_YIELD_LOW
    assert "uint32_t snap_lim = snap_at, snap_keep = 4096u << samp_shift;" in hook
    assert "ring_snap_skip(avail, snap_keep)" in hook
    assert "ring_snap_threshold(ring_len, samp_shift)" in hook


def test_hook_scan_and_bw_clamp() -> None:
    hook = _read("s2_ap_hook.c")
    assert "bw_code >= 1u && bw_code <= 6u" not in hook
    assert hook.count("if (bw_code == 4u || bw_code == 5u) (void)set_bw_code(bw_code);") >= 3
    scan = hook[hook.index("case CMD_SCAN_CH: {"):]
    scan = scan[:scan.index("            break;\n        }")]
    assert "if (got == 0u)" in scan and "scan_status = 0xe0000005u" in scan
    assert "send_rsp(opened, CMD_SCAN_CH, scan_status, res, sizeof(res));" in scan
    assert "return started ? len : 0u;" in hook


def test_cvbs_phase_correction_saturates() -> None:
    line = (ROOT / "sdr" / "cvbs" / "cvbs_line.c").read_text(encoding="utf-8")
    assert "vqadd_s8(vld1_s8(sc->fm+i), vqmovn_s16(diff))" in line
    assert "vadd_s8(vld1_s8(sc->fm+i)" not in line
    tail = line[line.index("int d = (int)(delta"):]
    assert "v < -128 ? -128" in tail[:300]


def test_mute_lock_checks_and_reads_back_both_words() -> None:
    rf = _read("s2_rf_switch.sh")
    block = rf[rf.index('pre_l1c2="$(lk_send_cmd "dw 0x73029d94 1"'):]
    block = block[:block.index("# Install 48B DTCM-gated")]
    assert 'pre_hold="$(lk_send_cmd "dw 0x73029db0 1"' in block
    assert block.index("grep -qi \"7320d040\"") < block.index('mw 0x73029d94 0x22022217')
    assert block.index('mw 0x73029db0 0x7320e040') < block.index('post_hold="$(lk_send_cmd "dw 0x73029db0 1"')
    # A failed read-back puts both words back to stock.
    assert 'mw 0x73029db0 0x7320d040' in block and 'mw 0x73029d94 0x09122217' in block


def test_mute_lock_block_in_a_real_shell(tmp_path: Path) -> None:
    rf = _read("s2_rf_switch.sh")
    block = rf[rf.index('            pre_l1c2="$(lk_send_cmd "dw 0x73029d94 1"'):]
    block = block[:block.index("            # Install 48B DTCM-gated")]
    harness = r"""
set -u
d94=09122217; db0=7320d040; FAIL_WRITE=${FAIL_WRITE:-0}
log_msg() { echo "LOG $1"; }
lk_send_cmd() {
    case "$1" in
        "dw 0x73029d94 1") echo "73029d94: $d94 ]" ;;
        "dw 0x73029db0 1") echo "73029db0: $db0 ]" ;;
        "mw 0x73029d94 "*) d94="${1##* 0x}" ;;
        "mw 0x73029db0 "*) [ "$FAIL_WRITE" = 1 ] || db0="${1##* 0x}" ;;
    esac
}
""" + block + r"""
echo "FINAL $d94 $db0"
"""
    ok = _run_sh(harness, tmp_path).stdout.decode()
    assert "FINAL 22022217 7320e040" in ok and "read back" in ok
    bad = _run_sh("FAIL_WRITE=1\n" + harness, tmp_path).stdout.decode()
    assert "FINAL 09122217 7320d040" in bad and "restored to stock" in bad
    odd = _run_sh(harness.replace("db0=7320d040", "db0=12345678"), tmp_path).stdout.decode()
    assert "FINAL 09122217 12345678" in odd and "leaving them unpatched" in odd


# ---------------------------------------------------------------- P0-7

def test_recovery_ladder_reads_queue_and_forces_gain() -> None:
    daemon = _read("s2_sdr_daemon_n3.c")
    frozen = _c_func(daemon, "static int l1c_c001_queue_frozen(int fd)")
    # DTCM counters only (never the 0x710xxxxx ITCM).
    assert "0x712070a0u" in frozen and "0x710" not in frozen.replace("0x712070a0u", "")
    assert "backlog > 100u" in frozen
    ladder = daemon[daemon.index("int site5 = (g_stream_err_site"):]
    ladder = ladder[:ladder.index("DMA arm timeout (site=5 0xe0000005), L1C queue healthy")]
    assert "l1c_c001_queue_frozen(fd)" in ladder and "dead_streak = 1u;" in ladder
    # DUAL is latched off only when the radio dropped off USB (site 13).
    assert "cur_ant >= 5u && !g_dual_fallback && g_stream_err_site == 13u" in daemon
    # Every gain re-apply after a tune or reset bypasses the same-value skip.
    assert "apply_rf_gain_idx(fd, g_rf_gain_idx)" not in daemon
    assert "if (idx == g_rf_gain_idx && !force) return;" in daemon
    assert daemon.count("reapply_rf_gain(fd);") >= 2


def test_daemon_defaults_to_hybrid_and_signals_ready() -> None:
    daemon = _read("s2_sdr_daemon_n3.c")
    assert "static int g_cvbs_preset = CVBS_PRESET_HYBRID;" in daemon
    snap = daemon.index("sdr_cmd_tail((int)cfd, &cmd_cur);")
    ready = daemon.index('ODJI_DIR "/sdr_daemon.ready"')
    probe = daemon.index("if (mode_scan_once) {", snap)
    assert snap < ready < probe


# ---------------------------------------------------------------- P0-8 and the set-mode race

def test_launcher_has_no_fixed_sleep_before_set_mode() -> None:
    launcher = _read("n3_analog_launcher.sh")
    # The fixed 0.8 s wait survives only for a daemon build without the marker.
    assert launcher.count("sleep 0.8") == 1
    func = _func(launcher, "start_daemon_and_tune")
    branch = func.index("if daemon_has_ready_marker; then")
    assert branch < func.index("    else\n", branch) < func.index("sleep 0.8")
    assert launcher.count("start_daemon_and_tune bg") == 1 and launcher.count("start_daemon_and_tune fg") == 1
    func = _func(launcher, "start_daemon_and_tune")
    assert func.index("sdr_daemon.ready") < func.index("set-mode analog")


def test_start_daemon_waits_for_ready(tmp_path: Path) -> None:
    func = _func(_read("n3_analog_launcher.sh"), "start_daemon_and_tune")
    script = r"""
set -u
RUN_DIR=.
daemon_running() { return 0; }
daemon_has_ready_marker() { return 0; }
fake_daemon() {
    sleep 0.4
    [ -e ./analog.cmd ] && echo early > ./early
    : > ./sdr_daemon.ready
    sleep 0.2
}
DAEMON_BIN=fake_daemon
""" + func + r"""
start_daemon_and_tune fg R 5 5806
wait
[ ! -e ./early ] || exit 3
grep -q "set-mode analog band R ch 5 freq 5806" ./analog.cmd || exit 4
[ -s ./sdr_daemon.pid ] || exit 5
"""
    res = _run_sh(script, tmp_path)
    assert res.returncode == 0, res.stderr.decode()


def test_start_daemon_without_marker_support_does_not_wait_10s(tmp_path: Path) -> None:
    """Flight, 2026-12-14: a menu session ran a /vendor daemon older than the launcher,
    which never writes sdr_daemon.ready, and the launcher waited the full 10 s."""
    launcher = _read("n3_analog_launcher.sh")
    func = _func(launcher, "start_daemon_and_tune")
    probe = launcher[launcher.index("daemon_has_ready_marker() {"):]
    probe = probe[:probe.index("\n")]
    assert 'grep -q "sdr_daemon.ready"' in probe
    script = r"""
set -u
RUN_DIR=.
daemon_running() { return 0; }
""" + probe + r"""
printf 'old daemon build\n' > ./old_daemon.bin
fake_daemon() { sleep 1; }
DAEMON_BIN=./old_daemon.bin
daemon_has_ready_marker || echo legacy > ./legacy
DAEMON_BIN=fake_daemon
daemon_has_ready_marker() { return 1; }
""" + func + r"""
t0=$(date +%s)
start_daemon_and_tune fg R 5 5806 2> ./err
t1=$(date +%s)
wait
[ -e ./legacy ] || exit 2
[ $((t1 - t0)) -le 3 ] || exit 3
grep -q "predates sdr_daemon.ready" ./err || exit 4
grep -q "set-mode analog band R ch 5 freq 5806" ./analog.cmd || exit 5
"""
    res = _run_sh(script, tmp_path)
    assert res.returncode == 0, res.stderr.decode()
    # A current build carries the marker path, so it takes the waiting branch.
    daemon = (ROOT / "s2_sdr_daemon_n3.c").read_text(encoding="utf-8")
    assert 'ODJI_DIR "/sdr_daemon.ready"' in daemon


def test_ready_marker_probe_survives_toybox_grep(tmp_path: Path) -> None:
    """Bench, 2026-12-14: toybox grep on the goggles stops at the first NUL, so it never
    found the marker in the shipped ELF and every start took the old-daemon path."""
    launcher = _read("n3_analog_launcher.sh")
    probe = launcher[launcher.index("daemon_has_ready_marker() {"):]
    probe = probe[:probe.index("\n")]
    shutil.copyfile(REPO / "device/prebuilt/analog/s2_sdr_daemon", tmp_path / "daemon.bin")
    script = r"""
set -u
# Like toybox: a file argument containing NULs never matches; a text stream does.
grep() {
    for last in "$@"; do :; done
    if [ "$#" -ge 3 ] && [ -f "$last" ]; then
        [ "$(tr -d '\0' < "$last" | wc -c)" = "$(wc -c < "$last")" ] || return 1
    fi
    command grep "$@"
}
DAEMON_BIN=./daemon.bin
grep -q "sdr_daemon.ready" "$DAEMON_BIN" && exit 2
""" + probe + r"""
daemon_has_ready_marker || exit 3
printf 'ELF\0old daemon\0' > ./old.bin
DAEMON_BIN=./old.bin
daemon_has_ready_marker && exit 4
DAEMON_BIN=./missing.bin
daemon_has_ready_marker && exit 5
exit 0
"""
    res = _run_sh(script, tmp_path)
    assert res.returncode == 0, (res.returncode, res.stderr.decode())


def test_rows_under_the_menu_or_hud_are_scaled_once() -> None:
    """Bench, 2026-12-14: rows pre-staged under the open quick menu were re-scaled with it
    on one thread (scale_us 1.4 -> 12.1 ms, work_us 16.0 ms of a 16.7 ms frame)."""
    disp = _read("n3_analog_disp.c")
    call = disp[disp.index("prestage_us += try_prestage_yuv("):]
    assert "ui_rows," in call[:call.index(";")]
    live = disp[disp.index("if (sfmt & SHM3_FMT_YUV) {\n            if (sw"):]
    live = live[:live.index("} else if")]
    # The limit comes from what is on screen now, before the receiver's strip at row 0 is added.
    assert (live.index("ui_rows = overlay_first_row(ui.area, ui.areas,") < live.index("SHM3_OVL_H, 0, SHM3_OVL_W"))
    # A panel that just opened over many prepared rows: start again on all threads.
    drop = live.index("staged.done_y - ui_rows > RESTAGE_MAX")
    assert live.index("ui_rows = overlay_first_row(") < drop < live.index("int y_from = staged_ok")
    stage = disp[disp.index("static uint64_t try_prestage_yuv("):]
    assert stage.index("if (upto > max_rows) upto = max_rows;") < stage.index("cubic_render_rows(")


def test_render_helpers_stay_out_of_the_rt_budget() -> None:
    """kmsg, 2026-12-14: the FIFO 20 render helper on CPU 2 (610 ms/s) plus the daemon's
    FIFO 30 demod (331 ms/s) tripped RT throttling on that core."""
    disp = _read("n3_analog_disp.c")
    helper = disp[disp.index("static void *render_lower(void *arg)"):]
    helper = helper[:helper.index("pthread_mutex_lock(&j->lock);")]
    assert "SCHED_FIFO" not in helper.replace("Not SCHED_FIFO", "")
    assert "sched_setscheduler(0, SCHED_OTHER, &sp)" in helper
    assert "setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), RENDER_HELPER_NICE)" in helper
    assert "#define RENDER_HELPER_NICE (-10)" in disp
    # The daemon's FIFO threads keep their cores; the display thread keeps core 3.
    daemon = (ROOT / "s2_sdr_daemon_n3.c").read_text(encoding="utf-8")
    assert daemon.count("set_rt_fifo(30);") == 2 and "set_rt_fifo(45);" in daemon
    assert "CPU_SET(3, &cpuset);" in disp


def test_overlay_compose_is_cached_and_prepared_before_dispatch() -> None:
    """Flight B, 2026-12-14: HYBRID quick menu took scale_us from 2.5 ms to 19-23 ms because
    every UV pair converted ARGB per frame. The cached path lives in n3_overlay_yuv.h and is
    checked byte-for-byte against the old per-pixel code by test_n3_overlay_yuv.c."""
    disp = _read("n3_analog_disp.c")
    assert '#include "n3_overlay_yuv.h"' in disp
    assert "static void compose_yuv_row(" not in disp
    finish = disp[disp.index("static void render_yuv_finish("):]
    assert finish.index("overlay_yuv_prepare(&overlay->strip)") < finish.index("pthread_cond_signal") < finish.index("cubic_render_rows")
    header = _read("n3_overlay_yuv.h")
    assert header.startswith("/* SPDX-License-Identifier: GPL-3.0-or-later */")
    assert "47 * red + 157 * green + 16 * blue" in header
    ref = _read("test_n3_overlay_yuv.c")
    assert "static void ref_compose_yuv_row(" in ref and "assert(overlay_cache.converted == 0);" in ref


@pytest.mark.parametrize("case,expect_stale", [
    ("live", False), ("dead", True), ("other_boot", True), ("fresh_no_pid", False), ("old_no_pid", True),
])
def test_lockdir_stale_rules(tmp_path: Path, case: str, expect_stale: bool) -> None:
    launcher = _read("n3_analog_launcher.sh")
    func = _func(launcher, "lockdir_stale").replace("/proc/sys/kernel/random/boot_id", "./boot_id")
    setup = {
        "live": 'echo bootA > L/boot_id; echo $$ > L/pid',
        "dead": 'echo bootA > L/boot_id; sh -c "exit 0" & dead=$!; wait; echo $dead > L/pid',
        "other_boot": 'echo bootZ > L/boot_id; echo $$ > L/pid',
        "fresh_no_pid": 'echo bootA > L/boot_id',
        "old_no_pid": 'echo bootA > L/boot_id; touch -d "2000-01-01" L',
    }[case]
    script = "set -u\necho bootA > boot_id\nmkdir L\n" + setup + "\n" + func + \
        '\nif lockdir_stale L; then echo STALE; else echo BUSY; fi\n'
    out = _run_sh(script, tmp_path).stdout.decode()
    assert ("STALE" if expect_stale else "BUSY") in out


def test_rf_switch_lock_never_breaks_a_lock_without_pid(tmp_path: Path) -> None:
    rf = _read("s2_rf_switch.sh")
    funcs = "".join(_func(rf, n) for n in ("lock_take", "lock_is_stale", "acquire_lock"))
    funcs = funcs.replace("/proc/sys/kernel/random/boot_id", "./boot_id")
    script = r"""
set -u
LOCK_DIR=./rf-switch.lock
LOCK_HELD=0
log_msg() { echo "LOG $1"; }
echo bootA > boot_id
# Owner between mkdir and writing its pid: busy, not stale.
mkdir "$LOCK_DIR"
if acquire_lock; then exit 3; fi
rm -rf "$LOCK_DIR"
# Fresh acquire writes boot_id and pid whole.
acquire_lock || exit 4
[ "$(cat "$LOCK_DIR/pid")" = "$$" ] && [ "$(cat "$LOCK_DIR/boot_id")" = bootA ] || exit 5
[ ! -e "$LOCK_DIR/pid.tmp" ] || exit 6
# A lock from another boot is reclaimed.
echo bootZ > "$LOCK_DIR/boot_id"; echo 1 > "$LOCK_DIR/pid"
LOCK_HELD=0
acquire_lock || exit 7
"""
    res = _run_sh(funcs + script, tmp_path)
    assert res.returncode == 0, (res.stdout.decode(), res.stderr.decode())


def test_start_lock_wraps_session_start() -> None:
    launcher = _read("n3_analog_launcher.sh")
    head = launcher[launcher.index("    start|start-menu|synth|synth-menu|scan)\n"):]
    assert head.index("start_lock_wait start") < head.index("Analog session already active")
    assert "trap 'start_lock_release' EXIT" in head
    # Every long-running start branch drops the lock once the session is launched.
    assert launcher.count("attach_guard_async\n") == launcher.count("attach_guard_async\n            start_lock_release") + \
        launcher.count("attach_guard_async\n        start_lock_release")


def test_guard_attach_needs_a_healthy_stream_not_a_locked_vtx() -> None:
    launcher = _read("n3_analog_launcher.sh")
    attach = launcher[launcher.index("guard_watch_main() {"):]
    attach = attach[:attach.index('} 9< "$RUN_DIR"')]
    healthy = _func(launcher, "stream_healthy")
    # Guarded mode must still attach with the VTX off (snow): USB frames advancing is enough.
    assert "stream_healthy 4 0" in attach
    assert "frames=" in healthy
    for text in (attach, healthy, _func(launcher, "guarded_attach")):
        assert "hsync" not in text


SETTLE_START = 'GLASSES_UP="$RUN_DIR/glasses_bound_at"'


def _settle_block(name: str) -> str:
    src = _read(name)
    block = src[src.index(SETTLE_START):]
    return block[:block.index("\n}\n", block.index("wait_glasses_settled() {")) + 3]


def test_settle_block_is_shared_and_runs_before_every_stop() -> None:
    launcher = _settle_block("n3_analog_launcher.sh")
    supervisor = _settle_block("n3_menu_supervisor.sh")
    assert launcher.replace("echo \"dji_glasses", "log \"dji_glasses") == supervisor
    assert "GLASSES_SETTLE_SEC=15" in launcher
    lw = _func(_read("n3_analog_launcher.sh"), "wait_glasses_stopped")
    assert lw.index("wait_glasses_settled") < lw.index("setprop dji.glasses_service 0")
    sw = _func(_read("n3_menu_supervisor.sh"), "stop_glasses_clean")
    assert sw.index("wait_glasses_settled") < sw.index("setprop dji.glasses_service 0")


SETTLE_FUNCS = ("now_s", "boot_age_s", "first_glasses_start_s", "glasses_start_s", "note_glasses_bound",
                "glasses_bound_age", "wait_glasses_settled")
SETTLE_VARS = ("GLASSES_UP", "GLASSES_SETTLE_SEC", "GLASSES_BRINGUP_SEC")


def test_settle_copies_stay_identical_apart_from_logging() -> None:
    """Issue #29 #7: the launcher (su / dji_services) and the supervisor (start_dji_system) run in
    different SELinux domains and cannot source one shared file, so each carries a copy. The whole
    copy, comments included, may differ only in the one message line (echo vs log), and neither
    script may define a shared name a second time outside it, which would override the copy."""
    head = "# dji_glasses must have been bound for GLASSES_SETTLE_SEC before it is stopped\n"
    blocks = {}
    for name in ("n3_analog_launcher.sh", "n3_menu_supervisor.sh"):
        src = _read(name)
        start = src.index(head)
        end = src.index("\n}\n", src.index("wait_glasses_settled() {", start)) + 3
        blocks[name] = src[start:end]
        rest = src[:start] + src[end:]
        for fn in SETTLE_FUNCS:
            assert re.search(rf"^{fn}\(\) {{$", blocks[name], re.M), (name, fn)
            assert not re.search(rf"^\s*{fn}\(\)", rest, re.M), f"{name}: {fn} defined outside the shared block"
        for var in SETTLE_VARS:
            assert re.search(rf"^{var}=", blocks[name], re.M), (name, var)
            assert not re.search(rf"^\s*{var}=", rest, re.M), f"{name}: {var} set outside the shared block"
    launcher = blocks["n3_analog_launcher.sh"].splitlines()
    supervisor = blocks["n3_menu_supervisor.sh"].splitlines()
    assert len(launcher) == len(supervisor)
    diff = [(a, b) for a, b in zip(launcher, supervisor) if a != b]
    assert len(diff) == 1, diff
    (a, b), = diff
    assert a.lstrip().startswith('echo "dji_glasses bound ') and b.lstrip().startswith('log "dji_glasses bound ')
    assert a.replace('echo "', 'log "', 1) == b


@pytest.mark.parametrize("bound,stamp,expect", [
    (False, "bootA 1000", ""),        # UI not bound: nothing to wait for
    (True, "bootA 995", "10"),        # bound 5 s ago: wait the other 10 s
    (True, "bootA 980", ""),          # bound 20 s ago: settled
    (True, "bootZ 999", "15"),        # stamp from another boot: unknown age, full wait
    (True, "", "15"),                 # no stamp: full wait, never skipped
    (True, "bootA garbage", "15"),    # corrupt stamp: full wait, no arithmetic error
    (True, "bootA 1300", "15"),       # clock went back: full wait
])
def test_wait_glasses_settled(tmp_path: Path, bound: bool, stamp: str, expect: str) -> None:
    block = _settle_block("n3_menu_supervisor.sh")
    # /proc/uptime is denied on N3: the settle must not read it at all.
    assert "/proc/uptime" not in block and "date +%s" in block
    # No ./input tree here: the input-device start time is unknown and the stamp decides.
    for real, fake in (("/proc/net/unix", "./unix"), ("/proc/sys/kernel/random/boot_id", "./boot_id"),
                       ("/sys/class/input", "./input")):
        block = block.replace(real, fake)
    (tmp_path / "unix").write_bytes(b"@/duss/mb/0x1c00\n" if bound else b"other\n")
    (tmp_path / "boot_id").write_bytes(b"bootA\n")
    if stamp:
        (tmp_path / "glasses_bound_at").write_bytes(stamp.encode() + b"\n")
    script = ("set -u\nRUN_DIR=.\nslept=''\nlog() { :; }\nsleep() { slept=\"$1\"; }\n"
              "date() { echo 1000; }\n" + block +
              'wait_glasses_settled\necho "SLEPT=$slept"\nnote_glasses_bound\ncat ./glasses_bound_at\n')
    out = _run_sh(script, tmp_path).stdout.decode()
    assert f"SLEPT={expect}\n" in out
    assert "bootA 1000" in out


def test_supervisor_stamps_a_ui_it_has_not_seen_this_boot() -> None:
    sup = _read("n3_menu_supervisor.sh")
    loop = sup[sup.index("# Main trigger watch loop"):]
    assert loop.index('SUP_BOOT_ID="$(cat /proc/sys/kernel/random/boot_id') < loop.index("while true; do")
    body = loop[loop.index("while true; do"):]
    assert body.index('[ "$sb" != "$SUP_BOOT_ID" ]') < body.index("note_glasses_bound") < body.index('if [ -f "$TRIGGER" ]')


def test_on_boot_clears_locks_and_pid_files() -> None:
    boot = BOOT_HOOK_TEXT
    for path in ("rf-switch.lock", "start.lock", "vendor_txn", "sdr_daemon.pid", "disp.pid",
                 "sdr_daemon.ready"):
        assert f"/data/local/tmp/odji/{path}" in boot, path
    # Keyed by boot ID, so a stale one is ignored; deleting it threw away the UI's real start time.
    for path in ("glasses_bound_at", "hook_live"):
        assert path not in boot, path


# ---------------------------------------------------------------- P0-9 / P0-11 / P1-2

def test_renderer_shows_no_signal_and_remaps_shm() -> None:
    disp = _read("n3_analog_disp.c")
    assert "const uint64_t STALE_FRAME_US = 150000ULL;" in disp
    assert "const uint64_t stale_after = shm->mode == 2u ? SCAN_STEP_US : STALE_FRAME_US;" in disp
    stale = disp[disp.index("if (now - last_frame_us >= stale_after"):]
    stale = stale[:stale.index("continue;")]
    assert "0xff101010u" in stale and "ui_draw(&ui, &view);" in stale and "disp_push" in stale
    remap = disp[disp.index("last_inode_check_us = now;"):]
    remap = remap[:remap.index("continue;")]
    assert "shm_attach(shm_path, &link) > 0" in remap and "shm = link.shm;" in remap
    attach = _read("n3_shm.h")
    assert "st.st_ino == l->st.st_ino" in attach and "munmap(l->shm" in attach
    assert re.search(r"last_commit = cur_commit;\n.*\n\s+last_frame_us = now_us\(\);", disp)


def test_guard_resolves_lazily_and_uses_renderer_lock() -> None:
    guard = _read("n3_guard.h")
    code = re.sub(r"/\*.*?\*/", "", guard, flags=re.S)
    assert "dlsym(RTLD_NEXT" not in code.replace("#define guard_lookup(name) dlsym(RTLD_NEXT, name)", "")
    for name in ("EwBspKeyEventProcess", "EwBspTouchEventProcess", "media_recorder_get_param",
                 "duss_hal_display_plane_blending_set", "duss_hal_display_release_plane",
                 "duss_hal_display_panel_set_power", "duss_hal_display_panel_set_brightness"):
        wrapper = guard[guard.index(f" {name}(void *"):]
        wrapper = wrapper[:wrapper.index("\n}\n")]
        assert "GUARD_NEXT(" in wrapper, name
    assert "LOCK_EX | LOCK_NB" in guard and "lease_want(lock_state" in guard
    dvr = _read("n3_dvr.h")
    hold = _c_func(dvr, "static void lease_lock_hold(void)")
    assert "O_CLOEXEC" in hold and "LOCK_SH | LOCK_NB" in hold and "st_ino" in hold
    assert _c_func(dvr, "static int guard_alive(void)").count("lease_lock_hold();") == 1


def test_hybrid_default_with_one_time_migration_and_full_height_quality_mp4() -> None:
    disp = _read("n3_analog_disp.c")
    assert "ic->preset = 1;" in disp
    assert "#define ANALOG_CONF_VERSION 3" in disp
    load = _c_func(disp, "static void load_and_apply_analog_conf(")
    assert "if (saved_preset == 1 && conf_v >= 2) ic->preset = 1;" in load
    # a saved QUALITY (36 fps, lat_us ~40 ms) is never restored at start: no session inherits it by accident
    assert "ic->preset = saved_preset" not in load and "ic->preset = 0" not in load
    # Decoder preferences reach the daemon even without a conf file.
    assert "while (fp && fgets(" in load and "if (!fp) return;" not in load
    assert "conf_v=%d" in _c_func(disp, "static void save_analog_conf(")
    avc = _read("n3_avc.h")
    wide = avc[avc.index("    if (wide) {"):]
    assert "render_nv12(r->pixels, sl.h, sl.stride" in wide[:400]


def test_hook_build_script_never_touches_prebuilt_by_default() -> None:
    ps = _read("build_hooks.ps1")
    assert "$out = 'build/hooks'" in ps
    assert ps.index("if (-not $Install)") < ps.index("Copy-Item")
    assert "-DENABLE_CP_OFFLOAD" in ps and "__aeabi_" in ps


# ---------------------------------------------------------------- 2026-12-14 flight-log fixes

@pytest.mark.parametrize("gfsk_prop,gfsk_svc,mark_boot,expect_pause", [
    ("1", "running", "bootA", True),     # woken after our pause: pause again
    ("0", "stopped", "bootA", False),    # still paused: nothing to do
    ("1", "running", "bootZ", False),    # marker from another boot: not ours
    ("1", "running", "", False),         # we never paused it: leave it alone
])
def test_services_repause(tmp_path: Path, gfsk_prop: str, gfsk_svc: str, mark_boot: str,
                          expect_pause: bool) -> None:
    launcher = _read("n3_analog_launcher.sh")
    funcs = "".join(_func(launcher, n) for n in ("mark_is_ours", "wait_svc_stopped", "services_repause"))
    funcs = funcs.replace("/proc/sys/kernel/random/boot_id", "./boot_id")
    (tmp_path / "boot_id").write_bytes(b"bootA\n")
    if mark_boot:
        (tmp_path / "gfsk.saved").write_bytes(f"{mark_boot}:123\n".encode())
    script = f"""
set -u
GFSK_MARK=./gfsk.saved; MEDIA_MARK=./media.saved; PERF_MARK=./perf.saved
gprop={gfsk_prop}; gsvc={gfsk_svc}
sleep() {{ :; }}
getprop() {{
    case "$1" in
        dji.gfsk_agent_service) echo "$gprop" ;;
        init.svc.dji_gfsk_agent) echo "$gsvc" ;;
        *) echo stopped ;;
    esac
}}
setprop() {{ echo "SETPROP $1 $2"; [ "$1" = dji.gfsk_agent_service ] && gprop="$2" && gsvc=stopped; return 0; }}
""" + funcs + 'services_repause "test"\n'
    out = _run_sh(script, tmp_path).stdout.decode()
    assert ("SETPROP dji.gfsk_agent_service 0" in out) == expect_pause, out
    assert "dji.media_server" not in out  # no media marker: never touched


def test_services_repaused_after_setup_and_attach() -> None:
    launcher = _read("n3_analog_launcher.sh")
    prepare = _func(launcher, "prepare_live")
    assert prepare.index("ensure_sparrow2_hook") < prepare.index('services_repause "after Sparrow2 setup"')
    attach = _func(launcher, "guarded_attach")
    assert attach.index('echo "Analog: guarded UI attached"') < attach.index("services_repause")
    watch = launcher[launcher.index("guard_watch_main() {"):]
    watch = watch[:watch.index('} 9< "$RUN_DIR"')]
    delayed = watch[watch.index("sleep 5"):]
    # The delayed re-pause holds the recovery lock, so it cannot undo a stop's restore.
    assert delayed.index("flock -x 9") < delayed.index("services_repause") < delayed.index("flock -u 9")


def test_site16_eproto_clears_halt_and_retries() -> None:
    daemon = _read("s2_sdr_daemon_n3.c")
    assert "#define USBDEVFS_CLEAR_HALT       0x80045515UL" in daemon
    fb = daemon[daemon.index("Fallback for non-2048 B USB framing"):]
    fb = fb[:fb.index("bb_stream_push(s_fb_chunk")]
    assert "(n == -71 || n == -32) && halt_clears < 3u" in fb
    assert fb.index("USBDEVFS_CLEAR_HALT") < fb.index("STREAM_FAIL(16u, n)")
    assert "usb_halt_clears=" in daemon


def test_guarded_reset_handoff() -> None:
    daemon = _read("s2_sdr_daemon_n3.c")
    rf = _c_func(daemon, "static int run_rf_switch(const char *action)")
    bound = rf[:rf.index("g_guard_reset_us = 0ULL;\n    const char *script")]
    # Under a bound UI: never reset; ask for the handoff first, end the session only after the wait.
    assert bound.index("touch_file(PATH_GUARD_RESET)") < bound.index('touch_file(ODJI_DIR "/disp_stop")')
    assert "GUARD_RESET_WAIT_US" in bound and "return -1;" in bound
    launcher = _read("n3_analog_launcher.sh")
    watch = _func(launcher, "guard_reset_watch")
    assert (watch.index('[ -e "$RUN_DIR/guard_reset" ]') < watch.index('"$RUN_DIR/guard_handoff"')
            < watch.index("guard_leave") < watch.index("wait_glasses_stopped")
            < watch.index("stream_healthy 4 0") < watch.index("guarded_attach"))
    main = launcher[launcher.index("guard_watch_main() {"):]
    assert "guard_reset_watch" in main[:main.index('} 9< "$RUN_DIR"')]
    stop = _func(launcher, "stop_daemons")
    assert '"$RUN_DIR/guard_reset" "$RUN_DIR/guard_handoff"' in stop
    dvr = _read("n3_dvr.h")
    alive = _c_func(dvr, "static int guard_alive(void)")
    # The renderer survives the expected guard loss and stays up through the reset.
    assert alive.index("GUARD_HANDOFF") < alive.index("UI guard lost")
    assert "/data/local/tmp/odji/guard_reset " in BOOT_HOOK_TEXT
    assert "/data/local/tmp/odji/guard_handoff" in BOOT_HOOK_TEXT


IDLE_SLOTS = (
    ("DuPowerManagementIdleManager_onSuspendTimeOut", "stock_suspend", "suspends"),
    ("MxPowerManagementIdleManager_onSleepAlarmTimeOut", "stock_sleep_alarm", "sleep_alarms"),
    ("MxPowerManagementIdleManager_onSleepTimeOut", "stock_sleep", "sleeps"),
    ("MxPowerManagementIdleManager_onScreenSaverTimeout", "stock_saver", "savers"),
)


def test_idle_timers_skipped_only_while_guarded() -> None:
    """Flight logs, 2026-12-14: untethered, the IdleManager went 1 -> 5 (sleep alarm) and
    5 -> 6 (deep sleep) while guarded Analog was on screen. Every IdleManager timer slot that
    changes state must be skipped while the guard is active and forwarded otherwise."""
    guard = _read("n3_guard.h")
    macro = guard[guard.index("#define IDLE_SLOT(fn, stock, count)"):guard.index("#undef IDLE_SLOT")]
    body = macro.replace("\\\n", "\n")
    assert body.index("if (active)") < body.index("count++;") < body.index("return;") < body.index("GUARD_NEXT(stock, #fn)")
    resolve = guard[guard.index("static int guard_resolve("):]
    resolve = resolve[:resolve.index("\n}\n")]
    for fn, stock, count in IDLE_SLOTS:
        assert f"IDLE_SLOT({fn}, {stock}, {count})" in macro
        assert f'GUARD_NEXT({stock}, "{fn}") != NULL' in resolve
        assert count in guard[guard.index('"Analog released'):guard.index("mlog(msg)")]
    media = _read("test_n3_media.c")
    for fn, _, _ in IDLE_SLOTS:
        assert f'"{fn}"' in media and f"{fn}(q, NULL);" in media


def test_glass_motion_suspend_blocked_only_while_guarded() -> None:
    """Flight logs after Wave 2: GlassMotionDetector -> onUpdateGlassMotionState (0 -> 1)
    -> keep static -> OnSetState(2) -> PM: suspend (black screen), and (0 -> 2) -> keep shaky
    -> OnSetState(5). Both go through the PLT-bound OnSetGlassMotionState setter."""
    guard = _read("n3_guard.h")
    fn = guard[guard.index("void MxPowerManagementIdleManager_OnSetGlassMotionState(void *self, int value) {"):]
    fn = fn[:fn.index("\n}\n")]
    assert fn.index("if (active && value != 0)") < fn.index("motions++;") < fn.index("return;") < fn.index("GUARD_NEXT(stock_motion")
    resolve = guard[guard.index("static int guard_resolve("):]
    resolve = resolve[:resolve.index("\n}\n")]
    assert 'GUARD_NEXT(stock_motion, "MxPowerManagementIdleManager_OnSetGlassMotionState") != NULL' in resolve
    release = guard[guard.index('"Analog released'):guard.index("mlog(msg)")]
    assert "motion=%u" in release and "motions" in release
    assert "motions = 0" in guard
    media = _read("test_n3_media.c")
    assert "MxPowerManagementIdleManager_OnSetGlassMotionState(q, 1);" in media
    assert "MxPowerManagementIdleManager_OnSetGlassMotionState(q, 0); /* reset passes */" in media


def test_attach_watcher_holds_no_caller_descriptors() -> None:
    """The watcher lives for the whole session. As a ( ... ) & subshell it kept mksh's saved
    copies of adb's stdout pipe (fds 12/13), so `start` never returned (bench, 2026-12-14)."""
    launcher = _read("n3_analog_launcher.sh")
    attach = _func(launcher, "attach_guard_async")
    assert 'nohup /system/bin/sh "$ANALOG_HOME/n3_analog_launcher.sh" guard-watch "$cmd"' in attach
    assert "(" not in attach.replace("${GUARD_WANTED:-0}", "").split("\n", 1)[1].split("nohup")[1]
    case = launcher[launcher.index("    guard-watch)\n"):]
    case = case[:case.index("        ;;")]
    assert "GUARD_WANTED=1" in case and "guard_watch_main" in case
