/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cvbs_sync.c - stream access, H edges + levels, line grid, V-sync/parity, acquisition. */
#include "cvbs_int.h"
#include "cvbs_math.h"

/* ---------------------------------------------------------------- stream view */

/* the discriminator restarts after a hole: its first samples are garbage (one phase step against a stale sample,
 * seen as 2 outliers of up to +-60 codes on real captures), so a hole reaches a few samples past each edge */
#define HOLE_PAD 8.0

int cvbs_in_hole(const cvbs_view_t *v, double s, double e)
{
    for (int i = 0; i < v->n_holes; i++)
        if ((double)v->holes[i].s - HOLE_PAD < e && (double)v->holes[i].e + HOLE_PAD > s) return 1;
    return 0;
}

static int avail(const cvbs_view_t *v, double s, double e)
{
    return s >= (double)v->floor && e <= (double)v->wr && e - s <= (double)v->mask;
}

/* ---------------------------------------------------------------- statistics */

static float median_f(float *a, int n)     /* selection; reorders a[] */
{
    int k = n / 2, lo = 0, hi = n - 1;
    while (lo < hi) {
        float p = a[(lo + hi) / 2];
        int i = lo, j = hi;
        while (i <= j) {
            while (a[i] < p) i++;
            while (a[j] > p) j--;
            if (i <= j) { float t = a[i]; a[i] = a[j]; a[j] = t; i++; j--; }
        }
        if (k <= j) hi = j; else if (k >= i) lo = i; else break;
    }
    return a[k];
}

/* ---------------------------------------------------------------- line grid */

static double crystal_period(double period, double nominal)
{
    const double allowed = nominal * 0.000250;
    return period < nominal - allowed ? nominal - allowed :
           period > nominal + allowed ? nominal + allowed : period;
}

double cvbs_gt(const cvbs_t *d, int64_t lam) { return d->ga + d->gb * (double)(lam - d->gl); }

void cvbs_grid_add(cvbs_t *d, int64_t lam, double t)
{
    d->eh_lam[d->eh_w] = lam;
    d->eh_t[d->eh_w] = t;
    d->eh_w = (d->eh_w + 1) % EH_N;
    if (d->eh_n < EH_N) d->eh_n++;
}

/* Least-squares line through the recent H edges (last ~200 lines), two passes with outlier rejection.
 * Fewer than 24 points or < 60 lines of spread: offset only (slope kept). */
void cvbs_grid_fit(cvbs_t *d)
{
    if (d->eh_n < 3) return;
    int64_t ln = d->eh_lam[0];
    for (int i = 1; i < d->eh_n; i++) if (d->eh_lam[i] > ln) ln = d->eh_lam[i];
    double c0 = 0.0, c1 = 0.0, lim = 1e9;
    double residual_msq = 0.0, span = 0.0;
    int inliers = 0, have_slope = 0;
    for (int pass = 0; pass < 2; pass++) {
        double sx = 0, sy = 0, sxx = 0, sxy = 0, ss = 0, xmin = 0;
        int n = 0;
        for (int i = 0; i < d->eh_n; i++) {
            double x = (double)(d->eh_lam[i] - ln);
            if (x < -200.0) continue;
            double y = d->eh_t[i] - cvbs_gt(d, d->eh_lam[i]);
            if (pass && m_fabs(y - (c0 + c1 * x)) > lim) continue;
            sx += x; sy += y; sxx += x * x; sxy += x * y; ss += y * y; n++;
            if (x < xmin) xmin = x;
        }
        if (n < 3) return;
        double den = n * sxx - sx * sx;
        have_slope = n >= 24 && xmin < -60.0 && den > 0.0;
        if (have_slope) {
            c1 = (n * sxy - sx * sy) / den;
            c0 = (sy - c1 * sx) / n;
        } else {
            c1 = 0.0;
            c0 = sy / n;
        }
        inliers = n;
        span = -xmin;
        residual_msq = (ss - c0 * sy - c1 * sxy) / n;
        double var = ss / n - (sy / n) * (sy / n);
        lim = 3.0 * m_sqrtf((float)(var > 0.0 ? var : 0.0)) + 0.6;
        if (lim > 3.0) lim = 3.0;
    }
    double a = cvbs_gt(d, ln) + 0.5 * c0;
    double b = crystal_period(d->gb + 0.25 * c1, d->L_nom);
    if (have_slope) {
        cvbs_clock_fit_t *fit = &d->clock_fit;
        fit->sequence++;
        fit->inliers = (uint32_t)inliers;
        fit->span_lines = (uint32_t)span;
        fit->observed_ppb = (int32_t)(((d->gb + c1) / d->L_nom - 1.0) * 1e9);
        fit->applied_ppb = (int32_t)((b / d->L_nom - 1.0) * 1e9);
        fit->residual_rms_ns = (uint32_t)(m_sqrtf((float)(residual_msq > 0.0 ? residual_msq : 0.0))
                                          * 1000.0 / d->spu);
        /* Independent line spans, both enough support and low residual.
         * Trust clock offsets only within 100 ppm of the video standard. */
        if (fit->observed_ppb >= -100000 && fit->observed_ppb <= 100000 &&
            fit->inliers >= 140 && fit->span_lines >= 150 && fit->residual_rms_ns <= 100 &&
            (!d->clock_anchor_count || ln - d->trusted_fit_line >= 200)) {
            const double observed = d->gb + c1;
            if (d->clock_anchor_count)
                d->trusted_period += 0.01 * (observed - d->trusted_period);
            else
                d->trusted_period = observed;
            d->clock_anchor_count++;
            d->trusted_fit_line = ln;
        }
    }
    d->gl = ln;
    d->ga = a;
    d->gb = b;
}

