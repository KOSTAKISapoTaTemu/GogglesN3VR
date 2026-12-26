/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * s2_cp_offload.h — Lock-free shared ABI between Sparrow2 AP (bank 0x00) and
 * Sparrow2 CP (bank 0x20, 624 MHz Cortex-M7 r1p2 with L1 I/D-Cache + FPU).
 *
 * Memory layout (verified live on Goggles 3 e3t_zv902 fw 01.00.1600):
 *   - CP ITCM hook load: 0x0006e500 (global LK addr 0x7006e500, 6,912 B free past cp.bin end @ 0x6e490)
 *   - CP Idle redirect : 0x00004118 (global LK addr 0x70004118: 0xe7fdbf30 -> 0xb9f2f06a = b.w 0x6e500)
 *   - I/Q DMA ring     : 0x73280000..0x733b4fff (0x00135000 B, L1 D-Cached on-demand via CP MPU R10 SRD=0x83)
 *   - CP private BSS   : 0x611fe000..0x611fefff (4 KiB cached WT on CP R12, zero SHARERAM writes!)
 *   - Control block    : 0x611ff000 (4 KiB Non-Cacheable on AP R4 & CP R13 -> zero stale cache!)
 */
#ifndef S2_CP_OFFLOAD_H
#define S2_CP_OFFLOAD_H

#include <stdint.h>
#include <stddef.h>

#define CP_HOOK_LOAD_LOCAL  0x0006e500u
#define CP_HOOK_LOAD_GLOBAL 0x7006e500u
#define CP_IDLE_PATCH_LOCAL 0x00004118u
#define CP_IDLE_PATCH_GLOB  0x70004118u
#define CP_IDLE_ORIG_WORD   0xe7fdbf30u   /* wfi; b.n .-2 */
#define CP_IDLE_BRANCH_WORD 0xb9f2f06au   /* b.w 0x6e500  */

#define CP_CTRL_ADDR        0x611ff000u
#define CP_CTRL_MAGIC       0x31485043u   /* 'CPH1' — AP armed control block */
#define CP_READY_MAGIC      0x59445243u   /* 'CRDY' — CP hook booted & ready */

/* CP job opcodes */
#define CP_OP_NOP           0u
#define CP_OP_BENCH         1u  /* Silicon cycle benchmark (only built with -DCP_WITH_BENCH) */
#define CP_OP_DEMOD_15M     2u  /* Full 15.36 MSPS [1,1]/2 IF + 360-MRC + 42.3dB LUT + Click Blank */
#define CP_OP_DEMOD_7M_BW   3u  /* 7.68 MSPS 2:1 anti-aliased B/W 360-MRC + Click Blank            */
#define CP_OP_RESET_STATE   4u  /* Reset CP continuous discriminator / IF / DC state               */
#define CP_OP_DEMOD_30M     5u  /* 30.72 MSPS 1-antenna ring, lag-2 discriminator to 15.36 MSPS.
                                 * n_samps counts 15.36 MSPS outputs (16 ring bytes each)          */
#define CP_OP_DEMOD_QUAD    6u  /* 15.36 MSPS 4-antenna i8x4 (bytes 0..7 of 16 B/sample) diff. MRC */
#define CP_OP_DEMOD_30M_QUAD 7u /* reserved: the AP refuses QUAD at bw=5 (L1C runs 2 chains there)  */
#define CP_OP_MRC4_IQ_15M   8u  /* 15.36 MSPS 4-ant i8x4 -> coherent MRC -> 15.36 MSPS int8 I/Q (2 B/samp) */
#define CP_OP_IQ_30M_PAIR   9u  /* 30.72 MSPS 1-antenna int16 ring (8 B a slot, word 0 = I | Q << 16) -> DC
                                 * per AP chord-fit segment, [1,1]/2 pair average -> 15.36 MSPS int8 I/Q
                                 * (2 B a sample). n_samps counts outputs (16 ring bytes each); CP mode 8 */
#define CP_OP_MRC4_IQ_30M   CP_OP_IQ_30M_PAIR   /* old name; 4-antenna QUAD does not run at 20 MHz */

