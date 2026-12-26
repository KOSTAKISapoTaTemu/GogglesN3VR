# SPDX-License-Identifier: GPL-3.0-or-later
"""In-band receive gain (ODJI_CAP_GAIN_V2): the daemon's two ways of setting a gain, and the hook's side."""
from __future__ import annotations

import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"
DAEMON = (ROOT / "s2_sdr_daemon_n3.c").read_text(encoding="utf-8")
HOOK = (ROOT / "s2_ap_hook.c").read_text(encoding="utf-8")


def _function(src: str, name: str) -> str:
    """Source of the static function `name`, from its return type to the closing brace."""
    m = re.search(rf"^static [^\n;]*\b{name}\([^;{{]*\)\s*\{{", src, re.M)
    assert m, name
    if src[m.end():].split("\n", 1)[0].rstrip().endswith("}"):
        return src[m.start():src.index("\n", m.end())]
    return src[m.start():src.index("\n}\n", m.end()) + 3]


def _run(tmp_path: Path, code: str) -> str:
    gcc = shutil.which("gcc") or shutil.which("cc")
    if not gcc:
        pytest.skip("Host C compiler unavailable")
    src, exe = tmp_path / "t.c", tmp_path / "t.exe"
    src.write_text(code, encoding="utf-8")
    subprocess.run([gcc, "-std=gnu11", "-Wall", "-Wno-unused-function", "-Werror=implicit-function-declaration",
                    "-I", ROOT, "-I", ROOT / "sdr", src, "-o", exe], check=True, timeout=90)
    return subprocess.run([exe], check=True, timeout=30, capture_output=True, text=True).stdout


def test_daemon_falls_back_to_the_gain_command(tmp_path: Path) -> None:
    funcs = "\n".join(_function(DAEMON, f) for f in ("req_eq", "gain_word", "apply_rf_gain_idx_ex"))
    out = _run(tmp_path, r"""
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include "n3_gain_map.h"
typedef uint32_t u32; typedef int32_t s32; typedef uint64_t u64;
struct odji_req { u32 magic, cmd, a0, a1, a2, a3; };
struct odji_rsp { u32 magic, cmd, status, len; };
#define CMD_SET_RX_GAIN 16u
static int g_gain_v2, g_rfic_gain_unsupported;
static s32 g_rf_gain_idx;
static char *buf_str(char *p, const char *s) { while (*s) *p++ = *s++; return p; }
static char *buf_u64(char *p, u64 v) { return p + sprintf(p, "%llu", (unsigned long long)v); }
static char *buf_hex16(char *p, u32 v) { return p + sprintf(p, "%04x", v); }
static void log_write(int fd, const char *b, size_t n) { (void)fd; (void)b; (void)n; }
static u32 cmds, last_a0;
static int s2_cmd(int fd, u32 cmd, u32 a0, u32 a1, u32 a2, u32 a3, struct odji_rsp *r, void *out, u32 len, u32 tmo)
{
    (void)fd; (void)a1; (void)a2; (void)a3; (void)r; (void)len; (void)tmo;
    if (cmd != CMD_SET_RX_GAIN) return -1;
    cmds++; last_a0 = a0;
    ((u32 *)out)[2] = 1u;
    return 0;
}
""" + funcs + r"""
int main(void)
{
    for (g_gain_v2 = 0; g_gain_v2 < 2; g_gain_v2++) {
        g_rf_gain_idx = 12; cmds = 0;
        const u32 w12 = gain_word();
        struct odji_req queued = { 1, 2, 3, 4, w12, 6 }, want = queued;
        apply_rf_gain_idx_ex(3, 12, 0);                 /* unchanged */
        printf("%u %08x ", cmds, w12);
        apply_rf_gain_idx_ex(3, 10, 0);                 /* a step of the gain loop */
        want.a2 = gain_word();
        printf("%d %u %08x %d ", (int)g_rf_gain_idx, cmds, want.a2, req_eq(&queued, &want));
        apply_rf_gain_idx_ex(3, 10, 1);                 /* after a tune, or before a channel search */
        printf("%u %08x ", cmds, last_a0);
        want.a3 = 7;                                    /* any other difference still counts */
        printf("%d\n", req_eq(&queued, &want));
    }
    return 0;
}
""").splitlines()
    # Without the capability: the index goes out by command and a2 stays 0, as with every earlier hook.
    assert out[0].split() == ["0", "00000000", "10", "1", "00000000", "1", "2", "0000000a", "0"]
    # With it: index 12 is sent too, a step needs no command, and a queued request stays usable.
    assert out[1].split() == ["0", "2047e916", "10", "0", "2047eb14", "1", "1", "80007c14", "0"]


