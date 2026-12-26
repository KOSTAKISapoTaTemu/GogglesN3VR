/* SPDX-License-Identifier: GPL-3.0-or-later. From AnalG3N 7122be1. */
/* cvbs_yuv.c - HYBRID preset: fields as YUV rows (cvbs.h CVBS_YUV_ROW: Y[640], Cb[320], Cr[320], BT.709 video
 * range). Temporal grain filter, concealment, native (deinterlaced) rows and the 640x360 ARGB DVR canvas. */
#include "cvbs_int.h"
#include "cvbs_math.h"
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#define W  CVBS_W
#define C2 (CVBS_W / 2)
#define RB CVBS_YUV_ROW

#if defined(__aarch64__)
#include "cvbs_yuv_neon.h"
#endif

static inline const uint8_t *frow(const uint32_t *f, int y) { return (const uint8_t *)f + y * RB; }
static inline uint8_t *crow(const cvbs_t *d, int y) { return (uint8_t *)d->fb + y * RB; }
static inline int blend(int c, int p, int w) { return c + (((p - c) * w + 64) >> 7); }   /* w / 128 of p */

/* ---------------------------------------------------------------- temporal grain filter
 * Per Y pixel: signed difference to the last field of this parity (already filtered: a recursive IIR), summed over
 * 5 px. FM grain is zero-mean and cancels in the sum, motion does not. |sum| <= 15 (static) -> 80/128 = 62.5 % of
 * the previous field; ramps to 0 at |sum| >= 40 (moving). Chroma takes the smaller weight of its pixel pair and of
 * its own change (Cb and Cr each summed over 3 samples: <= 9 still, >= 24 moving): colour can change at the same
 * brightness (a screen, a light), and blending it then leaves coloured trails. */
static inline int grain_w(int s)
{
    s = s < 0 ? -s : s;
    s = ((40 - s) * 13) >> 2;
    return s < 0 ? 0 : s > 80 ? 80 : s;
}

static inline int grain_wc(int s)
{
    s = s < 0 ? -s : s;
    s = ((24 - s) * 43) >> 3;
    return s < 0 ? 0 : s > 80 ? 80 : s;
}

void cvbs_grain_row_ref(uint8_t *cur, const uint8_t *prev)
{
    int16_t db[C2 + 2], dr[C2 + 2];
    for (int i = 0; i < C2; i++) {
        db[i + 1] = (int16_t)(cur[W + i] - prev[W + i]);
        dr[i + 1] = (int16_t)(cur[W + C2 + i] - prev[W + C2 + i]);
    }
    db[0] = db[1]; db[C2 + 1] = db[C2];
    dr[0] = dr[1]; dr[C2 + 1] = dr[C2];
    int16_t dd[W + 4];
    uint8_t wv[W];
    for (int x = 0; x < W; x++) dd[x + 2] = (int16_t)(cur[x] - prev[x]);
    dd[0] = dd[1] = dd[2];
    dd[W + 2] = dd[W + 3] = dd[W + 1];
    for (int x = 0; x < W; x++) wv[x] = (uint8_t)grain_w(dd[x] + dd[x + 1] + dd[x + 2] + dd[x + 3] + dd[x + 4]);
    for (int x = 0; x < W; x++) cur[x] = (uint8_t)blend(cur[x], prev[x], wv[x]);
    for (int i = 0; i < C2; i++) {
        int w = wv[2 * i] < wv[2 * i + 1] ? wv[2 * i] : wv[2 * i + 1];
        int wb = grain_wc(db[i] + db[i + 1] + db[i + 2]), wr = grain_wc(dr[i] + dr[i + 1] + dr[i + 2]);
        w = w < wb ? w : wb;
        w = w < wr ? w : wr;
        cur[W + i] = (uint8_t)blend(cur[W + i], prev[W + i], w);
        cur[W + C2 + i] = (uint8_t)blend(cur[W + C2 + i], prev[W + C2 + i], w);
    }
}

/* weak_adapt: the same filter on motion sums scaled by q / 256 (q = 256: exactly cvbs_grain_row_ref). Noise sums grow
 * with the picture noise and read as motion, so the filter stopped where it is needed most. */
void cvbs_grain_row_t_ref(uint8_t *cur, const uint8_t *prev, int qy, int qc)
{
    int16_t db[C2 + 2], dr[C2 + 2];
    for (int i = 0; i < C2; i++) {
        db[i + 1] = (int16_t)(cur[W + i] - prev[W + i]);
        dr[i + 1] = (int16_t)(cur[W + C2 + i] - prev[W + C2 + i]);
    }
    db[0] = db[1]; db[C2 + 1] = db[C2];
    dr[0] = dr[1]; dr[C2 + 1] = dr[C2];
    int16_t dd[W + 4];
    uint8_t wv[W];
    for (int x = 0; x < W; x++) dd[x + 2] = (int16_t)(cur[x] - prev[x]);
    dd[0] = dd[1] = dd[2];
    dd[W + 2] = dd[W + 3] = dd[W + 1];
    for (int x = 0; x < W; x++)
        wv[x] = (uint8_t)grain_w(((dd[x] + dd[x + 1] + dd[x + 2] + dd[x + 3] + dd[x + 4]) * qy) >> 8);
    for (int x = 0; x < W; x++) cur[x] = (uint8_t)blend(cur[x], prev[x], wv[x]);
    for (int i = 0; i < C2; i++) {
        int w = wv[2 * i] < wv[2 * i + 1] ? wv[2 * i] : wv[2 * i + 1];
        int wb = grain_wc(((db[i] + db[i + 1] + db[i + 2]) * qc) >> 8), wr = grain_wc(((dr[i] + dr[i + 1] + dr[i + 2]) * qc) >> 8);
        w = w < wb ? w : wb;
        w = w < wr ? w : wr;
        cur[W + i] = (uint8_t)blend(cur[W + i], prev[W + i], w);
        cur[W + C2 + i] = (uint8_t)blend(cur[W + C2 + i], prev[W + C2 + i], w);
    }
}

