# SPDX-License-Identifier: GPL-3.0-or-later
"""Two-branch (ANT2 + ANT3) combining laws for the N3's FM-CVBS receiver, offline model (Goal 2.2a).

The N3's za530_lite runs two receive chains, RXDFE2 (ANT2) and RXDFE3 (ANT3). The shipped DUAL path
(CP mode 1, s2_cp_hook_n3.c) filters each branch with the [1,1]/2 IF filter and takes ONE angle of the summed
lag-1 products:

    diff   angle( a[k] a*[k-1] + b[k] b*[k-1] )             (post-detection differential combining,
                                                              each branch weighted by |z|^2, phase-free)

This model compares it, at the same per-branch CNR, against:

    mrc     coherent maximal-ratio: per job, c = sum a b* over probes, y = a + sqrt(Pb/Pa) e^{j arg c} b,
            then ONE IF filter and ONE lag-1 discriminator on y. Weights from total power (no noise estimate)
    mrc_q14 as mrc, the weight clamped to |w| <= 2 (Q14 in one packed register; CP body 18 B larger than mode 1)
    mrc_q15 as mrc, the weight clamped to |w| <= 1 (Q15; equal gain when B is the stronger branch). Its CP body is
            2 B larger than mode 1 (pkhtb asr #16 packs the rotated sample in one instruction), both calling the
            shared step helper (`bl 80f`) as the shipped mode 0/1 does; the CP hook has 4 B free
    egc     equal gain: y = a + e^{j arg c} b
    egc_q4  the AP fallback's law (burst_pack_fm_dual, 10.24 MSPS): pick a branch when it has twice the power,
            else a +/- b or a +/- jb, the quadrant of c
    sel     per job, the branch with more power, single-branch discriminator
    genie   coherent MRC with the true channel (upper bound)
    single  ANT2 alone (the stronger branch when the branches are unequal)

Signal: a CVBS-like FM baseband (sync, blank, random luma, 3.58 MHz chroma), peak deviation ~3.3 MHz, sampled at
15.36 MSPS; complex noise of power 10^(-CNR/10) per sample on each branch, as in sdr/cvbs/test_cvbs.c.
Channel per branch: static (constant amplitude, random phase), Rician K = 6 dB, or Rayleigh, independent
between branches, Jakes sum-of-sinusoids Doppler (default 580 Hz: 30 m/s at 5.8 GHz), branch B attenuated by
the imbalance. Jobs of 4,096 samples (the CP's typical job is 4,096-8,192, s2_ring_snap.h).

Metrics, against the noiseless discriminator output through the same IF filter:
    click %  share of output samples whose error is above pi/2 rad (a 2-pi phase slip shows as one such sample)
    SNRo     post-detection SNR after a [1 2 1]/4 video filter, dB
    thr      CNR where the click rate falls to 0.1 % (log-linear interpolation), dB

The CP's 6-bit atan2 LUT and its click blank are not modelled: they act the same on every law.

Run:  python tools/overnight/sim_diversity_2rx.py [--quick] [--seeds N] [--samples N]
"""
from __future__ import annotations

import argparse
import cmath
import math
import random
import re
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

FS = 15.36e6
TWO_PI = 2.0 * math.pi
METHODS = ("single", "sel", "diff", "egc_q4", "egc", "mrc", "mrc_q14", "mrc_q15", "genie")
CLICK_RAD = math.pi / 2.0
THR_CLICK_PCT = 0.1


@dataclass
class Params:
    cnr_db: float = 8.0           # per-branch mean CNR of branch A (carrier / noise in 15.36 MHz)
    imbalance_db: float = 0.0     # branch B mean power below A
    fading: str = "static"        # static | rician | rayleigh
    k_db: float = 6.0             # Rician K
    doppler_hz: float = 580.0
    samples: int = 65536
    job: int = 4096               # samples per CP job: one phase / weight / selection decision per job
    probe_step: int = 64          # the AP reads every 64th sample of a job for c, Pa, Pb (64 probes per job)
    fade_hold: int = 64           # channel held over 64 samples (4.2 us; 1/fd is ~1.7 ms)
    seed: int = 1
    methods: tuple = METHODS


# ---------------------------------------------------------------------------------------------------------------
# Signal and channel

