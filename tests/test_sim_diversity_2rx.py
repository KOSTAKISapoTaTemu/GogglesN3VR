# SPDX-License-Identifier: GPL-3.0-or-later
"""Goal 2 offline models (overnight 2026-12-20): two-antenna combining (tools/overnight/sim_diversity_2rx.py),
the dup=1 path-alignment pre-arm (tools/overnight/sim_dup1_prearm.py, path_prearm_check.c).

The CP interpreter in sim_diversity_2rx.py must agree bit for bit with the cp_demod_asm interpreter of
test_batch2_rate30.py; the coherent body must collapse to mode 0 when its weight is 0; the combining laws must
match the shipped sources they model."""

from __future__ import annotations

import cmath
import importlib.util
import math
import random
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools" / "overnight"
SDR = ROOT / "device" / "analog-sdr"


def _load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod   # dataclasses look their module up while the file runs
    spec.loader.exec_module(mod)
    return mod


@pytest.fixture(scope="module")
def sim():
    return _load("sim_diversity_2rx", TOOLS / "sim_diversity_2rx.py")


@pytest.fixture(scope="module")
def dup():
    return _load("sim_dup1_prearm", TOOLS / "sim_dup1_prearm.py")


@pytest.fixture(scope="module")
def rate30():
    return _load("test_batch2_rate30_ref", ROOT / "tests" / "test_batch2_rate30.py")


def test_new_tools_carry_the_gpl_header() -> None:
    for name in ("sim_diversity_2rx.py", "sim_dup1_prearm.py", "path_prearm_check.c"):
        head = (TOOLS / name).read_text(encoding="utf-8")[:400]
        assert "SPDX-License-Identifier: GPL-3.0-or-later" in head, name


# ---------------------------------------------------------------------------------------------------------------
# CP Cortex-M7 bodies

def _rings(sim, n: int = 256, theta: float = 1.1, seed: int = 3, noise: float = 60.0):
    """Branch B is A's FM signal at 0.7 amplitude, rotated by -theta; both carry independent noise."""
    rng = random.Random(seed)

    def iq(z: complex) -> int:
        return sim._pack(int(round(z.real)), int(round(z.imag)))

    ph, clean, a, b = 0.0, [], [], []
    for k in range(n):
        ph += 0.9 * math.sin(k / 7.0)
        z = 900 * cmath.exp(1j * ph)
        clean.append(z)
        a.append(z + complex(rng.gauss(0, noise), rng.gauss(0, noise)))
        b.append(0.7 * z * cmath.exp(-1j * theta) + complex(rng.gauss(0, noise), rng.gauss(0, noise)))
    dual = [w for u, v in zip(a, b) for w in (iq(u), iq(v))]
    single = [w for u in a for w in (iq(u), 0)]
    return clean, b, dual, single


def test_mode1_body_is_extracted_from_the_shipped_hook(sim) -> None:
    src = sim.CP_SRC.read_text(encoding="utf-8")
    shipped = sim.mode1_body(src, calls=True)
    # four samples per turn, each through the shared step helper (one `bl 80f` per sample)
    assert sum(1 for ln in shipped if ln.split()[:2] == ["bl", "80f"]) == 4
    assert not any(ln.startswith("clz") for ln in shipped)
    step = sim.helper_lines(src)
    assert step == sim.step64_lines(src, "r3")    # the helper is exactly CP_STEP64 with r3 as temp
    body = sim.mode1_body()
    insns = [ln for ln in body if not ln.endswith(":")]
    assert len(insns) == 127                      # 4 x (16-instruction step + lr into r14 + its save) + 55
    assert sum(1 for ln in insns if ln.startswith("clz")) == 4
    assert any(ln.startswith("smlsdx") for ln in insns) and any(ln.startswith("smlad") for ln in insns)


def test_helper_calls_clobber_what_the_core_clobbers(sim, rate30) -> None:
    """expand_calls() writes lr into r14 and [sp, #32] like the core: a body that kept outw in [sp, #32] across a
    call would emit lr instead of the FM byte. The shipped mode 1 does not, so it still matches the reference."""
    _, _, dual, _ = _rings(sim)
    st = [1, 1, 0, 0, 0, 0, 0, 0]
    turns = len(dual) // 8
    src = sim.CP_SRC.read_text(encoding="utf-8")
    shipped = sim.mode1_body(src, calls=True)
    i = shipped.index("str     r2,  [sp, #32]")      # outw = y0, written after the first call returns
    j = next(k for k in range(i + 1, len(shipped)) if shipped[k].split()[:2] == ["bl", "80f"])
    broken = shipped[:i] + shipped[i + 1:j + 1] + [shipped[i]] + shipped[j + 1:]   # store before the next call
    ok = sim.run_body(sim.expand_calls(shipped, src), dual, turns, st, sim.cp_lut64())[0]
    bad = sim.run_body(sim.expand_calls(broken, src), dual, turns, st, sim.cp_lut64())[0]
    assert ok == rate30.run_kernel(dual, turns, st, 1)[0]
    assert bad != ok


