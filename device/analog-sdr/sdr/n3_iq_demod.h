/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * n3_iq_demod.h — A55 complex baseband 6 MHz IF low-pass FIR + FM discriminator
 * + envelope click blanker (15.36 MSPS interleaved int8 I/Q -> int8 FM baseband).
 *
 * Output scale matches the Sparrow2 CP FM discriminator exactly:
 *   int8_t in [-128, +127] where 127 = +pi rad/sample (+7.68 MHz at 15.36 MSPS).
 *
 * 9-tap symmetric Hamming-windowed sinc (fc = 6.0 MHz @ 15.36 MSPS, Q14):
 *   h = [-40, 330, -1385, 2870, 12834, 2870, -1385, 330, -40], sum = 16384.
 *   Response: 0.00 dB @ DC, -0.28 dB @ 3.58 MHz, -1.18 dB @ 4.43 MHz, -13.2 dB @ 7.68 MHz.
 *
 * Work per 256-sample tile (all buffers ~2.3 KiB, L1D-resident; runs on the USB stream thread):
 *   1. deinterleave I/Q (+ 8 samples of history)
 *   2. FIR -> fi[]/fq[] (int16, 2x scale), summing |fi| + |fq| for the click-blank envelope on the way
 *   3. envelope IIR update, click threshold for this tile
 *   4. discriminator: cross product with the previous sample, CLZ normalization, 12-bit LUT index plus a
 *      blank bit (bit 12) -> ix[]
 *   5. LUT + blank hold (the only serial dependency: a blanked sample repeats the last output)
 * Steps 2 and 4 are AArch64 NEON (8 samples per iteration) with a scalar fallback that computes the same integers;
 * N3_IQ_NEON forces the NEON path (host tests define it together with an intrinsic emulation header).
 */
#ifndef N3_IQ_DEMOD_H
#define N3_IQ_DEMOD_H

#include <stdint.h>
#include <stddef.h>
#if defined(__aarch64__) && !defined(N3_IQ_NO_NEON) && !defined(N3_IQ_NEON)
#define N3_IQ_NEON 1
#endif
#if defined(N3_IQ_NEON) && defined(__aarch64__)
#include <arm_neon.h>
#endif

#define N3_IQ_FIR_HALF 4u
#define N3_IQ_FIR_TAPS 9u
#define N3_IQ_HIST     8u    /* 2 * N3_IQ_FIR_HALF: overlap across blocks */
#define N3_IQ_TILE     256u  /* samples per L1-resident tile; a multiple of 8 */
#define N3_IQ_BLANK    4096u /* ix[] bit: below the click threshold, hold the last output */
#define N3_IQ_ENV_SH   6u    /* envelope IIR: 1/64 per 256-sample tile, time constant ~16 Ki samples (~1.1 ms) */

/* No libc: s2_sdr_daemon is built -ffreestanding -nostdlib (no memset / memcpy). */
static inline void n3_iq_copy8(int8_t *d, const int8_t *s)
{
    for (uint32_t k = 0u; k < N3_IQ_HIST; k++) d[k] = s[k];
}

typedef struct {
    int8_t   hist_i[N3_IQ_HIST];
    int8_t   hist_q[N3_IQ_HIST];
    int32_t  prev_i;       /* last filtered sample (fits int16) */
    int32_t  prev_q;
    uint32_t ma_iq;        /* smoothed mean |fi| + |fq| of the discriminator input, Q8 (filtered, 2x scale with
                            * the LPF; raw scale without) -> click-blank threshold */
    int8_t   prev_ang;
    uint8_t  seeded;       /* 0: the next tile seeds ma_iq outright */
    uint8_t  use_lpf;      /* 1 = 9-tap 6 MHz complex IF LPF (default), 0 = bypass */
    uint8_t  use_click;    /* 1 = envelope click blanker (default), 0 = off */
    int8_t   lut64[4096];  /* 64x64 CLZ-normalized atan2 LUT (built once at init) */
} n3_iq_demod_t;

/* Exact integer-free-of-libm-at-runtime atan2 LUT generator using polynomial atan(t) on [0, 1].
 * Max error < 0.001 rad (< 0.04 int8 codes); runs once at daemon startup. */
static inline float n3_iq_atan_unit(float t)
{
    /* Minimax degree-7 odd polynomial on [0, 1]: max error < 1.5e-5 rad */
    const float t2 = t * t;
    return t * (0.99997726f + t2 * (-0.33262347f + t2 * (0.19354346f + t2 * (-0.11643287f + t2 * 0.05265332f))));
}

