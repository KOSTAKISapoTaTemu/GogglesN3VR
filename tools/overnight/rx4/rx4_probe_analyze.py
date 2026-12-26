# SPDX-License-Identifier: GPL-3.0-or-later
"""Analyze `capture <hexmask>` ring snapshots from the RX0/RX1 / 4-chain probe (DJI Goggles N3).

Offline, read-only: reads files pulled from /data/local/tmp/odji/ and prints what they show. It
never talks to the goggles.

The shipped daemon's `capture <hexmask>` writes one SHARERAM ring snapshot (CMD_IQ_CAPTURE, RXDFE
post-filter, 15.36 MSPS at 10 MHz) to capture_<MHz>MHz.iq. Pull each one right after it is taken
and name it cap_m<hexmask>_<tag>.iq (for example cap_m5_on1.iq). The ring layout for masks other
than 0x04 / 0x08 / 0x0c has never been seen on the N3, so every file is read under each layout
below and the evidence is printed for all of them:

  i16x2   8 B a sample: word0 = lane 0, word1 = lane 1 (I, Q int16)  - 0x04 / 0x08 / 0x0c on the N3
  i16dup  16 B a sample: word0 = lane 0, word3 = lane 1               - DUAL "dup=1" (s2_cp_hook_n3.c mode 2)
  i16x4   16 B a sample: four int16 lanes                              - a 4-chain 16-bit layout, if any
  i8x4    8 B a sample: four (I8, Q8) lanes                            - the layout the G3 dump engine
                                                                          uses for 3- or 4-antenna masks

Per lane: share of zero samples, DC, RMS, lag-1 smoothness, and the FM line rate (autocorrelation of
the FM-demodulated signal near one TV line): a VTX shows a line period of 976 (NTSC) or 983 (PAL)
samples at 15.36 MSPS. Between lanes of one file: the complex correlation |rho| (best of +-8 sample
lags), and the SNR of the weaker lane that it implies, rho^2 / (1 - rho^2) when the other lane is
strong. That finds VTX energy far below what the line test can see.

Usage: python rx4_probe_analyze.py CAPTURE_DIR [--json OUT.json]
"""
from __future__ import annotations

import argparse
import array
import cmath
import json
import math
import re
import sys
from pathlib import Path

FS = 15.36e6
F_LINE = {"NTSC": 15734.264, "PAL": 15625.0}
DECIM = 8                    # FM output averaged over 8 samples before the line search
BLOCK = 8192                 # samples per analysis block (about 8 TV lines)
MAX_LAG = 8                  # +- lag search between lanes (path modes differ by whole samples)

LAYOUTS = {
    # name: (bytes per sample, element type, [(element offset of I, of Q) per lane])
    "i16x2": (8, "h", [(0, 1), (2, 3)]),
    "i16dup": (16, "h", [(0, 1), (6, 7)]),
    "i16x4": (16, "h", [(0, 1), (2, 3), (4, 5), (6, 7)]),
    "i8x4": (8, "b", [(0, 1), (2, 3), (4, 5), (6, 7)]),
}


def lanes_of(data: bytes, layout: str) -> list[list[complex]]:
    stride, typ, offs = LAYOUTS[layout]
    a = array.array(typ)
    a.frombytes(data[: len(data) - len(data) % stride])
    if sys.byteorder != "little":
        a.byteswap()
    per = stride // a.itemsize
    return [[complex(a[k + i], a[k + q]) for k in range(0, len(a), per)] for i, q in offs]


def hi_byte_small_frac(data: bytes) -> float:
    """Share of int16 halfwords whose top byte is a sign extension of a small value (|v| < 4096).

    Near 1.0 for genuine int16 I/Q at the N3's levels; much lower when the bytes are packed int8."""
    a = array.array("h")
    a.frombytes(data[: len(data) & ~1])
    n = min(len(a), 65536)
    return sum(1 for v in a[:n] if -4096 < v < 4096) / max(n, 1)