def cvbs_codes(n: int, rng: random.Random) -> list[float]:
    """FM codes in the units of test_cvbs.c (phase step = pi * code / 127): sync -29, blank 0, white +54."""
    line = 64e-6 * FS                       # 983 samples per line
    sc = TWO_PI * 3.579545e6 / FS
    out = [0.0] * n
    luma = 0.4
    target = 0.4
    for k in range(n):
        t = k % int(line)
        if t < 72:                          # 4.7 us sync tip
            lvl = -0.45
        elif t < 160:                       # back porch + burst
            lvl = 0.0 + (0.15 * math.sin(sc * k) if t > 90 else 0.0)
        else:
            if k % 8 == 0 and rng.random() < 0.25:
                target = rng.random()
            luma += 0.35 * (target - luma)
            lvl = luma + 0.2 * math.sin(sc * k + 0.7) * (0.3 + 0.7 * luma)
        out[k] = 64.0 * lvl
    return out


def jakes(n_blocks: int, hold: int, fd: float, rng: random.Random, m: int = 8) -> list[complex]:
    """Unit-power Rayleigh process, one value per block of `hold` samples."""
    w = []
    for i in range(m):
        alpha = (TWO_PI * (i + 0.5)) / (4 * m) + rng.uniform(-0.1, 0.1)
        w.append((TWO_PI * fd * math.cos(alpha), rng.uniform(0, TWO_PI), rng.uniform(0, TWO_PI),
                  TWO_PI * fd * math.sin(alpha)))
    norm = 1.0 / math.sqrt(m)
    out = []
    dt = hold / FS
    for b in range(n_blocks):
        t = b * dt
        re = sum(math.cos(wc * t + p1) for wc, p1, _, _ in w)
        im = sum(math.sin(ws * t + p2) for _, _, p2, ws in w)
        out.append(complex(re, im) * norm)
    return out


def channel(p: Params, rng: random.Random, gain: float) -> list[complex]:
    nb = p.samples // p.fade_hold + 2
    theta = rng.uniform(0, TWO_PI)
    los = cmath.exp(1j * theta)
    if p.fading == "static":
        blocks = [los] * nb
    else:
        g = jakes(nb, p.fade_hold, p.doppler_hz, rng)
        if p.fading == "rayleigh":
            blocks = g
        else:
            k = 10.0 ** (p.k_db / 10.0)
            a, s = math.sqrt(k / (k + 1.0)), math.sqrt(1.0 / (k + 1.0))
            blocks = [a * los + s * x for x in g]
    out = []
    for h in blocks:
        out.extend([h * gain] * p.fade_hold)
    return out[: p.samples]


def make_branches(p: Params):
    rng = random.Random(p.seed * 7919 + int(p.cnr_db * 10) * 31 + int(p.imbalance_db * 10))
    codes = cvbs_codes(p.samples, random.Random(p.seed))
    k = math.pi / 127.0
    phi, s = 0.0, []
    for c in codes:
        phi += k * c
        s.append(cmath.exp(1j * phi))
    ha = channel(p, rng, 1.0)
    hb = channel(p, rng, 10.0 ** (-p.imbalance_db / 20.0))
    sig = math.sqrt(10.0 ** (-p.cnr_db / 10.0) / 2.0)
    g = rng.gauss
    a = [h * x + complex(g(0, sig), g(0, sig)) for h, x in zip(ha, s)]
    b = [h * x + complex(g(0, sig), g(0, sig)) for h, x in zip(hb, s)]
    return s, ha, hb, a, b, sig * sig * 2.0


# ---------------------------------------------------------------------------------------------------------------
# Combining laws

def if_filter(x: list[complex]) -> list[complex]:
    """The CP's [1,1]/2 IF filter (shadd16 of each sample with the one before)."""
    return [(x[0]) * 0.5] + [(u + v) * 0.5 for u, v in zip(x[1:], x[:-1])]


def disc(y: list[complex]) -> list[float]:
    return [0.0] + [cmath.phase(u * v.conjugate()) for u, v in zip(y[1:], y[:-1])]


