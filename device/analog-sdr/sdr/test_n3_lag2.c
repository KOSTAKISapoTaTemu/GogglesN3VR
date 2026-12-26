/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 nitinbngowda. See sdr/LICENSE. */
/* Host test for the lag-2 kernel (mode 6 of s2_cp_hook_n3.c) on a synthetic 30.72 MSPS FM-CVBS carrier.
 *
 *   cc -O2 test_n3_lag2.c -lm -o t && ./t lut.bin                        signal tests
 *                                     ./t lut.bin words.bin dc click_thr  kernel output on stdout
 *
 * lut.bin holds the 4,096 bytes of g_lut64; tests/test_batch2_rate30.py takes them out of the hook and
 * also runs the second form against the interpreted assembly, so the C model here is the real kernel. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#define FS      30.72e6
#define FSC     3.579545e6
#define PI      3.14159265358979323846
#define LINE    1953              /* 63.57 us */
#define NL      120
#define N       (LINE * NL / 8 * 8)
#define CODE_HZ (7.68e6 / 128.0)  /* one output code of the 15.36 MSPS discriminator */

static int8_t g_lut[4096];
static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { int16_t i, q; } iq_t;

/* ---- the kernel ---- */
static uint8_t disc(iq_t a, iq_t p, uint32_t thr, uint8_t hold)
{
    int32_t dx = (int32_t)((uint32_t)(a.i * p.i) + (uint32_t)(a.q * p.q));
    int32_t dy = (int32_t)((uint32_t)(p.i * a.q) - (uint32_t)(p.q * a.i));
    uint32_t m = (uint32_t)(dx ^ (dx >> 31)) | (uint32_t)(dy ^ (dy >> 31));
    if (m < thr) return hold;
    int sh = 27 - __builtin_clz(m | 16u);
    return (uint8_t)g_lut[((uint32_t)(dx >> sh) & 63u) | (((uint32_t)(dy >> sh) & 63u) << 6)];
}
static iq_t halve(iq_t a, iq_t dc) { return (iq_t){ (int16_t)((a.i - dc.i) >> 1), (int16_t)((a.q - dc.q) >> 1) }; }
static iq_t mean2(iq_t a, iq_t b)  { return (iq_t){ (int16_t)((a.i + b.i) >> 1), (int16_t)((a.q + b.q) >> 1) }; }

static void lag2(const iq_t *z, int n, iq_t dc, uint32_t thr, uint8_t *out)
{
    iq_t p = { 1, 0 };
    uint8_t h = 0;
    for (int k = 0; k < n / 2; k++) {
        iq_t a = halve(z[2 * k], dc);
        out[k] = h = disc(a, p, thr, h);
        p = a;
    }
}
/* avg = 1, lpf = 1: the kernel before it (I/Q averaged 2:1, then the [1,1]/2 filter). lpf = 0: the average alone.
 * avg = 0, lpf = 1: mode 0 on a 15.36 MSPS ring, the shipped 10 MHz path. */
static void filtered(const iq_t *z, int n, int avg, int lpf, uint8_t *out)
{
    const iq_t zero = { 0, 0 };
    iq_t p = { 1, 0 }, raw = zero;
    for (int k = 0; k < (avg ? n / 2 : n); k++) {
        iq_t a = halve(avg ? mean2(z[2 * k], z[2 * k + 1]) : z[k], zero), f = lpf ? mean2(a, raw) : a;
        raw = a;
        out[k] = disc(f, p, 0u, 0);
        p = f;
    }
}

/* ---- the signal: NTSC-like lines at the level of our VTX (sync 22 codes, burst 20 IRE) ---- */
static double cvbs_codes(int n)
{
    const double us = (double)(n % LINE) / FS * 1e6, ire = 0.55;
    const double sc = sin(2 * PI * FSC * n / FS);
    double v = 0.0;
    if (us < 4.7) v = -40.0;
    else if (us > 5.3 && us < 7.8) v = 20.0 * sc;
    else if (us > 9.4 && us < 62.0) {
        const int bar = (int)((us - 9.4) / 6.6);
        static const double y[8] = { 77, 69, 56, 48, 36, 28, 15, 7.5 }, c[8] = { 0, 31, 44, 41, 41, 44, 31, 0 };
        v = y[bar & 7] + c[bar & 7] * sc;
    }
    return (v - 20.0) * ire;
}

static double gauss(uint32_t *s)
{
    double u[2];
    for (int k = 0; k < 2; k++) { *s = *s * 1664525u + 1013904223u; u[k] = (*s + 0.5) / 4294967296.0; }
    return sqrt(-2 * log(u[0])) * cos(2 * PI * u[1]);
}

