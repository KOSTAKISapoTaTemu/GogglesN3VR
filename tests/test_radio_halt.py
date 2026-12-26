# SPDX-License-Identifier: GPL-3.0-or-later
"""A radio whose L1C stops during the first tune after a setup (GitHub issues 14, 15, 16).

In those reports L1C stopped about 0.5 s after the radio booted: both 0xc001 counters
stood still (produced=1064 consumed=1064), every tune timed out, and the receiver
called the queue "healthy", re-armed in place, and printed "Analog RF auto-recovered!"
after a tune that had failed. These tests run the receiver's own functions
(s2_sdr_daemon_n3.c) against a small radio model with its own millisecond clock."""
from __future__ import annotations

import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"
DAEMON = (ROOT / "s2_sdr_daemon_n3.c").read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")


def _between(src: str, start: str, end: str) -> str:
    assert src.count(start) == 1, (src.count(start), start)
    at = src.index(start)
    return src[at:src.index(end, at + len(start)) + len(end)]


def _func(signature: str) -> str:
    return _between(DAEMON, signature, "\n}\n")


def _run(tmp_path: Path, code: str) -> str:
    gcc = shutil.which("gcc") or shutil.which("cc")
    if not gcc:
        pytest.skip("Host C compiler unavailable")
    src, exe = tmp_path / "t.c", tmp_path / "t.exe"
    src.write_text(code, encoding="utf-8")
    subprocess.run([gcc, "-std=gnu11", "-Wall", "-Wno-unused-function", "-Wno-unused-variable",
                    "-Werror=implicit-function-declaration", f"-I{ROOT / 'sdr'}", src, "-o", exe],
                   check=True, timeout=90)
    return subprocess.run([exe], check=True, timeout=30, capture_output=True, text=True).stdout


# The radio: L1C produces about 2 messages per ms and consumes them right away. It can stop
# for good (halt_at), pause briefly (pause_at), lose its consumer (cons_stuck), or answer
# tunes without ever switching (never_confirm). Every command costs 1 ms of radio time.
RADIO = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef int16_t s16; typedef uint32_t u32; typedef int32_t s32;
typedef unsigned long long u64; typedef long long s64;
#include "n3_path_align.h"
static void quad_path_align(int fd) { (void)fd; }
#define CMD_PING 1u
#define CMD_R32 2u
#define CMD_W32 3u
#define CMD_TUNE_5G 9u
#define CMD_SET_BW 10u
#define ODJI_TUNE_PA_PREARM (1u << 0)
#define ODJI_TUNE_QUAD4R (1u << 1)
static unsigned quad4r;                      /* QUAD at 10 MHz: the daemon asks for 4 chains */
static unsigned quad4r_wanted(void) { return quad4r; }
struct odji_rsp { u32 magic, cmd, status, len; };
static u32 g_rf_bw = 4u;
static u64 t_ms = 1600;
static s64 halt_at = -1, pause_at = -1;
static int usb_dead, never_confirm, cons_stuck, tunes, bw_writes;
static u32 hold = 0x7320e040u, cur_nf = 0x0a00u, slot0 = 0x0a000000u, slot1 = 0x00000a00u;
/* Issue 15 model (off unless slot_phase >= 0): L1C2 changes slots on its own 480 ms schedule
 * (boundaries at slot_phase + k*480), a tune returns 35 ms after the next boundary, a tune to
 * the channel in use returns at once with ms = 0, and L1C stops 18 ms after a DJI phy_arg_1
 * that falls while the hold is released. rel_at/held_at: when the hold was opened and closed. */
