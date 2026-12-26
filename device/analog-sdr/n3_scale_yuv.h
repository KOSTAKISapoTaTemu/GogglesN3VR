/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n3_scale_yuv.h - Clean-room 640xH NV21/YUV420 -> 1920x1080 NV12 scaler.
 *
 * Clean-room implementation from the OpenN3Display scaling specification
 * (see device/analog-sdr/test_n3_scale_yuv.c):
 * - Horizontal luma: 4-tap Catmull-Rom (a = -0.5, 1/128 fixed-point) with
 *   3x unrolled NEON phase kernels for 16:9 and block-indexed precomputed taps
 *   for 4:3, plus a shifted-vector OSD stroke nearest-neighbor guard.
 * - Horizontal chroma: bilinear 1/128 interpolation into interleaved CbCr.
 * - Vertical luma & chroma: 4-tap Catmull-Rom (or 2-tap bilinear, see
 *   cubic_geometry.vlinear) over a 4-slot modulo row cache
 *   supporting incremental strip rendering and overlay row composition.
 */
#ifndef N3_SCALE_YUV_H
#define N3_SCALE_YUV_H

#include <stdint.h>
#include <string.h>

#if defined(__aarch64__) && !defined(N3_SCALE_NO_NEON)
#include <arm_neon.h>
#define N3_SCALE_NEON 1
#endif

enum {
    N3_SCALE_SRC_W = 640,
    N3_SCALE_SRC_CW = 320,
    N3_SCALE_DST_W = 1920,
    N3_SCALE_DST_H = 1080,
    N3_SCALE_43_W = 1440,
    N3_SCALE_CACHE_SLOTS = 4,
    N3_SCALE_BLK = 16,       /* 4:3 output pixels per vector block */
    N3_SCALE_BLK_PERIOD = 9  /* 4:3 steps 4 source px per 9 outputs: lcm(9, 16) = 9 blocks */
};

typedef void (*cubic_overlay)(uint8_t *out, int y, int chroma, const void *context);

typedef struct {
    uint16_t row[4];
    int16_t w[4]; /* w[1], w[2] positive; w[0], w[3] subtracted magnitudes */
} cubic_v4;

typedef struct {
    uint16_t idx[4];
    int16_t w[4]; /* same convention: w[1]*s1 + w[2]*s2 - w[0]*s0 - w[3]*s3 */
} cubic_h4;

typedef struct {
    uint16_t i0, i1;
    uint8_t w0, w1;
} cubic_h2;

typedef struct {
    int height, aspect, field, parity;
    /* 1 = bilinear rows instead of Catmull-Rom, for the MP4 worker: the vertical pass
     * is most of the cost, and recordings have to share the CPU with the live picture.
     * Set before the first cubic_setup() and leave it. */
    int vlinear;
    int x, w;
    uint16_t y_near[N3_SCALE_DST_W];
    cubic_h4 hy[N3_SCALE_DST_W];
    cubic_h2 hc[N3_SCALE_DST_W / 2];
    cubic_v4 dy[N3_SCALE_DST_H];
    cubic_v4 dc[N3_SCALE_DST_H / 2];
    uint16_t pair_req[N3_SCALE_DST_H / 2];
    uint8_t tri_w[3][4]; /* 16:9 interior luma weights (n0, p1, p2, n3) */
    /* 4:3 interior blocks: taps relative to the block's first source column, and weights.
     * The same 9 patterns repeat across the row, so they stay small and L1-resident. */
    uint8_t blk_tap[N3_SCALE_BLK_PERIOD][4][N3_SCALE_BLK], blk_w[N3_SCALE_BLK_PERIOD][4][N3_SCALE_BLK];
    uint8_t blk_near[N3_SCALE_BLK_PERIOD][N3_SCALE_BLK];
    uint8_t blk_ctap[N3_SCALE_BLK_PERIOD][2][N3_SCALE_BLK], blk_cw[N3_SCALE_BLK_PERIOD][2][N3_SCALE_BLK];
} cubic_geometry;

typedef struct {
    int y_tag[N3_SCALE_CACHE_SLOTS];
    int c_tag[N3_SCALE_CACHE_SLOTS];
    uint8_t y_buf[N3_SCALE_CACHE_SLOTS][N3_SCALE_DST_W];
    uint8_t c_buf[N3_SCALE_CACHE_SLOTS][N3_SCALE_DST_W];
} cubic_rows;

