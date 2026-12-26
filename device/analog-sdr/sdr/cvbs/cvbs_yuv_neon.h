/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cvbs_yuv_neon.h - NEON kernels of cvbs_yuv.c (HYBRID native rows), each bit-identical to its scalar _ref there.
 * Included by cvbs_yuv.c after <arm_neon.h> on AArch64, and by the host test after test_neon_shim.h (a plain C
 * model of the intrinsics used here), so the vector code also runs against the references on x86.
 * Needs W, C2, RB (cvbs_yuv.c) and the YUV row layout of cvbs.h. */
#ifndef CVBS_YUV_NEON_H
#define CVBS_YUV_NEON_H

#include <stdint.h>

/* ELA pixel x of the missing row between A and B, scalar (the 2 pixels at each edge search fewer directions) */
static inline uint8_t ela_px_c(const uint8_t *A, const uint8_t *B, int x)
{
    int bd = 0, be = 1 << 30;
    for (int k = -2; k <= 2; k++) {
        int xa = x + k, xb = x - k;
        if (xa < 0 || xb < 0 || xa >= W || xb >= W) continue;
        int e = __builtin_abs(A[xa] - B[xb]) + (k < 0 ? -k : k) * 2;
        if (e < be) { be = e; bd = k; }
    }
    return (uint8_t)((A[x + bd] + B[x - bd] + 1) >> 1);
}

/* ELA, 16 px per pass. Per direction k = -2 .. 2 (in the reference's order): cost |A[x+k] - B[x-k]| + 2|k| in 16 bits
 * (the sum reaches 259), taken where strictly below the best so far, so ties keep the earlier k as the reference. */
static void ela_row_neon(const uint8_t *A, const uint8_t *B, uint8_t *o)
{
    o[0] = ela_px_c(A, B, 0);
    o[1] = ela_px_c(A, B, 1);
    o[W - 2] = ela_px_c(A, B, W - 2);
    o[W - 1] = ela_px_c(A, B, W - 1);
    for (int x = 2;; x += 16) {
        if (x > W - 18) x = W - 18;                       /* last pass overlaps the one before (same values) */
        uint8x16_t a = vld1q_u8(A + x - 2), b = vld1q_u8(B + x + 2);
        const uint16x8_t c4 = vdupq_n_u16(4);
        uint16x8_t el = vaddq_u16(vabdl_u8(vget_low_u8(a), vget_low_u8(b)), c4);
        uint16x8_t eh = vaddq_u16(vabdl_high_u8(a, b), c4);
        uint8x16_t best = vrhaddq_u8(a, b);
        for (int k = -1; k <= 2; k++) {
            const uint16x8_t ck = vdupq_n_u16((uint16_t)(2 * (k < 0 ? -k : k)));
            a = vld1q_u8(A + x + k);
            b = vld1q_u8(B + x - k);
            uint16x8_t nl = vaddq_u16(vabdl_u8(vget_low_u8(a), vget_low_u8(b)), ck);
            uint16x8_t nh = vaddq_u16(vabdl_high_u8(a, b), ck);
            uint8x16_t m = vcombine_u8(vmovn_u16(vcltq_u16(nl, el)), vmovn_u16(vcltq_u16(nh, eh)));
            el = vminq_u16(el, nl);
            eh = vminq_u16(eh, nh);
            best = vbslq_u8(m, vrhaddq_u8(a, b), best);
        }
        vst1q_u8(o + x, best);
        if (x == W - 18) break;
    }
    for (int c = W; c < RB; c += 16) vst1q_u8(o + c, vrhaddq_u8(vld1q_u8(A + c), vld1q_u8(B + c)));
}

/* o = p + ((o - p) * j) >> 3, 8 px: the reference's ((o - p) * wv) >> 8 with wv = 32 j, exactly (floor on both) */
static inline void blend_j8(uint8_t *o, const uint8_t *p, int16x8_t j)
{
    uint8x8_t o8 = vld1_u8(o), p8 = vld1_u8(p);
    int16x8_t dd = vreinterpretq_s16_u16(vsubl_u8(o8, p8));
    int16x8_t r = vaddq_s16(vreinterpretq_s16_u16(vmovl_u8(p8)), vshrq_n_s16(vmulq_s16(dd, j), 3));
    vst1_u8(o, vqmovun_s16(r));
}

