# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate Cortex-M7 timing-model kernels (llvm-mca input) for 4-chain combining on the CP.

Offline research only: none of this is built into a hook. Each file is one turn of a loop that
reads one 32-byte ring line, like the shipped mode 1 (mca_mode1_shipped.s, taken from the built
s2_cp_hook_n3.elf). The kernels follow the shipped law: per antenna the cross-product
z[n] * conj(z[n-1]) is summed over the antennas, then ONE atan2 table step per sample.

  v1_i8x4_if   4 antennas, int8 I/Q packed 4 x (I8,Q8) = 8 B/sample (the G3 dump format for 3-4
               antenna masks), DC subtract (ssub8) + [1,1]/2 IF pre-filter (shadd8), 4 samples/line
  v2_i8x4      as v1 without the IF pre-filter
  v3_i16x4_if  4 antennas, int16 I/Q, 16 B/sample (a 4-lane 16-bit format), 2 samples/line
  v4_pair_i8   2 antennas that share one word of the int8x4 format (0x03 or 0x0c pair), 4 samples/line

Usage: python gen_mca_kernels.py OUTDIR
"""
import sys
from pathlib import Path

STEP = """\
eor.w lr, r2, r2, asr #31
eor.w {t}, r12, r12, asr #31
orr.w lr, lr, {t}
ldr {t}, [sp, #20]
cmp lr, {t}
orr lr, lr, #16
clz lr, lr
rsb.w lr, lr, #27
asr.w r2, r2, lr
asr.w r12, r12, lr
and r2, r2, #63
bfi r2, r12, #6, #6
ldrb.w r2, [r11, r2]
it lo
ldrlo r2, [sp, #16]
str r2, [sp, #16]
"""


def merge(k, t):
    if k == 0:
        return "str r2, [sp, #24]\n"
    s = f"ldr {t}, [sp, #24]\norr.w {t}, {t}, r2, lsl #{8 * k}\n"
    return s + (f"str {t}, [r1], #4\n" if k == 3 else f"str {t}, [sp, #24]\n")


def i8x4_sample(k, use_if):
    # P = previous filtered unpacked (I01,Q01,I23,Q23), C = current; roles swap every sample
    P, C = (["r5", "r6", "r7", "r8"], ["r9", "r10", "r3", "r4"]) if k % 2 == 0 else \
           (["r9", "r10", "r3", "r4"], ["r5", "r6", "r7", "r8"])
    s = "ldrd r2, r12, [r0], #8\n"
    s += "ldr lr, [sp, #0]\nssub8 r2, r2, lr\nldr lr, [sp, #4]\nssub8 r12, r12, lr\n"
    if use_if:
        s += "ldr lr, [sp, #8]\nstr r2, [sp, #8]\nshadd8 r2, r2, lr\n"
        s += "ldr lr, [sp, #12]\nstr r12, [sp, #12]\nshadd8 r12, r12, lr\n"
    s += f"sxtb16 {C[0]}, r2\nsxtb16 {C[1]}, r2, ror #8\nsxtb16 {C[2]}, r12\nsxtb16 {C[3]}, r12, ror #8\n"
    s += f"smuad r2, {C[0]}, {P[0]}\nsmlad r2, {C[1]}, {P[1]}, r2\nsmlad r2, {C[2]}, {P[2]}, r2\nsmlad r2, {C[3]}, {P[3]}, r2\n"
    s += f"smuad r12, {C[1]}, {P[0]}\nsmlad r12, {C[3]}, {P[2]}, r12\n"
    s += f"smuad lr, {C[0]}, {P[1]}\nsmlad lr, {C[2]}, {P[3]}, lr\nsub r12, r12, lr\n"
    s += STEP.format(t=P[0]) + merge(k, P[1])
    return s


def i16x4_sample(k):
    # 4 words a sample, (I,Q) per antenna as in shipped mode 1; previous filtered words on the stack
    s = "ldmia r0!, {r3, r4, r5, r6}\n"
    for i, r in enumerate(["r3", "r4", "r5", "r6"]):
        s += f"ldr lr, [sp, #{32 + 4 * i}]\nshsub16 {r}, {r}, lr\n"
        s += f"ldr lr, [sp, #{48 + 4 * i}]\nstr {r}, [sp, #{48 + 4 * i}]\nshadd16 {r}, {r}, lr\n"
    s += "ldrd r7, r8, [sp, #64]\nldrd r9, r10, [sp, #72]\n"
    s += "smuad r2, r3, r7\nsmusdx r12, r7, r3\nsmlad r2, r4, r8, r2\nsmlsdx r12, r8, r4, r12\n"
    s += "smlad r2, r5, r9, r2\nsmlsdx r12, r9, r5, r12\nsmlad r2, r6, r10, r2\nsmlsdx r12, r10, r6, r12\n"
    s += "strd r3, r4, [sp, #64]\nstrd r5, r6, [sp, #72]\n"
    s += STEP.format(t="r3") + merge(k, "r4")
    return s


def pair_i8_sample(k):
    # the two antennas of one word: I01/Q01 only, the other word of the sample is skipped (ldr + add)
    P, C = (["r5", "r6"], ["r9", "r10"]) if k % 2 == 0 else (["r9", "r10"], ["r5", "r6"])
    s = "ldr r2, [r0], #8\nldr lr, [sp, #0]\nssub8 r2, r2, lr\n"
    s += "ldr lr, [sp, #8]\nstr r2, [sp, #8]\nshadd8 r2, r2, lr\n"
    s += f"sxtb16 {C[0]}, r2\nsxtb16 {C[1]}, r2, ror #8\n"
    s += f"smuad r2, {C[0]}, {P[0]}\nsmlad r2, {C[1]}, {P[1]}, r2\n"
    s += f"smuad r12, {C[1]}, {P[0]}\nsmuad lr, {C[0]}, {P[1]}\nsub r12, r12, lr\n"
    s += STEP.format(t=P[0]) + merge(k, P[1])
    return s


def loop(body):
    return ".syntax unified\n.thumb\npld [r0, #128]\n" + body + "ldr r2, [sp, #36]\ncmp r1, r2\n"


KERNELS = {
    "v1_i8x4_if": lambda: loop("".join(i8x4_sample(k, True) for k in range(4))),
    "v2_i8x4": lambda: loop("".join(i8x4_sample(k, False) for k in range(4))),
    # 2 samples per 32 B line; two lines make the 4 outputs of one output word
    "v3_i16x4_if": lambda: loop("".join(i16x4_sample(k) for k in range(4))),
    "v4_pair_i8": lambda: loop("".join(pair_i8_sample(k) for k in range(4))),
}

if __name__ == "__main__":
    out = Path(sys.argv[1] if len(sys.argv) > 1 else ".")
    out.mkdir(parents=True, exist_ok=True)
    for name, make in KERNELS.items():
        (out / f"mca_{name}.s").write_text(make(), newline="\n")
        print(out / f"mca_{name}.s")
