# SPDX-License-Identifier: GPL-3.0-or-later
"""The receiver and the renderer agree on the shared picture's memory layout.

The receiver (s2_sdr_daemon_n3.c) writes the picture with the layout in sdr/sdr_shm3.h. The renderer
(n3_analog_disp.c) may not include that header (THIRD_PARTY_NOTICES.md section 1.1), so it keeps its
own copy of both structs and of the constants. Its _Static_asserts pin only four offsets; a field
moved, resized or retyped anywhere else would make the renderer read the wrong bytes without any
build error. This test compiles both definitions side by side and compares every member.
"""

from __future__ import annotations

from pathlib import Path
import re
import shutil
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"
HEADER = ROOT / "sdr" / "sdr_shm3.h"
DISPLAY = ROOT / "n3_analog_disp.c"


def _strip_comments(text: str) -> str:
    return re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", "", text, flags=re.S))


def _struct(text: str, name: str) -> str:
    """The body of `typedef struct { ... } name;` (the last struct before that name)."""
    m = re.search(r"typedef struct \{((?:(?!typedef struct).)*?)\}\s*" + name + r"\s*;", text, re.S)
    assert m, f"typedef struct ... {name} not found"
    return m[1]


def _members(body: str) -> list[tuple[str, bool]]:
    """(name, is_array) of every member, in order."""
    out = []
    for decl in _strip_comments(body).split(";"):
        decl = re.sub(r"\[[^\]]*\]", "[]", decl.strip())
        if not decl:
            continue
        first, *rest = decl.split(",")
        for d in [first.split()[-1], *(r.strip() for r in rest)]:
            m = re.fullmatch(r"\*?(\w+)((?:\[\])*)", d)
            assert m, f"cannot read the member in {decl!r}"
            out.append((m[1], bool(m[2])))
    return out


def _defines(text: str) -> dict[str, int]:
    out = {}
    for name, value in re.findall(r"^#define\s+(\w+)\s+(0x[0-9a-fA-F]+|\d+)u?\b", _strip_comments(text), re.M):
        out[name] = int(value, 0)
    return out


def test_both_sides_declare_the_same_members_in_the_same_order() -> None:
    header, display = HEADER.read_text(encoding="utf-8"), DISPLAY.read_text(encoding="utf-8")
    for name in ("sdr_shm3_slot_t", "sdr_shm3_t"):
        assert _members(_struct(display, name)) == _members(_struct(header, name)), name


def test_both_sides_use_the_same_constants() -> None:
    header, display = _defines(HEADER.read_text(encoding="utf-8")), _defines(DISPLAY.read_text(encoding="utf-8"))
    shared = sorted(n for n in display if n.startswith(("SDR_SHM3_", "SHM3_")))
    assert len(shared) >= 8, shared  # the copy was found
    assert {n: display[n] for n in shared} == {n: header.get(n) for n in shared}


def test_every_member_has_the_same_offset_size_and_sign(tmp_path: Path) -> None:
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    display = DISPLAY.read_text(encoding="utf-8")
    copy = ("typedef struct {" + _struct(display, "sdr_shm3_slot_t") + "} disp_slot_t;\n"
            "typedef struct {" + _struct(display, "sdr_shm3_t").replace("sdr_shm3_slot_t", "disp_slot_t")
            + "} disp_shm_t;\n")
    checks = []
    for daemon_type, disp_type, body in (("sdr_shm3_slot_t", "disp_slot_t", _struct(display, "sdr_shm3_slot_t")),
                                          ("sdr_shm3_t", "disp_shm_t", _struct(display, "sdr_shm3_t"))):
        for member, is_array in _members(body):
            checks.append(f"SAME({daemon_type}, {disp_type}, {member});")
            if not is_array and member != "slot":
                checks.append(f"SIGN({daemon_type}, {disp_type}, {member});")
    code = r"""
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "sdr_shm3.h"
@COPY@
static int fails;
#define SAME(A, B, m) do { if (offsetof(A, m) != offsetof(B, m) || sizeof(((A *)0)->m) != sizeof(((B *)0)->m)) { \
    printf("FAIL %s.%s: offset %u/%u size %u/%u\n", #A, #m, (unsigned)offsetof(A, m), (unsigned)offsetof(B, m), \
           (unsigned)sizeof(((A *)0)->m), (unsigned)sizeof(((B *)0)->m)); fails++; } } while (0)
#define SIGN(A, B, m) do { if ((((__typeof__(((A *)0)->m))-1) < 0) != (((__typeof__(((B *)0)->m))-1) < 0)) { \
    printf("FAIL %s.%s: signedness differs\n", #A, #m); fails++; } } while (0)
int main(void)
{
    @CHECKS@
    if (sizeof(sdr_shm3_t) != sizeof(disp_shm_t) || sizeof(sdr_shm3_slot_t) != sizeof(disp_slot_t)) {
        printf("FAIL total size %u/%u\n", (unsigned)sizeof(sdr_shm3_t), (unsigned)sizeof(disp_shm_t)); fails++;
    }
    /* The slot being built is never the one shown now nor the one shown just before it. */
    unsigned active = 0, prev = 2;
    for (int i = 0; i < 9; i++) {
        unsigned build = sdr_shm3_next_slot(active);
        if (build >= SHM3_NSLOTS || build == active || build == prev) { printf("FAIL next slot %u\n", build); fails++; }
        prev = active;
        active = build;
    }
    printf(fails ? "shm layout: %d FAILED\n" : "shm layout: ALL PASS\n", fails);
    return fails != 0;
}
"""
    src = tmp_path / "shm_layout.c"
    src.write_text(code.replace("@COPY@", copy).replace("@CHECKS@", "\n    ".join(checks)), encoding="utf-8")
    exe = tmp_path / "shm_layout.exe"
    subprocess.run([compiler, "-O1", "-Wall", "-Werror", "-I", HEADER.parent, src, "-o", exe], check=True, timeout=90)
    run = subprocess.run([exe], capture_output=True, text=True, timeout=30)
    assert run.returncode == 0 and "ALL PASS" in run.stdout, run.stdout
    assert len(checks) > 40  # every member was compared