/* Windowed-sinc channel filter; cut in cycles per sample. Measured skirts: +-0.34 fs at both bandwidths. */
static void channel(const double *re, const double *im, int n, double cut, double *o_re, double *o_im)
{
    enum { T = 32 };
    double h[2 * T + 1], sum = 0;
    for (int k = -T; k <= T; k++) {
        double w = 0.54 + 0.46 * cos(PI * k / T), x = 2 * cut * k;
        sum += h[k + T] = w * (k ? sin(PI * x) / (PI * x) : 1.0);
    }
    for (int i = 0; i < n; i++) {
        double a = 0, b = 0;
        for (int k = -T; k <= T; k++) if (i - k >= 0 && i - k < n) { a += h[k + T] * re[i - k]; b += h[k + T] * im[i - k]; }
        o_re[i] = a / sum; o_im[i] = b / sum;
    }
}

static double wrap(double x) { return x - 256.0 * floor((x + 128.0) / 256.0); }

typedef struct { double sync, chroma, noise; int clicks; } meas_t;

/* Sync depth, burst amplitude, video noise below 5 MHz and clicks of one 15.36 MSPS output. */
static meas_t measure(const uint8_t *out, int lag_in)
{
    meas_t m = { 0, 0, 0, 0 };
    double s0 = 0, s1 = 0, cs = 0, cc = 0, e2 = 0;
    int ns = 0, nb = 0, nc = 0, ne = 0;
    double hist[9] = { 0 };
    for (int k = 16; k < N / 2 - 16; k++) {
        const double us = (double)((2 * k - lag_in + LINE) % LINE) / FS * 1e6, v = (int8_t)out[k];
        const double t = 2 * PI * FSC * (2.0 * k) / FS;
        if (us > 1.0 && us < 4.0) { s0 += v; ns++; }
        if (us > 8.2 && us < 9.2) { s1 += v; nb++; }
        if (us > 5.6 && us < 7.4) { cs += v * sin(t); cc += v * cos(t); nc++; }
        /* the true frequency over the two input steps, against the output */
        const double want = 0.5 * (cvbs_codes(2 * k - lag_in) + cvbs_codes(2 * k - 1 - lag_in));
        const double e = wrap(v - want);
        memmove(hist, hist + 1, sizeof(hist) - sizeof(hist[0])); hist[8] = e;
        if (us > 10.5 && us < 15.5) {   /* the white bar: no chroma */
            static const double f[9] = { .016, .05, .12, .2, .228, .2, .12, .05, .016 };
            double y = 0;
            for (int j = 0; j < 9; j++) y += f[j] * hist[j];
            e2 += y * y; ne++;
        }
        if (fabs(e) > 60) m.clicks++;
    }
    m.sync = s1 / nb - s0 / ns;
    m.chroma = 2 * sqrt(cs * cs + cc * cc) / nc;
    m.noise = sqrt(e2 / ne);
    return m;
}

static iq_t quant(double re, double im) { return (iq_t){ (int16_t)lrint(re), (int16_t)lrint(im) }; }