/* ADAPTIVE. Motion S = |5-px sum of A - A2| + |5-px sum of B - B2| (<= 2550), m = S / 5 by a doubling multiply-high
 * (S * 13108 >> 16 = floor(S / 5) for S < 4096), weight wv = clamp((m - 6) * 32, 0, 256) = 32 j, j = clamp(m - 6, 0, 8). */
static inline void adaptive_row_neon_t(const uint8_t *A, const uint8_t *B, const uint8_t *A2, const uint8_t *B2,
                                       const uint8_t *pr, uint8_t *o, int thr)
{
    ela_row_neon(A, B, o);
    int16_t dA[W + 16], dB[W + 16], jv[W];                /* dA[x + 2] = A[x] - A2[x], edges repeated */
    for (int x = 0; x < W; x += 16) {
        uint8x16_t a = vld1q_u8(A + x), a2 = vld1q_u8(A2 + x), b = vld1q_u8(B + x), b2 = vld1q_u8(B2 + x);
        vst1q_s16(dA + x + 2, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(a), vget_low_u8(a2))));
        vst1q_s16(dA + x + 10, vreinterpretq_s16_u16(vsubl_high_u8(a, a2)));
        vst1q_s16(dB + x + 2, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(b), vget_low_u8(b2))));
        vst1q_s16(dB + x + 10, vreinterpretq_s16_u16(vsubl_high_u8(b, b2)));
    }
    dA[0] = dA[1] = dA[2]; dB[0] = dB[1] = dB[2];
    dA[W + 2] = dA[W + 3] = dA[W + 1]; dB[W + 2] = dB[W + 3] = dB[W + 1];
    const int16x8_t z = vdupq_n_s16(0), c6 = vdupq_n_s16((int16_t)thr), c8 = vdupq_n_s16(8);   /* thr = 6 by default */
    for (int x = 0; x < W; x += 8) {
        int16x8_t sa = vaddq_s16(vaddq_s16(vld1q_s16(dA + x), vld1q_s16(dA + x + 1)),
                                 vaddq_s16(vaddq_s16(vld1q_s16(dA + x + 2), vld1q_s16(dA + x + 3)), vld1q_s16(dA + x + 4)));
        int16x8_t sb = vaddq_s16(vaddq_s16(vld1q_s16(dB + x), vld1q_s16(dB + x + 1)),
                                 vaddq_s16(vaddq_s16(vld1q_s16(dB + x + 2), vld1q_s16(dB + x + 3)), vld1q_s16(dB + x + 4)));
        int16x8_t m = vqdmulhq_n_s16(vaddq_s16(vabsq_s16(sa), vabsq_s16(sb)), 6554);
        int16x8_t j = vminq_s16(vmaxq_s16(vsubq_s16(m, c6), z), c8);
        vst1q_s16(jv + x, j);
        blend_j8(o + x, pr + x, j);
    }
    for (int i = 0; i < C2; i += 8) {                     /* chroma: the stronger motion of the pixel pair */
        int16x8x2_t jj = vld2q_s16(jv + 2 * i);
        int16x8_t j = vmaxq_s16(jj.val[0], jj.val[1]);
        blend_j8(o + W + i, pr + W + i, j);
        blend_j8(o + W + C2 + i, pr + W + C2 + i, j);
    }
}

static void adaptive_row_neon(const uint8_t *A, const uint8_t *B, const uint8_t *A2, const uint8_t *B2,
                              const uint8_t *pr, uint8_t *o)
{
    adaptive_row_neon_t(A, B, A2, B2, pr, o, 6);
}

/* y = lut[y], 16 px per pass: four 64-entry table lookups (an index past its table leaves the lane unchanged) */
static void gamma_row_neon(const uint8_t *lut, uint8_t *y, int n)
{
    const uint8x16x4_t t0 = {{ vld1q_u8(lut), vld1q_u8(lut + 16), vld1q_u8(lut + 32), vld1q_u8(lut + 48) }};
    const uint8x16x4_t t1 = {{ vld1q_u8(lut + 64), vld1q_u8(lut + 80), vld1q_u8(lut + 96), vld1q_u8(lut + 112) }};
    const uint8x16x4_t t2 = {{ vld1q_u8(lut + 128), vld1q_u8(lut + 144), vld1q_u8(lut + 160), vld1q_u8(lut + 176) }};
    const uint8x16x4_t t3 = {{ vld1q_u8(lut + 192), vld1q_u8(lut + 208), vld1q_u8(lut + 224), vld1q_u8(lut + 240) }};
    const uint8x16_t c64 = vdupq_n_u8(64);
    for (int i = 0; i < n; i += 16) {
        uint8x16_t v = vld1q_u8(y + i);
        uint8x16_t r = vqtbl4q_u8(t0, v);
        v = vsubq_u8(v, c64);
        r = vqtbx4q_u8(r, t1, v);
        v = vsubq_u8(v, c64);
        r = vqtbx4q_u8(r, t2, v);
        v = vsubq_u8(v, c64);
        r = vqtbx4q_u8(r, t3, v);
        vst1q_u8(y + i, r);
    }
}