def job_stats(a, b, j0, j1, step):
    c, pa, pb = 0j, 0.0, 0.0
    for k in range(j0, j1, step):
        c += a[k] * b[k].conjugate()
        pa += abs(a[k]) ** 2
        pb += abs(b[k]) ** 2
    n = max(1, len(range(j0, j1, step)))
    return c / n, pa / n, pb / n


def combine(method: str, p: Params, a, b, ha, hb) -> list[float]:
    n = len(a)
    if method == "single":
        return disc(if_filter(a))
    if method == "diff":
        fa, fb = if_filter(a), if_filter(b)
        return [0.0] + [cmath.phase(u * v.conjugate() + x * w.conjugate())
                        for u, v, x, w in zip(fa[1:], fa[:-1], fb[1:], fb[:-1])]
    if method == "sel":
        fa, fb = if_filter(a), if_filter(b)
        da, db = disc(fa), disc(fb)
        out = []
        for j0 in range(0, n, p.job):
            j1 = min(n, j0 + p.job)
            _, pa, pb = job_stats(a, b, j0, j1, p.probe_step)
            out.extend(da[j0:j1] if pa >= pb else db[j0:j1])
        return out
    y = [0j] * n
    for j0 in range(0, n, p.job):
        j1 = min(n, j0 + p.job)
        if method == "genie":
            wa_l = [h.conjugate() for h in ha[j0:j1]]
            wb_l = [h.conjugate() for h in hb[j0:j1]]
            for i, k in enumerate(range(j0, j1)):
                y[k] = wa_l[i] * a[k] + wb_l[i] * b[k]
            continue
        c, pa, pb = job_stats(a, b, j0, j1, p.probe_step)
        rot = c / abs(c) if abs(c) > 0 else 1.0
        if method == "egc":
            wa, wb = 1.0, rot
        elif method in ("mrc", "mrc_q14", "mrc_q15"):
            r = math.sqrt(pb / pa) if pa > 0 else 1.0
            if method == "mrc_q14":
                r = min(r, 2.0)
            elif method == "mrc_q15":
                r = min(r, 1.0)
            wa, wb = 1.0, r * rot
        elif method == "egc_q4":
            # burst_pack_fm_dual: mode 0 / 1 when one energy is twice the other, else the quadrant of c
            if pa >= 2.0 * pb:
                wa, wb = 1.0, 0.0
            elif pb >= 2.0 * pa:
                wa, wb = 0.0, 1.0
            else:
                if abs(c.real) >= abs(c.imag):
                    q = 1.0 if c.real >= 0 else -1.0
                else:
                    q = 1j if c.imag >= 0 else -1j
                wa, wb = 1.0, q
        else:
            raise ValueError(method)
        for k in range(j0, j1):
            y[k] = wa * a[k] + wb * b[k]
    return disc(if_filter(y))


# ---------------------------------------------------------------------------------------------------------------
# Metrics

def wrap(x: float) -> float:
    return (x + math.pi) % TWO_PI - math.pi


def score(d: list[float], ref: list[float]) -> dict:
    n = len(d)
    err = [wrap(u - v) for u, v in zip(d, ref)]
    clicks = sum(1 for e in err[4:] if abs(e) > CLICK_RAD)
    lp = [(err[k - 1] + 2.0 * err[k] + err[k + 1]) * 0.25 for k in range(4, n - 1)]
    mse = sum(e * e for e in lp) / max(1, len(lp))
    m = ref[4:]
    mu = sum(m) / len(m)
    pm = sum((x - mu) ** 2 for x in m) / len(m)
    return {"click_pct": 100.0 * clicks / max(1, n - 4), "snr_db": 10.0 * math.log10(pm / max(mse, 1e-30))}


def run_point(p: Params) -> dict:
    s, ha, hb, a, b, _ = make_branches(p)
    ref = disc(if_filter(s))
    return {m: score(combine(m, p, a, b, ha, hb), ref) for m in p.methods}


def mean_point(p: Params, seeds: int) -> dict:
    acc: dict = {}
    for sd in range(1, seeds + 1):
        q = Params(**{**p.__dict__, "seed": sd})
        r = run_point(q)
        for m, v in r.items():
            a = acc.setdefault(m, {"click_pct": 0.0, "snr_db": 0.0})
            a["click_pct"] += v["click_pct"] / seeds
            a["snr_db"] += v["snr_db"] / seeds
    return acc