static inline int n3s_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline int n3s_floori(double v)
{
    int i = (int)v;
    return ((double)i > v) ? (i - 1) : i;
}

static inline void n3s_cr_weights_q7(double t, int16_t w[4])
{
    double t2 = t * t;
    double t3 = t2 * t;
    double w0 = -0.5 * t3 + t2 - 0.5 * t;
    double w1 =  1.5 * t3 - 2.5 * t2 + 1.0;
    double w2 = -1.5 * t3 + 2.0 * t2 + 0.5 * t;
    double w3 =  0.5 * t3 - 0.5 * t2;
    int n0 = (int)(-w0 * 128.0 + 0.5);
    int n3 = (int)(-w3 * 128.0 + 0.5);
    int p1 = (int)(w1 * 128.0 + 0.5);
    int p2 = (int)(w2 * 128.0 + 0.5);
    int diff = 128 - (p1 + p2 - n0 - n3);
    if (p1 >= p2)
        p1 += diff;
    else
        p2 += diff;
    w[0] = (int16_t)n0;
    w[1] = (int16_t)p1;
    w[2] = (int16_t)p2;
    w[3] = (int16_t)n3;
}

static inline void n3s_cr_taps(double at, int extent, uint16_t idx[4], int16_t w[4])
{
    int base = n3s_floori(at);
    n3s_cr_weights_q7(at - (double)base, w);
    for (int k = 0; k < 4; ++k)
        idx[k] = (uint16_t)n3s_clampi(base - 1 + k, 0, extent - 1);
}

/* Vertical taps of one output row. The bilinear form is the same four taps with zero
 * outer weights, so everything that reads rows or weights stays the same. */
static inline void n3s_v_taps(const cubic_geometry *g, double at, cubic_v4 *v)
{
    if (!g->vlinear) {
        n3s_cr_taps(at, g->height, v->row, v->w);
        return;
    }
    int base = n3s_floori(at);
    int w2 = (int)((at - (double)base) * 128.0 + 0.5);
    v->row[0] = v->row[1] = (uint16_t)n3s_clampi(base, 0, g->height - 1);
    v->row[2] = v->row[3] = (uint16_t)n3s_clampi(base + 1, 0, g->height - 1);
    v->w[0] = v->w[3] = 0;
    v->w[1] = (int16_t)(128 - w2);
    v->w[2] = (int16_t)w2;
}

static inline uint8_t n3s_cr_apply(int s0, int s1, int s2, int s3, const int16_t w[4])
{
    int acc = s1 * w[1] + s2 * w[2] - s0 * w[0] - s3 * w[3];
    if (acc <= 0)
        return 0;
    acc = (acc + 64) >> 7;
    return (uint8_t)(acc > 255 ? 255 : acc);
}

static inline void cubic_cache_reset(cubic_rows *c)
{
    for (int i = 0; i < N3_SCALE_CACHE_SLOTS; ++i) {
        c->y_tag[i] = -1;
        c->c_tag[i] = -1;
    }
}