def repeat8_frac(data: bytes) -> float:
    """Share of 8-byte groups equal to the group before: high for a duplicated (dup=1) ring."""
    n = min(len(data) // 8, 65536)
    same = sum(1 for k in range(1, n) if data[8 * k: 8 * k + 8] == data[8 * k - 8: 8 * k])
    return same / max(n - 1, 1)


def _median(v: list[float]) -> float:
    s = sorted(v)
    return s[len(s) // 2] if s else 0.0


def _blocks(n: int, most: int = 6) -> list[tuple[int, int]]:
    """Up to `most` blocks spread over the capture: one ring seam or stale stretch spoils one block."""
    b = [(k, k + BLOCK) for k in range(0, n - BLOCK + 1, BLOCK)] or ([(0, n)] if n > 64 else [])
    step = max(1, len(b) // most)
    return b[::step][:most]


def line_search(z: list[complex]) -> tuple[float, float]:
    """(line rate in Hz at 15.36 MSPS, normalized autocorrelation) of the FM-demodulated lane."""
    d = [cmath.phase(z[n] * z[n - 1].conjugate()) if z[n] and z[n - 1] else 0.0 for n in range(1, len(z))]
    m = [sum(d[k: k + DECIM]) / DECIM for k in range(0, len(d) - DECIM + 1, DECIM)]
    if len(m) < 64:
        return 0.0, 0.0
    mu = sum(m) / len(m)
    m = [x - mu for x in m]
    e = sum(x * x for x in m) or 1.0
    best = (0.0, 0)
    lags = set()
    for f in F_LINE.values():
        for mult in (0.5, 1.0, 2.0):      # half or double: a layout with the wrong stride
            c = FS / f / DECIM * mult
            lags.update(range(int(c * 0.9), int(c * 1.1) + 1))
    for lag in sorted(lags):
        if lag >= len(m) // 2:
            continue
        r = sum(m[k] * m[k + lag] for k in range(len(m) - lag)) / e * len(m) / (len(m) - lag)
        if r > best[0]:
            best = (r, lag)
    r, lag = best
    return (FS / (lag * DECIM) if lag else 0.0), r


def lane_stats(z: list[complex]) -> dict:
    n = len(z)
    zero = sum(1 for v in z if v == 0) / max(n, 1)
    dc = sum(z) / max(n, 1)
    y = [v - dc for v in z]
    p = sum(abs(v) ** 2 for v in y) / max(n, 1)
    pk = max((max(abs(v.real), abs(v.imag)) for v in z), default=0.0)
    num = abs(sum(y[k] * y[k - 1].conjugate() for k in range(1, n)))
    rho1 = num / (p * (n - 1)) if p and n > 1 else 0.0
    rates, corrs = [], []
    for a, b in _blocks(n):
        f, r = line_search(z[a:b])
        rates.append(f)
        corrs.append(r)
    lr, lc = _median(rates), _median(corrs)
    std = min(F_LINE.items(), key=lambda kv: abs(kv[1] - lr))
    video = lc >= 0.3 and abs(lr - std[1]) <= 0.03 * std[1]
    return {
        "zero_frac": round(zero, 4), "dc_i": round(dc.real, 1), "dc_q": round(dc.imag, 1),
        "rms": round(math.sqrt(p), 2), "peak": int(pk), "rho1": round(rho1, 3),
        "line_hz": round(lr, 1), "line_corr": round(lc, 3),
        "video": (std[0] if video else ""),
    }


def pair_corr(a: list[complex], b: list[complex]) -> tuple[float, int]:
    """Best |rho| over +-MAX_LAG sample lags (median over blocks), and its lag (b later than a)."""
    da, db = sum(a) / len(a), sum(b) / len(b)
    a = [v - da for v in a]
    b = [v - db for v in b]
    out = []
    for s, e in _blocks(min(len(a), len(b)), 3):
        lo, hi = s + MAX_LAG, e - MAX_LAG
        ea = sum(abs(a[k]) ** 2 for k in range(lo, hi))
        best = (0.0, 0)
        for lag in range(-MAX_LAG, MAX_LAG + 1):
            eb = sum(abs(b[k + lag]) ** 2 for k in range(lo, hi))
            if ea <= 0 or eb <= 0:
                continue
            r = abs(sum(a[k] * b[k + lag].conjugate() for k in range(lo, hi))) / math.sqrt(ea * eb)
            if r > best[0]:
                best = (r, lag)
        out.append(best)
    if not out:
        return 0.0, 0
    out.sort()
    return out[len(out) // 2]


def snr_db_from_rho(rho: float) -> float:
    """SNR of the weaker lane implied by |rho| when the other lane is much stronger."""
    r2 = min(rho * rho, 0.999999)
    return 10 * math.log10(r2 / (1 - r2)) if r2 > 0 else -99.0


def analyze_bytes(data: bytes) -> dict:
    res = {"bytes": len(data), "hi_small": round(hi_byte_small_frac(data), 3),
           "repeat8": round(repeat8_frac(data), 3), "layouts": {}}
    for name in LAYOUTS:
        lanes = lanes_of(data, name)
        st = [lane_stats(z) for z in lanes]
        live = [i for i, s in enumerate(st) if s["zero_frac"] < 0.99 and s["rms"] > 0]
        pairs = {}
        for i in live:
            for j in live:
                if i < j:
                    r, lag = pair_corr(lanes[i], lanes[j])
                    pairs[f"{i}-{j}"] = {"rho": round(r, 4), "lag": lag, "weak_snr_db": round(snr_db_from_rho(r), 1)}
        # line structure at the right rate only: a wrong stride halves or doubles the line period
        score = sum(st[i]["line_corr"] for i in live if st[i]["video"]) / len(live) if live else 0.0
        res["layouts"][name] = {"lanes": st, "pairs": pairs, "score": round(score, 3)}
    res["guess"] = guess_layout(res)
    return res


def guess_layout(res: dict) -> str:
    """Packed int8 if the halfwords are not small sign-extended values; else the int16 layout whose
    live lanes show the clearest line structure (ties go to the shipped 8-byte layout)."""
    if res["hi_small"] < 0.8:
        return "i8x4"
    cands = ["i16x2", "i16dup", "i16x4"]          # in order of preference on a tie
    best = cands[0]
    for n in cands[1:]:
        if res["layouts"][n]["score"] > res["layouts"][best]["score"] + 0.05:
            best = n
    return best


NAME = re.compile(r"cap_m([0-9a-fA-F]{1,2})_(.+)\.iq$")


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Analyze RX0/RX1 / 4-chain probe captures")
    ap.add_argument("capdir", type=Path)
    ap.add_argument("--json", type=Path)
    args = ap.parse_args(argv)
    report = {}
    for p in sorted(args.capdir.glob("cap_m*.iq")):
        m = NAME.search(p.name)
        if not m:
            continue
        data = p.read_bytes()
        mask = int(m.group(1), 16)
        if not data:
            report[p.name] = {"mask": mask, "bytes": 0, "note": "empty: the DMA never armed for this mask"}
            print(f"{p.name}: mask 0x{mask:02x}  EMPTY (DMA never armed)")
            continue
        r = analyze_bytes(data)
        r["mask"] = mask
        report[p.name] = r
        g = r["guess"]
        print(f"\n{p.name}: mask 0x{mask:02x}  {r['bytes']} B  hi_small={r['hi_small']}  "
              f"repeat8={r['repeat8']}  layout guess: {g}")
        for name, L in r["layouts"].items():
            mark = "*" if name == g else " "
            print(f" {mark}{name:7s} score={L['score']}")
            for i, s in enumerate(L["lanes"]):
                print(f"     lane{i}: zero={s['zero_frac']:.3f} rms={s['rms']:9.1f} pk={s['peak']:6d} "
                      f"dc=({s['dc_i']:.0f},{s['dc_q']:.0f}) rho1={s['rho1']:.3f} "
                      f"line={s['line_hz']:8.1f} Hz r={s['line_corr']:.2f} {s['video']}")
            for k, v in L["pairs"].items():
                print(f"     pair {k}: |rho|={v['rho']:.4f} lag={v['lag']:+d} weak-lane SNR~{v['weak_snr_db']:+.1f} dB")
    if args.json:
        args.json.write_text(json.dumps(report, indent=1), newline="\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
