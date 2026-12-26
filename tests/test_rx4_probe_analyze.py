# SPDX-License-Identifier: GPL-3.0-or-later
"""RX0/RX1 / 4-chain probe analyzer (tools/overnight/rx4/rx4_probe_analyze.py) on synthetic ring snapshots.

The analyzer has to tell the ring layout from the bytes alone (it has never been seen on the N3 for masks
other than 0x04 / 0x08 / 0x0c), find a VTX by its TV line rate, call a noise-only lane noise, and estimate
the SNR of a weak lane from its correlation with a strong one. The 4-chain kernel generator must keep
producing the four timing-model kernels the R&D note quotes."""

from __future__ import annotations

import importlib.util
import math
import random
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RX4 = ROOT / "tools" / "overnight" / "rx4"


def _load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


AZ = _load("rx4_probe_analyze", RX4 / "rx4_probe_analyze.py")
GEN = _load("gen_mca_kernels", RX4 / "gen_mca_kernels.py")

N = 4 * 8192
LINE = 15.36e6 / 15734.264          # NTSC line in samples at 15.36 MSPS


def vtx(n: int, amp: float, seed: int) -> list[complex]:
    """FM-modulated NTSC-like video (sync pulses, porch, a moving luma ramp) at 15.36 MSPS."""
    rnd = random.Random(seed)
    ph, out = rnd.uniform(0, 2 * math.pi), []
    for k in range(n):
        t = k % LINE
        v = -0.4 if t < 72 else (0.0 if t < 140 else 0.4 + 0.3 * math.sin(2 * math.pi * k / 317.0))
        ph += 2 * math.pi * 2.5e6 * v / 15.36e6
        out.append(amp * complex(math.cos(ph), math.sin(ph)))
    return out


def noise(n: int, sigma: float, seed: int) -> list[complex]:
    rnd = random.Random(seed)
    return [complex(rnd.gauss(0, sigma), rnd.gauss(0, sigma)) for _ in range(n)]


def add(*xs):
    return [sum(v) for v in zip(*xs)]


def q16(z):
    return [(max(-32768, min(32767, round(v.real))), max(-32768, min(32767, round(v.imag)))) for v in z]


def q8(z):
    return [(max(-128, min(127, round(v.real))), max(-128, min(127, round(v.imag)))) for v in z]


def pack(lanes, fmt: str) -> bytes:
    return b"".join(struct.pack("<" + fmt * len(lanes), *[c for lane in s for c in lane]) for s in zip(*lanes))


def test_one_vtx_lane_and_one_noise_lane_int16():
    a = add(vtx(N, 800, 1), noise(N, 30, 2))
    b = noise(N, 30, 3)
    r = AZ.analyze_bytes(pack([q16(a), q16(b)], "hh"))
    assert r["guess"] == "i16x2"
    l0, l1 = r["layouts"]["i16x2"]["lanes"]
    assert l0["video"] == "NTSC" and abs(l0["line_hz"] - 15734) < 0.03 * 15734
    assert l1["video"] == ""
    assert r["layouts"]["i16x2"]["pairs"]["0-1"]["weak_snr_db"] < -15


def test_weak_lane_snr_from_correlation():
    """A lane 26 dB below the strong one, under noise of the same power: SNR -3 dB, invisible to the line test."""
    s = vtx(N, 800, 4)
    a = add(s, noise(N, 30, 5))
    b = add([v * complex(0, 0.05) for v in s], noise(N, 40, 6))   # 40 counts: 1/20 of the strong lane, 90 deg off
    r = AZ.analyze_bytes(pack([q16(a), q16(b)], "hh"))
    pair = r["layouts"]["i16x2"]["pairs"]["0-1"]
    truth = 10 * math.log10(40 ** 2 / (2 * 40 ** 2))
    assert abs(pair["weak_snr_db"] - truth) < 1.5
    assert pair["lag"] == 0


def test_lag_between_lanes_is_found():
    s = vtx(N + 2, 600, 7)
    a = add(s[2:], noise(N, 20, 8))
    b = add(s[:N], noise(N, 20, 9))                              # b is 2 samples late
    r = AZ.analyze_bytes(pack([q16(a), q16(b)], "hh"))
    assert r["layouts"]["i16x2"]["pairs"]["0-1"]["lag"] == 2
    assert r["layouts"]["i16x2"]["pairs"]["0-1"]["rho"] > 0.9


def test_int8_four_lane_layout():
    lanes = [add(vtx(N, 45, 10), noise(N, 3, 11)), add(vtx(N, 30, 12), noise(N, 3, 13)),
             noise(N, 3, 14), noise(N, 3, 15)]
    r = AZ.analyze_bytes(pack([q8(z) for z in lanes], "bb"))
    assert r["guess"] == "i8x4"
    v = [s["video"] for s in r["layouts"]["i8x4"]["lanes"]]
    assert v == ["NTSC", "NTSC", "", ""]


def test_duplicated_sixteen_byte_layout():
    a = add(vtx(N, 700, 16), noise(N, 25, 17))
    b = add(vtx(N, 500, 18), noise(N, 25, 19))
    A, B = q16(a), q16(b)
    data = b"".join(struct.pack("<8h", *A[k], *B[k - 1], *A[k], *B[k]) for k in range(1, N))
    r = AZ.analyze_bytes(data)
    assert r["guess"] == "i16dup"
    assert [s["video"] for s in r["layouts"]["i16dup"]["lanes"]] == ["NTSC", "NTSC"]


def test_empty_capture_is_reported(tmp_path, capsys):
    (tmp_path / "cap_m1_on1.iq").write_bytes(b"")
    assert AZ.main([str(tmp_path)]) == 0
    assert "EMPTY" in capsys.readouterr().out


def test_kernel_generator_writes_four_kernels(tmp_path):
    out = tmp_path / "k"
    for name, make in GEN.KERNELS.items():
        out.mkdir(exist_ok=True)
        (out / f"mca_{name}.s").write_text(make())
    names = sorted(p.stem for p in out.glob("*.s"))
    assert names == ["mca_v1_i8x4_if", "mca_v2_i8x4", "mca_v3_i16x4_if", "mca_v4_pair_i8"]
    for p in out.glob("*.s"):
        body = p.read_text()
        assert body.count("ldrb.w r2, [r11, r2]") == 4      # one atan2 table step a sample, 4 samples a turn
        assert body.count("it lo") == body.count("ldrlo")