#if defined(__aarch64__)
static inline uint8x8_t blend8(uint8x8_t c8, uint8x8_t p8, int16x8_t w)
{
    int16x8_t c = vreinterpretq_s16_u16(vmovl_u8(c8)), p = vreinterpretq_s16_u16(vmovl_u8(p8));
    return vqmovun_s16(vaddq_s16(c, vrshrq_n_s16(vmulq_s16(vsubq_s16(p, c), w), 7)));
}

void cvbs_grain_row(uint8_t *cur, const uint8_t *prev)   /* bit-identical to cvbs_grain_row_ref */
{
    int16_t dd[W + 8], wv[W];
    for (int x = 0; x < W; x += 16) {
        uint8x16_t c = vld1q_u8(cur + x), p = vld1q_u8(prev + x);
        vst1q_s16(dd + x + 2, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(c), vget_low_u8(p))));
        vst1q_s16(dd + x + 10, vreinterpretq_s16_u16(vsubl_high_u8(c, p)));
    }
    dd[0] = dd[1] = dd[2];
    dd[W + 2] = dd[W + 3] = dd[W + 1];
    const int16x8_t k40 = vdupq_n_s16(40), z = vdupq_n_s16(0), k80 = vdupq_n_s16(80);
    for (int x = 0; x < W; x += 8) {
        int16x8_t s = vaddq_s16(vaddq_s16(vld1q_s16(dd + x), vld1q_s16(dd + x + 1)),
                                vaddq_s16(vaddq_s16(vld1q_s16(dd + x + 2), vld1q_s16(dd + x + 3)), vld1q_s16(dd + x + 4)));
        int16x8_t w = vshrq_n_s16(vmulq_n_s16(vsubq_s16(k40, vabsq_s16(s)), 13), 2);
        w = vminq_s16(vmaxq_s16(w, z), k80);
        vst1q_s16(wv + x, w);
        vst1_u8(cur + x, blend8(vld1_u8(cur + x), vld1_u8(prev + x), w));
    }
    int16_t db[C2 + 8], dr[C2 + 8];
    for (int i = 0; i < C2; i += 16) {
        uint8x16_t cb = vld1q_u8(cur + W + i), pb = vld1q_u8(prev + W + i);
        uint8x16_t cr = vld1q_u8(cur + W + C2 + i), pr = vld1q_u8(prev + W + C2 + i);
        vst1q_s16(db + i + 1, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(cb), vget_low_u8(pb))));
        vst1q_s16(db + i + 9, vreinterpretq_s16_u16(vsubl_high_u8(cb, pb)));
        vst1q_s16(dr + i + 1, vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(cr), vget_low_u8(pr))));
        vst1q_s16(dr + i + 9, vreinterpretq_s16_u16(vsubl_high_u8(cr, pr)));
    }
    db[0] = db[1]; db[C2 + 1] = db[C2];
    dr[0] = dr[1]; dr[C2 + 1] = dr[C2];
    const int16x8_t k24 = vdupq_n_s16(24);
    for (int i = 0; i < C2; i += 8) {
        int16x8x2_t pr = vld2q_s16(wv + 2 * i);
        int16x8_t w = vminq_s16(pr.val[0], pr.val[1]);
        int16x8_t sb = vaddq_s16(vaddq_s16(vld1q_s16(db + i), vld1q_s16(db + i + 1)), vld1q_s16(db + i + 2));
        int16x8_t sr = vaddq_s16(vaddq_s16(vld1q_s16(dr + i), vld1q_s16(dr + i + 1)), vld1q_s16(dr + i + 2));
        int16x8_t wb = vminq_s16(vmaxq_s16(vshrq_n_s16(vmulq_n_s16(vsubq_s16(k24, vabsq_s16(sb)), 43), 3), z), k80);
        int16x8_t wr = vminq_s16(vmaxq_s16(vshrq_n_s16(vmulq_n_s16(vsubq_s16(k24, vabsq_s16(sr)), 43), 3), z), k80);
        w = vminq_s16(w, vminq_s16(wb, wr));
        vst1_u8(cur + W + i, blend8(vld1_u8(cur + W + i), vld1_u8(prev + W + i), w));
        vst1_u8(cur + W + C2 + i, blend8(vld1_u8(cur + W + C2 + i), vld1_u8(prev + W + C2 + i), w));
    }
}
/* weak_adapt: the NEON kernel (cvbs_yuv_neon.h) for q in 0 .. 256 (cvbs_grain_q gives 64 .. 256), bit-identical to
 * the reference; both 256 is the shipped filter itself */