/* ---------------------------------------------------------------- weak_adapt grain filter (cvbs_grain_row_t_ref) */
/* c + ((p - c) * w + 64) >> 7, 8 px (w <= 80: the product fits in 16 bits) */
static inline uint8x8_t grain_blend8(uint8x8_t c8, uint8x8_t p8, int16x8_t w)
{
    const int16x8_t c = vreinterpretq_s16_u16(vmovl_u8(c8)), p = vreinterpretq_s16_u16(vmovl_u8(p8));
    return vqmovun_s16(vaddq_s16(c, vrshrq_n_s16(vmulq_s16(vsubq_s16(p, c), w), 7)));
}

/* The reference's (s * q) >> 8 for q < 256 as one SQDMULH by 128 q: (2 s 128 q) >> 16 = floor(s q / 256), the
 * product never saturates (|s| <= 1275, 128 q <= 32640). q = 256 leaves the sum as it is. */
static inline int16x8_t grain_q8(int16x8_t s, int q)
{
    return q >= 256 ? s : vqdmulhq_n_s16(s, (int16_t)(q * 128));
}

/* motion sums scaled by qy / qc (0 .. 256), else cvbs_grain_row's arithmetic: weights in 16 bits, 8 px per pass */
static void grain_row_t_neon(uint8_t *cur, const uint8_t *prev, int qy, int qc)
{
    int16_t dd[W + 8], wv[W];
    for (int x = 0; x < W; x += 16) {
        const uint8x16_t c = vld1q_u8(cur + x), p = vld1q_u8(prev + x);
        vst1q_s16(dd + x + 2, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(c), vget_low_u8(p))));
        vst1q_s16(dd + x + 10, vreinterpretq_s16_u16(vsubl_high_u8(c, p)));
    }
    dd[0] = dd[1] = dd[2];
    dd[W + 2] = dd[W + 3] = dd[W + 1];
    const int16x8_t k40 = vdupq_n_s16(40), z = vdupq_n_s16(0), k80 = vdupq_n_s16(80);
    for (int x = 0; x < W; x += 8) {
        int16x8_t s = vaddq_s16(vaddq_s16(vld1q_s16(dd + x), vld1q_s16(dd + x + 1)),
                                vaddq_s16(vaddq_s16(vld1q_s16(dd + x + 2), vld1q_s16(dd + x + 3)), vld1q_s16(dd + x + 4)));
        int16x8_t w = vshrq_n_s16(vmulq_n_s16(vsubq_s16(k40, vabsq_s16(grain_q8(s, qy))), 13), 2);
        w = vminq_s16(vmaxq_s16(w, z), k80);
        vst1q_s16(wv + x, w);
        vst1_u8(cur + x, grain_blend8(vld1_u8(cur + x), vld1_u8(prev + x), w));
    }
    int16_t db[C2 + 8], dr[C2 + 8];
    for (int i = 0; i < C2; i += 16) {
        const uint8x16_t cb = vld1q_u8(cur + W + i), pb = vld1q_u8(prev + W + i);
        const uint8x16_t cr = vld1q_u8(cur + W + C2 + i), pr = vld1q_u8(prev + W + C2 + i);
        vst1q_s16(db + i + 1, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(cb), vget_low_u8(pb))));
        vst1q_s16(db + i + 9, vreinterpretq_s16_u16(vsubl_high_u8(cb, pb)));
        vst1q_s16(dr + i + 1, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(cr), vget_low_u8(pr))));
        vst1q_s16(dr + i + 9, vreinterpretq_s16_u16(vsubl_high_u8(cr, pr)));
    }
    db[0] = db[1]; db[C2 + 1] = db[C2];
    dr[0] = dr[1]; dr[C2 + 1] = dr[C2];
    const int16x8_t k24 = vdupq_n_s16(24);
    for (int i = 0; i < C2; i += 8) {
        const int16x8x2_t pw = vld2q_s16(wv + 2 * i);
        int16x8_t w = vminq_s16(pw.val[0], pw.val[1]);
        const int16x8_t sb = grain_q8(vaddq_s16(vaddq_s16(vld1q_s16(db + i), vld1q_s16(db + i + 1)), vld1q_s16(db + i + 2)), qc);
        const int16x8_t sr = grain_q8(vaddq_s16(vaddq_s16(vld1q_s16(dr + i), vld1q_s16(dr + i + 1)), vld1q_s16(dr + i + 2)), qc);
        const int16x8_t wb = vminq_s16(vmaxq_s16(vshrq_n_s16(vmulq_n_s16(vsubq_s16(k24, vabsq_s16(sb)), 43), 3), z), k80);
        const int16x8_t wr = vminq_s16(vmaxq_s16(vshrq_n_s16(vmulq_n_s16(vsubq_s16(k24, vabsq_s16(sr)), 43), 3), z), k80);
        w = vminq_s16(w, vminq_s16(wb, wr));
        vst1_u8(cur + W + i, grain_blend8(vld1_u8(cur + W + i), vld1_u8(prev + W + i), w));
        vst1_u8(cur + W + C2 + i, grain_blend8(vld1_u8(cur + W + C2 + i), vld1_u8(prev + W + C2 + i), w));
    }
}

