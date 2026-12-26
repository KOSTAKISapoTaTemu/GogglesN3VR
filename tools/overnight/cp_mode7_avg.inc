@ SPDX-License-Identifier: GPL-3.0-or-later
@ Candidate CP kernel "mode 7" for 20 MHz (NOT in s2_cp_hook_n3.c: 8 B of CP ITCM are free and this needs
@ ~360 B as its own loop, docs/overnight/2026-12-20-analog-limits-report.md). Mode 6 (lag-2) with one
@ shadd16 pre-average per output: a[k] = (z[2k] + z[2k+1]) / 2, then the mode 6 step from a[k-1] to a[k].
@ The odd samples sit in the same 32 B lines mode 6 already fetches, so the memory cost is unchanged.
@ Entered from cp_demod_asm with r0 = ring, r1 = dst, [sp, #36] = end of dst, as mode 6 (label 60).
@ tests/test_bw5_avg7_prototype.py splices it into the hook's kernel text and runs it in the
@ test_batch2_rate30.py interpreter; llvm-mca: 19.0 cycles per output against mode 6's 17.75.
70:
ldr     r7,  [sp, #0]
ldr     r8,  [sp, #8]
ldr     r9,  [sp, #20]
ldr     r10, [sp, #12]
71:
pld     [r0, #256]
ldr     r3,  [r0, #0]
ldr     r2,  [r0, #8]
shadd16 r3, r3, r2
ldr     r4,  [r0, #16]
ldr     r12, [r0, #24]
shadd16 r4, r4, r12
pld     [r0, #288]
ldr     r5,  [r0, #32]
ldr     r2,  [r0, #40]
shadd16 r5, r5, r2
ldr     r6,  [r0, #48]
ldr     r12, [r0, #56]
shadd16 r6, r6, r12
add.w   r0,  r0,  #64
STEP6
bne.w   71b
str     r7,  [sp, #0]
str     r8,  [sp, #8]
b.w     90f
