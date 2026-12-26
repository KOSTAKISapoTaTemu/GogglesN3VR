# SPDX-License-Identifier: GPL-3.0-or-later
"""Output identity of the analog stack: tools/audit/golden/*.c against the hashes made from main (0c7eb48).

Every stage line ("<stage> <case> <fnv64> <extra>") must equal the stored one. An optimisation leaves them all alone;
a bug fix that moves one updates expected_*.txt in the same commit and names the lines in
docs/audit/2026-12-20-analog-audit.md. The default run covers the decoder at two CNRs (the full matrix:
N3_AUDIT_GOLDEN_FULL=1, about three minutes).

The decoder lines were made with MinGW gcc -O3 on x86-64 Windows. The generator uses the decoder's own libm-free
maths, but only that platform has been checked for every line, so elsewhere the decoder's noisy cases are reported
and not enforced.
"""
from __future__ import annotations

import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys

import pytest

REPO = Path(__file__).resolve().parents[1]
GOLD = REPO / "tools" / "audit" / "golden"
AN = REPO / "device" / "analog-sdr"
CVBS = ("cvbs", "cvbs_sync", "cvbs_line", "cvbs_field", "cvbs_yuv")


def _compiler() -> str:
    cc = shutil.which("gcc") or shutil.which("cc")
    if not cc:
        pytest.skip("Host C compiler unavailable")
    return cc


def _lines(text: str) -> dict[str, tuple[str, str]]:
    out = {}
    for ln in text.splitlines():
        parts = ln.split()
        if len(parts) == 4:
            out[f"{parts[0]} {parts[1]}"] = (parts[2], parts[3])
    return out


def _enforced(key: str) -> bool:
    if sys.platform == "win32" and platform.machine().lower() in ("amd64", "x86_64"):
        return True
    return not key.startswith("dec.") or "/cnr0/" in key


def _check(got_text: str, expected_file: str, subset: bool) -> None:
    got = _lines(got_text)
    want = _lines((GOLD / expected_file).read_text(encoding="utf-8"))
    assert got, "the harness printed nothing"
    if not subset:
        assert sorted(got) == sorted(want), "stage list differs from the stored corpus"
    missing = [k for k in got if k not in want]
    assert missing == [], f"cases not in {expected_file}: {missing[:5]}"
    moved = [f"{k}: {got[k]} != {want[k]}" for k in got if got[k] != want[k] and _enforced(k)]
    assert moved == [], f"{len(moved)} stage outputs differ from main:\n" + "\n".join(moved[:20])


def test_golden_receiver_side(tmp_path: Path) -> None:
    exe = tmp_path / "golden_sdr.exe"
    extra = os.environ.get("N3_TEST_CFLAGS", "").split()
    srcs = [GOLD / "golden_sdr.c", *[AN / "sdr" / "cvbs" / f"{n}.c" for n in CVBS]]
    subprocess.run([_compiler(), "-O3", *extra, "-I", REPO / "device/pc-display/include", "-I", AN, "-I", AN / "sdr",
                    *srcs, "-lm", "-o", exe], check=True, timeout=120)
    full = os.environ.get("N3_AUDIT_GOLDEN_FULL") == "1"
    run = subprocess.run([exe] + ([] if full else ["quick"]), cwd=tmp_path, capture_output=True, check=True,
                         timeout=1800 if (full or extra) else 300)
    _check(run.stdout.decode(), "expected_sdr.txt", subset=not full)


def test_golden_renderer_side(tmp_path: Path) -> None:
    exe = tmp_path / "golden_disp.exe"
    extra = os.environ.get("N3_TEST_CFLAGS", "").split()
    subprocess.run([_compiler(), "-O3", *extra, "-I", AN, GOLD / "golden_disp.c", "-o", exe], check=True, timeout=120)
    run = subprocess.run([exe], cwd=tmp_path, capture_output=True, check=True, timeout=300)
    _check(run.stdout.decode(), "expected_disp.txt", subset=False)


def test_golden_renderer_harness_holds_no_analg3n_code() -> None:
    """golden_disp.c stands in for n3_analog_disp.c, so it keeps the renderer's licence boundary."""
    from test_licenses import _from_analg3n, _with_includes  # type: ignore[import-not-found]

    files = _with_includes(GOLD / "golden_disp.c")
    assert len(files) > 3
    assert [str(p) for p in files if _from_analg3n(p)] == []
