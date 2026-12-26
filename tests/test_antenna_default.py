# SPDX-License-Identifier: GPL-3.0-or-later
"""QUAD (all four chains combined) is the antenna mode Analog starts with, and how it falls back: to DUAL (ANT2 + ANT3)
with radio hooks that lack ODJI_CAP_QUAD, to one antenna at 20 MHz or after DUAL/QUAD lost the radio, and back to the
setting at 10 MHz.

The daemon's own lines are cut out of s2_sdr_daemon_n3.c and compiled with stand-ins for the radio."""
from __future__ import annotations

import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"


def _read(name: str) -> str:
    return (ROOT / name).read_text(encoding="utf-8").replace("\r\n", "\n")


DAEMON, DISP, MENU = _read("s2_sdr_daemon_n3.c"), _read("n3_analog_disp.c"), _read("n3_menu.h")


def _between(src: str, start: str, end: str) -> str:
    """From `start` up to and including the first `end` after it; `start` must be unique."""
    assert src.count(start) == 1, start
    at = src.index(start)
    return src[at:src.index(end, at) + len(end)]


def _run(tmp_path: Path, code: str) -> str:
    gcc = shutil.which("gcc") or shutil.which("cc")
    if not gcc:
        pytest.skip("Host C compiler unavailable")
    src, exe = tmp_path / "t.c", tmp_path / "t.exe"
    src.write_text(code, encoding="utf-8")
    subprocess.run([gcc, "-std=gnu11", "-Wall", "-Wno-unused-function", "-Wno-unused-variable",
                    "-Werror=implicit-function-declaration", "-I", ROOT, src, "-o", exe], check=True, timeout=90)
    return subprocess.run([exe], check=True, timeout=30, capture_output=True, text=True).stdout


def test_menu_starts_on_quad_and_offers_all_five(tmp_path: Path) -> None:
    tables = _between(DISP, "static const char *k_ant_names", "};") + "\n" + _between(DISP, "static const char *k_ant_cmds", "};")
    out = _run(tmp_path, '#include <stdio.h>\n#include "n3_menu.h"\n' + tables + r'''
int main(void)
{
    printf("%s=%s", k_ant_names[ANT_DEFAULT], k_ant_cmds[ANT_DEFAULT]);
    for (int m = ANT_DEFAULT, i = 0; i < ANT_MODES; i++, m = (m + ANT_MODES + 1) % ANT_MODES) printf("%s ", k_ant_names[m]);
    return 0;
}''')
    assert out.splitlines() == ["QUAD=set-antenna quad", "QUAD AUTO ANT2 ANT3 DUAL "]
    assert re.search(r"ANT_DEFAULT = ANT_QUAD \};", MENU)
    init = _between(DISP, "static void input_init(", "\n}\n")
    assert re.search(r"ic->ant_mode = ANT_DEFAULT;", init)
    # Chosen for one session: neither saved nor read back.
    assert "ant" not in re.findall(r"(\w+)=%", _between(DISP, "static void save_analog_conf(const", "\n}\n"))
    assert 'strcmp(k, "ant")' not in DISP
    assert "(ic->ant_mode + ANT_MODES + delta) % ANT_MODES" in DISP


def test_daemon_knows_every_command_the_menu_sends() -> None:
    parse = _between(DAEMON, 'starts_with(line, "set-antenna ")', "g_ant_probe_rem = 1u;")
    for mode, number in (("auto", "0u"), ("ant2", "1u"), ("ant3", "2u"), ("dual", "ANT_DUAL"), ("quad", "ANT_QUAD")):
        assert re.search(rf'starts_with\(av, "{mode}"\)\)\s+cur_ant = {number};', parse), mode


def test_daemon_and_menu_start_on_the_same_mode() -> None:
    """The renderer sends k_ant_cmds[ANT_DEFAULT] at start; the daemon must already be on that mode."""
    assert re.search(r"^#define ANT_DEFAULT ANT_QUAD$", DAEMON, re.M)
    assert re.search(r"^    u32 cur_ant  = ANT_DEFAULT;$", DAEMON, re.M)