static inline void cubic_setup(cubic_geometry *g, int height, int aspect, int field, int parity)
{
    int f = field ? 1 : 0;
    int p = parity ? 1 : 0;
    int a = aspect ? 1 : 0;
    if (height < 1)
        height = 1;
    if (g->height == height && g->aspect == a && g->field == f && g->parity == p)
        return;

    g->height = height;
    g->aspect = a;
    g->field = f;
    g->parity = p;
    g->w = a ? N3_SCALE_DST_W : N3_SCALE_43_W;
    g->x = (N3_SCALE_DST_W - g->w) / 2;

    for (int x = 0; x < g->w; ++x) {
        double at = ((double)x + 0.5) * (double)N3_SCALE_SRC_W / (double)g->w - 0.5;
        n3s_cr_taps(at, N3_SCALE_SRC_W, g->hy[x].idx, g->hy[x].w);
        double nr = at + 0.5;
        g->y_near[x] = (uint16_t)n3s_clampi(nr < 0.0 ? 0 : (int)nr, 0, N3_SCALE_SRC_W - 1);
    }

    /* Record canonical interior weights for the 16:9 3x periodic path. */
    for (int phase = 0; phase < 3; ++phase) {
        for (int k = 0; k < 4; ++k)
            g->tri_w[phase][k] = (uint8_t)g->hy[3 * 2 + phase].w[k];
    }

    const int cw = g->w / 2;
    for (int x = 0; x < cw; ++x) {
        double at = ((double)x + 0.5) * (double)N3_SCALE_SRC_CW / (double)cw - 0.5;
        int b = n3s_floori(at);
        int w1 = n3s_clampi((int)((at - (double)b) * 128.0 + 0.5), 0, 128);
        g->hc[x].i0 = (uint16_t)n3s_clampi(b, 0, N3_SCALE_SRC_CW - 1);
        g->hc[x].i1 = (uint16_t)n3s_clampi(b + 1, 0, N3_SCALE_SRC_CW - 1);
        g->hc[x].w0 = (uint8_t)(128 - w1);
        g->hc[x].w1 = (uint8_t)w1;
    }

    if (!a) {
        /* Blocks 1..9 are clear of the clamped left edge. */
        for (int b = 1; b <= N3_SCALE_BLK_PERIOD; ++b) {
            const int p9 = b % N3_SCALE_BLK_PERIOD, x0 = b * N3_SCALE_BLK;
            const int lb = g->hy[x0].idx[0], cb = g->hc[x0].i0;
            for (int i = 0; i < N3_SCALE_BLK; ++i) {
                for (int k = 0; k < 4; ++k) {
                    g->blk_tap[p9][k][i] = (uint8_t)(g->hy[x0 + i].idx[k] - lb);
                    g->blk_w[p9][k][i] = (uint8_t)g->hy[x0 + i].w[k];
                }
                g->blk_near[p9][i] = (uint8_t)(g->y_near[x0 + i] - lb);
                g->blk_ctap[p9][0][i] = (uint8_t)(g->hc[x0 + i].i0 - cb);
                g->blk_ctap[p9][1][i] = (uint8_t)(g->hc[x0 + i].i1 - cb);
                g->blk_cw[p9][0][i] = g->hc[x0 + i].w0;
                g->blk_cw[p9][1][i] = g->hc[x0 + i].w1;
            }
        }
    }

    const double shift = f ? (0.25 - 0.5 * (double)p) : 0.0;
    const double half_step = 0.5 * (double)height / (double)N3_SCALE_DST_H;
    for (int y = 0; y < N3_SCALE_DST_H; ++y) {
        double at = ((double)y + 0.5) * (double)height / (double)N3_SCALE_DST_H - 0.5 + shift;
        n3s_v_taps(g, at, &g->dy[y]);
        if ((y & 1) == 0) {
            int yc = y >> 1;
            n3s_v_taps(g, at + half_step, &g->dc[yc]);
            uint16_t m = g->dc[yc].row[3];
            if (g->dy[y].row[3] > m)
                m = g->dy[y].row[3];
            g->pair_req[yc] = m;
        } else {
            int yc = y >> 1;
            if (g->dy[y].row[3] > g->pair_req[yc])
                g->pair_req[yc] = g->dy[y].row[3];
        }
    }
}

/* Return the largest even output row whose required source rows are all < rows_ready. */
static inline int cubic_out_rows_ready(const cubic_geometry *g, int rows_ready)
{
    if (rows_ready <= 0)
        return 0;
    if (rows_ready >= g->height)
        return N3_SCALE_DST_H;
    int yc = 0;
    while (yc + 32 <= N3_SCALE_DST_H / 2 && (int)g->pair_req[yc + 31] < rows_ready)
        yc += 32;
    while (yc < N3_SCALE_DST_H / 2 && (int)g->pair_req[yc] < rows_ready)
        ++yc;
    return yc << 1;
}