def test_coherent_body_in_call_form_runs_as_the_inline_one(sim) -> None:
    _, _, dual, single = _rings(sim)
    src, lut = sim.CP_SRC.read_text(encoding="utf-8"), sim.cp_lut64()
    for q in (14, 15):
        calls = sim.coherent_body(src, q, calls=True)
        assert sum(1 for ln in calls if ln.split()[:2] == ["bl", "80f"]) == 4
        for words in (single, dual):
            st = [1, 1, 0, 0, 0, 0, 0, sim._pack(20000, -9000)]
            inline = sim.run_body(sim.coherent_body(src, q), words, len(words) // 8, st, lut)
            called = sim.run_body(sim.expand_calls(calls, src), words, len(words) // 8, st, lut)
            assert called == inline


@pytest.mark.parametrize("mode", [0, 1])
def test_interpreter_matches_cp_demod_asm(sim, rate30, mode: int) -> None:
    _, _, dual, single = _rings(sim)
    words = dual if mode == 1 else single
    st = [1, 1, 0, 0, 0, 0, 0, 0]
    o_ref, st_ref, _ = rate30.run_kernel(words, len(words) // 8, st, mode)
    o_me, st_me = sim.run_body(sim.mode1_body(), words, len(words) // 8, st, sim.cp_lut64())
    assert o_me == o_ref
    assert st_me == st_ref[:8]


def test_coherent_body_with_zero_weight_is_mode0(sim, rate30) -> None:
    """w = 0 leaves branch A alone: same bytes as the shipped single-antenna kernel, on both ring layouts."""
    _, _, dual, single = _rings(sim)
    st = [1, 1, 0, 0, 0, 0, 0, 0]
    o0, _, _ = rate30.run_kernel(single, len(single) // 8, st, 0)
    lut = sim.cp_lut64()
    for words in (single, dual):
        oc, stc = sim.run_body(sim.coherent_body(q=15), words, len(words) // 8, st, lut)
        assert oc == o0
        assert stc[7] == 0


def test_coherent_body_combines_with_the_right_rotation(sim) -> None:
    """Against the clean FM signal: the right weight beats one antenna, the opposite weight is worst."""
    theta = 1.1
    clean, _, dual, single = _rings(sim, theta=theta, noise=250.0)
    lut, st = sim.cp_lut64(), [1, 1, 0, 0, 0, 0, 0, 0]
    turns = len(dual) // 8

    def w(sign: float) -> int:
        return sim._pack(int(sign * 32767 * 0.7 * math.cos(theta)), int(sign * 32767 * 0.7 * math.sin(theta)))

    filt = [(x + y) / 2 for x, y in zip(clean, [clean[0]] + clean[:-1])]
    ref = [round(cmath.phase(u * v.conjugate()) * 127 / math.pi) for u, v in zip(filt[1:], filt[:-1])]

    def err(out: bytes) -> float:
        x = [((v + 128) % 256) - 128 for v in out][1:]
        return sum(abs(((p - r) + 128) % 256 - 128) for p, r in zip(x[2:], ref[2:])) / len(ref)

    e_single = err(sim.run_body(sim.coherent_body(q=15), single, turns, st, lut)[0])
    o_good, st_good = sim.run_body(sim.coherent_body(q=15), dual, turns, st[:7] + [w(1.0)], lut)
    e_bad = err(sim.run_body(sim.coherent_body(q=15), dual, turns, st[:7] + [w(-1.0)], lut)[0])
    assert st_good[7] == w(1.0)                   # the AP-written weight survives the job
    assert err(o_good) < e_single < e_bad


def test_cost_model_q15_fits_the_cp_itcm(sim) -> None:
    for tool in ("llvm-mca", "arm-none-eabi-as", "arm-none-eabi-objcopy"):
        if not sim._tool(tool):
            pytest.skip(f"{tool} not installed")
    r = sim.cost_model()
    assert r["mode1_bytes"] == 220                # the shipped loop with its four `bl 80f`, helper not included
    # The Q15 body in the same call form must fit the CP ITCM that is still free (6,912 B, linker script)
    cp_free = 6912 - (SDR.parent / "prebuilt" / "analog" / "s2_cp_hook_n3.bin").stat().st_size
    assert 0 <= cp_free <= 8
    assert r["coh_q15_delta_bytes"] <= cp_free
    assert r["coh_q15_bytes"] < r["coh_q14_bytes"]
    assert r["coh_q15_mca"] == pytest.approx(r["mode1_mca"], abs=0.05)
    assert r["coh_q14_delta_bytes"] > 8           # the Q14 rotate does not fit


# ---------------------------------------------------------------------------------------------------------------
# Combining laws and their conventions

def test_cnr_convention_matches_test_cvbs(sim) -> None:
    """Carrier 1, complex noise power 10^(-CNR/10) per sample at 15.36 MSPS, as in test_cvbs.c."""
    for cnr in (4.0, 8.0, 14.0):
        *_, noise = sim.make_branches(sim.Params(cnr_db=cnr, samples=1024))
        assert noise == pytest.approx(10.0 ** (-cnr / 10.0))
    assert sim.FS == 15.36e6


def test_egc_q4_mirrors_burst_pack_fm_dual(sim) -> None:
    src = (SDR / "s2_ap_hook.c").read_text(encoding="utf-8")
    assert "if (ea_ema >= (eb_ema << 1)) {" in src and "} else if (eb_ema >= (ea_ema << 1)) {" in src
    # 6 dB static imbalance: energy ratio 4 >= 2, so the AP law always selects A and equals one antenna
    p = sim.Params(cnr_db=6.0, imbalance_db=6.0, samples=16384, methods=("single", "egc_q4"))
    r = sim.run_point(p)
    assert r["egc_q4"]["click_pct"] == pytest.approx(r["single"]["click_pct"])


def test_two_antennas_beat_one_at_equal_branches(sim) -> None:
    p = sim.Params(cnr_db=5.0, samples=16384, methods=("single", "diff", "mrc", "mrc_q15"))
    r = sim.run_point(p)
    for m in ("diff", "mrc", "mrc_q15"):
        assert r[m]["click_pct"] < 0.3 * r["single"]["click_pct"], m
        assert r[m]["snr_db"] > r["single"]["snr_db"] + 2.0, m
    assert r["mrc"]["snr_db"] > r["diff"]["snr_db"]     # coherent: less grain above threshold


def test_threshold_interpolation(sim) -> None:
    assert sim.threshold([4, 6], [1.0, 0.01]) == pytest.approx(5.0)
    assert sim.threshold([4, 6], [0.05, 0.01]) == float("-inf")
    assert math.isnan(sim.threshold([4, 6], [1.0, 0.5]))


# ---------------------------------------------------------------------------------------------------------------
# dup=1 start: path alignment armed before the first tune

def test_prearm_removes_the_dup1_heal_and_keeps_the_first_window(dup) -> None:
    shipped = dup.summary("shipped", n=3000)
    prearm = dup.summary("prearm", n=3000)
    assert shipped["lost_blocks_per_start"] > 50
    assert prearm["lost_blocks_per_start"] == 0
    assert prearm["hold_windows_per_start"] == pytest.approx(1.0)
    assert prearm["first_open_ms_max"] == pytest.approx(shipped["first_open_ms_max"], abs=0.01)
    assert prearm["first_margin_ms_min"] == pytest.approx(shipped["first_margin_ms_min"], abs=0.01)
    assert prearm["first_open_ms_max"] < dup.PHY_PERIOD    # inside DJI's phy_arg_1 gap (AR 35.4)


def test_prearm_with_no_valid_result_is_the_shipped_start(dup) -> None:
    a = dup.summary("shipped", n=2000, q_valid=0.0)
    b = dup.summary("prearm", n=2000, q_valid=0.0)
    assert a["lost_blocks_per_start"] == pytest.approx(b["lost_blocks_per_start"])
    assert a["hold_windows_per_start"] == pytest.approx(b["hold_windows_per_start"])


def test_prearm_never_writes_for_one_antenna(dup) -> None:
    assert dup.summary("prearm", n=2000, dual=False)["pa_writes_single_ant"] == 0


def test_path_prearm_check_c(tmp_path: Path) -> None:
    cc = shutil.which("gcc") or shutil.which("clang")
    if cc is None:
        pytest.skip("no host C compiler")
    exe = tmp_path / ("prearm.exe" if sys.platform == "win32" else "prearm")
    subprocess.run([cc, "-O2", "-Wall", "-I", str(SDR / "sdr"), str(TOOLS / "path_prearm_check.c"), "-lm",
                    "-o", str(exe)], check=True, capture_output=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stdout + r.stderr
    assert "ALL PASS" in r.stdout