def test_daemon_uses_it_only_with_the_capability() -> None:
    assert ("g_gain_v2 = (g_hook_caps & ODJI_CAP_GAIN_V2) && !path_exists(PATH_NO_GAIN_V2);") in DAEMON
    assert DAEMON.count("g_gain_v2 =") == 1
    # Every stream request carries it, and the queue check compares with the same word.
    assert re.findall(r"CMD_IQ_FIELD_FM, \w+_bytes, asel, ([^,]+),", DAEMON) == ["gain_word()"] * 3
    # A channel search sends no stream requests, so its gain has to go by command.
    search = DAEMON[DAEMON.index('"search "'):]
    assert search.index("apply_rf_gain_idx_ex(fd, 12, g_gain_v2)") < search.index("run_live_scan(")


def test_hook_applies_a_gain_once_per_change(tmp_path: Path) -> None:
    out = _run(tmp_path, r"""
#include <stdio.h>
#include <stdint.h>
#include "n3_gain_map.h"
static uint32_t lut[17];
#define REG32(a) lut[(a) / 4u]
#define G3_RFIC_LUT_LEN 17u
static uint32_t g_rfic_cur_r21, g_rfic_cur_r25, g_rfic_lut_addr, g_warm_mean_abs, g_gain_steps;
static int g_rfic_gain_custom, g_rfic_lut_saved;
static uint8_t g_cp_need_reseed;
static n3_gain_tpl_t g_gain_tpl;
static uint32_t mem[64];
#define GAIN_TPL_MEM mem
#define GAIN_TPL_WORDS 64u
static int writes;
static void g3_rfic_save_lut_once(void) { g_rfic_lut_saved = 1; }
static void g3_rfic_scan_templates_once(void) { }
static uint32_t live21, live25;
static void g3_rfic_apply_live_spi(uint32_t r21, uint32_t r25, uint32_t mask) { (void)mask; live21 = r21; live25 = r25; writes++; }
""" + re.sub(r"__asm__ volatile[^;]*;", "", _function(HOOK, "n3_gain_sweep") + _function(HOOK, "n3_gain_inline")) + r"""
static void show(void)
{
    printf("%d %02x %02x %02x %u %d\n", writes, live21, live25, lut[16], g_warm_mean_abs, g_cp_need_reseed);
    g_warm_mean_abs = 500u; g_cp_need_reseed = 0u; writes = 0;
}
int main(void)
{
    g_warm_mean_abs = 500u;
    n3_gain_inline(0x16u, 1); show();   /* the first request, even at the stock index */
    n3_gain_inline(0x16u, 1); show();   /* unchanged: no register write, envelope kept */
    n3_gain_inline(0x12u, 0); show();   /* sweep left to the request (s2_bw5_v2.h): the step itself is the same */
    g_rfic_gain_custom = 0;             /* after a restore */
    n3_gain_inline(0x12u, 1); show();
    return 0;
}
""").splitlines()
    # Every change goes through the routine that also pulses r21/r29, as CMD_SET_RX_GAIN and DJI's own sequences do:
    # without the pulse, half of the starts near a transmitter stayed noisy at low gain.
    assert out == ["1 7c 16 16 0 1", "0 7c 16 16 500 0", "1 7c 12 12 0 1", "1 7c 12 12 0 1"]


def test_hook_takes_the_gain_before_the_epoch_starts() -> None:
    fn = HOOK[HOOK.rindex("run_iq_field_fm(void *dev"):]
    take, apply = fn.index("n3_gain_unpack(bw_code)"), fn.index("n3_gain_inline(gain, !v2_req)")
    # A gain must never reach the bandwidth write, and it resets the envelope before the epoch reads it.
    assert take < apply < fn.index("bw_code = 0u;") < fn.index("set_bw_code(bw_code)", take)
    assert apply < fn.index("g_warm_mean_abs")
    # A tune rewrites a gain that came either way.
    tune = _function(HOOK, "tune_5g_sync")
    assert tune.count("g3_rfic_apply_live_spi(g_rfic_cur_r21, g_rfic_cur_r25, 0u)") == 2


def test_20mhz_tune_can_only_lock_the_wide_slot() -> None:
    tune = _function(HOOK, "tune_5g_sync")
    n3 = tune[tune.index("n3_set_seize_suppress(0)"):]
    park, wait = n3.index("REG32(L1C_SCAN_SLOT0) = w0;"), n3.index("cur == nf) break;")
    back, hold = n3.index("(w0 & 0x0000ffffu) | (nf << 16)"), n3.rindex("= 0x7320e040u;")
    assert n3.index("n3_slot0_nf(") < park < wait < back < hold