static inline float n3_iq_atan2f(float y, float x)
{
    const float pi = 3.14159265f;
    const float pi2 = 1.57079633f;
    const float ax = x < 0.0f ? -x : x;
    const float ay = y < 0.0f ? -y : y;
    if (ax == 0.0f && ay == 0.0f) return 0.0f;
    float a;
    if (ax >= ay) {
        a = n3_iq_atan_unit(ay / ax);
    } else {
        a = pi2 - n3_iq_atan_unit(ax / ay);
    }
    if (x < 0.0f) a = pi - a;
    return (y < 0.0f) ? -a : a;
}

static inline void n3_iq_demod_init(n3_iq_demod_t *st)
{
    for (uint32_t k = 0u; k < N3_IQ_HIST; k++) { st->hist_i[k] = 0; st->hist_q[k] = 0; }
    st->prev_q    = 0;
    st->ma_iq     = 0u;
    st->prev_ang  = 0;
    st->seeded    = 0u;
    st->prev_i    = 1;
    st->use_lpf   = 1u;
    st->use_click = 1u;
    const float scale = 128.0f / 3.14159265f;
    for (int iy = 0; iy < 64; iy++) {
        const int sy = (iy >= 32) ? (iy - 64) : iy;
        const float fy = (float)sy + 0.5f;
        for (int ix = 0; ix < 64; ix++) {
            const int sx = (ix >= 32) ? (ix - 64) : ix;
            const float fx = (float)sx + 0.5f;
            float v = n3_iq_atan2f(fy, fx) * scale;
            int iv = (v >= 0.0f) ? (int)(v + 0.5f) : (int)(v - 0.5f);
            if (iv > 127)  iv = 127;
            if (iv < -128) iv = -128;
            st->lut64[(iy << 6) | ix] = (int8_t)iv;
        }
    }
}

static inline void n3_iq_demod_reset(n3_iq_demod_t *st)
{
    for (uint32_t k = 0u; k < N3_IQ_HIST; k++) { st->hist_i[k] = 0; st->hist_q[k] = 0; }
    st->prev_i   = 1;
    st->prev_q   = 0;
    st->ma_iq    = 0u;
    st->prev_ang = 0;
    st->seeded   = 0u;
}

/* Scalar discriminator index for one cross product: 12-bit LUT index, | N3_IQ_BLANK when |re| v |im| < click_thr.
 * The NEON path (n3_iq_disc4) computes exactly these integers. */
static inline uint32_t n3_iq_disc_idx(int32_t re, int32_t im, uint32_t click_thr)
{
    const uint32_t mag = (uint32_t)((re ^ (re >> 31)) | (im ^ (im >> 31)));
    const int sh = 27 - __builtin_clz(mag | 16u);
    const uint32_t idx = ((uint32_t)(re >> sh) & 63u) | (((uint32_t)(im >> sh) & 63u) << 6);
    return idx | (mag < click_thr ? N3_IQ_BLANK : 0u);
}

/* One sample through the LUT with the blank hold (test reference and scalar tail). */
static inline int8_t n3_iq_lut_step(const int8_t *lut64, int32_t re, int32_t im,
                                    uint32_t click_thr, int8_t *io_prev_ang)
{
    const uint32_t x = n3_iq_disc_idx(re, im, click_thr);
    if (x & N3_IQ_BLANK) return *io_prev_ang;
    const int8_t ang = lut64[x];
    *io_prev_ang = ang;
    return ang;
}

#if defined(N3_IQ_NEON)
/* 4 lanes of n3_iq_disc_idx */
static inline uint16x4_t n3_iq_disc4(int32x4_t re, int32x4_t im, uint32x4_t vthr)
{
    const uint32x4_t mag = vreinterpretq_u32_s32(vorrq_s32(veorq_s32(re, vshrq_n_s32(re, 31)),
                                                           veorq_s32(im, vshrq_n_s32(im, 31))));
    /* -sh = clz(mag | 16) - 27; vshlq_s32 by a negative count is an arithmetic shift right */
    const int32x4_t nsh = vaddq_s32(vreinterpretq_s32_u32(vclzq_u32(vorrq_u32(mag, vdupq_n_u32(16u)))),
                                    vdupq_n_s32(-27));
    const uint32x4_t m63 = vdupq_n_u32(63u);
    const uint32x4_t ri = vandq_u32(vreinterpretq_u32_s32(vshlq_s32(re, nsh)), m63);
    const uint32x4_t qi = vandq_u32(vreinterpretq_u32_s32(vshlq_s32(im, nsh)), m63);
    uint32x4_t idx = vorrq_u32(ri, vshlq_n_u32(qi, 6));
    idx = vorrq_u32(idx, vandq_u32(vcltq_u32(mag, vthr), vdupq_n_u32(N3_IQ_BLANK)));
    return vmovn_u32(idx);
}