/* ---------------------------------------------------------------- chroma_smooth (cvbs_cs_*_ref in cvbs_yuv.c) */
/* gate weight 0 .. 64 of differences d (<= 510): (clamp(2t - d, 0, t) * k) >> 8, all in 16 bits (t <= 255) */
static inline int16x8_t cs_wt8(int16x8_t d, int16x8_t t, int16x8_t t2, int16x8_t k)
{
    const int16x8_t r = vminq_s16(vmaxq_s16(vsubq_s16(t2, d), vdupq_n_s16(0)), t);
    return vshrq_n_s16(vmulq_s16(r, k), 8);
}

/* cb + (a / 256 rounded half away from 0), saturated to 0 .. 255 (|a| <= 128 x 255) */
static inline uint8x8_t cs_apply8(uint8x8_t cb, int16x8_t a)
{
    const int16x8_t sg = vshrq_n_s16(a, 15);
    const int16x8_t q = vsubq_s16(veorq_s16(vrshrq_n_s16(vabsq_s16(a), 8), sg), sg);
    return vqmovun_s16(vaddq_s16(vreinterpretq_s16_u16(vmovl_u8(cb)), q));
}

/* 16 chroma pairs per pass, both neighbours' weights and sums in 16 bits */
static void cs_vert_row_neon(uint8_t *c, const uint8_t *y, const uint8_t *uy, const uint8_t *uc, const uint8_t *dy,
                             const uint8_t *dc, const cvbs_cs_gate_t *g)
{
    const int one = !uc || !dc;
    const int16x8_t ty = vdupq_n_s16(g->ty), ty2 = vdupq_n_s16((int16_t)(2 * g->ty)), ky = vdupq_n_s16(g->ky);
    const int16x8_t tc = vdupq_n_s16(g->tc), tc2 = vdupq_n_s16((int16_t)(2 * g->tc)), kc = vdupq_n_s16(g->kc);
    for (int i = 0; i < C2; i += 16) {
        const uint8x16_t cb = vld1q_u8(c + i), cr = vld1q_u8(c + C2 + i);
        const uint8x16_t y0 = vld1q_u8(y + 2 * i), y1 = vld1q_u8(y + 2 * i + 16);
        int16x8_t bl = vdupq_n_s16(0), bh = bl, rl = bl, rh = bl;
        for (int s = 0; s < 2; s++) {
            const uint8_t *ny = s ? dy : uy, *nc = s ? dc : uc;
            if (!nc) continue;
            const uint8x16_t nb = vld1q_u8(nc + i), nr = vld1q_u8(nc + C2 + i);
            const int16x8_t dyl = vreinterpretq_s16_u16(vpaddlq_u8(vabdq_u8(vld1q_u8(ny + 2 * i), y0)));
            const int16x8_t dyh = vreinterpretq_s16_u16(vpaddlq_u8(vabdq_u8(vld1q_u8(ny + 2 * i + 16), y1)));
            const uint8x16_t eb = vabdq_u8(nb, cb), er = vabdq_u8(nr, cr);
            const int16x8_t dcl = vreinterpretq_s16_u16(vaddl_u8(vget_low_u8(eb), vget_low_u8(er)));
            const int16x8_t dch = vreinterpretq_s16_u16(vaddl_u8(vget_high_u8(eb), vget_high_u8(er)));
            int16x8_t wl = vminq_s16(cs_wt8(dyl, ty, ty2, ky), cs_wt8(dcl, tc, tc2, kc));
            int16x8_t wh = vminq_s16(cs_wt8(dyh, ty, ty2, ky), cs_wt8(dch, tc, tc2, kc));
            if (one) { wl = vaddq_s16(wl, wl); wh = vaddq_s16(wh, wh); }
            bl = vaddq_s16(bl, vmulq_s16(wl, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(nb), vget_low_u8(cb)))));
            bh = vaddq_s16(bh, vmulq_s16(wh, vreinterpretq_s16_u16(vsubl_u8(vget_high_u8(nb), vget_high_u8(cb)))));
            rl = vaddq_s16(rl, vmulq_s16(wl, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(nr), vget_low_u8(cr)))));
            rh = vaddq_s16(rh, vmulq_s16(wh, vreinterpretq_s16_u16(vsubl_u8(vget_high_u8(nr), vget_high_u8(cr)))));
        }
        vst1q_u8(c + i, vcombine_u8(cs_apply8(vget_low_u8(cb), bl), cs_apply8(vget_high_u8(cb), bh)));
        vst1q_u8(c + C2 + i, vcombine_u8(cs_apply8(vget_low_u8(cr), rl), cs_apply8(vget_high_u8(cr), rh)));
    }
}