void cvbs_grain_row_t(uint8_t *cur, const uint8_t *prev, int qy, int qc)
{
    if (qy == 256 && qc == 256) cvbs_grain_row(cur, prev);
    else if ((unsigned)qy <= 256u && (unsigned)qc <= 256u) grain_row_t_neon(cur, prev, qy, qc);
    else cvbs_grain_row_t_ref(cur, prev, qy, qc);
}
#else
void cvbs_grain_row(uint8_t *cur, const uint8_t *prev) { cvbs_grain_row_ref(cur, prev); }
void cvbs_grain_row_t(uint8_t *cur, const uint8_t *prev, int qy, int qc) { cvbs_grain_row_t_ref(cur, prev, qy, qc); }
#endif

/* ---------------------------------------------------------------- weak-signal experiments (cfg.weak_adapt) */
float cvbs_noise_y(const cvbs_t *d)
{
    const float span = (float)d->std->span_ratio * d->depth_f;
    return span > 0.0f ? d->nz_f * (219.0f / span) : 0.0f;
}

int cvbs_adaptive_thr(const cvbs_t *d)
{
    if (!(d->wa & WA_ADAPT)) return 6;
    return clampi(6 + (int)(WA_ADAPT_K * cvbs_noise_y(d) + 0.5f), 6, WA_ADAPT_MAX);
}

void cvbs_grain_q(const cvbs_t *d, int *qy, int *qc)
{
    const float n = cvbs_noise_y(d);
    *qy = *qc = 256;
    if (!(d->wa & WA_GRAIN) || !(n > WA_GRAIN_N0)) return;
    *qy = *qc = clampi((int)(256.0f * WA_GRAIN_N0 / n), WA_GRAIN_QMIN, 256);
}

/* ---------------------------------------------------------------- chroma_smooth: vertical chroma average
 * At 8 dB the decoded colour turns from line to line (NTSC ~9 deg, PAL ~17 deg in test_cvbs_weak.c): chroma noise, and
 * in PAL the line-alternating phase error a PAL delay line would cancel. Field rows are consecutive lines (in PAL with
 * the V switch already undone), so each decoded row takes [1 2 1] / 4 of its neighbours' Cb / Cr where
 *  - both neighbours are decoded rows in colour whose burst references agree within ~20 deg (no burst step between);
 *  - the luma of the pixel pair and the chroma match (no edge): full weight below a threshold, none above twice it,
 *    thresholds raised with the measured picture noise.
 * The last row of a strip has no row below yet (rows are final when staged): it averages with the row above only.
 * Integer only (the first version took ~13 ms of a field on the A55 with a division per gate and a float square root
 * per pixel): the gate ramp is a multiply by the reciprocal of its threshold, the coring gain a table per noise. */
void cvbs_cs_gate(float n, cvbs_cs_gate_t *g)
{
    const int ty = clampi(CS_TY + (int)(CS_TY_K * n), 1, 255), tc = clampi(CS_TC + (int)(CS_TC_K * n), 1, 255);
    g->ty = (int16_t)ty;
    g->tc = (int16_t)tc;
    g->ky = (int16_t)((16384 + ty - 1) / ty);
    g->kc = (int16_t)((16384 + tc - 1) / tc);
}

/* weight 0 .. 64 for a difference d: 64 up to t, 0 from 2t, between (2t - d) * 64 / t as (2t - d) * ceil(16384 / t) >> 8
 * (never below the division, at most 1 above it). r * k <= t * k < 16384 + t: 16 bits, and at most 64, for t <= 255. */
static inline int cs_wt(int d, int t, int k)
{
    int r = 2 * t - d;
    r = r < 0 ? 0 : r > t ? t : r;
    return (r * k) >> 8;
}

static inline int cs_round8(int a) { return a >= 0 ? (a + 128) >> 8 : -((-a + 128) >> 8); }   /* half away from 0 */

void cvbs_cs_vert_row_ref(uint8_t *c, const uint8_t *y, const uint8_t *uy, const uint8_t *uc, const uint8_t *dy,
                          const uint8_t *dc, const cvbs_cs_gate_t *g)
{
    const int one = !uc || !dc;                          /* one neighbour: [1 1] / 2, the weight doubled */
    for (int i = 0; i < C2; i++) {
        const int cb = c[i], cr = c[C2 + i], y0 = y[2 * i], y1 = y[2 * i + 1];
        int ab = 0, ar = 0;
        for (int s = 0; s < 2; s++) {
            const uint8_t *ny = s ? dy : uy, *nc = s ? dc : uc;
            if (!nc) continue;
            const int wy = cs_wt(__builtin_abs(ny[2 * i] - y0) + __builtin_abs(ny[2 * i + 1] - y1), g->ty, g->ky);
            const int wc = cs_wt(__builtin_abs(nc[i] - cb) + __builtin_abs(nc[C2 + i] - cr), g->tc, g->kc);
            const int w = (wy < wc ? wy : wc) << one;        /* 0 .. 128: |sum| <= 128 x 255, 16 bits */
            ab += w * (nc[i] - cb);
            ar += w * (nc[C2 + i] - cr);
        }
        c[i] = (uint8_t)clampi(cb + cs_round8(ab), 0, 255);
        c[C2 + i] = (uint8_t)clampi(cr + cs_round8(ar), 0, 255);
    }
}