/* Build OSD stroke + +-2 dilation guard mask on 640 source luma bytes. */
static inline void n3s_build_osd_mask(const uint8_t *src, uint8_t mask[N3_SCALE_SRC_W])
{
#ifdef N3_SCALE_NEON
    uint8_t dark[N3_SCALE_SRC_W + 32];
    uint8_t hit[N3_SCALE_SRC_W + 32];
    const uint8x16_t th_dark = vdupq_n_u8(80);
    const uint8x16_t th_bright = vdupq_n_u8(188);

    memset(dark, 0, sizeof dark);
    for (int x = 0; x < N3_SCALE_SRC_W; x += 16)
        vst1q_u8(dark + 16 + x, vcleq_u8(vld1q_u8(src + x), th_dark));

    memset(hit, 0, 16);
    memset(hit + 16 + N3_SCALE_SRC_W, 0, 16);
    for (int x = 0; x < N3_SCALE_SRC_W; x += 16) {
        uint8x16_t prev = vld1q_u8(dark + x);
        uint8x16_t cur  = vld1q_u8(dark + 16 + x);
        uint8x16_t next = vld1q_u8(dark + 32 + x);
        uint8x16_t near_dark = vorrq_u8(cur,
            vorrq_u8(vorrq_u8(vextq_u8(prev, cur, 15), vextq_u8(cur, next, 1)),
                     vorrq_u8(vorrq_u8(vextq_u8(prev, cur, 14), vextq_u8(cur, next, 2)),
                              vorrq_u8(vextq_u8(prev, cur, 13), vextq_u8(cur, next, 3)))));
        uint8x16_t bright = vcgeq_u8(vld1q_u8(src + x), th_bright);
        vst1q_u8(hit + 16 + x, vandq_u8(bright, near_dark));
    }

    for (int x = 0; x < N3_SCALE_SRC_W; x += 16) {
        uint8x16_t prev = vld1q_u8(hit + x);
        uint8x16_t cur  = vld1q_u8(hit + 16 + x);
        uint8x16_t next = vld1q_u8(hit + 32 + x);
        uint8x16_t dilated = vorrq_u8(cur,
            vorrq_u8(vorrq_u8(vextq_u8(prev, cur, 15), vextq_u8(cur, next, 1)),
                     vorrq_u8(vextq_u8(prev, cur, 14), vextq_u8(cur, next, 2))));
        vst1q_u8(mask + x, dilated);
    }
#else
    uint8_t hit[N3_SCALE_SRC_W];
    memset(hit, 0, sizeof hit);
    memset(mask, 0, N3_SCALE_SRC_W);
    for (int x = 0; x < N3_SCALE_SRC_W; ++x) {
        if (src[x] < 188)
            continue;
        int lo = x > 3 ? x - 3 : 0;
        int hi = x + 3 < N3_SCALE_SRC_W ? x + 3 : N3_SCALE_SRC_W - 1;
        for (int xx = lo; xx <= hi; ++xx) {
            if (src[xx] <= 80) {
                hit[x] = 1;
                break;
            }
        }
    }
    for (int x = 0; x < N3_SCALE_SRC_W; ++x) {
        if (!hit[x])
            continue;
        int lo = x > 2 ? x - 2 : 0;
        int hi = x + 2 < N3_SCALE_SRC_W ? x + 2 : N3_SCALE_SRC_W - 1;
        for (int xx = lo; xx <= hi; ++xx)
            mask[xx] = 1;
    }
#endif
}

static inline void n3s_h_luma_scalar_range(const cubic_geometry *g, const uint8_t *src,
                                           const uint8_t mask[N3_SCALE_SRC_W],
                                           int x_begin, int x_end, uint8_t *out)
{
    for (int x = x_begin; x < x_end; ++x) {
        int near = (int)g->y_near[x];
        if (mask[near]) {
            out[x] = src[near];
        } else {
            const cubic_h4 *h = &g->hy[x];
            out[x] = n3s_cr_apply(src[h->idx[0]], src[h->idx[1]],
                                  src[h->idx[2]], src[h->idx[3]], h->w);
        }
    }
}

#ifdef N3_SCALE_NEON
static inline uint8x16_t n3s_neon_cr4_u8(uint8x16_t s0, uint8x16_t s1,
                                         uint8x16_t s2, uint8x16_t s3,
                                         uint8x16_t w0, uint8x16_t w1,
                                         uint8x16_t w2, uint8x16_t w3)
{
    uint16x8_t p_lo = vmull_u8(vget_low_u8(s1), vget_low_u8(w1));
    uint16x8_t n_lo = vmull_u8(vget_low_u8(s0), vget_low_u8(w0));
    uint16x8_t p_hi = vmull_high_u8(s1, w1);
    uint16x8_t n_hi = vmull_high_u8(s0, w0);
    p_lo = vmlal_u8(p_lo, vget_low_u8(s2), vget_low_u8(w2));
    n_lo = vmlal_u8(n_lo, vget_low_u8(s3), vget_low_u8(w3));
    p_hi = vmlal_high_u8(p_hi, s2, w2);
    n_hi = vmlal_high_u8(n_hi, s3, w3);
    return vqrshrn_high_n_u16(vqrshrn_n_u16(vqsubq_u16(p_lo, n_lo), 7), vqsubq_u16(p_hi, n_hi), 7);
}
#endif