/* Feature words: the CP hook sets bench[CP_CAPS*_WORD] before cp_ready. */
#define CP_CAPS_WORD        7u
#define CP_CAPS_30M         0x4d303343u   /* 'C30M' - CP_OP_DEMOD_30M present */
#define CP_CAPS2_WORD       6u
#define CP_CAPS_QUAD        0x44415551u   /* 'QUAD' - CP_OP_DEMOD_QUAD (i8x4, 16 B/sample) present */
#define CP_CAPS3_WORD       5u
#define CP_CAPS_IQ_MRC      0x32514943u   /* 'CIQ2' - CP_OP_MRC4_IQ_15M (coherent 4-ant I/Q, 10 MHz) and
                                           * CP_OP_IQ_30M_PAIR (1-ant I/Q, 20 MHz) present. A CP hook that reports
                                           * the old 'CIQM' (0x4d514943) has a 4-antenna op 9: it gets no I/Q */

/* CMD_PING status bits from the AP hook (older hooks answer 0). */
#define ODJI_CAP_BW5        (1u << 0)     /* 20 MHz: separate ring, rate check, 30.72 -> 15.36 MSPS */
#define ODJI_CAP_DCFIT      (1u << 1)     /* FM flag 16384 is the chord fit of s2_dcf.h, which keeps V-sync intact */
#define ODJI_CAP_GAIN_V2    (1u << 2)     /* CMD_IQ_FIELD_FM takes a gain in a2 (n3_gain_map.h) */
#define ODJI_CAP_BW5_V2     (1u << 3)     /* FM flag 0x10000: opt-in 20 MHz read-loop rules (s2_bw5_v2.h) */
#define ODJI_CAP_PA_PREARM  (1u << 4)     /* CMD_TUNE_5G a1 ODJI_TUNE_PA_PREARM: arm the DUAL path alignment first */
#define ODJI_CAP_QUAD       (1u << 5)     /* 4-antenna i8x4 QuadFusion (mask 0x0f, CP_OP_DEMOD_QUAD) */
#define ODJI_CAP_IQ_MRC     (1u << 6)     /* FM flag 0x20000: 8-bit I/Q over USB3 from the CP: 10 MHz QUAD as
                                           * coherent 4-ant MRC (and 20 MHz with ODJI_CAP_IQ_PAIR) */
#define ODJI_CAP_IQ_PAIR    (1u << 7)     /* set with ODJI_CAP_IQ_MRC: FM flag 0x20000 also runs one antenna at
                                           * 20 MHz (CP_OP_IQ_30M_PAIR). Hooks with only bit 6 refuse that */

/* CMD_TUNE_5G a1 flags (older hooks ignore a1; the host sends a flag only to a hook that reports its cap). */
#define ODJI_TUNE_PA_PREARM (1u << 0)     /* exp_pa_prearm: path_align_arm() before the tune (DUAL, 10 MHz) */
#define ODJI_TUNE_QUAD4R    (1u << 1)     /* QUAD at 10 MHz: 4R request word 0x7124fff4 = 1 for this tune (else 0);
                                           * L1C maps all 4 RX chains at the switch (n3_lk_load.h stub) */

/* Job flags (bitmask) */
#define CP_FLG_DUAL_MRC     (1u << 0)  /* 2-antenna instantaneous 360-deg coherent MRC (ANT2+ANT3) */
#define CP_FLG_DUP2         (1u << 1)  /* 16 B/sample duplicated 2-ant DMA stride                  */
#define CP_FLG_IF_FILTER    (1u << 2)  /* Complex IF pre-filter active (always-on in 15.36M!)      */
#define CP_FLG_BB_LPF       (1u << 3)  /* Reserved                                                 */
#define CP_FLG_CLICK_BLANK  (1u << 4)  /* Envelope-gated FM click blanker                          */
#define CP_FLG_GAIN_2X      (1u << 5)  /* Reserved                                                 */
#define CP_FLG_SEED_DC      (1u << 6)  /* Cold-seed I/Q DC + envelope from first 128 samples       */
#define CP_FLG_QUAD_MRC     (1u << 7)  /* 4-antenna i8x4 differential MRC (RX0+RX1+ANT2+ANT3)      */