/* CS_CORE: noise adds power to the chroma, so weak colour reads too saturated. |c| -> sqrt(|c|^2 - s^2), s from the
 * measured picture noise: c x g(|c|^2), g = sqrt(1 - s^2 / |c|^2) (0 below s) from a table. Exact |c|^2 below 1024,
 * then steps of 32 (gain at the step's centre: < 0.1 code off for s <= 30). */
void cvbs_cs_core_lut(float s, int16_t *lut)
{
    const float s2 = s * s;
    for (int i = 0; i < CS_GLUT; i++) {
        const float m2 = i < 1024 ? (float)i : (float)((i - 992) << 5) + 15.5f;
        const float g = m2 > s2 ? m_sqrtf((m2 - s2) / m2) : 0.0f;
        lut[i] = (int16_t)clampi((int)(g * 16384.0f + 0.5f), 0, 16384);
    }
}

static inline int cs_round14(int p) { return (p + 8192 - (p < 0)) >> 14; }   /* half away from 0 */

void cvbs_cs_core_row_ref(uint8_t *c, const int16_t *lut)
{
    for (int i = 0; i < C2; i++) {
        const int u = c[i] - 128, v = c[C2 + i] - 128, g = lut[cvbs_cs_gidx(u * u + v * v)];
        c[i] = (uint8_t)(128 + cs_round14(u * g));
        c[C2 + i] = (uint8_t)(128 + cs_round14(v * g));
    }
}

#if defined(__aarch64__)
void cvbs_cs_vert_row(uint8_t *c, const uint8_t *y, const uint8_t *uy, const uint8_t *uc, const uint8_t *dy,
                      const uint8_t *dc, const cvbs_cs_gate_t *g) { cs_vert_row_neon(c, y, uy, uc, dy, dc, g); }
void cvbs_cs_core_row(uint8_t *c, const int16_t *lut) { cs_core_row_neon(c, lut); }
#else
void cvbs_cs_vert_row(uint8_t *c, const uint8_t *y, const uint8_t *uy, const uint8_t *uc, const uint8_t *dy,
                      const uint8_t *dc, const cvbs_cs_gate_t *g) { cvbs_cs_vert_row_ref(c, y, uy, uc, dy, dc, g); }
void cvbs_cs_core_row(uint8_t *c, const int16_t *lut) { cvbs_cs_core_row_ref(c, lut); }
#endif

static int cs_agree(const cvbs_rowc_t *a, const cvbs_rowc_t *b) { return a->rre * b->rre + a->rim * b->rim > CS_AGREE; }
static int cs_row_ok(const cvbs_t *d, int r) { return d->row_ok[r] == 1 && d->rowc[r].color; }

/* Row r of the strip into cs_out, from the rows as they were before smoothing (frame rows only read), averaged with
 * its neighbours, then cored. A row not decoded in colour has no output. */
static void cs_row(cvbs_t *d, const cvbs_cs_job_t *j, int r)
{
    if (!cs_row_ok(d, r)) return;
    const uint8_t *row = crow(d, r);
    const cvbs_rowc_t *rc = &d->rowc[r];
    uint8_t *o = d->cs_out[r];
    m_copy32((uint32_t *)o, (const uint32_t *)(row + W), 2 * C2 / 4);
    if (j->vert) {
        const uint8_t *uy = 0, *uc = 0, *dn = 0;
        if (r > j->r0 ? cs_row_ok(d, r - 1) && cs_agree(&d->rowc[r - 1], rc) : j->uc && cs_agree(&d->rowc[r - 1], rc)) {
            uy = r > j->r0 ? crow(d, r - 1) : j->uy;
            uc = r > j->r0 ? uy + W : j->uc;
        }
        if (r + 1 < j->r1 && cs_row_ok(d, r + 1) && cs_agree(&d->rowc[r + 1], rc)) dn = crow(d, r + 1);
        if (uc || dn) cvbs_cs_vert_row(o, row, uy, uc, dn, dn ? dn + W : 0, &j->g);
    }
    if (j->core) cvbs_cs_core_row(o, d->cs_glut);
}

static void cs_put(cvbs_t *d, int r)                    /* row r's smoothed Cb / Cr back into the frame */
{
    if (cs_row_ok(d, r)) m_copy32((uint32_t *)(crow(d, r) + W), (const uint32_t *)d->cs_out[r], 2 * C2 / 4);
}

/* Per strip, before its rows are rendered: gates, coring table and the row above the strip (cs_last). The noise
 * (nz_f, per field) and the rows' burst references (rowc, sequential before the render) are final by then. */
void cvbs_cs_begin(cvbs_t *d, int r0, int r1, cvbs_cs_job_t *j)
{
    const float n = cvbs_noise_y(d);
    j->r0 = r0;
    j->r1 = r1;
    j->vert = d->cs & CS_VERT;
    j->core = (d->cs & CS_CORE) && n > 0.0f;
    j->uy = j->uc = 0;
    cvbs_cs_gate(n, &j->g);
    if (j->core) {
        const int key = 1 + clampi((int)(CS_CORE_K * n * 16.0f + 0.5f), 0, 16 * 30);
        if (key != d->cs_gkey) { cvbs_cs_core_lut((float)(key - 1) * (1.0f / 16), d->cs_glut); d->cs_gkey = key; }
    }
    const int64_t lam0 = d->lam0 + d->std->first_active;
    if (j->vert && r0 > 0 && d->cs_lam == lam0 + r0 - 1 && cs_row_ok(d, r0 - 1)) {
        j->uy = d->cs_last;
        j->uc = d->cs_last + W;
    }
    for (int r = r0; r < r1; r++) d->cs_st[r] = 0;
}