static inline void n3s_h_luma(const cubic_geometry *g, const uint8_t *src, uint8_t *out)
{
    uint8_t mask[N3_SCALE_SRC_W];
    n3s_build_osd_mask(src, mask);

#ifdef N3_SCALE_NEON
    if (g->aspect) {
        /* Boundary triplets k = 0, 1 and k = 626..639 handled in scalar;
         * interior k = 2..625 uses unaligned contiguous loads in 16-col chunks. */
        n3s_h_luma_scalar_range(g, src, mask, 0, 6, out);

        const uint8x16_t p0w0 = vdupq_n_u8(g->tri_w[0][0]), p0w1 = vdupq_n_u8(g->tri_w[0][1]);
        const uint8x16_t p0w2 = vdupq_n_u8(g->tri_w[0][2]), p0w3 = vdupq_n_u8(g->tri_w[0][3]);
        const uint8x16_t p2w0 = vdupq_n_u8(g->tri_w[2][0]), p2w1 = vdupq_n_u8(g->tri_w[2][1]);
        const uint8x16_t p2w2 = vdupq_n_u8(g->tri_w[2][2]), p2w3 = vdupq_n_u8(g->tri_w[2][3]);

        int k = 2;
        for (; k + 16 <= 638; k += 16) {
            uint8x16_t sm2 = vld1q_u8(src + k - 2);
            uint8x16_t sm1 = vld1q_u8(src + k - 1);
            uint8x16_t s0  = vld1q_u8(src + k);
            uint8x16_t sp1 = vld1q_u8(src + k + 1);
            uint8x16_t sp2 = vld1q_u8(src + k + 2);
            uint8x16_t msk = vld1q_u8(mask + k);

            uint8x16x3_t tri;
            tri.val[0] = vbslq_u8(msk, s0, n3s_neon_cr4_u8(sm2, sm1, s0, sp1, p0w0, p0w1, p0w2, p0w3));
            tri.val[1] = s0;
            tri.val[2] = vbslq_u8(msk, s0, n3s_neon_cr4_u8(sm1, s0, sp1, sp2, p2w0, p2w1, p2w2, p2w3));
            vst3q_u8(out + 3 * k, tri);
        }
        n3s_h_luma_scalar_range(g, src, mask, 3 * k, N3_SCALE_DST_W, out);
        return;
    }
    /* 4:3: one 16-byte window covers the taps of 16 outputs; edge blocks are scalar. */
    int b = 1;
    n3s_h_luma_scalar_range(g, src, mask, 0, N3_SCALE_BLK, out);
    for (; (b + 1) * N3_SCALE_BLK <= g->w; ++b) {
        const int base = g->hy[b * N3_SCALE_BLK].idx[0], p9 = b % N3_SCALE_BLK_PERIOD;
        if (base + 16 > N3_SCALE_SRC_W)
            break;
        const uint8x16_t win = vld1q_u8(src + base), near = vld1q_u8(g->blk_near[p9]);
        const uint8x16_t v = n3s_neon_cr4_u8(
            vqtbl1q_u8(win, vld1q_u8(g->blk_tap[p9][0])), vqtbl1q_u8(win, vld1q_u8(g->blk_tap[p9][1])),
            vqtbl1q_u8(win, vld1q_u8(g->blk_tap[p9][2])), vqtbl1q_u8(win, vld1q_u8(g->blk_tap[p9][3])),
            vld1q_u8(g->blk_w[p9][0]), vld1q_u8(g->blk_w[p9][1]),
            vld1q_u8(g->blk_w[p9][2]), vld1q_u8(g->blk_w[p9][3]));
        vst1q_u8(out + b * N3_SCALE_BLK,
                 vbslq_u8(vqtbl1q_u8(vld1q_u8(mask + base), near), vqtbl1q_u8(win, near), v));
    }
    n3s_h_luma_scalar_range(g, src, mask, b * N3_SCALE_BLK, g->w, out);
    return;
#endif
    n3s_h_luma_scalar_range(g, src, mask, 0, g->w, out);
}