def threshold(cnrs: list[float], clicks: list[float], target: float = THR_CLICK_PCT) -> float:
    """CNR where the click rate first falls to `target` %, log-linear between grid points; nan if never."""
    pts = list(zip(cnrs, clicks))
    for (c0, k0), (c1, k1) in zip(pts, pts[1:]):
        if k0 >= target >= k1:
            l0, l1 = math.log10(max(k0, 1e-6)), math.log10(max(k1, 1e-6))
            lt = math.log10(target)
            return c0 + (c1 - c0) * ((l0 - lt) / (l0 - l1) if l0 != l1 else 0.0)
    if pts and pts[0][1] <= target:
        return float("-inf")
    return float("nan")


# ---------------------------------------------------------------------------------------------------------------
# CP Cortex-M7 cost: the shipped mode-1 body against a coherent body (one rotate-and-add per sample)

ROOT = Path(__file__).resolve().parents[2]
CP_SRC = ROOT / "device" / "analog-sdr" / "s2_cp_hook_n3.c"

COHERENT_BODY = """
20:
pld     [r0, #128]
ldmia   r0!, {r3, r4, r5, r6, r7, r8, r9, r10}
ldr     r2,  [sp, #12]
shsub16 r3, r3, r2
shsub16 r5, r5, r2
shsub16 r7, r7, r2
shsub16 r9, r9, r2
ldr     r2,  [sp, #16]
{BSUB} r4, r4, r2
{BSUB} r6, r6, r2
{BSUB} r8, r8, r2
{BSUB} r10, r10, r2
ldr     r14, [sp, #28]
{ROTATE}
ldr     r14, [sp, #24]
str     r9,  [sp, #24]
shadd16 r9, r9, r7
shadd16 r7, r7, r5
shadd16 r5, r5, r3
shadd16 r3, r3, r14
ldr     r14, [sp, #0]
smuad   r2,  r3,  r14
smusdx  r12, r14, r3
{STEP_R6}
mov     r4,  r2
smuad   r2,  r5,  r3
smusdx  r12, r3,  r5
{STEP_R6}
orr.w   r4,  r4,  r2, lsl #8
smuad   r2,  r7,  r5
smusdx  r12, r5,  r7
{STEP_R6}
orr.w   r4,  r4,  r2, lsl #16
smuad   r2,  r9,  r7
smusdx  r12, r7,  r9
{STEP_R6}
orr.w   r4,  r4,  r2, lsl #24
str     r9,  [sp, #0]
str     r4,  [r1], #4
ldr     r2,  [sp, #36]
cmp     r1,  r2
bne.w   20b
"""


def _c_asm_strings(text: str) -> list[str]:
    return [m.group(1).replace("\\n\\t", "").replace("\\t", "").strip()
            for m in re.finditer(r'"((?:[^"\\]|\\.)*)"', text)]


def step64_lines(src: str, tmp: str) -> list[str]:
    m = re.search(r"#define CP_STEP64\(TMP\)(.*?)\n\n", src, re.S)
    if not m:
        raise RuntimeError("CP_STEP64 not found")
    body = m.group(1).replace('" TMP "', tmp)
    return [ln for ln in _c_asm_strings(body) if ln]


# Since the CP ITCM trade (ANALOG_RESEARCH 34.8) modes 0..5 call one shared CP_STEP64("r3") at label 80 with
# `bl 80f` instead of expanding it per sample. The helper parks lr at [sp, #32], runs the step with r3 as its temp
# and returns with `ldr pc, [sp, #32]`.
HELPER_RET = 0xA500_A500   # stands for the return address `bl` leaves in lr (r14); a Thumb-2 immediate, never data