/* After a fade, correct phase without interpreting the jump as clock drift.
 * Require a cluster within +/-0.2 us. Keep the old period and leave a fifth
 * of the offset (at most 0.6 us) for the normal +/-1 us tracker. */
int cvbs_grid_resume(cvbs_t *d, float *errors, int n, int tried)
{
    cvbs_resume_t *r = &d->resume;
    r->sequence++;
    r->tried = (uint32_t)tried;
    r->detected = (uint32_t)n;
    r->coherent = 0;
    r->accepted = 0;
    r->phase_ns = r->correction_ns = 0;
    if (n == 0) return 0;
    const float center = median_f(errors, n);
    r->phase_ns = (int32_t)(center * 1000.0 / d->spu);
    int good = 0;
    for (int i = 0; i < n; i++)
        if (m_fabsf(errors[i] - center) <= 0.2 * d->spu) good++;
    r->coherent = (uint32_t)good;
    if (n < 6 || n * 6 < tried || good < 6 || good * 6 < tried || good * 2 <= n) return 0;
    r->accepted = 1;
    r->correction_ns = (int32_t)(0.8 * center * 1000.0 / d->spu);
    d->ga += 0.8 * center;
    d->eh_n = d->eh_w = 0;
    return 1;
}

/* ---------------------------------------------------------------- one H edge */

/* 50 % falling sync edge nearest to `pred` within +-win, with the line's tip and back-porch medians.
 * Returns 1 if found and the levels look like a sync pulse of the tracked height. */
int cvbs_measure(const cvbs_t *d, const cvbs_view_t *v, double pred, double win, double *edge, float *tip, float *blank,
                 float *x)
{
    const double spu = d->spu;
    int64_t s0 = (int64_t)m_floor(pred - win) - 2;
    int n = (int)(2.0 * win + 9.0 * spu) + 6;
    if (n > LRAW) return 0;
    if (s0 < 0 || !avail(v, (double)s0, (double)(s0 + n)) || cvbs_in_hole(v, (double)s0, (double)(s0 + n))) return 0;
    for (int i = 0; i < n; i++) x[i] = cvbs_vget(d, v, (uint64_t)(s0 + i));

    const float thr = d->tip + 0.5f * d->sync_h;
    const double c = pred - (double)s0;
    const int r0 = (int)(1.2 * spu), r1 = (int)(3.4 * spu);
    int lo = (int)(c - win), hi = (int)(c + win) + 1;
    if (lo < 2) lo = 2;
    if (hi > n - (int)(9.0 * spu)) hi = n - (int)(9.0 * spu);
    double best = -1.0, bestd = 1e9;
    float prev = (x[lo - 2] + 2.0f * x[lo - 1] + x[lo]) * 0.25f;
    for (int i = lo; i <= hi; i++) {
        float cur = (x[i - 1] + 2.0f * x[i] + x[i + 1]) * 0.25f;
        if (prev >= thr && cur < thr) {
            double t = (double)(i - 1) + (double)((prev - thr) / (prev - cur));
            double dd = m_fabs(t - c);
            if (dd < bestd) {
                float m = 0.0f;                            /* stays low: a sync pulse, not a dip */
                for (int k = i + r0; k < i + r1; k++) m += x[k];
                if (m / (float)(r1 - r0) < thr) { bestd = dd; best = t; }
            }
        }
        prev = cur;
    }
    if (best < 0.0 || bestd > win) return 0;

    float tmp[160];
    int a = (int)(best + 1.0 * spu), b = (int)(best + 3.8 * spu), k = 0;
    for (int i = a; i < b && k < 160; i++) tmp[k++] = x[i];
    *tip = median_f(tmp, k);
    a = (int)(best + 5.0 * spu); b = (int)(best + 8.8 * spu); k = 0;
    for (int i = a; i < b && i < n && k < 160; i++) tmp[k++] = x[i];
    if (k < 8) return 0;
    *blank = median_f(tmp, k);
    *edge = (double)s0 + best;
    float sh = *blank - *tip;
    return sh > 0.55f * d->sync_h && sh < 1.6f * d->sync_h && m_fabsf(*blank - d->blank) < 0.6f * d->sync_h;
}