static inline void n3s_h_chroma_scalar_range(const cubic_geometry *g,
                                             const uint8_t *cb, const uint8_t *cr,
                                             int x_begin, int x_end, uint8_t *out)
{
    for (int x = x_begin; x < x_end; ++x) {
        const cubic_h2 *h = &g->hc[x];
        out[2 * x + 0] = (uint8_t)(((int)cb[h->i0] * h->w0 + (int)cb[h->i1] * h->w1 + 64) >> 7);
        out[2 * x + 1] = (uint8_t)(((int)cr[h->i0] * h->w0 + (int)cr[h->i1] * h->w1 + 64) >> 7);
    }
}

static inline void n3s_h_chroma(const cubic_geometry *g, const uint8_t *src, uint8_t *out)
{
    const uint8_t *cb = src + N3_SCALE_SRC_W;
    const uint8_t *cr = src + N3_SCALE_SRC_W + N3_SCALE_SRC_CW;
    const int cw = g->w / 2;

#ifdef N3_SCALE_NEON
    if (g->aspect) {
        const uint8x8_t w85 = vdup_n_u8(85);
        const uint8x8_t w43 = vdup_n_u8(43);

        /* Output pixels 0..2 (source k = 0); the vector loop starts at pixel 3 * k = 3. */
        n3s_h_chroma_scalar_range(g, cb, cr, 0, 3, out);
        int k = 1;
        for (; k + 8 <= 319; k += 8) {
            uint8x8_t cb_m = vld1_u8(cb + k - 1);
            uint8x8_t cb_0 = vld1_u8(cb + k);
            uint8x8_t cb_p = vld1_u8(cb + k + 1);
            uint8x8_t cr_m = vld1_u8(cr + k - 1);
            uint8x8_t cr_0 = vld1_u8(cr + k);
            uint8x8_t cr_p = vld1_u8(cr + k + 1);

            uint8x8_t cb_left  = vqrshrn_n_u16(vmlal_u8(vmull_u8(cb_m, w43), cb_0, w85), 7);
            uint8x8_t cb_right = vqrshrn_n_u16(vmlal_u8(vmull_u8(cb_0, w85), cb_p, w43), 7);
            uint8x8_t cr_left  = vqrshrn_n_u16(vmlal_u8(vmull_u8(cr_m, w43), cr_0, w85), 7);
            uint8x8_t cr_right = vqrshrn_n_u16(vmlal_u8(vmull_u8(cr_0, w85), cr_p, w43), 7);

            uint8x8x2_t z0 = vzip_u8(cb_left,  cr_left);
            uint8x8x2_t z1 = vzip_u8(cb_0,     cr_0);
            uint8x8x2_t z2 = vzip_u8(cb_right, cr_right);

            uint16x4x3_t lo, hi;
            lo.val[0] = vreinterpret_u16_u8(z0.val[0]);
            lo.val[1] = vreinterpret_u16_u8(z1.val[0]);
            lo.val[2] = vreinterpret_u16_u8(z2.val[0]);
            vst3_u16((uint16_t *)(out + 6 * k), lo);

            hi.val[0] = vreinterpret_u16_u8(z0.val[1]);
            hi.val[1] = vreinterpret_u16_u8(z1.val[1]);
            hi.val[2] = vreinterpret_u16_u8(z2.val[1]);
            vst3_u16((uint16_t *)(out + 6 * (k + 4)), hi);
        }
        n3s_h_chroma_scalar_range(g, cb, cr, 3 * k, cw, out);
        return;
    }
    int b = 1;
    n3s_h_chroma_scalar_range(g, cb, cr, 0, N3_SCALE_BLK, out);
    for (; (b + 1) * N3_SCALE_BLK <= cw; ++b) {
        const int base = g->hc[b * N3_SCALE_BLK].i0, p9 = b % N3_SCALE_BLK_PERIOD;
        if (base + 16 > N3_SCALE_SRC_CW)
            break;
        const uint8x16_t t0 = vld1q_u8(g->blk_ctap[p9][0]), t1 = vld1q_u8(g->blk_ctap[p9][1]);
        const uint8x16_t w0 = vld1q_u8(g->blk_cw[p9][0]), w1 = vld1q_u8(g->blk_cw[p9][1]);
        const uint8_t *plane[2] = { cb + base, cr + base };
        uint8x16x2_t px;
        for (int c = 0; c < 2; ++c) {
            const uint8x16_t win = vld1q_u8(plane[c]);
            const uint8x16_t a0 = vqtbl1q_u8(win, t0), a1 = vqtbl1q_u8(win, t1);
            uint16x8_t lo = vmull_u8(vget_low_u8(a0), vget_low_u8(w0));
            uint16x8_t hi = vmull_high_u8(a0, w0);
            lo = vmlal_u8(lo, vget_low_u8(a1), vget_low_u8(w1));
            hi = vmlal_high_u8(hi, a1, w1);
            px.val[c] = vrshrn_high_n_u16(vrshrn_n_u16(lo, 7), hi, 7);
        }
        vst2q_u8(out + 2 * b * N3_SCALE_BLK, px);
    }
    n3s_h_chroma_scalar_range(g, cb, cr, b * N3_SCALE_BLK, cw, out);
    return;
#endif
    n3s_h_chroma_scalar_range(g, cb, cr, 0, cw, out);
}