int main(int argc, char **argv)
{
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!f || fread(g_lut, 1, sizeof(g_lut), f) != sizeof(g_lut)) { printf("usage: lut.bin [words.bin dc thr]\n"); return 2; }
    fclose(f);
    static double re[N], im[N], nr[N], ni[N], cr[N], ci[N];
    static iq_t z[N];
    static uint8_t out[N], old[N];

    if (argc > 4) {
        int n = 0;
        f = fopen(argv[2], "rb");
        if (!f || (n = (int)fread(z, sizeof(iq_t), N, f)) <= 0) return 2;
        fclose(f);
        const uint32_t dc = (uint32_t)strtoul(argv[3], NULL, 0);
        lag2(z, n, (iq_t){ (int16_t)dc, (int16_t)(dc >> 16) }, (uint32_t)strtoul(argv[4], NULL, 0), out);
#ifdef _WIN32
        (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
        return fwrite(out, 1, (size_t)(n / 2), stdout) == (size_t)(n / 2) ? 0 : 2;
    }

    /* 1. Clean carrier: lag-2 is the FM-domain [1,1] decimation, sample by sample. */
    double ph = 0;
    for (int n = 0; n < N; n++) {
        ph += 2 * PI * cvbs_codes(n) * CODE_HZ / FS;
        re[n] = 4000 * cos(ph); im[n] = 4000 * sin(ph);
        z[n] = quant(re[n], im[n]);
    }
    lag2(z, N, (iq_t){ 0, 0 }, 0u, out);
    double worst = 0, sq = 0;
    for (int k = 1; k < N / 2; k++) {
        double sum = 0;   /* the two 30.72 MSPS phase steps that end at sample 2k, each from atan2 */
        for (int j = 0; j < 2; j++) {
            const iq_t a = z[2 * k - j], p = z[2 * k - j - 1];
            sum += atan2((double)a.q * p.i - (double)a.i * p.q, (double)a.i * p.i + (double)a.q * p.q);
        }
        const double e = fabs(wrap((int8_t)out[k] - sum * 128.0 / PI));
        if (e > worst) worst = e;
        sq += e * e;
    }
    printf("lag-2 against the sum of two 30.72 MSPS steps: rms %.2f, worst %.2f codes\n", sqrt(sq / (N / 2 - 1)), worst);
    CHECK(worst < 2.5 && sqrt(sq / (N / 2 - 1)) < 0.8, "lag-2 is not the [1,1] FM-domain decimation");

    /* 2. Sync and colour, against the kernel it replaces (I/Q average, then the [1,1]/2 filter). */
    channel(re, im, N, 0.34, cr, ci);
    for (int n = 0; n < N; n++) z[n] = quant(cr[n], ci[n]);
    lag2(z, N, (iq_t){ 0, 0 }, 0u, out);
    filtered(z, N, 1, 1, old);
    const meas_t a = measure(out, 0), b = measure(old, 1);
    filtered(z, N, 1, 0, old);
    const meas_t c = measure(old, 1);
    channel(re, im, N, 0.17, cr, ci);
    for (int n = 0; n < N / 2; n++) z[n] = quant(cr[2 * n], ci[2 * n]);
    filtered(z, N / 2, 0, 1, old);
    const meas_t d = measure(old, 1);
    const double burst = 11.0 * cos(PI * FSC / FS);   /* 20 IRE through the two-step sum */
    printf("clean, sync (22.00 sent) / burst (%.2f ideal): lag-2 %.2f / %.2f, average+filter %.2f / %.2f, "
           "average %.2f / %.2f, 10 MHz %.2f / %.2f\n",
           burst, a.sync, a.chroma, b.sync, b.chroma, c.sync, c.chroma, d.sync, d.chroma);
    CHECK(fabs(a.sync - 22.0) < 0.5, "sync depth %.2f", a.sync);
    CHECK(fabs(a.chroma / burst - 1.0) < 0.03, "burst %.2f, ideal %.2f", a.chroma, burst);
    CHECK(a.chroma > b.chroma && a.clicks == 0, "burst %.2f not above the old kernel's %.2f", a.chroma, b.chroma);

    /* 3. Noise. The same noise density reaches three receivers: lag-2 and the old kernel behind the 20 MHz filter,
     * and the normal 10 MHz path (15.36 MSPS ring, [1,1]/2 filter). cnr is in the 20 MHz filter. */
    printf("cnr    noise: lag-2  avg+filt  average   10 MHz    clicks: lag-2  avg+filt  average   10 MHz   (of %d)\n", N / 2);
    for (int cnr = 24; cnr >= 3; cnr -= 3) {
        uint32_t seed = 11;
        static double tr[N], ti[N];
        static iq_t zn[N];
        static uint8_t nar[N];
        const double sg = 4000 * pow(10, -cnr / 20.0) / sqrt(2 * 0.68);
        for (int n = 0; n < N; n++) { tr[n] = re[n] + sg * gauss(&seed); ti[n] = im[n] + sg * gauss(&seed); }
        channel(tr, ti, N, 0.34, cr, ci);
        for (int n = 0; n < N; n++) z[n] = quant(cr[n], ci[n]);
        channel(tr, ti, N, 0.17, nr, ni);
        for (int n = 0; n < N / 2; n++) zn[n] = quant(nr[2 * n], ni[2 * n]);
        lag2(z, N, (iq_t){ 0, 0 }, 0u, out);
        filtered(z, N, 1, 1, old);
        filtered(zn, N / 2, 0, 1, nar);
        const meas_t l = measure(out, 0), o = measure(old, 1), w = measure(nar, 1);
        filtered(z, N, 1, 0, old);
        const meas_t v = measure(old, 1);
        printf("%2d dB        %6.2f   %6.2f   %6.2f   %6.2f           %6d    %6d   %6d   %6d\n", cnr, l.noise, o.noise,
               v.noise, w.noise, l.clicks, o.clicks, v.clicks, w.clicks);
        if (cnr >= 15) CHECK(l.clicks <= 2 && l.noise < 2.0 * o.noise, "strong signal: lag-2 noise %.2f, %d clicks", l.noise, l.clicks);
    }
    printf(g_fail ? "%d FAILED\n" : "PASS\n", g_fail);
    return g_fail != 0;
}
