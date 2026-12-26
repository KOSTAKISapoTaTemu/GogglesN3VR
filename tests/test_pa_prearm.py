# SPDX-License-Identifier: GPL-3.0-or-later
"""exp_pa_prearm (docs/overnight/2026-12-20-analog-limits-report.md 2.2b): the first tune after a radio setup can ask
the AP hook to arm the DUAL path alignment (sdr/n3_path_align.h) before it switches. On by default since v0.6.0 (off
with the file no_pa_prearm or set-pa-prearm 0); the daemon sends the CMD_TUNE_5G a1 flag only for DUAL at 10 MHz
(also QUAD run as DUAL by a hook without ODJI_CAP_QUAD), and only to a
hook that reports ODJI_CAP_PA_PREARM. The hook's lines are cut out of s2_ap_hook.c and run over a fake calibration
memory; the daemon's rule is cut out of s2_sdr_daemon_n3.c and run over every input. Offline checks only."""

from __future__ import annotations

import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"


def _read(name: str) -> str:
    return (ROOT / name).read_text(encoding="utf-8").replace("\r\n", "\n")


DAEMON, HOOK, OFFLOAD = _read("s2_sdr_daemon_n3.c"), _read("s2_ap_hook.c"), _read("sdr/s2_cp_offload.h")


def _between(src: str, start: str, end: str) -> str:
    assert src.count(start) == 1, start
    at = src.index(start)
    return src[at:src.index(end, at) + len(end)]


def _function(src: str, name: str) -> str:
    start = re.search(rf"^(?:static )?[\w ]+\**\b{name}\([^;{{]*\)\s*\{{", src, re.M)
    assert start, name
    return src[start.start():src.index("\n}", start.start()) + 2]


def _run(tmp_path: Path, code: str) -> str:
    gcc = shutil.which("gcc") or shutil.which("cc")
    if not gcc:
        pytest.skip("Host C compiler unavailable")
    src, exe = tmp_path / "t.c", tmp_path / "t.exe"
    src.write_text(code, encoding="utf-8")
    subprocess.run([gcc, "-std=gnu11", "-Wall", "-Wno-unused-function", "-Werror=implicit-function-declaration",
                    "-I", ROOT / "sdr", src, "-o", exe], check=True, timeout=90)
    return subprocess.run([exe], check=True, timeout=30, capture_output=True, text=True).stdout


def _bits(src: str) -> dict[str, int]:
    return {m[1]: int(m[2]) for m in re.finditer(r"^#define (ODJI_(?:CAP|TUNE)_\w+)\s+\(1u << (\d+)\)", src, re.M)}


def test_cap_bit_is_the_next_free_one_and_daemon_and_hook_agree() -> None:
    hook, daemon = _bits(OFFLOAD), _bits(DAEMON)
    assert hook["ODJI_CAP_PA_PREARM"] == 4 and hook["ODJI_TUNE_PA_PREARM"] == 0
    caps = [v for k, v in hook.items() if k.startswith("ODJI_CAP_")]
    assert len(caps) == len(set(caps))
    for name in ("ODJI_CAP_BW5", "ODJI_CAP_DCFIT", "ODJI_CAP_GAIN_V2", "ODJI_CAP_BW5_V2", "ODJI_CAP_PA_PREARM",
                 "ODJI_TUNE_PA_PREARM"):
        assert daemon[name] == hook[name], name


def test_hook_reports_the_cap_only_where_it_arms() -> None:
    caps = _function(HOOK, "hook_caps")
    n3 = caps[caps.index("#if defined(ENABLE_CP_OFFLOAD) && !defined(TARGET_G3_1400)"):caps.index("#endif")]
    returns = re.findall(r"return ([^;]+);", n3)
    assert len(returns) == 2 and all("ODJI_CAP_PA_PREARM" in r for r in returns)
    assert "ODJI_CAP_PA_PREARM" not in caps[caps.index("#endif"):]
    tune = _between(HOOK, "case CMD_TUNE_5G: {", "break;\n        }")
    gate = "#if defined(ENABLE_CP_OFFLOAD) && !defined(TARGET_G3_1400)"
    # armed straight before the tune that applies it; nothing else in the case changes
    assert (tune.index(gate) < tune.index("if (req->a1 & ODJI_TUNE_PA_PREARM) path_align_arm(&g_path_align);")
            < tune.index("#endif") < tune.index("uint32_t cur = tune_5g_sync(nf, &ms);"))
    assert HOOK.count("ODJI_TUNE_PA_PREARM") == 1
    sync = _function(HOOK, "tune_5g_sync")
    assert sync.index("REG32(0x73029db0u) = 0x7320d040u;") < sync.index("path_align_apply(&g_path_align);") \
        < sync.index("REG32(L1C_SCAN_SLOT0) = w0;")