static inline void n3s_v_cr_row(const uint8_t *r0, const uint8_t *r1,
                                const uint8_t *r2, const uint8_t *r3,
                                const int16_t w[4], int width, uint8_t *out)
{
#ifdef N3_SCALE_NEON
    const uint8x16_t w0 = vdupq_n_u8((uint8_t)w[0]);
    const uint8x16_t w1 = vdupq_n_u8((uint8_t)w[1]);
    const uint8x16_t w2 = vdupq_n_u8((uint8_t)w[2]);
    const uint8x16_t w3 = vdupq_n_u8((uint8_t)w[3]);
    int x = 0;
    /* No outer taps: the same arithmetic without the two subtracted products. */
    for (; !(w[0] | w[3]) && x + 32 <= width; x += 32) {
        const uint8x16_t a1 = vld1q_u8(r1 + x), a2 = vld1q_u8(r2 + x);
        const uint8x16_t b1 = vld1q_u8(r1 + x + 16), b2 = vld1q_u8(r2 + x + 16);
        uint16x8_t al = vmull_u8(vget_low_u8(a1), vget_low_u8(w1));
        uint16x8_t ah = vmull_high_u8(a1, w1);
        uint16x8_t bl = vmull_u8(vget_low_u8(b1), vget_low_u8(w1));
        uint16x8_t bh = vmull_high_u8(b1, w1);
        al = vmlal_u8(al, vget_low_u8(a2), vget_low_u8(w2));
        ah = vmlal_high_u8(ah, a2, w2);
        bl = vmlal_u8(bl, vget_low_u8(b2), vget_low_u8(w2));
        bh = vmlal_high_u8(bh, b2, w2);
        vst1q_u8(out + x, vrshrn_high_n_u16(vrshrn_n_u16(al, 7), ah, 7));
        vst1q_u8(out + x + 16, vrshrn_high_n_u16(vrshrn_n_u16(bl, 7), bh, 7));
    }
    /* 32 pixels per step: the in-order A55 would otherwise stall on multiply latency. */
    for (; x + 32 <= width; x += 32) {
        uint8x16_t a = n3s_neon_cr4_u8(vld1q_u8(r0 + x), vld1q_u8(r1 + x),
                                       vld1q_u8(r2 + x), vld1q_u8(r3 + x), w0, w1, w2, w3);
        uint8x16_t b = n3s_neon_cr4_u8(vld1q_u8(r0 + x + 16), vld1q_u8(r1 + x + 16),
                                       vld1q_u8(r2 + x + 16), vld1q_u8(r3 + x + 16), w0, w1, w2, w3);
        vst1q_u8(out + x, a);
        vst1q_u8(out + x + 16, b);
    }
    for (; x + 16 <= width; x += 16) {
        uint8x16_t v = n3s_neon_cr4_u8(vld1q_u8(r0 + x), vld1q_u8(r1 + x),
                                       vld1q_u8(r2 + x), vld1q_u8(r3 + x),
                                       w0, w1, w2, w3);
        vst1q_u8(out + x, v);
    }
    for (; x < width; ++x)
        out[x] = n3s_cr_apply(r0[x], r1[x], r2[x], r3[x], w);
#else
    for (int x = 0; x < width; ++x)
        out[x] = n3s_cr_apply(r0[x], r1[x], r2[x], r3[x], w);
#endif
}