/* In the render slice of rows [lo, hi) (render_slice in cvbs.c), once row q + 1 is final (rendered, grain-filtered,
 * row_ok set), and with q = hi - 1 after the slice's last row. A row reads its neighbours final and unsmoothed, so the
 * slice smooths the rows whose neighbours are its own: all but its first row (unless the strip's first, which reads
 * cs_last) and its last (unless the strip's last, which has no row below). Row q - 1 goes back into the frame as soon
 * as nothing reads it any more: it and both its neighbours smoothed here, and never the strip's last row (cs_last).
 * cvbs_cs_finish does the rest after the slices. The same rows from the same inputs as one pass after the render, so
 * any split and any order of the slices gives the one-thread output; the rows are still in the cache of the core that
 * rendered them, and the strip needs no second round of the workers (a wake-up and a barrier per strip). */
void cvbs_cs_stage(cvbs_t *d, const cvbs_cs_job_t *j, int lo, int hi, int q)
{
    const int clo = lo > j->r0 ? lo + 1 : lo, chi = hi < j->r1 ? hi - 1 : hi;   /* rows smoothed in this slice */
    if (q < clo || q >= chi) return;
    cs_row(d, j, q);
    d->cs_st[q] = 1;
    const int p = q - 1;                                 /* back once p - 1, p and q are smoothed here */
    if (p >= clo && (p == j->r0 || p - 1 >= clo)) {
        cs_put(d, p);
        d->cs_st[p] = 2;
    }
}

/* After the slices (their writes visible): the rows at the slice edges, cs_last, the rows not yet copied back. */
void cvbs_cs_finish(cvbs_t *d, const cvbs_cs_job_t *j)
{
    const int r0 = j->r0, r1 = j->r1;
    if (r1 <= r0) return;
    for (int r = r0; r < r1; r++)
        if (!d->cs_st[r]) cs_row(d, j, r);
    if (j->vert) {
        if (d->row_ok[r1 - 1] == 1) {
            m_copy32((uint32_t *)d->cs_last, (const uint32_t *)crow(d, r1 - 1), RB / 4);
            d->cs_lam = d->lam0 + d->std->first_active + r1 - 1;
        } else {
            d->cs_lam = INT64_MIN;
        }
    }
    for (int r = r0; r < r1; r++)
        if (d->cs_st[r] != 2) cs_put(d, r);
}

/* ---------------------------------------------------------------- concealment
 * Rows [a, b) not decoded (Wi-Fi burst, radio seize), held at most twice per parity:
 *  - the newest field, half-line interpolated when its parity differs (moving content one field stale, never torn);
 *  - per pixel where the same-parity fields show no change (blend_still): the same-parity field itself, exact
 *    raster (full vertical detail, thin OSD strokes).
 * After 2 held fields, on a scene cut (the held picture matches neither decoded neighbour) or with no history:
 * vertical interpolation between the decoded rows around the gap. */
static const uint32_t *same_parity(const cvbs_t *d)
{
    for (int k = 1; k <= 2; k++) {
        int p = 0;
        const uint32_t *f = cvbs_hist_k(d, k, &p);
        if (f && (d->il_score < 2 || p == d->par)) return f;
    }
    return 0;
}

/* row y of the current raster from the newest field (half-line interpolated when the parity differs) */
static void newest_row(const cvbs_t *d, const uint32_t *H1, int p1, int y, uint8_t *o)
{
    const int h = d->rows;
    if (d->il_score < 2 || p1 == d->par) { m_copy32((uint32_t *)o, (const uint32_t *)frow(H1, clampi(y, 0, h - 1)), RB / 4); return; }
    const int ya = d->par ? y : y - 1;
    const uint8_t *A = frow(H1, clampi(ya, 0, h - 1)), *B = frow(H1, clampi(ya + 1, 0, h - 1));
    for (int x = 0; x < RB; x++) o[x] = (uint8_t)((A[x] + B[x] + 1) >> 1);
}

/* still pixels of a held row -> the same-parity field H2 (exact raster). Motion: signed luma change, summed over
 * 5 px, between same-parity fields only (H1/H3 on the rows around, H2/H4 on this row): an interpolated row against
 * a same-parity row would read one-line vertical detail as motion. 0 still .. 256 moving, as the QUALITY fill. */