/* 8 output samples of the symmetric 9-tap Q14 FIR centred at c[0], rounded >> 13 (2x int8) */
static inline int16x8_t n3_iq_fir8(const int8_t *c)
{
    const int16x8_t x0 = vmovl_s8(vld1_s8(c));
    const int16x8_t x1 = vaddq_s16(vmovl_s8(vld1_s8(c - 1)), vmovl_s8(vld1_s8(c + 1)));
    const int16x8_t x2 = vaddq_s16(vmovl_s8(vld1_s8(c - 2)), vmovl_s8(vld1_s8(c + 2)));
    const int16x8_t x3 = vaddq_s16(vmovl_s8(vld1_s8(c - 3)), vmovl_s8(vld1_s8(c + 3)));
    const int16x8_t x4 = vaddq_s16(vmovl_s8(vld1_s8(c - 4)), vmovl_s8(vld1_s8(c + 4)));
    int32x4_t lo = vmull_n_s16(vget_low_s16(x0), 12834);
    int32x4_t hi = vmull_high_n_s16(x0, 12834);
    lo = vmlal_n_s16(lo, vget_low_s16(x1), 2870);
    hi = vmlal_high_n_s16(hi, x1, 2870);
    lo = vmlal_n_s16(lo, vget_low_s16(x2), -1385);
    hi = vmlal_high_n_s16(hi, x2, -1385);
    lo = vmlal_n_s16(lo, vget_low_s16(x3), 330);
    hi = vmlal_high_n_s16(hi, x3, 330);
    lo = vmlal_n_s16(lo, vget_low_s16(x4), -40);
    hi = vmlal_high_n_s16(hi, x4, -40);
    /* +8192 = +0.5 input LSB in Q14 (sum(h)=16384): cancels the CP's arithmetic-shift floor bias (-0.5 LSB). */
    lo = vaddq_s32(lo, vdupq_n_s32(8192));
    hi = vaddq_s32(hi, vdupq_n_s32(8192));
    return vcombine_s16(vrshrn_n_s32(lo, 13), vrshrn_n_s32(hi, 13));
}
#endif

/* Process n_samps interleaved int8 (I, Q) pairs into n_samps int8 FM bytes, in N3_IQ_TILE-sample tiles
 * (~2.3 KiB of stack, no malloc). */