static inline const uint8_t *n3s_fetch_y(const cubic_geometry *g, cubic_rows *c,
                                         const uint8_t *src, int pitch, uint16_t sr)
{
    int slot = sr & (N3_SCALE_CACHE_SLOTS - 1);
    if (c->y_tag[slot] != (int)sr) {
        n3s_h_luma(g, src + (size_t)sr * (size_t)pitch, c->y_buf[slot]);
        c->y_tag[slot] = (int)sr;
    }
    return c->y_buf[slot];
}

static inline const uint8_t *n3s_fetch_c(const cubic_geometry *g, cubic_rows *c,
                                         const uint8_t *src, int pitch, uint16_t sr)
{
    int slot = sr & (N3_SCALE_CACHE_SLOTS - 1);
    if (c->c_tag[slot] != (int)sr) {
        n3s_h_chroma(g, src + (size_t)sr * (size_t)pitch, c->c_buf[slot]);
        c->c_tag[slot] = (int)sr;
    }
    return c->c_buf[slot];
}

static inline void cubic_render_rows(const cubic_geometry *g, cubic_rows *c,
                                     const uint8_t *src, int pitch,
                                     uint8_t *dst, int dst_stride,
                                     int y_from, int y_to,
                                     cubic_overlay ov_fn, const void *ov_ctx)
{
    uint8_t row_stage[N3_SCALE_DST_W];
    const int x0 = g->x;
    const int w = g->w;
    const int right_pad = N3_SCALE_DST_W - (x0 + w);

    if (y_from < 0)
        y_from = 0;
    if (y_to > N3_SCALE_DST_H)
        y_to = N3_SCALE_DST_H;

    for (int y = y_from; y < y_to; ++y) {
        const cubic_v4 *vy = &g->dy[y];
        const uint8_t *yr0 = n3s_fetch_y(g, c, src, pitch, vy->row[0]);
        const uint8_t *yr1 = n3s_fetch_y(g, c, src, pitch, vy->row[1]);
        const uint8_t *yr2 = n3s_fetch_y(g, c, src, pitch, vy->row[2]);
        const uint8_t *yr3 = n3s_fetch_y(g, c, src, pitch, vy->row[3]);

        /* An overlay reads the row back, so it is staged in cached memory; without one
         * the row goes straight to the frame. */
        uint8_t *line = dst + (size_t)y * (size_t)dst_stride;
        uint8_t *to = ov_fn ? row_stage : line;
        if (x0 > 0) {
            memset(to, 16, (size_t)x0);
            if (right_pad > 0)
                memset(to + x0 + w, 16, (size_t)right_pad);
        }
        n3s_v_cr_row(yr0, yr1, yr2, yr3, vy->w, w, to + x0);
        if (ov_fn) {
            ov_fn(row_stage, y, 0, ov_ctx);
            memcpy(line, row_stage, N3_SCALE_DST_W);
        }

        if ((y & 1) == 0) {
            int yc = y >> 1;
            const cubic_v4 *vc = &g->dc[yc];
            const uint8_t *cr0 = n3s_fetch_c(g, c, src, pitch, vc->row[0]);
            const uint8_t *cr1 = n3s_fetch_c(g, c, src, pitch, vc->row[1]);
            const uint8_t *cr2 = n3s_fetch_c(g, c, src, pitch, vc->row[2]);
            const uint8_t *cr3 = n3s_fetch_c(g, c, src, pitch, vc->row[3]);

            line = dst + (size_t)(N3_SCALE_DST_H + yc) * (size_t)dst_stride;
            to = ov_fn ? row_stage : line;
            if (x0 > 0) {
                memset(to, 128, (size_t)x0);
                if (right_pad > 0)
                    memset(to + x0 + w, 128, (size_t)right_pad);
            }
            n3s_v_cr_row(cr0, cr1, cr2, cr3, vc->w, w, to + x0);
            if (ov_fn) {
                ov_fn(row_stage, y, 1, ov_ctx);
                memcpy(line, row_stage, N3_SCALE_DST_W);
            }
        }
    }
}

#endif /* N3_SCALE_YUV_H */