HOOK_MODEL = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define MEM_BASE 0x73190000u
#define MEM_SIZE 0x00050000u
static uint32_t mem[MEM_SIZE / 4u], before[MEM_SIZE / 4u], writes;
static uint32_t fake_rd(uint32_t a) { return mem[(a - MEM_BASE) / 4u]; }
static void fake_wr(uint32_t a, uint32_t v) { writes++; mem[(a - MEM_BASE) / 4u] = v; }
#define PA_RD(a)    fake_rd(a)
#define PA_WR(a, v) fake_wr((a), (v))
#include "n3_path_align.h"
#include "s2_cp_offload.h"
#define ENABLE_CP_OFFLOAD 1
struct odji_req { uint32_t cmd, a0, a1, a2, a3; };
static uint32_t quad4r_word = 0xffu, g_l1c_4r;  /* the 4R request: every tune writes it */
static void n3_request_4r(uint32_t q4) { quad4r_word = q4; g_l1c_4r |= q4; }
static int iq_bw5(void) { return 0; }
static path_align_t g_path_align;
static uint32_t tune_5g_sync(uint32_t nf, uint32_t *ms) { path_align_apply(&g_path_align); *ms = 1u; return nf; }
static void put(uint32_t ant, uint32_t mode, int f0, int f1, int f2, int f3)
{
    const int f[4] = { f0, f1, f2, f3 };
    mem[(PA_TABLE(ant) - MEM_BASE) / 4u]       = 0x5a000000u | (mode << 16);
    mem[(PA_TABLE(ant) + 4u - MEM_BASE) / 4u]  = ((uint32_t)f0 & 0xffffu) | ((uint32_t)f1 << 16);
    mem[(PA_TABLE(ant) + 8u - MEM_BASE) / 4u]  = ((uint32_t)f2 & 0xffffu) | ((uint32_t)f3 << 16);
    mem[(PA_RESULT(ant) - MEM_BASE) / 4u]      = 0xa5a50000u | mode;
    for (uint32_t i = 0u; i < 4u; i++) mem[(PA_RESULT(ant) + 4u + 4u * i - MEM_BASE) / 4u] = (uint32_t)f[i];
    mem[(PA_RESULT(ant) + 0x20u - MEM_BASE) / 4u] = 1u;          /* valid, as read on the goggles 2026-12-19 */
}
static void fresh(uint32_t mode2, uint32_t mode3)
{
    for (uint32_t i = 0u; i < MEM_SIZE / 4u; i++) mem[i] = 0xdead0000u + i;
    put(0u, 2u, -1, 505, 9, -1); put(1u, 3u, -2, 506, 9, -1);
    put(2u, mode2, -2, 507, 9, -2); put(3u, mode3, -1, 503, 12, -2);
    memcpy(before, mem, sizeof mem);
    memset(&g_path_align, 0, sizeof g_path_align);
    writes = 0u;
}
static uint32_t changed01(void)
{
    uint32_t n = 0u;
    for (uint32_t ant = 0u; ant < 2u; ant++)
        for (uint32_t i = 0u; i < PA_WORDS; i++) n += fake_rd(pa_addr(ant, i)) != before[(pa_addr(ant, i) - MEM_BASE) / 4u];
    return n;
}
static uint32_t cmd_tune(uint32_t a1, uint32_t nf)
{
    const struct odji_req r = { 9u, nf, a1, 0u, 0u }, *req = &r;
CASE
    (void)cur;
    return g_path_align.report & 0xffu;
}
int main(void)
{
    uint32_t r;                                                  /* each call before its printf (argument order) */
    fresh(2u, 3u); r = cmd_tune(0u, 0x0a00u); printf("off:%u/%u ", r, writes);       /* no flag: nothing written */
    fresh(2u, 3u); r = cmd_tune(ODJI_TUNE_PA_PREARM, 0x0a00u);
    printf("on:%u/%u/%u/%u ", r, writes, g_path_align.ant, changed01());
    const uint32_t w = writes; (void)cmd_tune(ODJI_TUNE_PA_PREARM, 0x0a01u); printf("again:%u ", writes - w);
    fresh(2u, 2u); r = cmd_tune(ODJI_TUNE_PA_PREARM, 0x0a00u); printf("same:%u/%u ", r, writes);
    fresh(3u, 2u); r = cmd_tune(ODJI_TUNE_PA_PREARM, 0x0a00u); printf("ant2:%u/%u", r, g_path_align.ant);
    return 0;
}
'''


def test_hook_arms_before_the_tune_and_moves_the_mode3_antenna(tmp_path: Path) -> None:
    tune = _between(HOOK, "case CMD_TUNE_5G: {", "break;\n        }")
    case = tune[tune.index("            uint32_t ms = 0u;"):tune.index("            uint32_t res[2]")]
    out = _run(tmp_path, HOOK_MODEL.replace("CASE\n", case))
    # PA_MOVED = 2, PA_SAME = 1; 8 words written, ANT3 moved, RX0/RX1 entries untouched, a later tune writes nothing
    assert out == "off:0/0 on:2/8/3/0 again:0 same:1/0 ant2:2/2"


def test_daemon_flag_is_on_by_default_with_an_opt_out() -> None:
    assert re.search(r"^static volatile u32 g_pa_prearm = 1u;", DAEMON, re.M)
    assert '#define PATH_NO_PA_PREARM ODJI_DIR "/no_pa_prearm"' in DAEMON and "exp_pa_prearm\"" not in DAEMON
    main = _function(DAEMON, "c_main")
    assert "g_pa_prearm = path_exists(PATH_NO_PA_PREARM) ? 0u : 1u;" in main
    m = re.search(r'starts_with\(line, "set-pa-prearm "\)\) \{\s*g_pa_prearm = \(parse_dec\(line \+ (\d+)\) != 0\) \? 1u : 0u;', DAEMON)
    assert m and int(m[1]) == len("set-pa-prearm ")
    assert DAEMON.count('"set-pa-prearm "') == 1


def test_daemon_sends_the_flag_only_with_the_first_tune() -> None:
    tune = _function(DAEMON, "n3_tune_and_clock")
    assert ("const u32 ta1 = (g_tune_prearm ? ODJI_TUNE_PA_PREARM : 0u) | (quad4r_wanted() ? ODJI_TUNE_QUAD4R : 0u);"
            in tune)
    sends = re.findall(r"s2_cmd\(fd, CMD_TUNE_5G, (\w+), (\w+), 0, 0,", tune)
    assert sends == [("aux", "ta1"), ("nf", "ta1")]
    # every other CMD_TUNE_5G keeps a1 = 0 (scan mode, older paths)
    assert len(re.findall(r"CMD_TUNE_5G, \w+, ta1,", DAEMON)) == 2
    assert len(re.findall(r"CMD_TUNE_5G, \w+, 0, 0, 0,", DAEMON)) == 1
    # set only around the first-tune calls, cleared right after, never anywhere else
    sets = re.findall(r"g_tune_prearm = ([^;]+);", DAEMON)
    assert sorted(sets) == sorted(["fresh ? pa_prearm_on(cur_ant) : 0u", "0u", "pa_prearm_on(cur_ant)", "0u"])
    for first, arm in (("g_first_tune = fresh ? first_tune_no() : 0u;", "g_tune_prearm = fresh ? pa_prearm_on(cur_ant) : 0u;"),
                       ("g_first_tune = first_tune_no();", "g_tune_prearm = pa_prearm_on(cur_ant);")):
        at = DAEMON.index(arm)
        block = DAEMON[at:DAEMON.index("g_tune_prearm = 0u;", at) + 1]
        assert block.index(first) < block.index("n3_tune_and_clock(fd,") < block.index("g_first_tune = 0u;")
        assert "\n\n" not in block and block.count(";") <= 7          # one run of statements around that call


def test_daemon_rule_is_dual_at_10mhz_with_the_cap_and_the_flag(tmp_path: Path) -> None:
    defines = "\n".join(re.findall(r"^#define (?:ANT_|ODJI_CAP_)\w+.*$", DAEMON, re.M))
    code = (
        "#include <stdio.h>\n#include <stdint.h>\ntypedef uint32_t u32;\n" + defines + "\n"
        "static int g_dual_fallback, g_video_mode = 0, g_quad_pa_fallback;\nstatic u32 g_rf_bw, g_hook_caps, g_cp_ready = 1u;\nstatic volatile u32 g_pa_prearm;\n"
        + _function(DAEMON, "ant_in_use") + "\n" + _function(DAEMON, "pa_prearm_on") + r'''