/* ---------------------------------------------------------------- V-sync */

/* Broad V pulses among half lines j in [jlo, jhi) of the field whose line 0 is lam0 (half line j starts at
 * t(lam0 + floor(j/2)) + (j odd) * L/2). Picks the run of broad_n broad half lines closest to jexp.
 * Returns 1 with the field origin it implies and its parity (see cvbs_std.h). */
static int vsync_on_grid(const cvbs_t *d, const cvbs_view_t *v, const cvbs_std_t *std,
                         double anchor, double period, float thr, int64_t origin, int64_t lam0,
                         int jlo, int jhi, int jexp, float broad_duty, int64_t *lam0_new, int *par)
{
    enum { HMAX = 1024 };
    float duty[HMAX];
    const double hl = period * 0.5;
    int n = jhi - jlo;
    if (n > HMAX) { jlo = jhi - HMAX; n = HMAX; }
    for (int i = 0; i < n; i++) {
        int j = jlo + i;
        int fl = j >= 0 ? j / 2 : -((1 - j) / 2);
        double t0 = anchor + period * (double)(lam0 + fl - origin) + (double)(j - 2 * fl) * hl;
        double a = t0 + 0.1 * hl, b = t0 + 0.9 * hl;
        if (a < 0.0 || !avail(v, a, b) || cvbs_in_hole(v, a, b)) { duty[i] = -1.0f; continue; }
        int low = 0, cnt = 0;
        for (uint64_t s = (uint64_t)a; s < (uint64_t)b; s += 2, cnt++) low += cvbs_vget(d, v, s) < thr;
        duty[i] = (float)low / (float)cnt;
    }
    const int bn = std->broad_n;
    int best = -1, bestd = 1 << 30;
    for (int i = 1; i + bn <= n; i++) {
        if (duty[i - 1] < 0.0f || duty[i - 1] >= 0.5f || duty[i] < broad_duty) continue;
        int nb = 0, unk = 0;
        for (int k = 0; k < bn; k++) { unk += duty[i + k] < 0.0f; nb += duty[i + k] >= broad_duty; }
        if (unk || nb < bn - 1) continue;
        int dd = jlo + i - jexp;
        if (dd < 0) dd = -dd;
        if (dd < bestd) { bestd = dd; best = jlo + i; }
    }
    if (bestd == 1 << 30) return 0;
    int p = best & 1;
    *par = p;
    *lam0_new = lam0 + (best + p) / 2 - std->vs_line;
    return 1;
}

int cvbs_vsync_at_level(cvbs_t *d, const cvbs_view_t *v, int64_t lam0,
                        int jlo, int jhi, int jexp, int coast, float sync_level,
                        int64_t *lam0_new, int *par)
{
    const double anchor = d->ga + (coast == VSYNC_RAW_BLANKING ? d->raw_blanking_phase : coast ? d->blanking_candidate : 0.0);
    return vsync_on_grid(d, v, d->std, anchor, d->gb, d->tip + sync_level * d->sync_h, d->gl, lam0,
                         jlo, jhi, jexp, coast ? 0.65f : 0.5f, lam0_new, par);
}