/* 128 + (u * g / 16384 rounded half away from 0), 4 lanes in 32 bits: (p + 8192 - (p < 0)) >> 14 */
static inline int16x4_t cs_gain4(int16x4_t u, int16x4_t g)
{
    const int32x4_t p = vmull_s16(u, g);
    return vmovn_s32(vshrq_n_s32(vaddq_s32(vaddq_s32(p, vdupq_n_s32(8192)), vshrq_n_s32(p, 31)), 14));
}

/* |c|^2 and the table index in vector, the table read per pair, the gain in vector */
static void cs_core_row_neon(uint8_t *c, const int16_t *lut)
{
    uint16_t ix[C2] __attribute__((aligned(16)));
    int16_t gv[C2] __attribute__((aligned(16)));
    const uint8x16_t k128 = vdupq_n_u8(128);
    const uint16x8_t k1024 = vdupq_n_u16(1024), k992 = vdupq_n_u16(992);
    for (int i = 0; i < C2; i += 16) {
        const uint8x16_t ub = vabdq_u8(vld1q_u8(c + i), k128), ur = vabdq_u8(vld1q_u8(c + C2 + i), k128);
        const uint16x8_t ml = vmlal_u8(vmull_u8(vget_low_u8(ub), vget_low_u8(ub)), vget_low_u8(ur), vget_low_u8(ur));
        const uint16x8_t mh = vmlal_u8(vmull_u8(vget_high_u8(ub), vget_high_u8(ub)), vget_high_u8(ur), vget_high_u8(ur));
        vst1q_u16(ix + i, vbslq_u16(vcltq_u16(ml, k1024), ml, vaddq_u16(vshrq_n_u16(ml, 5), k992)));
        vst1q_u16(ix + i + 8, vbslq_u16(vcltq_u16(mh, k1024), mh, vaddq_u16(vshrq_n_u16(mh, 5), k992)));
    }
    for (int i = 0; i < C2; i++) gv[i] = lut[ix[i]];
    const int16x8_t s128 = vdupq_n_s16(128);
    for (int i = 0; i < C2; i += 8) {
        const int16x8_t g = vld1q_s16(gv + i);
        for (int k = 0; k < 2; k++) {
            uint8_t *p = c + k * C2 + i;
            const int16x8_t u = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(p))), s128);
            const int16x8_t o = vcombine_s16(cs_gain4(vget_low_s16(u), vget_low_s16(g)), cs_gain4(vget_high_s16(u), vget_high_s16(g)));
            vst1_u8(p, vqmovun_s16(vaddq_s16(o, s128)));
        }
    }
}

#endif