STATE = r'''
#include <stdio.h>
#include <stdint.h>
typedef uint32_t u32; typedef uint64_t u64;
#define ODJI_CAP_QUAD (1u << 5)
#define ODJI_CAP_IQ_MRC (1u << 6)   /* ant_in_use: QUAD at 20 MHz only as coherent I/Q */
static int g_dual_fallback, g_dual_crashed, g_spec_pending, g_rf_gain_idx = 12, g_video_mode = 0;
static int g_quad_pa_fallback, g_quad_pa_checked;   /* QUAD path-mode check: aligned here */
static u32 g_rf_bw = 4u, g_hook_caps = ODJI_CAP_QUAD, g_cp_ready = 1u, g_ant_probe_idx, g_ant_probe_rem, g_bb_tx_diag, g_stream_err_site, g_auto_ant_idx;
static u64 clock_us = 10000000ULL;
static int tunes, dup_after_tune, dup;          /* the radio: the format it delivers for two antennas */
static u64 now_us(void) { return clock_us; }
static int spec_consume(int fd, u32 ms) { (void)fd; (void)ms; return 0; }
static void bb_pause_worker(void) {}
static void reapply_rf_gain(int fd) { (void)fd; }
static void out_str(const char *s) { (void)s; }
static int n3_tune_and_clock(int fd, u32 nf) { (void)fd; (void)nf; tunes++; dup = dup_after_tune; return 0; }
'''


def _daemon_model() -> str:
    defines = "\n".join(re.findall(r"^#define ANT_\w+.*$", DAEMON, re.M))
    use = _between(DAEMON, "static u32 ant_in_use(u32 ant)", "\n}\n")
    start = re.search(r"^    u32 cur_ant  = .*;$", DAEMON, re.M)[0]
    heal = _between(DAEMON, "u32 cur_dup = (__atomic_load_n(&g_bb_tx_diag", "dup_streak = 0u;\n                    }\n")
    lost = _between(DAEMON, "if (cur_ant >= 5u && !g_dual_fallback && g_stream_err_site == 13u", "\n                    }\n")
    return STATE + defines + "\n" + use + f'''
{start}
static u32 dup_streak, dup_fix_tries, last_tuned_nf = 0x0a00u;
static u64 last_dup_fix_us;
static int pipe_pending_reset, fd = 3;
static u32 route(void)          /* the stream request's chain: 15 = 0x0f QUAD, 4 = DUAL, 9 = AUTO picks */
{{
    const u32 a = ant_in_use(cur_ant);
    return a == ANT_QUAD ? 0x0fu : a >= 5u ? 4u : a >= 1u ? a - 1u : 9u;
}}
static void epoch_ok(void)      /* one block of pictures arrived */
{{
    const u32 asel = route();
    g_bb_tx_diag = (asel == 4u && dup) ? 1u << 9 : 0u;
    clock_us += 70000ULL;
    {heal}
}}
static void epoch_failed(u32 site)
{{
    g_stream_err_site = site;
    {lost}
}}
'''


def test_quad_is_the_start_mode(tmp_path: Path) -> None:
    out = _run(tmp_path, _daemon_model() + r'''
int main(void)
{
    printf("%u %u ", cur_ant, route());
    dup = dup_after_tune = 1;                               /* the DUAL-only 16-byte format: no heal retune for QUAD */
    for (int i = 0; i < 100; i++) epoch_ok();
    printf("%u %d %d", route(), tunes, g_dual_fallback);
    return 0;
}''')
    assert out == "6 15 15 0 0"


def test_quad_runs_as_dual_without_the_hook_cap(tmp_path: Path) -> None:
    """An older AP hook has no 4-antenna support: QUAD is sent as DUAL, with DUAL's own heal of the 16-byte start."""
    out = _run(tmp_path, _daemon_model() + r'''
int main(void)
{
    g_hook_caps = 0u;
    printf("%u ", route());
    dup = 1; dup_after_tune = 0;
    for (int i = 0; i < 100; i++) epoch_ok();
    printf("%u %d %d ", route(), tunes, g_dual_fallback);
    g_hook_caps = ODJI_CAP_QUAD;                            /* a newer hook after a restart: QUAD again */
    printf("%u", route());
    return 0;
}''')
    assert out == "4 4 1 0 15"