int cvbs_vsync(cvbs_t *d, const cvbs_view_t *v, int64_t lam0, int jlo, int jhi, int jexp,
               int coast, int64_t *lam0_new, int *par)
{
    return cvbs_vsync_at_level(d, v, lam0, jlo, jhi, jexp, coast, 0.5f, lam0_new, par);
}

/* ---------------------------------------------------------------- acquisition */

void cvbs_set_std(cvbs_t *d, const cvbs_std_t *s)
{
    int changed = d->std != s;
    d->std = s;
    d->L_nom = (double)d->cfg.fs / s->fh;
    d->rows = s->active_rows;
    d->st.std = s->id;
    if (changed) cvbs_line_init(d);
}

/* H-sync pulses (falling crossing of thr, low for 3.4..6.4 us) in a[0..n) -> edge positions, ascending */
static int h_edges(const int8_t *a, int n, float thr, double spu, double *e, int emax)
{
    /* smoothed [1 2 1] (x4, integer) below thr for 3.4 .. 6.4 us; edge = the falling crossing, interpolated */
    const int wmin = (int)(3.4 * spu), wmax = (int)(6.4 * spu);
    const float t4 = 4.0f * thr;
    const int T = -(int)m_floor(-(double)t4);        /* ceil: c < 4 thr  <=>  c < T  (c integer) */
    int ne = 0, from = -1;
    int prev = a[0] + 2 * a[1] + a[2];
    for (int i = 2; i < n - 1; i++) {
        int cur = a[i - 1] + 2 * a[i] + a[i + 1];
        if (from < 0) {
            if (cur < T && prev >= T) {
                from = i;
                if (ne < emax) e[ne] = (double)(i - 1) + (double)(((float)prev - t4) / (float)(prev - cur));
            }
        } else if (cur >= T) {
            int w = i - from;
            if (w >= wmin && w <= wmax && ne < emax) ne++;
            from = -1;
        }
        prev = cur;
    }
    return ne;
}

static void line_levels(const int8_t *a, int n, double e, double spu, float *tip, float *blank)
{
    float t[160];
    int i0 = (int)(e + 1.0 * spu), i1 = (int)(e + 3.8 * spu), k = 0;
    for (int i = i0; i < i1 && i < n && k < 160; i++) t[k++] = a[i];
    *tip = k ? median_f(t, k) : 0.0f;
    i0 = (int)(e + 5.0 * spu); i1 = (int)(e + 8.8 * spu); k = 0;
    for (int i = i0; i < i1 && i < n && k < 160; i++) t[k++] = a[i];
    *blank = k ? median_f(t, k) : 0.0f;
}

/* Line periods may differ this much from nominal when edges are paired: 0.25 % rejected most pairs of a weak
 * signal. NTSC and PAL lines are 0.7 % apart, so the larger count still tells them apart, and the grid fit, the
 * 1 % period check and the V-sync search reject what is not video. */
#define ACQ_TOL 0.006

static inline int8_t mn8(int8_t a, int8_t b) { return a < b ? a : b; }
static inline int8_t mx8(int8_t a, int8_t b) { return a > b ? a : b; }
static inline int8_t med5(int8_t p0, int8_t p1, int8_t p2, int8_t p3, int8_t p4)
{
    /* the smaller of the two pair minima and the larger of the two maxima cannot be the median: of 3 from here */
    const int8_t lo = mx8(mn8(p0, p1), mn8(p3, p4)), hi = mn8(mx8(p0, p1), mx8(p3, p4));
    return mx8(mn8(lo, hi), mn8(mx8(lo, hi), p2));
}
static inline int8_t mean5(int s) { return (int8_t)((s + (s >= 0 ? 2 : -2)) / 5); }

/* Acquisition input only: median of 5 (drops FM clicks up to 2 samples wide), then mean of 5. The sync pulse is
 * 72 samples wide at 15.36 MSPS, so its edges stay where they are. Method and limits from analog-n3 (3cb70da).
 * Without branches, so the compiler can vectorize it: this also runs on every try on an empty channel. */
