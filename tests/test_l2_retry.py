# SPDX-License-Identifier: GPL-3.0-or-later
"""L2 epoch pipelining is no longer lost for a whole session after one request that never reached the M7.

Before: spec_read_hdr turned g_spec_disabled on and only a link reopen turned it off again, so a healthy link
streamed the rest of the session without L2 (a hidden latency trap). Now it comes back after 10 s, then 20 s,
and stays off only after a third miss within a minute (or after a failed read, until the link reopens).
The daemon's own spec_retry_check and miss bookkeeping are compiled here around a fake clock."""
from __future__ import annotations

import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"
DAEMON = (ROOT / "s2_sdr_daemon_n3.c").read_text(encoding="utf-8")


def _function(src: str, name: str) -> str:
    start = re.search(rf"^(?:static )?[\w ]+\**\b{name}\([^;{{]*\)\s*\{{", src, re.M)
    assert start, name
    return src[start.start():src.index("\n}", start.start()) + 2]


def test_wiring() -> None:
    submit = _function(DAEMON, "spec_submit")
    assert submit.index("spec_retry_check(now_us());") < submit.index(
        "if (!next || g_spec_disabled || g_spec_pending || g_spec_urb_live) return;")
    hdr = _function(DAEMON, "spec_read_hdr")
    assert hdr.index("g_spec_disabled = 1;") < hdr.index("g_spec_miss_us = t;") < hdr.index("bulk_xfer(fd, EP_OUT")
    # a failed read: off until the link reopens, never on a timer
    assert "g_spec_miss_us = 0ULL;" in _function(DAEMON, "pipe_epoch_fallback")
    assert "g_spec_disabled = 0; /* fresh link: pipelining may work again */" in DAEMON


def test_backoff(tmp_path: Path) -> None:
    cc = shutil.which("gcc") or shutil.which("cc")
    if not cc:
        pytest.skip("Host C compiler unavailable")
    defines = "\n".join(re.findall(r"^#define SPEC_RETRY_\w+ +\S+", DAEMON, re.M))
    hdr = _function(DAEMON, "spec_read_hdr")
    miss = hdr[hdr.index("    {\n        const u64 t = now_us();"):hdr.index("    err_str(g_spec_miss_n <= SPEC_RETRY_MAX")]
    src = f"""
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
typedef uint32_t u32;
typedef uint64_t u64;
static int g_spec_disabled;
static u32 g_spec_miss_n;
static u64 g_spec_miss_us, g_now;
static int logs;
static u64 now_us(void) {{ return g_now; }}
static void err_str(const char *s) {{ (void)s; logs++; }}
{defines}
{_function(DAEMON, "spec_retry_check")}
static void miss(u64 t) {{ g_now = t; g_spec_disabled = 1;
{miss}
}}
static void fallback(void) {{ g_spec_disabled = 1; g_spec_miss_us = 0ULL; }}
#define S 1000000ULL
#define CHECK(c) do {{ if (!(c)) {{ fprintf(stderr, "line %d: %s\\n", __LINE__, #c); exit(1); }} }} while (0)
int main(void)
{{
    miss(1 * S);
    CHECK(g_spec_disabled && g_spec_miss_n == 1u);
    spec_retry_check(1 * S + 9 * S);  CHECK(g_spec_disabled);
    spec_retry_check(11 * S);         CHECK(!g_spec_disabled && logs == 1);
    miss(12 * S);                     CHECK(g_spec_miss_n == 2u);
    spec_retry_check(31 * S);         CHECK(g_spec_disabled);
    spec_retry_check(32 * S);         CHECK(!g_spec_disabled);
    miss(33 * S);                     CHECK(g_spec_miss_n == 3u);
    spec_retry_check(1000 * S);       CHECK(g_spec_disabled);    /* a third miss in a minute: off */
    /* the link reopens (the daemon clears g_spec_disabled); a miss a minute later counts from one again */
    g_spec_disabled = 0;
    miss(200 * S);                    CHECK(g_spec_miss_n == 1u);
    spec_retry_check(210 * S);        CHECK(!g_spec_disabled);
    /* a failed read: no timer */
    fallback();
    spec_retry_check(10000 * S);      CHECK(g_spec_disabled);
    puts("l2 retry OK");
    return 0;
}}
"""
    c = tmp_path / "l2_retry.c"
    c.write_text(src, encoding="utf-8")
    exe = tmp_path / "l2_retry.exe"
    subprocess.run([cc, "-O2", "-Wall", "-Werror", "-o", str(exe), str(c)], check=True, timeout=60)
    out = subprocess.run([str(exe)], check=True, timeout=30, capture_output=True, text=True)
    assert "l2 retry OK" in out.stdout
