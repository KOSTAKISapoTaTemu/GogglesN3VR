# SPDX-License-Identifier: GPL-3.0-or-later
"""The shipped n3_cp_offsets.conf is read the same way by both radio loaders.

The native loader (n3_lk_load.h, lk_parse_cp_conf) and the shell fallback (s2_rf_switch.sh,
load_hex_conf) each parse the file. test_n3_lk_load.c checks the C parser on its own copy of the
text, so the file that actually ships was never parsed in a test. Here both parsers read the shipped
bytes as they are (a byte-order mark and no final line end included) and must agree with each other
and with the plain key=value reading, and the values must pass the loader's own range check.
"""

from __future__ import annotations

import os
from pathlib import Path
import re
import shutil
import subprocess

import pytest

from test_analog_native import _posix_shell

ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"
CONF = ROOT.parent / "prebuilt" / "analog" / "n3_cp_offsets.conf"
KEYS = ("CP_HOOK_LOAD", "CP_PATCH_ADDR1", "CP_ORIG_WORD1", "CP_PATCH_WORD1",
        "CP_PATCH_ADDR2", "CP_ORIG_WORD2", "CP_PATCH_WORD2")


def _plain_reading() -> dict[str, int]:
    out = {}
    for line in CONF.read_text(encoding="utf-8-sig").splitlines():
        line = line.split("#", 1)[0].strip()
        if "=" in line:
            key, value = (s.strip().strip("\"'") for s in line.split("=", 1))
            out[key] = int(value, 16)
    return out


def test_the_file_names_every_key_once() -> None:
    values = _plain_reading()
    assert sorted(values) == sorted(KEYS)
    text = CONF.read_text(encoding="utf-8-sig")
    for key in KEYS:
        assert len(re.findall(rf"^\s*{key}=", text, re.M)) == 1, key


def test_the_native_loader_reads_the_shipped_file(tmp_path: Path) -> None:
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    code = r"""
#include "n3_lk_load.h"
int main(int argc, char **argv)
{
    static char text[65536];
    FILE *f = fopen(argv[1], "rb");
    size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f) fclose(f);
    text[n] = 0;
    struct lk_cp_conf c;
    int ok = lk_parse_cp_conf(text, &c);
    printf("parsed=%d have2=%d sane=%d\n", ok, c.have2, lk_cp_conf_sane(&c));
    printf("CP_HOOK_LOAD=%x\nCP_PATCH_ADDR1=%x\nCP_ORIG_WORD1=%x\nCP_PATCH_WORD1=%x\n", c.load, c.addr1, c.orig1, c.patch1);
    printf("CP_PATCH_ADDR2=%x\nCP_ORIG_WORD2=%x\nCP_PATCH_WORD2=%x\nLK_CP_HOOK_MAX=%u\n", c.addr2, c.orig2, c.patch2,
           (unsigned)LK_CP_HOOK_MAX);
    return argc < 2;
}
"""
    (tmp_path / "conf.c").write_text(code, encoding="utf-8")
    exe = tmp_path / "conf.exe"
    extra = os.environ.get("N3_TEST_CFLAGS", "").split()
    subprocess.run([compiler, "-O1", *extra, "-Wno-unused-function", "-I", ROOT, tmp_path / "conf.c", "-o", exe],
                   check=True, timeout=90)
    run = subprocess.run([exe, CONF], capture_output=True, text=True, timeout=30, check=True)
    lines = run.stdout.splitlines()
    assert lines[0] == "parsed=1 have2=1 sane=1", run.stdout
    got = dict(ln.split("=") for ln in lines[1:])
    assert {k: int(got[k], 16) for k in KEYS} == _plain_reading()
    # the hook the file points at fits the room the loader allows for it
    hook = ROOT.parent / "prebuilt" / "analog" / "s2_cp_hook_n3.bin"
    assert 0 < hook.stat().st_size <= int(got["LK_CP_HOOK_MAX"])


def test_the_shell_fallback_reads_the_shipped_file(tmp_path: Path) -> None:
    shell = _posix_shell()
    rf = (ROOT / "s2_rf_switch.sh").read_text(encoding="utf-8")
    funcs = rf[rf.index("is_hex_token() {"):rf.index("\ntrap 'cleanup_all' EXIT")]
    assert "load_hex_conf() {" in funcs
    shutil.copyfile(CONF, tmp_path / "n3_cp_offsets.conf")  # the shipped bytes, unchanged
    script = funcs + "\nload_hex_conf ./n3_cp_offsets.conf || exit 3\n" + "".join(
        f'echo "{k}=${{{k}:-}}"\n' for k in KEYS)
    run = subprocess.run([shell, "-s"], input=script.encode(), cwd=tmp_path, capture_output=True, timeout=30)
    if os.name == "nt" and run.returncode == 0xC0000142:
        pytest.skip("Git Bash runtime could not initialize in this Windows environment")
    assert run.returncode == 0, run.stderr.decode()
    got = dict(ln.split("=", 1) for ln in run.stdout.decode().splitlines())
    assert all(got[k] for k in KEYS), got  # the last line has no line end and must still be read
    assert {k: int(got[k], 16) for k in KEYS} == _plain_reading()