static void acq_smooth(int8_t *restrict a, int n)
{
    static int8_t m[ACQ_MAX];
    if (n < 8) return;
    for (int i = 2; i < n - 2; i++) m[i] = med5(a[i - 2], a[i - 1], a[i], a[i + 1], a[i + 2]);
    m[0] = med5(a[0], a[0], a[0], a[1], a[2]);
    m[1] = med5(a[0], a[0], a[1], a[2], a[3]);
    m[n - 2] = med5(a[n - 4], a[n - 3], a[n - 2], a[n - 1], a[n - 1]);
    m[n - 1] = med5(a[n - 3], a[n - 2], a[n - 1], a[n - 1], a[n - 1]);
    for (int i = 2; i < n - 2; i++) a[i] = mean5(m[i - 2] + m[i - 1] + m[i] + m[i + 1] + m[i + 2]);
    a[0] = mean5(3 * m[0] + m[1] + m[2]);
    a[1] = mean5(2 * m[0] + m[1] + m[2] + m[3]);
    a[n - 2] = mean5(m[n - 4] + m[n - 3] + m[n - 2] + 2 * m[n - 1]);
    a[n - 1] = mean5(m[n - 3] + m[n - 2] + 3 * m[n - 1]);
}

/* Lock onto the newest ~1.3 fields: levels, standard, line grid of the newest contiguous stretch, newest V-sync.
 * On success the field after that V-sync is the next to build and 1 is returned. */
