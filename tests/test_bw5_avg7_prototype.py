# SPDX-License-Identifier: GPL-3.0-or-later
"""Candidate 20 MHz CP kernel "mode 7" (tools/overnight/cp_mode7_avg.inc), not in the shipped CP hook.

Mode 6 (lag-2) with a shadd16 pre-average of each sample pair. The loop is spliced into the hook's own
cp_demod_asm text and run in the Thumb-2 interpreter of test_batch2_rate30.py, so it is proven bit for bit
against its definition before anyone finds the ~360 B of CP ITCM it needs. Signal quality comes from
tools/overnight/lag2_variants.c on the sdr/test_n3_lag2.c signal."""
from __future__ import annotations

import importlib.util
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

TESTS = Path(__file__).resolve().parent
ROOT = TESTS.parent
INC = ROOT / "tools" / "overnight" / "cp_mode7_avg.inc"


def _load_rate30():
    spec = importlib.util.spec_from_file_location("rate30_for_avg7", TESTS / "test_batch2_rate30.py")
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


R = _load_rate30()


def _parse(lines: list[str]) -> list[tuple[str, list[str]]]:
    out = []
    for line in lines:
        op, _, rest = line.strip().partition(" ")
        out.append((op, [a.strip() for a in re.findall(r"\{[^}]*\}|\[[^\]]*\]|[^,\s][^,]*", rest)]))
    return out


def _with_mode7():
    code, labels = R.KERNEL
    p60, p61, p90 = labels["60"][0], labels["61"][0], labels["90"][0]
    first = next(k for k in range(p61, len(code)) if code[k][0] == "shsub16")
    back = next(k for k in range(p61, len(code)) if code[k][0] == "bne.w")
    step6 = code[first:back]                       # shsub16 .. cmp r1, r2 of the shipped mode 6
    text = [ln for ln in INC.read_text(encoding="utf-8").splitlines() if ln.strip() and not ln.startswith("@")]
    block: list[tuple[str, list[str]]] = []
    own: dict[str, int] = {}
    for ln in text:
        if re.fullmatch(r"\d+:", ln.strip()):
            own[ln.strip()[:-1]] = len(block)
        elif ln.strip() == "STEP6":
            block += step6
        else:
            block += _parse([ln])
    # mode 5 ends in "b.w 90f" and mode 6 falls through into 90, so the block goes in front of label 60,
    # which now starts with the dispatch: mode >= 6 reaches it through "bhi.w 60f"
    dispatch = _parse(["cmp r4, #7", "beq.w 70b"])
    # the shipped dispatch sends mode > 6 to "85:" (mode 8, 20 MHz I/Q, or on to the QUAD mode 7 at 70); this
    # candidate takes the number 7 itself, so its bhi goes to the nearest 70 again, which is the spliced one
    hi = [k for k in range(p60) if code[k] == ("bhi.w", ["85f"])]
    assert len(hi) == 1
    code = code[:hi[0]] + [("bhi.w", ["70f"])] + code[hi[0] + 1:]
    new = code[:p60] + block + dispatch + code[p60:]
    lab: dict[str, list[int]] = {}
    for name, pos in labels.items():
        lab[name] = [p if p < p60 else p + len(block) + (0 if name == "60" else len(dispatch)) for p in pos]
    for name, p in own.items():
        lab.setdefault(name, []).append(p60 + p)
    assert p90 > p60
    return new, lab


MODE7 = _with_mode7()