int main(void)
{
    int on = 0, total = 0;
    for (u32 flag = 0; flag < 2; flag++)
    for (u32 caps = 0; caps < 2; caps++)
    for (u32 quad = 0; quad < 2; quad++)
    for (u32 bw = 4; bw <= 5; bw++)
    for (int fb = 0; fb < 2; fb++)
    for (u32 ant = 0; ant <= ANT_QUAD; ant++) {
        g_pa_prearm = flag; g_rf_bw = bw; g_dual_fallback = fb;
        g_hook_caps = (caps ? 0xffu : 0xffu & ~ODJI_CAP_PA_PREARM) & (quad ? 0xffu : ~ODJI_CAP_QUAD);
        const u32 r = pa_prearm_on(ant);
        total++;
        if (r) { on++; printf("flag=%u caps=%u quad=%u bw=%u fb=%d ant=%u\n", flag, caps, quad, bw, fb, ant); }
    }
    printf("%d of %d\n", on, total);
    return 0;
}''')
    out = _run(tmp_path, code)
    # DUAL by hand with either hook, and QUAD (the default) only where a hook without 4 antennas runs it as DUAL
    assert out.splitlines() == ["flag=1 caps=1 quad=0 bw=4 fb=0 ant=5", "flag=1 caps=1 quad=0 bw=4 fb=0 ant=6",
                                "flag=1 caps=1 quad=1 bw=4 fb=0 ant=5", "3 of 224"]