def test_dual_by_hand_and_one_retune_keeps_it(tmp_path: Path) -> None:
    out = _run(tmp_path, _daemon_model() + r'''
int main(void)
{
    cur_ant = ANT_DUAL;
    printf("%u ", route());
    for (int i = 0; i < 100; i++) epoch_ok();               /* 8 bytes per sample: nothing to repair */
    printf("%u %d ", route(), tunes);
    dup = 1; dup_after_tune = 0;                            /* the 16-byte start that the path alignment cures */
    for (int i = 0; i < 100; i++) epoch_ok();
    printf("%u %d %d", route(), tunes, g_dual_fallback);
    return 0;
}''')
    assert out == "4 4 0 4 1 0"


def test_stuck_dup_and_lost_usb_end_on_auto(tmp_path: Path) -> None:
    main = r'''
int main(void)
{
    cur_ant = ANT_DUAL;
    %s
    printf("%%u probe=%%u tunes=%%d crashed=%%d ", route(), g_ant_probe_rem, tunes, g_dual_crashed);
    for (int i = 0; i < 100; i++) epoch_ok();
    cur_ant = 2u; printf("%%u ", route());                   /* ANT3 by hand */
    cur_ant = 0u; printf("%%u", route());
    return 0;
}'''
    stuck = _run(tmp_path, _daemon_model() + main % "dup = dup_after_tune = 1; for (int i = 0; i < 100; i++) epoch_ok();")
    assert stuck == "9 probe=1 tunes=1 crashed=0 1 9"
    lost = _run(tmp_path, _daemon_model() + main % "epoch_failed(13u);")
    assert lost == "9 probe=1 tunes=0 crashed=1 1 9"
    other = _run(tmp_path, _daemon_model() + main % "epoch_failed(5u);")
    assert other.startswith("4 probe=0 tunes=0 crashed=0 ")  # a stream error alone is no reason


def test_quad_that_lost_the_radio_ends_on_auto_until_the_setting_changes(tmp_path: Path) -> None:
    out = _run(tmp_path, _daemon_model() + r'''
int main(void)
{
    epoch_failed(13u);
    printf("%u probe=%u crashed=%d ", route(), g_ant_probe_rem, g_dual_crashed);
    g_dual_fallback = g_dual_crashed;                       /* a new channel: the fallback stays */
    printf("%u", route());
    return 0;
}''')
    assert out == "9 probe=1 crashed=1 9"


def test_20mhz_runs_on_one_antenna_and_brings_quad_back_at_10mhz(tmp_path: Path) -> None:
    """At 20 MHz the hook takes one antenna only; the setting (QUAD, or QUAD shown as DUAL without the cap) is kept
    and runs again as soon as a start is at 10 MHz."""
    out = _run(tmp_path, _daemon_model() + r'''
int main(void)
{
    g_rf_bw = 5u;
    printf("%u ", route());
    epoch_failed(13u);                                      /* not QUAD's fault: it was not running */
    printf("%d%d %u ", g_dual_fallback, g_dual_crashed, cur_ant);
    g_rf_bw = 4u;
    printf("%u ", route());
    g_hook_caps = 0u;
    g_rf_bw = 5u; printf("%u ", route());
    g_rf_bw = 4u; printf("%u", route());
    return 0;
}''')
    assert out == "9 00 6 15 9 4"


def test_20mhz_runs_on_one_antenna_and_leaves_dual_for_10mhz(tmp_path: Path) -> None:
    """The radio hook refuses two antennas at 20 MHz (0xe0000006), which would cost a radio reset on every start."""
    out = _run(tmp_path, _daemon_model() + r'''
int main(void)
{
    cur_ant = ANT_DUAL;
    g_rf_bw = 5u;
    printf("%u ", route());
    epoch_failed(13u);                                      /* not DUAL's fault: it was not running */
    printf("%d%d ", g_dual_fallback, g_dual_crashed);
    cur_ant = 1u; printf("%u ", route());
    cur_ant = ANT_DUAL; g_rf_bw = 4u;
    printf("%u", route());
    return 0;
}''')
    assert out == "9 00 0 4"