#define CP_MAX_SEG          40u        /* DC segments per job: 8192 samples / 512 + step cuts       */

typedef struct {
    /* ---- CP-owned status & live silicon telemetry (0x00..0x4f) ---- */
    volatile uint32_t cp_ready;        /* +0x00: CP_READY_MAGIC once CP hook entered & MPU set    */
    volatile uint32_t cp_heartbeat;    /* +0x04: increments on every CP idle wake / job           */
    volatile uint32_t cp_cpuid;        /* +0x08: SCB->CPUID (0x411fc272 = Cortex-M7 r1p2)         */
    volatile uint32_t cp_ccr;          /* +0x0c: SCB->CCR (bit16=DC, bit17=IC, bit18=BP)          */
    volatile uint32_t cp_cacr;         /* +0x10: SCB->CACR                                        */
    volatile uint32_t cp_cpacr;        /* +0x14: SCB->CPACR                                       */
    volatile uint32_t cp_systick_load; /* +0x18: SYST->RVR (623999 = 624.000 MHz!)                */
    volatile uint32_t done_seq;        /* +0x1c: echoes req_seq once outputs are committed (dsb)  */
    volatile uint32_t last_cycles;     /* +0x20: DWT->CYCCNT elapsed for last job                 */
    volatile uint32_t out_nbytes;      /* +0x24: FM output bytes written                          */
    volatile uint32_t out_mean_abs;    /* +0x28: live envelope mean_abs (max of A/B)              */
    volatile uint32_t out_mrc_diag;    /* +0x2c: packed (maA<<16 | maB)                           */
    volatile uint32_t bench[8];        /* +0x30..0x4f: CP_OP_BENCH cycles; [7] = CP_CAPS_* word   */

    /* ---- AP-owned request block (0x50..0x7f) ---- */
    volatile uint32_t magic;           /* +0x50: CP_CTRL_MAGIC when AP has armed CP offload       */
    volatile uint32_t req_seq;         /* +0x54: bump to trigger new job (must != done_seq)       */
    volatile uint32_t op;              /* +0x58: CP_OP_*                                          */
    volatile uint32_t flags;           /* +0x5c: CP_FLG_*                                         */
    volatile uint32_t src_addr;        /* +0x60: SHARERAM I/Q source pointer (32-byte aligned)    */
    volatile uint32_t dst_addr;        /* +0x64: LK-SRAM FM output pointer (g_fm_field slot)      */
    volatile uint32_t n_samps;         /* +0x68: input 15.36 MSPS complex samples to consume      */
    volatile uint32_t ring_base;       /* +0x6c: DIAG: ring overruns since the radio was loaded   */
    volatile uint32_t ring_len;        /* +0x70: DIAG: jobs fitted with half the probes           */
    volatile uint32_t param0;          /* +0x74: reserved                                         */
    volatile uint32_t param1;          /* +0x78: reserved                                         */
    volatile uint32_t active_hint;     /* +0x7c: 1 = AP actively streaming (CP fast-polls)        */

    /* ---- AP-owned DC segments (0x80..): the AP fits the DC (circle fit, ported from djAI) and
     * splits the job where it steps; n_seg = 0 -> the CP's own mean-based DC tracker as before ---- */
    volatile uint32_t n_seg;           /* +0x80: segments in seg[] (sum of lengths = n_samps)     */
    volatile uint32_t seg_ma;          /* +0x84: envelope mean_abs (maA << 16 | maB)              */
    volatile uint32_t seg[CP_MAX_SEG][3]; /* +0x88: { n_samps (multiple of 4), dc_a, dc_b } packed int16 I | Q << 16 */
} cp_ctrl_t;

_Static_assert(offsetof(cp_ctrl_t, done_seq) == 0x1c, "cp_ctrl_t.done_seq offset");
_Static_assert(offsetof(cp_ctrl_t, magic)    == 0x50, "cp_ctrl_t.magic offset");
_Static_assert(offsetof(cp_ctrl_t, n_seg)    == 0x80, "cp_ctrl_t.n_seg offset");
_Static_assert(sizeof(cp_ctrl_t)             <= 0x1000, "cp_ctrl_t exceeds its 4 KiB page");

#endif /* S2_CP_OFFLOAD_H */
