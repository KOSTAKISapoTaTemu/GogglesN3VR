# SPDX-License-Identifier: GPL-3.0-or-later
"""sdr/sdr_gain.h: the receiver's reading of a gain request ("gain=" in analog.conf, "set-gain" in analog.cmd).

The scale is 0 = automatic, 1..10 = fixed steps, plus the words auto/low/med/high/max/boost and a raw
"index N" (0..13). Anything else must be refused and leave the current gain alone.
"""

from __future__ import annotations

from pathlib import Path
import shutil
import subprocess

import pytest

SDR = Path(__file__).resolve().parents[1] / "device" / "analog-sdr" / "sdr"

HARNESS = r"""
#include <stdio.h>
#include <string.h>
#include "sdr_gain.h"
static int fails;
static void want(const char *text, int ok, int index)
{
    int got = 12345, r = sdr_gain_parse(text, &got);
    if (r != ok || (ok && got != index) || (!ok && got != 12345)) {
        printf("FAIL \"%s\": ok %d index %d, wanted ok %d index %d\n", text, r, got, ok, ok ? index : 12345);
        fails++;
    }
}
int main(void)
{
    /* words, also with the line end the command reader leaves on */
    want("auto", 1, -1); want("auto\n", 1, -1); want("auto\r\n", 1, -1);
    want("low", 1, 4); want("med", 1, 6); want("high", 1, 12); want("max", 1, 13); want("boost", 1, 13);
    want("autox", 0, 0); want("Auto", 0, 0); want("hi", 0, 0); want("", 0, 0); want(" auto", 0, 0);
    /* 0 is automatic, 1..10 spread over the indices 1..13 */
    want("0", 1, -1); want("1", 1, 1); want("5", 1, 7); want("10", 1, 13); want("10\n", 1, 13); want("7 ", 1, 9);
    want("11", 0, 0); want("-1", 0, 0); want("5x", 0, 0); want("5 6", 0, 0); want("99999999999", 0, 0);
    /* raw hardware index */
    want("index 0", 1, 0); want("index 13", 1, 13); want("index 13\r\n", 1, 13);
    want("index 14", 0, 0); want("index", 0, 0); want("index ", 0, 0); want("index -1", 0, 0); want("indexx 3", 0, 0);
    /* every fixed step is a real index, and a higher step never gives less gain */
    int last = 0;
    for (int level = 1; level <= 10; level++) {
        char text[8];
        int idx = -2;
        snprintf(text, sizeof text, "%d", level);
        if (!sdr_gain_parse(text, &idx) || idx < 1 || idx > 13 || idx <= last) {
            printf("FAIL step %d -> index %d\n", level, idx);
            fails++;
        }
        last = idx;
    }
    printf(fails ? "sdr_gain: %d FAILED\n" : "sdr_gain: ALL PASS\n", fails);
    return fails != 0;
}
"""


def test_gain_requests_are_read_and_bad_ones_refused(tmp_path: Path) -> None:
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    src, exe = tmp_path / "gain.c", tmp_path / "gain.exe"
    src.write_text(HARNESS, encoding="utf-8")
    subprocess.run([compiler, "-O1", "-Wall", "-Wextra", "-Wno-unused-function", "-I", SDR, src, "-o", exe],
                   check=True, timeout=90)
    run = subprocess.run([exe], capture_output=True, text=True, timeout=30)
    assert run.returncode == 0 and "ALL PASS" in run.stdout, run.stdout