def helper_lines(src: str) -> list[str]:
    """The shared step helper between `80:` and its return, checked against the call contract above."""
    start = src.index('"80:\\n\\t"')
    end = src.index('"ldr     pc,  [sp, #32]\\n\\t"', start)
    seg = src[start:end]
    lines: list[str] = []
    for raw in seg.splitlines():
        sm = re.search(r'CP_STEP64\("(r\d+)"\)', raw)
        if sm:
            if sm.group(1) != "r3":
                raise RuntimeError(f"helper temp is {sm.group(1)}, the bodies assume r3")
            lines.extend(step64_lines(src, "r3"))
            continue
        for st in _c_asm_strings(raw.split("/*")[0]):
            lines.extend(x.strip() for x in st.split("\\n") if x.strip())
    lines = [ln for ln in lines if ln and ln != "80:"]
    if not lines or lines[0].split() != ["str", "lr,", "[sp,", "#32]"]:
        raise RuntimeError(f"helper does not start by saving lr at [sp, #32]: {lines[:1]}")
    return lines[1:]


def expand_calls(body: list[str], src: str) -> list[str]:
    """`bl 80f` as the core runs it: lr gets the return address, the helper stores it at [sp, #32] (clobbering
    that slot) and runs CP_STEP64 with r3 as temp (clobbering r3, r14). So a body that kept anything live in r3,
    r14 or [sp, #32] across a call computes different bytes here, as on the goggles."""
    step = helper_lines(src)
    out: list[str] = []
    for ln in body:
        if ln.split()[:2] == ["bl", "80f"]:
            out += [f"mov     r14, #{HELPER_RET:#x}", "str     r14, [sp, #32]", *step]
        else:
            out.append(ln)
    return out


def mode1_body(src: str | None = None, calls: bool = False) -> list[str]:
    """The shipped mode 0/1 loop (label 20 to its bne), IF filter on (CP_NO_IF_LPF unset). Each `bl 80f` is
    expanded to what the core executes (expand_calls), or kept as written with calls=True (encoded size)."""
    src = src if src is not None else CP_SRC.read_text(encoding="utf-8")
    start = src.index('"20:\\n\\t"')
    end = src.index('"b.w     90f\\n\\t"', start)
    seg = src[start:end].replace("#ifndef CP_NO_IF_LPF", "").replace("#endif", "")
    out: list[str] = []
    for raw in seg.splitlines():
        sm = re.search(r'CP_STEP64\("(r\d+)"\)', raw)
        if sm:
            out.extend(step64_lines(src, sm.group(1)))
            continue
        code = raw.split("/*")[0]
        for s in _c_asm_strings(code):
            out.extend(x.strip() for x in s.split("\\n") if x.strip())
    out = [ln for ln in out if ln]
    return out if calls else expand_calls(out, src)


ROT_Q14 = """smusd   r2,  {B},  r14
smuadx  r12, {B},  r14
asr.w   r2,  r2,  #14
pkhbt   {B},  r2,  r12, lsl #2
shadd16 {A},  {A},  {B}"""

# b keeps its full scale (ssub16, not shsub16), so pkhtb's >> 16 makes w Q15 against the halved a. sadd16 (no
# halving): |a/2| + |w b/2| <= 32767 for |w| <= 1, and w = 0 leaves y = a/2, bit for bit mode 0's input
ROT_Q15 = """smusd   r2,  {B},  r14
smuadx  r12, {B},  r14
pkhtb   {B},  r12, r2, asr #16
sadd16  {A},  {A},  {B}"""


def coherent_body(src: str | None = None, q: int = 15, calls: bool = False) -> list[str]:
    """Mode-1 replacement: rotate-and-add B into A with w (packed wr | wi << 16 at state +0x1c, the slot of
    raw_prev_b, which this body no longer needs), then mode 0's IF filter and single discriminator.
    calls=False expands CP_STEP64 inline with r6 as temp. calls=True writes it as the shipped mode 0/1 does: `bl 80f`
    to the shared helper, a0 (r3) parked at [sp, #0] around the first call (prev_za is consumed by then, and the
    loop end rewrites the slot); expand_calls() turns that into what the core executes."""
    src = src if src is not None else CP_SRC.read_text(encoding="utf-8")
    rot_t = ROT_Q15 if q == 15 else ROT_Q14
    rot = "\n".join(rot_t.replace("{B}", b).replace("{A}", a)
                    for a, b in (("r3", "r4"), ("r5", "r6"), ("r7", "r8"), ("r9", "r10")))
    body = COHERENT_BODY.replace("{ROTATE}", rot).replace("{BSUB}", "ssub16 " if q == 15 else "shsub16")
    if calls:
        first = body.index("{STEP_R6}")
        body = (body[:first] + "str     r3,  [sp, #0]\nbl      80f\nldr     r3,  [sp, #0]"
                + body[first + len("{STEP_R6}"):]).replace("{STEP_R6}", "bl      80f")
    else:
        body = body.replace("{STEP_R6}", "\n".join(step64_lines(src, "r6")))
    return [ln.strip() for ln in body.splitlines() if ln.strip()]