def test_auto_is_probed_whenever_one_antenna_is_used() -> None:
    """A start or a channel change that cannot use DUAL has to look for the better antenna, as AUTO does."""
    assert DAEMON.count("g_ant_probe_rem = (ant_in_use(cur_ant) == 0u) ? 1u : 0u;") == 3  # start, failed start, search
    assert "(cur_ant == 0u) ? 1u : 0u" not in DAEMON
    assert "const u32 sel_ant = ant_in_use(cur_ant);" in DAEMON
    # The fallback to one antenna survives a new channel only if DUAL took the radio down.
    assert DAEMON.count("g_dual_fallback = g_dual_crashed;") == 4


def test_auto_starts_on_ant2_and_site5_swaps_to_ant3(tmp_path: Path) -> None:
    """AUTO's first chain is ANT2 (index 0), a connected antenna: RX1 (index 3) idles on N3 and showed no picture until
    the first probe moved off it. A site=5 re-arm swaps index ^ 1, so AUTO stays on ANT2 <-> ANT3."""
    init = re.search(r"^static u32 g_auto_ant_idx = (\w+);", DAEMON, re.M)
    assert init and init[1] == "0u"
    assert DAEMON.count("g_auto_ant_idx ^= 1u;") == 1
    names = _between(DAEMON, "static const char *ant_chain_name(u32 idx)", "\n}\n")
    out = _run(tmp_path, "#include <stdio.h>\n#include <stdint.h>\ntypedef uint32_t u32;\n" + names + rf'''
int main(void)
{{
    u32 idx = {init[1]};
    printf("%s ", ant_chain_name(idx & 3u));
    idx ^= 1u; printf("%s ", ant_chain_name(idx & 3u));
    idx ^= 1u; printf("%s", ant_chain_name(idx & 3u));
    return 0;
}}''')
    assert out == "ANT2 ANT3 ANT2"


# ---- 4R request (ODJI_TUNE_QUAD4R): L1C runs 4 RX chains only for QUAD at 10 MHz (AR section 37.6) ----

def test_4r_is_requested_only_for_quad_as_it_runs(tmp_path: Path) -> None:
    defines = "\n".join(re.findall(r"^#define ANT_\w+.*$", DAEMON, re.M))
    code = (STATE + defines + "\nstatic u32 g_ant_set, g_tune_quad4r;\n" + _between(DAEMON, "static u32 ant_in_use(u32 ant)", "\n}\n")
            + "\n" + _between(DAEMON, "static u32 quad4r_wanted(void)\n{", "\n}\n") + r'''
int main(void)
{
    int on = 0, total = 0;
    for (u32 caps = 0; caps < 2; caps++)
    for (u32 bw = 4; bw <= 5; bw++)
    for (int fb = 0; fb < 2; fb++)
    for (u32 ant = 0; ant <= ANT_QUAD; ant++) {
        g_hook_caps = caps ? ODJI_CAP_QUAD : 0u; g_rf_bw = bw; g_dual_fallback = fb; g_ant_set = ant; g_tune_quad4r = 0u;
        total++;
        if (quad4r_wanted()) { on++; printf("caps=%u bw=%u fb=%d ant=%u\n", caps, bw, fb, ant); }
    }
    printf("%d of %d\n", on, total);
    /* Once latched in 4R at 10 MHz, 4R stays on for DUAL/AUTO (never tears down 4R->2R mid-session), but bw=5 stays 0. */
    g_hook_caps = ODJI_CAP_QUAD; g_tune_quad4r = 1u; g_ant_set = ANT_DUAL;
    g_rf_bw = 4u; u32 latched10 = quad4r_wanted();
    g_rf_bw = 5u; u32 latched20 = quad4r_wanted();
    printf("latched10=%u latched20=%u\n", latched10, latched20);
    return 0;
}''')
    assert _run(tmp_path, code).splitlines() == ["caps=1 bw=4 fb=0 ant=6", "1 of 56", "latched10=1 latched20=0"]