int cvbs_acquire(cvbs_t *d, const cvbs_view_t *v, int probe)
{
    static double e[4096], ea[4096];
    static int64_t el[4096];
    const double spu = d->spu, fpal = 0.02 * (double)d->cfg.fs;
    if ((double)(v->wr - v->floor) < 1.12 * fpal) { DBG("acq: fail at line %d\n", __LINE__); return 0; }
    uint64_t n = (uint64_t)(1.35 * fpal);
    if (n > v->wr - v->floor) n = v->wr - v->floor;
    if (n > ACQ_MAX) n = ACQ_MAX;
    const uint64_t s = v->wr - n;
    /* the newest 10 ms first: with no video there (noise, a dead channel: acquisition runs every 8 ms then),
     * stop before the full-window passes */
    const uint64_t nq = (uint64_t)(0.010 * (double)d->cfg.fs) < n ? (uint64_t)(0.010 * (double)d->cfg.fs) : n;
    for (uint64_t i = n - nq; i < n; i++) {
        int x = (int8_t)v->buf[(s + i) & v->mask];
        d->acq[i] = (int8_t)(d->cfg.invert ? (x == -128 ? 127 : -x) : x);
    }
    acq_smooth(d->acq + (n - nq), (int)nq);

    /* levels from percentiles of the newest 10 ms, then refined from the sync pulses found with them. p1 is the sync
     * tip. Sync takes 7-9 % of the time and blanking reaches to 16 % or more, so p13 is blanking whatever the picture
     * shows. The median is picture: alone it put the threshold above blanking when most of the picture was bright.
     * A limit of 0.6 instead of 0.8 cost locks at 4-6 dB (docs/ANALOG_RESEARCH.md, "Bright pictures"). */
    uint32_t h[256], cnt = 0;
    m_zero(h, sizeof h);
    for (uint64_t i = n - nq; i < n; i += 3) { h[(uint8_t)(d->acq[i] + 128)]++; cnt++; }
    int p1 = -1000, p13 = -1000, p50 = -1000;
    for (uint32_t i = 0, acc = 0; i < 256; i++) {
        acc += h[i];
        if (p1 == -1000 && acc > cnt / 100) p1 = (int)i - 128;
        if (p13 == -1000 && acc > cnt * 13 / 100) p13 = (int)i - 128;
        if (acc > cnt / 2) { p50 = (int)i - 128; break; }
    }
    if (p50 - p1 < 6) { DBG("acq: p1 %d p50 %d n %llu\n", p1, p50, (unsigned long long)n); return 0; }
    float thr = (float)p1 + 0.35f * (float)(p50 - p1);
    const float top = (float)p1 + 0.8f * (float)(p13 - p1);
    if (thr > top) thr = top;
    {   /* line rhythm in the newest 10 ms: >= 10 edge pairs one line apart (either standard) */
        int nqe = h_edges(d->acq + (n - nq), (int)nq, thr, spu, e, 4096), per = 0;
        for (int i = 1; i < nqe; i++) {
            double dd = e[i] - e[i - 1];
            for (int c = 0; c < 2; c++) {
                double Ln = (double)d->cfg.fs / (c ? CVBS_STD_PAL_BG.fh : CVBS_STD_NTSC_M.fh);
                per += m_fabs(dd - Ln) < ACQ_TOL * Ln;
            }
        }
        if (per < 10) { DBG("acq: no line rhythm (%d)\n", per); return 0; }
    }
    for (uint64_t i = 0; i < n - nq; i++) {
        int x = (int8_t)v->buf[(s + i) & v->mask];
        d->acq[i] = (int8_t)(d->cfg.invert ? (x == -128 ? 127 : -x) : x);
    }
    acq_smooth(d->acq, (int)(n - nq));                   /* the newest nq are done */
    int ne = h_edges(d->acq, (int)n, thr, spu, e, 4096);
    if (ne < 100) { DBG("acq: fail at line %d\n", __LINE__); return 0; }
    float tips[96], blanks[96];
    int nm = 0;
    for (int i = ne - 1; i >= 0 && nm < 96; i -= 3) { line_levels(d->acq, (int)n, e[i], spu, &tips[nm], &blanks[nm]); nm++; }
    float tip = median_f(tips, nm), blank = median_f(blanks, nm);
    if (blank - tip < 4.0f) { DBG("acq: fail at line %d\n", __LINE__); return 0; }
    thr = 0.5f * (tip + blank);
    ne = h_edges(d->acq, (int)n, thr, spu, e, 4096);
    if (ne < 100) { DBG("acq: fail at line %d\n", __LINE__); return 0; }

    /* standard from the line period */
    const cvbs_std_t *cand[2] = { &CVBS_STD_NTSC_M, &CVBS_STD_PAL_BG };
    const cvbs_std_t *stdp = 0;
    double L0 = 0.0;
    int bestc = 0;
    for (int c = 0; c < 2; c++) {
        if (d->cfg.std && d->cfg.std != cand[c]->id) continue;
        double Ln = (double)d->cfg.fs / cand[c]->fh;
        float dl[512];
        int k = 0;
        for (int i = ne - 1; i > 0 && k < 512; i--) {
            double dd = e[i] - e[i - 1];
            if (m_fabs(dd - Ln) < ACQ_TOL * Ln) dl[k++] = (float)dd;
        }
        if (k > bestc) { bestc = k; stdp = cand[c]; L0 = k ? median_f(dl, k) : Ln; }
    }
    if (!stdp || bestc < 35) { DBG("acq: fail at line %d\n", __LINE__); return 0; }
    /* During holdover first verify a line train anywhere in phase. Leave the
     * live grid and standard untouched until the full fit succeeds. */

    /* newest contiguous stretch on one grid: walk back from the newest edge, stop at 16 off-grid in a row */
    int m = 0, off = 0;
    double a = e[ne - 1], b = L0;
    for (int i = ne - 1; i >= 0; i--) {
        double x = m_round((e[i] - e[ne - 1]) / b);
        double r = e[i] - (a + b * x);
        if (m_fabs(r) < 4.0) {
            el[m] = (int64_t)x; ea[m] = e[i]; m++; off = 0;
            if (m == 48 || (m > 48 && (m & 63) == 0)) {         /* refit */
                double sx = 0, sy = 0, sxx = 0, sxy = 0;
                for (int k = 0; k < m; k++) { sx += el[k]; sy += ea[k]; sxx += (double)el[k] * el[k]; sxy += el[k] * ea[k]; }
                double den = m * sxx - sx * sx;
                if (den > 0.0) { b = (m * sxy - sx * sy) / den; a = (sy - b * sx) / m; }
            }
        } else if (++off >= 16) break;
    }
    if (m < 60) { DBG("acq: fail at line %d\n", __LINE__); return 0; }
    {   /* final fit, outliers out */
        double lim = 3.0;
        for (int pass = 0; pass < 2; pass++) {
            double sx = 0, sy = 0, sxx = 0, sxy = 0;
            int k2 = 0;
            for (int k = 0; k < m; k++) {
                if (m_fabs(ea[k] - (a + b * el[k])) > lim) continue;
                sx += el[k]; sy += ea[k]; sxx += (double)el[k] * el[k]; sxy += el[k] * ea[k]; k2++;
            }
            double den = k2 * sxx - sx * sx;
            if (k2 < 40 || den <= 0.0) { DBG("acq: fail at line %d\n", __LINE__); return 0; }
            b = (k2 * sxy - sx * sy) / den;
            a = (sy - b * sx) / k2;
            lim = 1.5;
        }
    }
    if (m_fabs(b / ((double)d->cfg.fs / stdp->fh) - 1.0) > 0.01) { DBG("acq: fail at line %d\n", __LINE__); return 0; }

    const double anchor = (double)s + a;
    const double period = crystal_period(b, (double)d->cfg.fs / stdp->fh);
    const double search_period = probe ? b : period;
    const int64_t lam_old = el[m - 1];
    int64_t l0;
    int par;
    if (!vsync_on_grid(d, v, stdp, anchor, search_period, tip + 0.5f * (blank - tip),
                       0, 0, (int)(2 * lam_old) + 2, -6, -6, 0.5f, &l0, &par))
        return CVBS_ACQUIRE_FAILED;

    if (probe) {
        const double vbi = anchor + b * ((double)l0 - 0.5 * par);

        int agrees = 0;
        if (d->probe_votes) {
            const double lines = (anchor - d->probe_anchor) / d->probe_period;
            const double phase = (lines - m_round(lines)) * d->probe_period;
            const double field_lines = (vbi - d->probe_vbi_at) / d->probe_period;
            const double fields = m_round(field_lines / (stdp->field_lines + 0.5));
            agrees = d->probe_std == stdp->id && fields >= 1 &&
                     m_fabs(field_lines - fields * (stdp->field_lines + 0.5)) <= fields * 0.6 &&
                     m_fabs(b - d->probe_period) <= b * 0.0001 &&
                     m_fabs(phase) <= 2.0 * spu;
        }
        d->probe_votes = agrees ? d->probe_votes + 1 : 1;
        d->probe_anchor = anchor;
        d->probe_period = b;
        d->probe_vbi_at = vbi;
        d->probe_std = stdp->id;
        if (d->probe_votes < 2) return CVBS_ACQUIRE_PENDING;
        cvbs_reset(d);
        d->reset_reason = CVBS_RESET_NEW_GRID;
        d->st.slips++;
    }
    cvbs_set_std(d, stdp);
    d->gl = 0;
    /* Preserve the validated VBI position if the installed period is clamped. */
    d->ga = anchor + (search_period - period) * ((double)l0 - 0.5 * par);
    d->gb = period;
    d->last_h = 0;
    d->v_matches = d->v_period = 0;
    d->eh_n = d->eh_w = 0;
    for (int k = (m < EH_N ? m : EH_N) - 1; k >= 0; k--) cvbs_grid_add(d, el[k], (double)s + ea[k]);
    d->lam_meas = 1;
    d->tip = tip;
    d->blank = blank;
    d->sync_h = blank - tip;
    d->black = blank;
    d->depth = d->depth_f = d->sync_h;

    /* Use the validated field and look one field back to learn its cadence. */
    d->lam0 = l0;
    d->par = par;
    d->il_score = 2;
    d->step[0] = stdp->field_lines + 1;
    d->step[1] = stdp->field_lines;
    int64_t l1;
    int p1b;
    const int fl = stdp->field_lines, jx = 2 * stdp->vs_line;
    if (l0 - fl - 4 > lam_old &&
        cvbs_vsync(d, v, l0 - fl, jx - 2 * 3 - 2, jx + 2 * 3 + stdp->broad_n, jx - (par ^ 1), 0, &l1, &p1b)) {
        int stp = (int)(l0 - l1);
        if (stp >= fl - 1 && stp <= fl + 2) {
            d->v_period = 2 * stp + p1b - par;
            d->v_matches = 1;
            d->il_score = p1b != par ? 4 : 0;
            d->step[p1b] = stp;
            if (p1b == par) d->step[p1b ^ 1] = stp;
        }
    }
    d->vs_prev_ok = 1;
    d->vs_prev_lam0 = l0;
    d->vs_prev_par = par;
    d->have_grid = 1;
    d->locked = 1;
    d->weak = 0;
    d->strip = 0;
    d->vs_done = 1;
    d->st.reacq++;
    return CVBS_ACQUIRE_LOCKED;
}