static s64 slot_phase = -1, rel_at = -1, held_at = -1;
static u32 oversleep;
static const u64 PHY_ARG1[] = { 2032, 2672, 3312, 3966, 4593, 5233, 5873, 6513, 7153 };
static s64 phy_arg1_between(u64 a, u64 b)
{
    for (unsigned i = 0; i < sizeof PHY_ARG1 / sizeof PHY_ARG1[0]; i++)
        if (PHY_ARG1[i] >= a && PHY_ARG1[i] <= b) return (s64)PHY_ARG1[i];
    return -1;
}
static int stopped(void) { return halt_at >= 0 && (s64)t_ms >= halt_at; }
static u64 l1c_ms(void)
{
    if (stopped()) return (u64)halt_at;
    if (pause_at >= 0 && (s64)t_ms >= pause_at) return (s64)t_ms < pause_at + 50 ? (u64)pause_at : t_ms - 50;
    return t_ms;
}
static u32 produced(void) { return (u32)(2u * l1c_ms()) & 0xffffu; }
static u32 consumed(void) { return cons_stuck ? 3200u : ((u32)(2u * l1c_ms()) - 3u) & 0xffffu; }
static u32 reg(u32 a)
{
    switch (a) {
    case 0x712070a0u: return produced() << 16;
    case 0x712070a4u: return consumed();
    case 0x7125331cu: return 0x00040000u | 0x0a00u;
    case 0x71253324u: return slot0;
    case 0x71253328u: return slot1;
    case 0x71238dacu: return (4u << 0) | (cur_nf << 16);
    case 0x73029db0u: return hold;
    }
    return 0xdeadbeefu;
}
static void sleep_ms(u32 ms) { t_ms += ms + oversleep; oversleep = 0u; }   /* one late wake-up */
static int quiet;
static void log_write(int fd, const char *s, size_t n) { (void)fd; if (!quiet) fwrite(s, 1, n, stdout); }
static void out_str(const char *s) { if (!quiet) fputs(s, stdout); }
static int s2_cmd(int fd, u32 cmd, u32 a0, u32 a1, u32 a2, u32 a3,
                  struct odji_rsp *rsp, void *payload, u32 max_len, u32 tmo)
{
    (void)fd; (void)a2; (void)a3; (void)tmo;
    u32 *w = (u32 *)payload;
    t_ms += 1;
    if (usb_dead) return -1;
    rsp->status = 0u; rsp->len = 0u;
    switch (cmd) {
    case CMD_PING:
        w[0] = (u32)t_ms; rsp->len = 32u; break;
    case CMD_R32:
        for (u32 i = 0u; i < a1 && i * 4u < max_len; i++) w[i] = reg(a0 + 4u * i);
        rsp->len = 4u * a1; break;
    case CMD_W32:
        if (a0 == 0x73029db0u) {
            hold = a1;
            if (a1 == 0x7320d040u && rel_at < 0) rel_at = (s64)t_ms;
            if (a1 == 0x7320e040u) held_at = (s64)t_ms;
        }
        w[0] = a1; rsp->len = 4u; break;
    case CMD_SET_BW:
        bw_writes++; w[0] = a0 << 16; rsp->len = 4u; break;
    case CMD_TUNE_5G:
        tunes++;
        if (slot_phase >= 0 && !stopped()) {
            if (a0 == cur_nf) { w[0] = cur_nf; w[1] = 0u; rsp->len = 8u; break; }
            u64 b = t_ms + 480u - (t_ms - (u64)slot_phase) % 480u;
            s64 p = hold == 0x7320d040u ? phy_arg1_between((u64)rel_at, b + 35u) : -1;
            if (p >= 0) halt_at = p + 18;
            if (p >= 0 && (u64)halt_at <= b) { t_ms += 800; w[0] = cur_nf; w[1] = 0u; }
            else { w[1] = (u32)(b - t_ms); t_ms = b + 35u; cur_nf = a0; w[0] = a0; }
        } else if (stopped() || never_confirm) { t_ms += 800; w[0] = cur_nf; w[1] = 0u; }
        else { t_ms += 40; cur_nf = a0; w[0] = a0; w[1] = 40u; }
        rsp->len = 8u; break;
    }
    return 0;
}
'''


def _first_tune_block() -> str:
    """The phy_arg_1 table, first_tune_wait_ms(), g_first_tune and first_tune_gate()."""
    block = _between(DAEMON, "static const u32 k_phy_arg1_ms[]", "/* Release/re-apply the N3")
    return block[:block.rindex("/* Release/re-apply the N3")]


def _receiver() -> str:
    helpers = _between(DAEMON, "static char *buf_str(char *p, const char *s)", "static u32 parse_hex(const char *s)")
    helpers = helpers[:helpers.rindex("static u32 parse_hex")]
    return (RADIO + helpers
            + _between(DAEMON, "static int g_start_trace;", "\n")
            + _func("static void start_trace(int fd, const char *step)")
            + _func("static void trace_tune(int fd, u32 want, int trc, const u32 *tres)")
            + _func("static int l1c_c001_queue_frozen(int fd)\n{")
            + _first_tune_block()
            + _func("static void n3_set_slot_hold(int fd, int hold)")
            + _func("static int n3_tune_and_clock(int fd, u32 nf)"))


def _queue(tmp_path: Path, setup: str) -> int:
    out = _run(tmp_path, _receiver() + "int main(void)\n{\n" + setup + "\n"
               "    printf(\"rc=%d\\n\", l1c_c001_queue_frozen(3));\n    return 0;\n}\n")
    m = re.search(r"rc=(-?\d+)", out)
    assert m, out
    return int(m[1])


def test_queue_check_names_a_stopped_l1c(tmp_path: Path) -> None:
    assert _queue(tmp_path, "") == 0                                   # running
    assert _queue(tmp_path, "cons_stuck = 1;") == 1                    # consumer frozen (the 0x232 case)
    assert _queue(tmp_path, "halt_at = 1000;") == 2                    # nothing produced either: L1C stopped
    assert _queue(tmp_path, "usb_dead = 1;") == -1                     # could not read
    assert _queue(tmp_path, "pause_at = 1590;") == 0                   # a short pause is not a stop


def _tune(tmp_path: Path, setup: str, trace: int = 1) -> tuple[int, str, dict[str, int]]:
    out = _run(tmp_path, _receiver() + "int main(void)\n{\n" + setup + "\n"
               f"    g_start_trace = {trace};\n"
               "    int rc = n3_tune_and_clock(3, 0x0a3cu);\n"
               "    printf(\"rc=%d tunes=%d hold=%08x bw=%d\\n\", rc, tunes, hold, bw_writes);\n"
               "    return 0;\n}\n")
    last = out.strip().splitlines()[-1]
    m = re.search(r"rc=(-?\d+) tunes=(\d+) hold=(\w+) bw=(\d+)", last)
    assert m, out
    return int(m[1]), out, {"tunes": int(m[2]), "hold": int(m[3], 16), "bw": int(m[4])}


def test_good_tune_holds_and_traces_on_the_radio_clock(tmp_path: Path) -> None:
    rc, out, st = _tune(tmp_path, "")
    assert rc == 0 and st["tunes"] == 2 and st["hold"] == 0x7320E040
    assert "first tune after setup" not in out                         # an ordinary retune: no wait
    steps = re.findall(r"^\[sdr\] start (.+?): radio_ms=(\d+) c001=(\d+)/(\d+) ", out, re.M)
    names = [s[0] for s in steps]
    assert names[0] == "before tune" and "hold released" in names and "bandwidth sent" in names
    assert any(n.startswith("tune 0x0a3d -> 0x0a3d") for n in names)
    assert any(n.startswith("tune 0x0a3c -> 0x0a3c") for n in names)
    assert names[-1] == "held"
    clock = [int(s[1]) for s in steps]
    assert clock == sorted(clock) and clock[0] >= 1600                 # the radio's own milliseconds
    assert all(int(s[2]) > 0 for s in steps)
    line = next(ln for ln in out.splitlines() if ln.startswith("[sdr] start held:"))
    assert "hold=0x7320e040" in line and "cur=0x0a3c0004" in line


def test_trace_is_silent_unless_asked(tmp_path: Path) -> None:
    rc, out, _ = _tune(tmp_path, "", trace=0)
    assert rc == 0 and "[sdr] start" not in out


def test_stopped_l1c_ends_the_tune_early_with_its_own_code(tmp_path: Path) -> None:
    rc, out, st = _tune(tmp_path, "halt_at = 1500;")
    assert rc == -3
    assert st["tunes"] == 2                                            # one hop, not three (4.8 s)
    assert st["hold"] == 0x7320D040                                    # hold left released
    assert "[sdr] tune: L1C has stopped" in out


def test_alive_but_unconfirmed_tune_keeps_its_old_code(tmp_path: Path) -> None:
    rc, out, st = _tune(tmp_path, "never_confirm = 1;")
    assert rc == -2 and st["tunes"] == 6 and st["hold"] == 0x7320D040
    assert "L1C has stopped" not in out


def test_usb_failure_keeps_its_old_code(tmp_path: Path) -> None:
    rc, _, _ = _tune(tmp_path, "usb_dead = 1;")
    assert rc == -1


# ---- the first tune after a setup: when it opens the hold, and for how long (issue 15) ----

# DJI's phy_arg_1 on the radio clock in issue 15's passing SDRUART log (ssfn + 1616 ms), and the
# next one a period later. The model radio above uses the same times.
PHY_ARG1 = [2032, 2672, 3312, 3966, 4593, 5233, 5873]


def _waits(tmp_path: Path, cases: list[tuple[int, int]]) -> list[int]:
    body = "".join(f'    printf("%u\\n", first_tune_wait_ms({r}u, {s}u));\n' for r, s in cases)
    out = _run(tmp_path, _receiver() + "int main(void)\n{\n" + body + "    return 0;\n}\n")
    return [int(x) for x in out.split()]


def test_first_tune_waits_for_the_gap_after_a_phy_arg_1(tmp_path: Path) -> None:
    cases = {
        (1609, 0): 2077 - 1609,            # the hook's boot tick in issue 15: wait for 2032 + 45
        (1990, 0): 2077 - 1990,            # where v0.4.1's retries opened it (stopped at 2.050 s)
        (2072, 0): 0, (2102, 0): 0,        # 40-70 ms after the first phy_arg_1: open now
        (2071, 0): 2077 - 2071,            # 1 ms early: aim for 45 ms after
        (2103, 0): 2717 - 2103,            # just missed: the next one
        (2050, 1): 2717 - 2050,            # setups 2 and 3 let one or two windows pass
        (2050, 2): 3357 - 2050,
        (2080, 1): 2717 - 2080,            # inside a window, but setup 2 takes the next one
        (4000, 0): 4011 - 4000,            # 3966 from the log, not 2032 + 3 * 640
        (5000, 0): 5278 - 5000,            # one period past the table
        (4600, 2): 5278 - 4600,            # two would be past the known schedule: one
        (5320, 0): 0, (100000, 0): 0,      # up longer than the schedule is known: no wait
    }
    assert _waits(tmp_path, list(cases)) == list(cases.values())


def _sweep(tmp_path: Path, setup: str, tries: str, starts: str, phases: str = "ph = 0; ph < 480; ph += 37") -> list[tuple[int, ...]]:
    """Run the tune from many radio times and L1C2 slot phases: (try, phase, start, rc, tunes, rel, held).
    With the start trace on, as in the receiver: its reads take radio time inside the open hold."""
    out = _run(tmp_path, _receiver() + r'''