def test_every_tune_carries_the_4r_request_of_the_moment() -> None:
    tune = _between(DAEMON, "static int n3_tune_and_clock(int fd, u32 nf)", "\n}\n")
    assert ("const u32 ta1 = (g_tune_prearm ? ODJI_TUNE_PA_PREARM : 0u) | (quad4r_wanted() ? ODJI_TUNE_QUAD4R : 0u);"
            in tune)
    assert "g_tune_quad4r = (ta1 & ODJI_TUNE_QUAD4R) ? 1u : 0u;" in tune
    # both tunes of the hop carry it: the neighbour and the channel
    assert re.findall(r"s2_cmd\(fd, CMD_TUNE_5G, (\w+), (\w+), 0, 0,", tune) == [("aux", "ta1"), ("nf", "ta1")]
    # g_ant_set follows the setting from the start
    assert re.search(r"^    u32 cur_ant  = ANT_DEFAULT;\n    g_ant_set = cur_ant;$", DAEMON, re.M)


def test_switching_into_or_out_of_quad_retunes_at_once(tmp_path: Path) -> None:
    """Switching from 2R into QUAD retunes once to wake 4R; once in 4R at 10 MHz, 4R stays latched across
    DUAL/AUTO/QUAD switches (tearing down 4R->2R mid-session halts L1C). 20 MHz never asks for 4R."""
    handler = _between(DAEMON, '} else if (starts_with(line, "set-antenna ")) {', "\n                        } else if")
    handler = handler[len("} else if (starts_with(line, \"set-antenna \")) {"):-len("\n                        } else if")]
    defines = "\n".join(re.findall(r"^#define ANT_\w+.*$", DAEMON, re.M))
    code = (STATE.replace("static int n3_tune_and_clock(int fd, u32 nf) { (void)fd; (void)nf; tunes++; dup = dup_after_tune; return 0; }\n", "")
            + defines + "\n#include <string.h>\n#include <stdlib.h>\n"
            "static u32 g_ant_set, g_tune_quad4r, cur_ant = ANT_DUAL, last_tuned_nf = 0x0a00u;\n"
            "typedef int32_t s32;\nstatic int cur_mode = 1, fd = 3, pipe_pending_reset, g_usb_2k_framing, retuned_to;\n"
            "static int starts_with(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }\n"
            "static int parse_dec(const char *s) { return atoi(s); }\n"
            "static void close_sparrow2_bulk10(int f) { (void)f; }\n"
            + _between(DAEMON, "static u32 ant_in_use(u32 ant)", "\n}\n") + "\n"
            + _between(DAEMON, "static u32 quad4r_wanted(void)\n{", "\n}\n") + r'''
static int n3_tune_and_clock(int f, u32 nf) { (void)f; tunes++; retuned_to = (int)nf; g_tune_quad4r = quad4r_wanted(); return 0; }
static void cmd(const char *line)
{
''' + handler + r'''
}
int main(void)
{
    g_ant_set = cur_ant; g_tune_quad4r = quad4r_wanted();          /* started on DUAL (2R) */
    const char *seq[] = { "set-antenna dual", "set-antenna quad", "set-antenna dual", "set-antenna ant2",
                          "set-antenna auto", "set-antenna quad", "set-antenna 6", "set-antenna ant3" };
    for (unsigned i = 0; i < sizeof(seq) / sizeof(seq[0]); i++) {
        const int t = tunes;
        cmd(seq[i] + 0);
        printf("%s:%d:%u ", seq[i] + 12, tunes - t, g_tune_quad4r);
    }
    printf("nf=%x\n", retuned_to);
    g_rf_bw = 5u; g_tune_quad4r = 0u; tunes = 0;       /* 20 MHz fresh start: QUAD runs as AUTO, never 4R, no retune */
    cmd("set-antenna dual"); cmd("set-antenna quad"); cmd("set-antenna ant2");
    cur_mode = 0; g_rf_bw = 4u;                         /* not streaming: the next start tunes with the request */
    cmd("set-antenna quad");
    printf("bw5:%d %u idle:%u\n", tunes, g_tune_quad4r, quad4r_wanted());
    return 0;
}''')
    out = _run(tmp_path, code).splitlines()
    assert out == ["dual:0:0 quad:1:1 dual:0:1 ant2:0:1 auto:0:1 quad:0:1 6:0:1 ant3:0:1 nf=a00", "bw5:0 0 idle:1"]