static inline void n3_iq_demod_block(n3_iq_demod_t *st, const int8_t *src_iq,
                                     int8_t *dst_fm, uint32_t n_samps)
{
    if (n_samps == 0u) return;

    int8_t pang = st->prev_ang;

    int8_t   ti[N3_IQ_TILE + N3_IQ_HIST];
    int8_t   tq[N3_IQ_TILE + N3_IQ_HIST];
    int16_t  fi[N3_IQ_TILE + 8u];   /* fi[0] = previous filtered sample, fi[1 .. len] = this tile */
    int16_t  fq[N3_IQ_TILE + 8u];
    uint16_t ix[N3_IQ_TILE];
    fi[0] = (int16_t)st->prev_i;
    fq[0] = (int16_t)st->prev_q;

    uint32_t off = 0u;
    while (off < n_samps) {
        const uint32_t len = (n_samps - off > N3_IQ_TILE) ? N3_IQ_TILE : (n_samps - off);
        n3_iq_copy8(ti, st->hist_i);
        n3_iq_copy8(tq, st->hist_q);

        /* 1. Deinterleave interleaved int8 (I, Q) into contiguous planar arrays */
        const int8_t *in = src_iq + 2u * off;
        uint32_t k = 0u;
#if defined(N3_IQ_NEON)
        for (; k + 16u <= len; k += 16u) {
            const int8x16x2_t v = vld2q_s8(in + 2u * k);
            vst1q_s8(ti + N3_IQ_HIST + k, v.val[0]);
            vst1q_s8(tq + N3_IQ_HIST + k, v.val[1]);
        }
#endif
        for (; k < len; k++) {
            ti[N3_IQ_HIST + k] = in[2u * k];
            tq[N3_IQ_HIST + k] = in[2u * k + 1u];
        }

        /* Save last 8 samples for next tile / next block */
        n3_iq_copy8(st->hist_i, ti + len);
        n3_iq_copy8(st->hist_q, tq + len);

        /* 2. FIR (or bypass) into fi[1..len] / fq[1..len], with sum |fi| + |fq| */
        uint32_t env = 0u;
        uint32_t j = 0u;
        if (st->use_lpf) {
#if defined(N3_IQ_NEON)
            uint32x4_t vacc = vdupq_n_u32(0u);
            for (; j + 8u <= len; j += 8u) {
                const int16x8_t yi = n3_iq_fir8(ti + 4u + j);
                const int16x8_t yq = n3_iq_fir8(tq + 4u + j);
                vst1q_s16(fi + 1u + j, yi);
                vst1q_s16(fq + 1u + j, yq);
                vacc = vpadalq_u16(vacc, vreinterpretq_u16_s16(vaddq_s16(vabsq_s16(yi), vabsq_s16(yq))));
            }
            env = vaddvq_u32(vacc);
#endif
            /* Symmetric 9-tap Q14 FIR centered at index (k + 4), scaled >> 13 (2x int8) */
            const int32_t h0 = 12834, h1 = 2870, h2 = -1385, h3 = 330, h4 = -40;
            for (; j < len; j++) {
                const int8_t *pi_c = ti + 4u + j;
                const int8_t *pq_c = tq + 4u + j;
                const int32_t vi = h0 * pi_c[0]
                    + h1 * (pi_c[-1] + pi_c[1]) + h2 * (pi_c[-2] + pi_c[2])
                    + h3 * (pi_c[-3] + pi_c[3]) + h4 * (pi_c[-4] + pi_c[4]);
                const int32_t vq = h0 * pq_c[0]
                    + h1 * (pq_c[-1] + pq_c[1]) + h2 * (pq_c[-2] + pq_c[2])
                    + h3 * (pq_c[-3] + pq_c[3]) + h4 * (pq_c[-4] + pq_c[4]);
                const int16_t yi = (int16_t)((vi + 12288) >> 13);
                const int16_t yq = (int16_t)((vq + 12288) >> 13);
                fi[1u + j] = yi;
                fq[1u + j] = yq;
                env += (uint32_t)((yi < 0 ? -yi : yi) + (yq < 0 ? -yq : yq));
            }
        } else {
            for (; j < len; j++) {
                const int16_t yi = ti[N3_IQ_HIST + j], yq = tq[N3_IQ_HIST + j];
                fi[1u + j] = yi;
                fq[1u + j] = yq;
                env += (uint32_t)((yi < 0 ? -yi : yi) + (yq < 0 ? -yq : yq));
            }
        }

        /* 3. Envelope (Q8 mean, seeded by the first tile after a reset) -> click threshold for this tile */
        const uint32_t cur = (env << 8) / len;
        if (!st->seeded) {
            st->ma_iq  = cur;
            st->seeded = 1u;
        } else {
            st->ma_iq = (uint32_t)((int32_t)st->ma_iq + (((int32_t)cur - (int32_t)st->ma_iq) >> N3_IQ_ENV_SH));
        }
        const uint32_t ma_f = st->ma_iq >> 8;
        const uint32_t gate = st->use_lpf ? 20u : 10u;   /* 10 codes of raw |I| + |Q| */
        const uint32_t click_thr = (st->use_click && ma_f >= gate) ? ((ma_f * ma_f) >> 7) : 0u;

        /* 4. Complex FM discriminator: z[k] * conj(z[k-1]) -> LUT index + blank bit */
        j = 0u;
#if defined(N3_IQ_NEON)
        const uint32x4_t vthr = vdupq_n_u32(click_thr);
        for (; j + 8u <= len; j += 8u) {
            const int16x8_t ci = vld1q_s16(fi + 1u + j), cq = vld1q_s16(fq + 1u + j);
            const int16x8_t pi = vld1q_s16(fi + j),      pq = vld1q_s16(fq + j);
            const int32x4_t re_lo = vmlal_s16(vmull_s16(vget_low_s16(ci), vget_low_s16(pi)),
                                              vget_low_s16(cq), vget_low_s16(pq));
            const int32x4_t re_hi = vmlal_high_s16(vmull_high_s16(ci, pi), cq, pq);
            const int32x4_t im_lo = vmlsl_s16(vmull_s16(vget_low_s16(cq), vget_low_s16(pi)),
                                              vget_low_s16(ci), vget_low_s16(pq));
            const int32x4_t im_hi = vmlsl_high_s16(vmull_high_s16(cq, pi), ci, pq);
            vst1q_u16(ix + j, vcombine_u16(n3_iq_disc4(re_lo, im_lo, vthr), n3_iq_disc4(re_hi, im_hi, vthr)));
        }
#endif
        for (; j < len; j++) {
            const int32_t ci = fi[1u + j], cq = fq[1u + j];
            const int32_t pi = fi[j],      pq = fq[j];
            ix[j] = (uint16_t)n3_iq_disc_idx(ci * pi + cq * pq, cq * pi - ci * pq, click_thr);
        }

        /* 5. LUT + blank hold */
        int8_t *out = dst_fm + off;
        for (j = 0u; j < len; j++) {
            const uint32_t x = ix[j];
            const int8_t a = st->lut64[x & (N3_IQ_BLANK - 1u)];
            pang = (x & N3_IQ_BLANK) ? pang : a;
            out[j] = pang;
        }

        fi[0] = fi[len];
        fq[0] = fq[len];
        off += len;
    }

    st->prev_i   = fi[0];
    st->prev_q   = fq[0];
    st->prev_ang = pang;
}

#endif /* N3_IQ_DEMOD_H */