static void blend_still(const cvbs_t *d, const uint32_t *H1, const uint32_t *H2, const uint32_t *H3, const uint32_t *H4,
                        int y, uint8_t *row)
{
    const int h = d->rows, ya = d->par ? y : y - 1;
    const uint8_t *A1 = frow(H1, clampi(ya, 0, h - 1)), *B1 = frow(H1, clampi(ya + 1, 0, h - 1));
    const uint8_t *A3 = frow(H3, clampi(ya, 0, h - 1)), *B3 = frow(H3, clampi(ya + 1, 0, h - 1));
    const uint8_t *S2 = frow(H2, y), *S4 = frow(H4, y);
    int16_t dA[W + 4], dB[W + 4], dS[W + 4];
    uint16_t wv[W];
    for (int x = 0; x < W; x++) {
        dA[x + 2] = (int16_t)(A1[x] - A3[x]);
        dB[x + 2] = (int16_t)(B1[x] - B3[x]);
        dS[x + 2] = (int16_t)(S2[x] - S4[x]);
    }
    dA[0] = dA[1] = dA[2]; dB[0] = dB[1] = dB[2]; dS[0] = dS[1] = dS[2];
    dA[W + 2] = dA[W + 3] = dA[W + 1]; dB[W + 2] = dB[W + 3] = dB[W + 1]; dS[W + 2] = dS[W + 3] = dS[W + 1];
    for (int x = 0; x < W; x++) {
        int sa = dA[x] + dA[x + 1] + dA[x + 2] + dA[x + 3] + dA[x + 4];
        int sb = dB[x] + dB[x + 1] + dB[x + 2] + dB[x + 3] + dB[x + 4];
        int ss = dS[x] + dS[x + 1] + dS[x + 2] + dS[x + 3] + dS[x + 4];
        sa = sa < 0 ? -sa : sa; sb = sb < 0 ? -sb : sb; ss = ss < 0 ? -ss : ss;
        int m = sa > sb ? sa : sb;
        m = m > ss ? m : ss;
        wv[x] = (uint16_t)clampi((m * 205 >> 10) * 32 - 192, 0, 256);
        row[x] = (uint8_t)(S2[x] + (((row[x] - S2[x]) * (int)wv[x]) >> 8));
    }
    for (int i = 0; i < C2; i++) {
        int w = wv[2 * i] > wv[2 * i + 1] ? wv[2 * i] : wv[2 * i + 1];
        for (int c = W + i; c < RB; c += C2) row[c] = (uint8_t)(S2[c] + (((row[c] - S2[c]) * w) >> 8));
    }
}

void cvbs_conceal_yuv(cvbs_t *d, int a, int b)
{
    const int h = d->rows;
    const int ua = (a > 0 && d->row_ok[a - 1] == 1) ? a - 1 : -1;
    const int lb = (b < h && d->row_ok[b] == 1) ? b : -1;
    int p1 = 0, p2 = 0, p3 = 0, p4 = 0;
    const uint32_t *H1 = cvbs_hist_k(d, 1, &p1), *H2 = cvbs_hist_k(d, 2, &p2), *H3 = cvbs_hist_k(d, 3, &p3);
    const uint32_t *H4 = cvbs_hist_k(d, 4, &p4), *Hs = same_parity(d);
    const int adapt = d->il_score >= 2 && H4 && p1 != d->par && p2 == d->par && p3 == p1 && p4 == p2;
    const int cont = a > 0 && d->row_ok[a - 1] == 2;
    uint8_t tmp[RB];
    if (!cont) {                                     /* else: the gap continues from the previous strip */
        int s = 0, n = 0;
        const int rr[2] = { ua, lb };
        for (int i = 0; i < 2 && H1; i++) {
            if (rr[i] < 0) continue;
            const uint8_t *c = crow(d, rr[i]), *o2 = Hs ? frow(Hs, rr[i]) : 0;
            newest_row(d, H1, p1, rr[i], tmp);
            for (int x = 0; x < W; x += 2) {
                int e = __builtin_abs(c[x] - tmp[x]);
                if (o2) { int e2 = __builtin_abs(c[x] - o2[x]); e = e2 < e ? e2 : e; }
                s += e; n++;
            }
        }
        d->gap_cut = n && s > 22 * n;
    }
    const int cut = d->gap_cut;
    for (int y = a; y < b; y++) {
        uint8_t *row = crow(d, y);
        uint8_t *held = &d->held[d->par & 1][y];
        if (H1 && !cut && *held < 2) {
            newest_row(d, H1, p1, y, row);
            if (adapt) blend_still(d, H1, H2, H3, H4, y, row);
        } else if (ua >= 0 && lb >= 0) {
            const int wy = (y - ua) * 256 / (lb - ua);
            const uint8_t *A = crow(d, ua), *B = crow(d, lb);
            for (int x = 0; x < RB; x++) row[x] = (uint8_t)(A[x] + (((B[x] - A[x]) * wy) >> 8));
        } else if (y > 0 || lb >= 0) {               /* repeat the row above (decoded or just filled), else below */
            m_copy32((uint32_t *)row, (const uint32_t *)crow(d, y > 0 ? y - 1 : lb), RB / 4);
        } else {
            for (int x = 0; x < W; x++) row[x] = 16;
            for (int x = W; x < RB; x++) row[x] = 128;
        }
        if (*held < 2) ++*held;
        d->row_ok[y] = 2;
    }
    d->st.rows_concealed += (uint32_t)(b - a);
    d->st.cuts += (uint32_t)(cut && !cont);
}

/* ---------------------------------------------------------------- native rows (deinterlacers on YUV) */
static int full_frame(const cvbs_t *d) { return d->cfg.deint != CVBS_DEINT_BOB; }