def reference(raw: list[int], state: list[int]) -> tuple[bytes, list[int]]:
    """Definition: the 15.36 MSPS discriminator (mode 0, no IF filter) on shadd16(z[2k], z[2k+1])."""
    avg = [R.avg(raw[2 * k], raw[2 * k + 1]) for k in range(len(raw) // 2)]
    out, st, _ = R.run_kernel(R.ring(avg), len(avg) // 4, state, 0, R.NO_FILTER)
    return out, st


@pytest.mark.parametrize("amp,thr", [(1500, 0), (300, 2000), (30000, 131072), (6, 100)])
def test_mode7_is_the_discriminator_on_pair_averages(amp: int, thr: int) -> None:
    raw = R.fm_signal(2048, amp, amp + 3)
    state = list(R.RESET)
    state[3], state[5] = R.pack(40, -25), thr
    want, want_st = reference(raw, state)
    got, got_st, _ = R.run_kernel(R.ring(raw), 1024 // 2, state, 7, MODE7)
    assert len(got) == 1024 and got == want
    assert [got_st[i] for i in (0, 2)] == [want_st[i] for i in (0, 2)]


def test_mode7_extreme_words_and_job_split() -> None:
    import random
    rng = random.Random(17)
    raw = [rng.choice([0x7FFF7FFF, 0x80008000, 0x7FFF8000, 0, rng.getrandbits(32)]) for _ in range(512)]
    state = list(R.RESET)
    state[3] = R.pack(-300, 211)
    assert R.run_kernel(R.ring(raw), 128, state, 7, MODE7)[0] == reference(raw, state)[0]
    sig = R.fm_signal(1024, 900, 3)
    whole, st_whole, _ = R.run_kernel(R.ring(sig), 256, R.RESET, 7, MODE7)
    a, mid, _ = R.run_kernel(R.ring(sig[:392]), 98, R.RESET, 7, MODE7)
    b, st_b, _ = R.run_kernel(R.ring(sig[392:]), 158, mid, 7, MODE7)
    assert a + b == whole and st_b == st_whole


def test_shipped_modes_unchanged_by_the_splice() -> None:
    words = R.ring(R.fm_signal(512, 1100, 9))
    for mode, groups in ((0, 64), (6, 128), (3, 32)):
        assert R.run_kernel(words, groups, R.RESET, mode, MODE7)[:2] == R.run_kernel(words, groups, R.RESET, mode)[:2]


def test_mode7_costs_two_instructions_per_output_more_than_mode6() -> None:
    n = 256
    words = R.ring(R.fm_signal(2 * n, 900, 1))
    per6 = R.run_kernel(words, n // 2, R.RESET, 6, MODE7)[2] / n
    per7 = R.run_kernel(words, n // 2, R.RESET, 7, MODE7)[2] / n
    assert 1.9 < per7 - per6 < 2.2   # +4 ldr +4 shadd16 per 4 outputs (+2 dispatch per job)


def test_pair_average_quarters_the_6db_clicks(tmp_path: Path) -> None:
    gcc = shutil.which("gcc") or shutil.which("cc")
    if not gcc:
        pytest.skip("no host C compiler")
    assert gcc is not None
    lut, exe = tmp_path / "lut.bin", tmp_path / "lag2v.exe"
    lut.write_bytes(bytes(v & 0xFF for v in R.LUT))
    subprocess.run([gcc, "-O2", "-I", str(ROOT / "device" / "analog-sdr" / "sdr"), str(ROOT / "tools" / "overnight" /
                    "lag2_variants.c"), "-lm", "-o", str(exe)], check=True, timeout=90)
    out = subprocess.run([str(exe), str(lut)], check=True, capture_output=True, text=True, timeout=180).stdout
    rows = {int(m[1]): [int(x) for x in m[2].split()[4:8]] for m in re.finditer(r"^\s*(\d+) dB\s+(.*)$", out, re.M)}
    lag2, avg = rows[6][0], rows[6][1]
    assert avg * 4 < lag2, out
    assert rows[9][1] <= rows[9][0] and rows[3][1] < rows[3][0]
    burst = {m[1]: float(m[2]) for m in re.finditer(r"^\s+(\w+)\s+sync\s+[\d.]+ burst\s+([\d.]+)", out, re.M)}
    assert burst["avg"] > 9.0 and burst["lag2"] > burst["avg"]   # still well above 10 MHz's 7.68