def _tool(name: str) -> str | None:
    for cand in (shutil.which(name), shutil.which(name + ".exe"),
                 str(Path("C:/Program Files/LLVM/bin") / (name + ".exe"))):
        if cand and Path(cand).exists():
            return cand
    return None


def mca_cycles_per_sample(body: list[str], iters: int = 200) -> float | None:
    """llvm-mca Cortex-M7 cycles per sample (4 samples per turn), memory not modelled."""
    mca = _tool("llvm-mca")
    if not mca:
        return None
    asm = ".syntax unified\n.thumb\n" + "\n".join(ln for ln in body if not ln.endswith(":")) + "\n"
    asm = asm.replace("bne.w   20b", "").replace("bne.w 20b", "")
    with tempfile.TemporaryDirectory() as td:
        f = Path(td) / "body.s"
        f.write_text(asm, encoding="utf-8")
        r = subprocess.run([mca, "-mtriple=thumbv7em-none-eabi", "-mcpu=cortex-m7", f"-iterations={iters}",
                            "-skip-unsupported-instructions=lack-sched", str(f)], capture_output=True, text=True)
    m = re.search(r"Total Cycles:\s+(\d+)", r.stdout)
    return int(m.group(1)) / iters / 4.0 if m else None


def thumb_bytes(body: list[str]) -> int | None:
    """Encoded size of a loop body with arm-none-eabi-as (Cortex-M7, Thumb-2)."""
    as_ = _tool("arm-none-eabi-as")
    objcopy = _tool("arm-none-eabi-objcopy")
    if not as_ or not objcopy:
        return None
    # `bl 80f` resolves to the shared helper, which is not part of the body: an empty label after it
    asm = ".syntax unified\n.thumb\n.text\n" + "\n".join(body) + "\n" + ("80:\n" if any(
        ln.split()[:2] == ["bl", "80f"] for ln in body) else "")
    with tempfile.TemporaryDirectory() as td:
        s, o, b = Path(td) / "b.s", Path(td) / "b.o", Path(td) / "b.bin"
        s.write_text(asm, encoding="utf-8")
        if subprocess.run([as_, "-mcpu=cortex-m7", "-mthumb", "-o", str(o), str(s)], capture_output=True).returncode:
            return None
        subprocess.run([objcopy, "-O", "binary", "-j", ".text", str(o), str(b)], check=True)
        return b.stat().st_size


M32 = 0xFFFFFFFF


def _s16(v: int) -> int:
    v &= 0xFFFF
    return v - 0x10000 if v >> 15 else v


def _s32(v: int) -> int:
    v &= M32
    return v - (1 << 32) if v >> 31 else v


def _lanes(v: int) -> tuple[int, int]:
    return _s16(v), _s16(v >> 16)


def _pack(lo: int, hi: int) -> int:
    return (lo & 0xFFFF) | ((hi & 0xFFFF) << 16)


def cp_lut64(src: str | None = None) -> list[int]:
    src = src if src is not None else CP_SRC.read_text(encoding="utf-8")
    return [int(v) for v in re.findall(r"-?\d+", src.split("g_lut64[4096] = {")[1].split("};")[0])]