/* missing frame row between YUV rows A (above) and B: edge-directed on Y (+-2 px), chroma averaged */
void cvbs_ela_row_ref(const uint8_t *A, const uint8_t *B, uint8_t *o)
{
    for (int x = 0; x < W; x++) {
        int bd = 0, be = 1 << 30;
        for (int k = -2; k <= 2; k++) {
            int xa = x + k, xb = x - k;
            if (xa < 0 || xb < 0 || xa >= W || xb >= W) continue;
            int e = __builtin_abs(A[xa] - B[xb]) + (k < 0 ? -k : k) * 2;
            if (e < be) { be = e; bd = k; }
        }
        o[x] = (uint8_t)((A[x + bd] + B[x - bd] + 1) >> 1);
    }
    for (int x = W; x < RB; x++) o[x] = (uint8_t)((A[x] + B[x] + 1) >> 1);
}

/* ADAPTIVE: ELA, then per pixel the other field's row pr where still (signed luma change of the rows above/below
 * against the same-parity field before, A2 / B2, summed over 5 px: FM noise cancels, motion does not); chroma
 * follows the pair's stronger motion. */
void cvbs_adaptive_row_ref(const uint8_t *A, const uint8_t *B, const uint8_t *A2, const uint8_t *B2, const uint8_t *pr,
                           uint8_t *o)
{
    cvbs_adaptive_row_t_ref(A, B, A2, B2, pr, o, 6);
}

/* weak_adapt: the motion test with threshold thr (6 above) */
void cvbs_adaptive_row_t_ref(const uint8_t *A, const uint8_t *B, const uint8_t *A2, const uint8_t *B2,
                             const uint8_t *pr, uint8_t *o, int thr)
{
    cvbs_ela_row_ref(A, B, o);
    int16_t dA[W + 4], dB[W + 4];
    uint16_t wv[W];
    for (int x = 0; x < W; x++) { dA[x + 2] = (int16_t)(A[x] - A2[x]); dB[x + 2] = (int16_t)(B[x] - B2[x]); }
    dA[0] = dA[1] = dA[2]; dB[0] = dB[1] = dB[2];
    dA[W + 2] = dA[W + 3] = dA[W + 1]; dB[W + 2] = dB[W + 3] = dB[W + 1];
    for (int x = 0; x < W; x++) {
        int sa = dA[x] + dA[x + 1] + dA[x + 2] + dA[x + 3] + dA[x + 4];
        int sb = dB[x] + dB[x + 1] + dB[x + 2] + dB[x + 3] + dB[x + 4];
        int m = (__builtin_abs(sa) + __builtin_abs(sb)) / 5;
        wv[x] = (uint16_t)clampi((m - thr) * 32, 0, 256);             /* 0 still (woven) .. 256 moving (ELA) */
        o[x] = (uint8_t)(pr[x] + (((o[x] - pr[x]) * (int)wv[x]) >> 8));
    }
    for (int i = 0; i < C2; i++) {
        int w = wv[2 * i] > wv[2 * i + 1] ? wv[2 * i] : wv[2 * i + 1];
        for (int c = W + i; c < RB; c += C2) o[c] = (uint8_t)(pr[c] + (((o[c] - pr[c]) * w) >> 8));
    }
}

void cvbs_gamma_row_ref(const uint8_t *lut, uint8_t *y, int n)
{
    for (int i = 0; i < n; i++) y[i] = lut[y[i]];
}

#if defined(__aarch64__)
void cvbs_ela_row(const uint8_t *A, const uint8_t *B, uint8_t *o) { ela_row_neon(A, B, o); }
void cvbs_adaptive_row(const uint8_t *A, const uint8_t *B, const uint8_t *A2, const uint8_t *B2, const uint8_t *pr,
                       uint8_t *o) { adaptive_row_neon(A, B, A2, B2, pr, o); }
void cvbs_adaptive_row_t(const uint8_t *A, const uint8_t *B, const uint8_t *A2, const uint8_t *B2, const uint8_t *pr,
                         uint8_t *o, int thr) { adaptive_row_neon_t(A, B, A2, B2, pr, o, thr); }
void cvbs_gamma_row(const uint8_t *lut, uint8_t *y, int n) { gamma_row_neon(lut, y, n); }
#else
void cvbs_ela_row(const uint8_t *A, const uint8_t *B, uint8_t *o) { cvbs_ela_row_ref(A, B, o); }
void cvbs_adaptive_row(const uint8_t *A, const uint8_t *B, const uint8_t *A2, const uint8_t *B2, const uint8_t *pr,
                       uint8_t *o) { cvbs_adaptive_row_ref(A, B, A2, B2, pr, o); }
void cvbs_adaptive_row_t(const uint8_t *A, const uint8_t *B, const uint8_t *A2, const uint8_t *B2, const uint8_t *pr,
                         uint8_t *o, int thr) { cvbs_adaptive_row_t_ref(A, B, A2, B2, pr, o, thr); }
void cvbs_gamma_row(const uint8_t *lut, uint8_t *y, int n) { cvbs_gamma_row_ref(lut, y, n); }
#endif

/* Gamma on video-range luma: t = (Y - 16) / 219 -> t^(1 / g), g = 1 + gamma / 100 (> 1 lifts the mid tones).
 * Black, white and the codes outside 16 .. 235 (sub-black, super-white OSD) map to themselves. Applied to the
 * native rows only: the field buffers, the grain filter, concealment and the ADAPTIVE motion test stay linear. */