int main(void)
{
    g_start_trace = 1;
    for (u32 tr = ''' + tries + r'''; tr++)
    for (s64 ''' + phases + r''')
    for (u64 r = ''' + starts + r''') {
        t_ms = r; slot_phase = ph; rel_at = held_at = halt_at = -1; tunes = 0;
        hold = 0x7320e040u; cur_nf = 0x0a00u;
        ''' + setup + r'''
        g_first_tune = tr;
        quiet = 1;
        int rc = n3_tune_and_clock(3, 0x0a3cu);
        quiet = 0;
        printf("R %u %lld %llu %d %d %lld %lld\n", tr, ph, r, rc, tunes, rel_at, held_at);
    }
    return 0;
}''')
    return [tuple(int(x) for x in ln.split()[1:]) for ln in out.splitlines() if ln.startswith("R ")]


def test_v041_two_hops_at_the_retry_time_always_stop_in_the_model(tmp_path: Path) -> None:
    """The model reproduces issue 15: v0.4.1's retries opened the hold at ~1.99 s for two hops, so
    the phy_arg_1 at 2.032 s fell inside at every L1C2 slot phase, and L1C stopped every time."""
    runs = _sweep(tmp_path, "", "0; tr <= 0", "1985; r <= 1995; r += 5")
    assert runs and all(rc == -3 for _, _, _, rc, _, _, _ in runs)


def test_first_tune_keeps_every_phy_arg_1_out_of_the_open_hold(tmp_path: Path) -> None:
    """Under the hypothesis of AR section 35.2 the first tune is safe at every radio time a start can
    reach it (hook boot 1.609 s to past the `sleep 2` experiment), every slot phase and every setup."""
    runs = _sweep(tmp_path, "", "1; tr <= 3", "1609; r <= 4300; r += 7")
    assert len(runs) == 3 * 13 * 385
    for tr, ph, r, rc, tunes, rel, held in runs:
        where = (tr, ph, r, rel, held)
        assert rc == 0 and tunes == 1, where                       # one hop, confirmed
        before = max(p for p in PHY_ARG1 if p <= rel)
        after = min(p for p in PHY_ARG1 if p > rel)
        assert 40 <= rel - before <= 80, where                     # opened just after a phy_arg_1
        assert held - rel <= 530 and after - held >= 15, where     # closed before the next one


def test_the_three_setups_meet_the_slot_schedule_at_different_points(tmp_path: Path) -> None:
    """v0.4.1's retries all stopped at the same frame. Each setup now lets one more window pass,
    which moves L1C2's 480 ms slot schedule by about 160 ms against the open hold."""
    # Up to 4.03 s: from there on the third setup's gap would be past the known schedule (5.3 s).
    runs = _sweep(tmp_path, "", "1; tr <= 3", "1609; r <= 4030; r += 13", "ph = 0; ph < 480; ph += 120")
    opened = {(tr, ph, r): rel for tr, ph, r, _, _, rel, _ in runs}
    assert len(opened) == 3 * 4 * 187
    for _, ph, r in [k for k in opened if k[0] == 1]:
        at = [(opened[(t, ph, r)] - ph) % 480 for t in (1, 2, 3)]
        for i in range(3):
            for j in range(i + 1, 3):
                d = abs(at[i] - at[j])
                assert min(d, 480 - d) >= 100, (ph, r, at)


def test_a_late_wake_up_moves_on_to_the_next_window(tmp_path: Path) -> None:
    runs = _sweep(tmp_path, "oversleep = 100;", "1; tr <= 1", "1700; r <= 1700; r += 1", "ph = 200; ph <= 200; ph++")
    (_, _, _, rc, _, rel, held), = runs
    assert rc == 0 and 2672 + 40 <= rel <= 2672 + 80 and held < 3312


def test_first_tune_still_hops_through_a_neighbour_when_already_on_the_channel(tmp_path: Path) -> None:
    """A tune to the channel in use returns at once with ms = 0, so the neighbour hop stays. The
    two hops do not fit between two phy_arg_1 (in the model some phases stop). A known gap: after a
    setup L1C is expected on DJI's stock slot channels 0x0a00 (5746 MHz, no standard channel) or
    0x0856 (outside the band); the start trace's cur= will show whether that holds."""
    runs = _sweep(tmp_path, "cur_nf = 0x0a3cu;", "1; tr <= 1", "2100; r <= 2100; r += 1", "ph = 0; ph < 480; ph += 60")
    assert len(runs) == 8 and all(tunes == 2 for _, _, _, _, tunes, _, _ in runs)


def test_first_tune_logs_its_wait_on_the_radio_clock(tmp_path: Path) -> None:
    _, out, st = _tune(tmp_path, "t_ms = 1990; g_first_tune = 2;", trace=1)
    assert "[sdr] first tune after setup 2: radio_ms=1991, waiting 726 ms for DJI's radio schedule" in out
    assert "[sdr] first tune after setup 2: radio_ms=2718, hold opens now" in out
    assert out.index("hold opens now") < out.index("[sdr] start before tune")
    assert st["tunes"] == 1


def test_ordinary_retunes_do_not_wait_and_keep_both_hops(tmp_path: Path) -> None:
    rc, out, st = _tune(tmp_path, "t_ms = 1990;", trace=0)
    assert rc == 0 and st["tunes"] == 2 and "first tune after setup" not in out


# ---- the stream loop: what it does with a stopped L1C (source contracts) ----

def _start_block() -> str:
    return _between(DAEMON, 'if (starts_with(line, "set-mode analog")) {', "s2_sdr_daemon: analog RX streaming active on ")


def _recovery_block() -> str:
    return _between(DAEMON, "if (ok_rec && fd >= 0) {", "sleep_ms(50);")


def test_start_traces_the_first_tune_and_resets_a_stopped_radio() -> None:
    start = _start_block()
    tune = start.index("int trc = n3_tune_and_clock(fd, nf);")
    assert start.rindex("g_start_trace = fresh;", 0, tune) > start.rindex("g_start_trace = 0;", 0, tune)
    # Only the first tune after a setup waits for DJI's schedule; both flags end with that tune.
    assert re.search(r"g_first_tune = fresh \? first_tune_no\(\) : 0u;\s*int trc = n3_tune_and_clock\(fd, nf\);"
                     r"\s*g_first_tune = 0u;\s*g_start_trace = 0;", start)
    first_bw = start[start.index('start_trace(fd, "radio online");'):]
    assert first_bw.index("CMD_SET_BW") < first_bw.index('start_trace(fd, "first bandwidth sent");')
    stop = start[start.index("if (trc == -3) {"):]
    stop = stop[:stop.index("}")]
    for line in ("site5_reclock = 1;", "dead_streak = 1u;", "recov_fast_tries = 2u;"):
        assert line in stop, line                                      # next recovery: reset-setup
    assert start.index("if (trc == -3) {") > start.index("site5_reclock = 0;")


def test_recovery_says_recovered_only_after_a_confirmed_tune() -> None:
    rec = _recovery_block()
    assert "g_start_trace = 1;" in rec and "g_start_trace = 0;" in rec
    assert re.search(r"g_first_tune = first_tune_no\(\);\s*int trc = nf \? n3_tune_and_clock\(fd, nf\) : 0;"
                     r"\s*g_first_tune = 0u;", rec)
    said = rec[rec.index('"s2_sdr_daemon: Analog RF auto-recovered!\\n"') - 120:]
    assert "trc == 0" in said[:200]
    stop = rec[rec.index("if (trc == -3 || trc == -1) {"):]
    stop = stop[:stop.index("} else {")]
    for line in ("close_sparrow2_bulk10(fd);", "fd = -1;"):
        assert line in stop, line
    assert "site5_reclock = 1;" in stop and "dead_streak = 1u;" in stop


def test_other_tunes_are_ordinary_retunes() -> None:
    """Channel changes, fine tuning, set-nf and the DUAL heal tune a radio that is already up:
    no wait, both hops, as verified in AR section 20.3."""
    assert DAEMON.count("g_first_tune = ") == 4             # set and cleared around the two first tunes
    # the definition and 9 calls (incl. the QUAD switch and the 10 MHz QUAD ring-rate retune, quad_rate_action)
    assert DAEMON.count("n3_tune_and_clock(") == 10
    assert "static u32 first_tune_no(void) { return g_start_tries ? g_start_tries : 1u; }" in DAEMON


def test_site5_ladder_resets_a_stopped_l1c() -> None:
    ladder = _between(DAEMON, "int site5 = (g_stream_err_site", "DMA arm timeout (site=5 0xe0000005), L1C queue healthy")
    assert "site=5 and L1C has stopped" in ladder
    assert "q_frozen == 2" in ladder