def run_body(body: list[str], words: list[int], turns: int, state: list[int], lut: list[int]) -> tuple[bytes, list[int]]:
    """Runs a mode 0/1-style loop body (4 samples per turn) for `turns` turns. Stack frame as in cp_demod_asm:
    sp + 0..28 mirror state words 0..7 (prev_za, prev_zb, prev_ang, dc_a, dc_b, click_thr, raw_prev_a, raw_prev_b),
    sp + 32 outw, sp + 36 end of dst. Returns the FM bytes and the 8 state words (cp_demod_asm writes the mirror
    back at its exit). Only the opcodes of these bodies are known; anything else raises."""
    code = []
    for ln in body:
        if ln.endswith(":"):
            continue
        op, _, rest = ln.partition(" ")
        code.append((op.replace(".w", ""), [a.strip() for a in re.findall(r"\{[^}]*\}|\[[^\]]*\]|[^,\s][^,]*", rest)]))
    regs = {f"r{i}": 0 for i in range(15)}
    stack = list(state[:8]) + [0, 0]
    out = bytearray()
    src_i = 0

    def val(args: list[str]) -> int:
        a = args[0]
        v = int(a[1:], 0) & M32 if a[0] == "#" else regs[a]
        if len(args) > 1:
            kind, amt = args[1].split()
            n = int(amt[1:])
            v = (_s32(v) >> n if kind == "asr" else v << n) & M32
        return v

    stack[9] = turns * 4
    for _ in range(turns):
        lo = False
        it = []
        for op, a in code:
            run = it.pop(0) if it else True
            if op == "it":
                it = [lo]
                continue
            if op in ("ldrlo",):
                op = "ldr"
            if not run:
                continue
            if op == "pld" or op.startswith("bne"):
                continue
            if op == "ldmia":
                for reg in a[1].strip("{}").split(","):
                    regs[reg.strip()] = words[src_i] & M32
                    src_i += 1
            elif op in ("ldr", "str", "ldrb"):
                m = re.fullmatch(r"\[(\w+)(?:,\s*(#?\w+))?\]", a[1])
                if m is None:
                    raise ValueError(f"address {a[1]}")
                base, idx = m[1], m[2] or "#0"
                off = int(idx[1:]) if idx[0] == "#" else regs[idx]
                if base == "r11":
                    regs[a[0]] = lut[off & 0xFFF] & 0xFF
                elif base == "sp":
                    if op == "ldr":
                        regs[a[0]] = stack[off // 4] & M32 if off != 36 else 0
                    else:
                        stack[off // 4] = regs[a[0]]
                else:
                    assert base == "r1" and op == "str" and a[2] == "#4", (op, a)
                    out += (regs[a[0]] & M32).to_bytes(4, "little")
            elif op in ("shadd16", "shsub16", "sadd16", "ssub16"):
                x, y = _lanes(regs[a[1]]), _lanes(regs[a[2]])
                g = 1 if "add" in op else -1
                sh = 1 if op.startswith("sh") else 0
                regs[a[0]] = _pack((x[0] + g * y[0]) >> sh, (x[1] + g * y[1]) >> sh)
            elif op in ("smuad", "smusdx", "smlad", "smlsdx", "smusd", "smuadx"):
                x, y = _lanes(regs[a[1]]), _lanes(regs[a[2]])
                v = {"smuad": x[0] * y[0] + x[1] * y[1], "smlad": x[0] * y[0] + x[1] * y[1],
                     "smusdx": x[0] * y[1] - x[1] * y[0], "smlsdx": x[0] * y[1] - x[1] * y[0],
                     "smusd": x[0] * y[0] - x[1] * y[1], "smuadx": x[0] * y[1] + x[1] * y[0]}[op]
                regs[a[0]] = (v + (regs[a[3]] if len(a) > 3 else 0)) & M32
            elif op == "pkhtb":
                regs[a[0]] = (regs[a[1]] & 0xFFFF0000) | (val(a[2:]) & 0xFFFF)
            elif op == "pkhbt":
                regs[a[0]] = (regs[a[1]] & 0xFFFF) | (val(a[2:]) & 0xFFFF0000)
            elif op == "cmp":
                lo = regs[a[0]] < val(a[1:])
            elif op == "clz":
                regs[a[0]] = 32 - regs[a[1]].bit_length()
            elif op == "bfi":
                lsb, w = int(a[2][1:]), int(a[3][1:])
                mask = ((1 << w) - 1) << lsb
                regs[a[0]] = regs[a[0]] & ~mask & M32 | (regs[a[1]] << lsb) & mask
            elif op == "mov":
                regs[a[0]] = val(a[1:])
            elif op == "asr" and a[2][0] != "#":
                regs[a[0]] = (_s32(regs[a[1]]) >> min(regs[a[2]] & 0xFF, 31)) & M32
            elif op == "asr":
                regs[a[0]] = (_s32(regs[a[1]]) >> int(a[2][1:])) & M32
            else:
                x, y = regs[a[1]], val(a[2:])
                regs[a[0]] = {"rsb": y - x, "eor": x ^ y, "orr": x | y, "and": x & y}[op] & M32
    return bytes(out), stack[:8]


def cost_model() -> dict:
    """Loop bodies only. The cycle estimate adds the model's difference to mode 1's goggles figure (28.36 cycles per
    sample, 8,192-sample jobs, ANALOG_RESEARCH 34.10): both bodies read the same 32 B line per turn."""
    src = CP_SRC.read_text(encoding="utf-8")
    # Sizes as encoded (each body calls the shared step helper like the shipped mode 0/1); cycles and instruction
    # counts on what the core executes, the helper expanded at every call.
    bodies = {"mode1": mode1_body(src, calls=True), "coh_q14": coherent_body(src, 14, calls=True),
              "coh_q15": coherent_body(src, 15, calls=True)}
    res: dict = {"mode1_measured": 28.36}
    for k, body in bodies.items():
        run = expand_calls(body, src)
        res[k + "_insns_per_4"] = sum(1 for ln in run if not ln.endswith(":"))
        res[k + "_mca"] = mca_cycles_per_sample(run)
        res[k + "_bytes"] = thumb_bytes(body)
    for k in ("coh_q14", "coh_q15"):
        if res[k + "_mca"] is not None and res["mode1_mca"] is not None:
            res[k + "_estimate"] = round(res["mode1_measured"] + res[k + "_mca"] - res["mode1_mca"], 2)
        if res[k + "_bytes"] is not None and res["mode1_bytes"] is not None:
            res[k + "_delta_bytes"] = res[k + "_bytes"] - res["mode1_bytes"]
    return res


# ---------------------------------------------------------------------------------------------------------------

def sweep(cnrs, imbalances, fadings, samples, seeds, methods=METHODS, doppler=580.0, job=4096, out=sys.stdout):
    table = {}
    for fad in fadings:
        for imb in imbalances:
            rows = {m: [] for m in methods}
            for cnr in cnrs:
                r = mean_point(Params(cnr_db=cnr, imbalance_db=imb, fading=fad, samples=samples,
                                      methods=tuple(methods), doppler_hz=doppler, job=job), seeds)
                for m in methods:
                    rows[m].append(r[m])
            table[(fad, imb)] = rows
            if out:
                print(f"\n## {fad}, imbalance {imb:g} dB, fd {doppler:g} Hz, job {job}, {samples} samples x {seeds} seeds",
                      file=out)
                print("method   " + " ".join(f"{c:>12g}" for c in cnrs) + "   thr(0.1%)", file=out)
                for m in methods:
                    cl = [v["click_pct"] for v in rows[m]]
                    thr = threshold(list(cnrs), cl)
                    cells = " ".join(f"{v['click_pct']:6.3f}/{v['snr_db']:5.1f}" for v in rows[m])
                    print(f"{m:8s} {cells}   {thr:6.2f}", file=out)
    return table


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Two-branch combining laws, offline model")
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--seeds", type=int, default=3)
    ap.add_argument("--samples", type=int, default=98304)
    ap.add_argument("--doppler", type=float, default=580.0)
    ap.add_argument("--job", type=int, default=4096)
    ap.add_argument("--fading", default="static,rician,rayleigh")
    ap.add_argument("--imb", default="0,3,6,10")
    ap.add_argument("--cnr", default="4,6,8,10,12,14")
    ap.add_argument("--no-cost", action="store_true")
    a = ap.parse_args(argv)
    if a.quick:
        a.seeds, a.samples, a.imb, a.fading = 1, 32768, "0,6", "static,rayleigh"
    cnrs = [float(x) for x in a.cnr.split(",")]
    print("cells: click % / SNRo dB; thr = CNR (dB) where clicks fall to 0.1 %")
    sweep(cnrs, [float(x) for x in a.imb.split(",")], a.fading.split(","), a.samples, a.seeds,
          doppler=a.doppler, job=a.job)
    if not a.no_cost:
        print("\n## CP cost (Cortex-M7, cycles per sample)")
        for k, v in cost_model().items():
            print(f"{k:20s} {v}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