void cvbs_gamma_lut(int gamma, uint8_t *lut)
{
    const double ig = 1.0 / (1.0 + gamma / 100.0);
    for (int v = 0; v < 256; v++) {
        if (!gamma || v <= 16 || v >= 235) { lut[v] = (uint8_t)v; continue; }
        const double t = (v - 16) / 219.0, o = 16.0 + 219.0 * m_exp(ig * m_ln(t));
        lut[v] = (uint8_t)clampi((int)(o + 0.5), 16, 235);
    }
}

/* Same contract as cvbs_render_native_rows (cvbs_field.c), dst rows pitch bytes apart. ADAPTIVE: per pixel, the
 * other field's row where still, ELA where moving (cvbs_adaptive_row). Gamma last, on the output row's luma only. */
void cvbs_render_native_rows_yuv(const cvbs_t *d, uint8_t *dst, int pitch, int r0, int r1)
{
    const int h = d->rows, il = d->il_score >= 2, p = il ? d->par : 0;
    int pp = 0, pp2 = 0;
    const int k0 = d->pushed;
    const uint32_t *prev = cvbs_hist_k(d, 1 + k0, &pp), *p2 = cvbs_hist_k(d, 2 + k0, &pp2);
    const int prev_ok = prev && il && pp != d->par, p2_ok = p2 && pp2 == d->par;
    const int thr = cvbs_adaptive_thr(d);                 /* 6 unless weak_adapt */
    for (int y = r0; y < r1; y++) {
        uint8_t *o = dst + (long)y * pitch;
        if (!full_frame(d)) {
            m_copy32((uint32_t *)o, (const uint32_t *)crow(d, clampi(y, 0, h - 1)), RB / 4);
        } else if ((y & 1) == p) {
            m_copy32((uint32_t *)o, (const uint32_t *)crow(d, clampi((y - p) >> 1, 0, h - 1)), RB / 4);
        } else {
            const int ra = clampi((y - 1 - p) >> 1, 0, h - 1), rb = clampi(((y - 1 - p) >> 1) + 1, 0, h - 1);
            const uint8_t *A = crow(d, ra), *B = crow(d, rb);
            const uint8_t *pr = prev ? frow(prev, clampi((y - (1 - p)) >> 1, 0, h - 1)) : 0;
            if (d->cfg.deint == CVBS_DEINT_WEAVE && prev_ok) m_copy32((uint32_t *)o, (const uint32_t *)pr, RB / 4);
            else if (d->cfg.deint == CVBS_DEINT_ADAPTIVE && prev_ok && p2_ok && thr != 6)
                cvbs_adaptive_row_t(A, B, frow(p2, ra), frow(p2, rb), pr, o, thr);
            else if (d->cfg.deint == CVBS_DEINT_ADAPTIVE && prev_ok && p2_ok) cvbs_adaptive_row(A, B, frow(p2, ra), frow(p2, rb), pr, o);
            else cvbs_ela_row(A, B, o);
        }
        if (d->gamma_on) cvbs_gamma_row(d->gamma_lut, o, W);
    }
}

/* ---------------------------------------------------------------- 640x360 ARGB (DVR, no-SHM fallback) */
static inline uint32_t yuv_argb(int y, int cb, int cr)          /* BT.709 video range -> full-range RGB */
{
    const int yy = (y - 16) * 298, u = cb - 128, v = cr - 128;  /* 1.164 << 8 */
    const int r = (yy + 459 * v + 128) >> 8, g = (yy - 55 * u - 136 * v + 128) >> 8, b = (yy + 541 * u + 128) >> 8;
    return 0xff000000u | (uint32_t)clampi(r, 0, 255) << 16 | (uint32_t)clampi(g, 0, 255) << 8 | (uint32_t)clampi(b, 0, 255);
}

void cvbs_blit_640x360_yuv(const cvbs_t *d, uint32_t *dst, int aspect_16_9)
{
    const int h = d->rows, p = d->il_score >= 2 ? d->par : 0;
    const int ow = aspect_16_9 ? W : 480, ox = (W - ow) / 2;
    for (int y = 0; y < 360; y++) {
        uint32_t *o = dst + y * W;
        double fy = ((y + 0.5) * (2.0 * h) / 360.0 - 0.5 - p) * 0.5;
        int y0 = (int)m_floor(fy), w8 = (int)((fy - y0) * 256.0);
        const uint8_t *A = crow(d, clampi(y0, 0, h - 1)), *B = crow(d, clampi(y0 + 1, 0, h - 1));
        for (int x = 0; x < W; x++) {
            if (x < ox || x >= ox + ow) { o[x] = 0xff000000u; continue; }
            double fx = (x - ox + 0.5) * (double)W / ow - 0.5;
            int x0 = clampi((int)fx, 0, W - 2), wx = (int)((fx - x0) * 256.0), c = W + (x0 >> 1);
            int ya = A[x0] + (((A[x0 + 1] - A[x0]) * wx) >> 8), yb = B[x0] + (((B[x0 + 1] - B[x0]) * wx) >> 8);
            int yv = ya + (((yb - ya) * w8) >> 8);
            if (d->gamma_on) yv = d->gamma_lut[yv];        /* the DVR canvas looks like the live picture */
            o[x] = yuv_argb(yv,(A[c] + B[c] + 1) >> 1, (A[c + C2] + B[c + C2] + 1) >> 1);
        }
    }
}
