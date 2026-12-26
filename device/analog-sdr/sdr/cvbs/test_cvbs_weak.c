/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_cvbs_weak.c - lock on weak signals and whatever the picture shows, no lock on noise. Uses the generator of test_cvbs.c.
 *   cc -O3 test_cvbs_weak.c cvbs.c cvbs_line.c cvbs_field.c cvbs_yuv.c -lm -o test_cvbs_weak && ./test_cvbs_weak */
#define main test_cvbs_main
#include "test_cvbs.c"
#undef main
#include "cvbs_sync.c"                 /* acq_smooth() is static */

/* plain reference: sorted median of 5, then the mean of 5 rounded half away from zero; edge samples repeat */
static void smooth_ref(const int8_t *in, int8_t *out, int n)
{
    int8_t *m = malloc((size_t)n);
    for (int i = 0; i < n; i++) {
        int w[5];
        for (int k = 0; k < 5; k++) w[k] = in[clampi(i + k - 2, 0, n - 1)];
        for (int x = 1; x < 5; x++)
            for (int y = x; y > 0 && w[y - 1] > w[y]; y--) { int q = w[y]; w[y] = w[y - 1]; w[y - 1] = q; }
        m[i] = (int8_t)w[2];
    }
    for (int i = 0; i < n; i++) {
        int s = 0;
        for (int k = -2; k <= 2; k++) s += m[clampi(i + k, 0, n - 1)];
        out[i] = (int8_t)((s + (s >= 0 ? 2 : -2)) / 5);
    }
    free(m);
}

static void test_smooth(void)
{
    static int8_t a[4099], want[4099];
    unsigned seed = 99;
    static const int sizes[] = { 0, 1, 4, 7, 8, 9, 23, 64, 4099 };
    for (unsigned s = 0; s < sizeof sizes / sizeof *sizes; s++) {
        const int n = sizes[s];
        for (int i = 0; i < n; i++) { seed = seed * 1664525u + 1013904223u; a[i] = (int8_t)(seed >> 24); }
        if (n >= 8) smooth_ref(a, want, n); else memcpy(want, a, (size_t)n);
        acq_smooth(a, n);
        CHECK(!memcmp(a, want, (size_t)n), "smoothing of %d samples differs from the reference", n);
    }
}

typedef struct { double sync, blank; int n, std_ok; const cvbs_std_t *want; } lvl_t;
static void levels(const cvbs_t *d, int idx, void *ctx)
{
    lvl_t *l = ctx;
    (void)idx;
    l->sync += d->sync_h; l->blank += d->blank; l->n++;
    l->std_ok += d->std->id == l->want->id;
}

/* The camera may look at bright sky or a white wall when Analog starts or the signal comes back: the lock must not
 * depend on the picture. */
static void test_even_pictures(void)
{
    const cvbs_std_t *S[2] = { &CVBS_STD_NTSC_M, &CVBS_STD_PAL_BG };
    static const int white[] = { 0, 90, 100 }, cnr[] = { 0, 20, 10 };     /* 0 dB: clean */
    for (int pal = 0; pal < 2; pal++)
        for (int c = 0; c < 3; c++)
            for (int w = 0; w < 3; w++) {
                gen_t g = { S[pal], 15.36e6, cnr[c], 0.6, 0, 100 + white[w] };
                lvl_t l = { 0, 0, 0, 0, S[pal] };
                g_seed = 777u;
                run_t r = run(&g, (long)(0.3 * g.fs), levels, &l);
                const double sync = l.n ? l.sync / l.n : 0.0, blank = l.n ? l.blank / l.n : 0.0;
                printf("%s %3d %% white, %2d dB: %d fields, sync %.1f, blank %.1f\n", pal ? "PAL" : "NTSC", white[w], cnr[c],
                       r.fields, sync, blank);
                CHECK(r.fields >= (pal ? 10 : 12), "%s %d %% white at %d dB: %d fields", pal ? "PAL" : "NTSC", white[w],
                      cnr[c], r.fields);
                CHECK(l.std_ok == l.n && r.par_ok >= r.par_seen - 2, "%s %d %% white at %d dB: standard or field order",
                      pal ? "PAL" : "NTSC", white[w], cnr[c]);
                CHECK(l.n && fabs(sync - 22.0) < 2.2 && fabs(blank + 29.0) < 2.2, "%s %d %% white at %d dB: levels",
                      pal ? "PAL" : "NTSC", white[w], cnr[c]);
            }
}

/* Colour on a weak signal (HYBRID, what the goggles run). Counted from field 12 on: the killer needs a moment. */
#define SETTLED 12
typedef struct {
    int n, on, tinted;                 /* fields, fields with colour, fields with any chroma sample off neutral */
    double re, im, tt;                 /* decoded bars against the truth, complex least squares */
    double turn2; int lines;           /* hue of one line against its field, squared degrees: coloured streaks */
    int last_on;                       /* last field with colour, also before SETTLED */
} col_t;

static void colour(const cvbs_t *d, int idx, void *ctx)
{
    col_t *c = ctx;
    int rows, par;
    const uint8_t *f = (const uint8_t *)cvbs_field(d, &rows, &par);
    const int on = cvbs_stats(d)->color;
    if (on) c->last_on = idx;
    if (idx < SETTLED) return;
    c->n++;
    c->on += on;
    int tint = 0;
    for (int y = 0; y < rows; y++)
        for (int x = CVBS_W; x < CVBS_YUV_ROW; x++) tint |= f[y * CVBS_YUV_ROW + x] != 128;
    c->tinted += tint;
    double lre[CVBS_H_MAX], lim[CVBS_H_MAX], fre = 0.0, fim = 0.0;
    const int r0 = 8, r1 = rows / 3 - 8;
    for (int y = r0; y < r1; y++) {
        const uint8_t *cb = f + y * CVBS_YUV_ROW + CVBS_W, *cr = cb + CVBS_W / 2;
        lre[y] = lim[y] = 0.0;
        for (int b = 1; b < 7; b++) {                              /* the six coloured bars */
            const float *t = BARS_LOW[b];
            const double ty = 0.2126 * t[0] + 0.7152 * t[1] + 0.0722 * t[2];
            const double tu = 224.0 * (t[2] - ty) / 1.8556, tv = 224.0 * (t[0] - ty) / 1.5748;
            double u = 0.0, v = 0.0;
            for (int x = b * 40 + 10; x < b * 40 + 30; x++) { u += (cb[x] - 128) / 20.0; v += (cr[x] - 128) / 20.0; }
            lre[y] += u * tu + v * tv;
            lim[y] += v * tu - u * tv;
            c->tt += tu * tu + tv * tv;
        }
        fre += lre[y];
        fim += lim[y];
    }
    c->re += fre;
    c->im += fim;
    for (int y = r0; y < r1 && on; y++) {
        const double turn = atan2(lim[y] * fre - lre[y] * fim, lre[y] * fre + lim[y] * fim) * 180.0 / M_PI;
        c->turn2 += turn * turn;
        c->lines++;
    }
}

static const char *const std_name[2] = { "NTSC", "PAL" };
static col_t colour_run(int pal, int picture, double att, double cnr, unsigned k, double seconds, run_t *r)
{
    const gen_t g = { pal ? &CVBS_STD_PAL_BG : &CVBS_STD_NTSC_M, 15.36e6, cnr, att, 0, picture };
    col_t c = { 0 };
    bars = BARS_LOW;
    g_seed = 777u + 1013u * k;
    *r = run(&g, (long)(seconds * g.fs), colour, &c);
    return c;
}

static void test_colour_holds(void)
{
    static const int cnr[] = { 20, 10, 8 };
    run_t r;
    for (int pal = 0; pal < 2; pal++)
        for (unsigned i = 0; i < sizeof cnr / sizeof *cnr; i++)
            for (unsigned k = 0; k < (cnr[i] < 20 ? 2 : 1); k++) {
                const col_t c = colour_run(pal, 3, 0.6, cnr[i], k, 0.45, &r);
                const double gain = sqrt(c.re * c.re + c.im * c.im) / c.tt, hue = atan2(c.im, c.re) * 180.0 / M_PI;
                const double streak = c.lines ? sqrt(c.turn2 / c.lines) : 180.0;
                printf("%s colour %2d dB run %u: on in %d of %d fields, gain %.2f, hue %+.1f deg, line to line %.1f deg\n",
                       std_name[pal], cnr[i], k, c.on, c.n, gain, hue, streak);
                CHECK(c.n >= (pal ? 7 : 10) && c.on == c.n, "%s at %d dB: colour in %d of %d fields", std_name[pal],
                      cnr[i], c.on, c.n);
                CHECK(gain > 0.70 && gain < 1.20 && fabs(hue) < 8.0, "%s at %d dB: colour gain %.2f, hue %.1f",
                      std_name[pal], cnr[i], gain, hue);
                CHECK(streak < 23.0, "%s at %d dB: hue differs by %.1f deg from line to line", std_name[pal], cnr[i],
                      streak);
            }
}

/* No colour in the signal, so none may appear: a black-and-white camera down to the edge of the lock, and
 * one with an interferer near the subcarrier, which is as steady as a burst but also there after it. */
static void test_colour_stays_off(void)
{
    run_t r;
    int fields = 0;
    for (int pal = 0; pal < 2; pal++)
        for (int picture = 3; picture <= 4; picture++)
            for (int cnr = 16; cnr >= 4; cnr -= picture == 4 ? 4 : 6) {
                if (picture == 4 && cnr < 8) break;      /* as strong as a burst and in deep noise: not always told apart */
                const col_t c = colour_run(pal, picture, 0.0, cnr, 0, 0.45, &r);
                fields += c.n;
                CHECK(cnr < 8 || c.n >= (pal ? 7 : 10), "%s without colour at %d dB: %d fields", std_name[pal], cnr, c.n);
                CHECK(!c.last_on && !c.tinted, "%s %s at %d dB: false colour in %d of %d fields", std_name[pal],
                      picture == 4 ? "interferer" : "black and white", cnr, c.on, c.n);
            }
    printf("no colour in the signal: 0 of %d fields may show any\n", fields);
}

/* The transmitter goes off while colour is on. The line flywheel runs on for a moment over pure noise: no rainbow. */
#define FADE_S 0.3
static double g_fade_to;
static double fade_cnr(double t) { return t < FADE_S ? 10.0 : g_fade_to; }

static void test_colour_ends_with_the_signal(void)
{
    static const double to[] = { 0.0, -6.0, -60.0 };
    run_t r;
    for (int pal = 0; pal < 2; pal++)
        for (int i = 0; i < 3; i++) {
            g_fade_to = to[i];
            g_cnr_at = fade_cnr;
            const col_t c = colour_run(pal, 3, 0.6, 10, 0, 0.55, &r);
            g_cnr_at = 0;
            const double f0 = FADE_S * (pal ? 50.0 : 59.94);
            printf("%s fade from 10 to %.0f dB at field %.1f: last colour in field %d of %d\n", std_name[pal], to[i], f0,
                   c.last_on, r.fields);
            CHECK(c.last_on >= SETTLED, "%s: no colour before the fade", std_name[pal]);
            CHECK(r.fields >= f0 + 3.0 && c.last_on <= f0 + 1.0, "%s fade to %.0f dB: colour until field %d, signal until %.1f",
                  std_name[pal], to[i], c.last_on, f0);
        }
}

/* The Sparrow2 RFIC DC update (every 1.000 ms, ~16 lines) can land on a line's H sync and burst: that one line arrives
 * off in timing, its burst and its chroma turned by the same angle, while the lines around it are fine. The burst PLL
 * skips such a burst, but the line itself, and the comb of the lines above and below it, must not draw it in false
 * colour (a full-width green / magenta stripe). Per row of the bars: decoded chroma against the truth, turned by
 * the field's mean hue and scaled by its gain; "off" is the part that is not the true hue (missing colour is not). */
typedef struct { int n; double worst, sum; int rows, grey; } glitch_t;
static void glitch_rows(const cvbs_t *d, int idx, void *ctx)
{
    glitch_t *c = ctx;
    int rows, par;
    const uint8_t *f = (const uint8_t *)cvbs_field(d, &rows, &par);
    if (idx < SETTLED || !cvbs_stats(d)->color) return;
    c->n++;
    double lre[CVBS_H_MAX], lim[CVBS_H_MAX], tt[CVBS_H_MAX], fre = 0.0, fim = 0.0, ftt = 0.0;
    const int r0 = 8, r1 = rows / 3 - 8;
    for (int y = r0; y < r1; y++) {
        const uint8_t *cb = f + y * CVBS_YUV_ROW + CVBS_W, *cr = cb + CVBS_W / 2;
        lre[y] = lim[y] = tt[y] = 0.0;
        for (int b = 1; b < 7; b++) {
            const float *t = BARS_LOW[b];
            const double ty = 0.2126 * t[0] + 0.7152 * t[1] + 0.0722 * t[2];
            const double tu = 224.0 * (t[2] - ty) / 1.8556, tv = 224.0 * (t[0] - ty) / 1.5748;
            double u = 0.0, v = 0.0;
            for (int x = b * 40 + 10; x < b * 40 + 30; x++) { u += (cb[x] - 128) / 20.0; v += (cr[x] - 128) / 20.0; }
            lre[y] += u * tu + v * tv;
            lim[y] += v * tu - u * tv;
            tt[y] += tu * tu + tv * tv;
        }
        fre += lre[y]; fim += lim[y]; ftt += tt[y];
    }
    const double fm = sqrt(fre * fre + fim * fim), gain = fm / ftt;
    if (gain < 1e-6) return;
    for (int y = r0; y < r1; y++) {                            /* w: this row in units of the field's chroma */
        const double wr = (lre[y] * fre + lim[y] * fim) / fm / tt[y] / gain, wi = (lim[y] * fre - lre[y] * fim) / fm / tt[y] / gain;
        const double along = wr > 0.0 ? wr : 0.0, off = sqrt((wr - along) * (wr - along) + wi * wi);
        if (off > c->worst) c->worst = off;
        c->sum += off;
        c->rows++;
        c->grey += sqrt(wr * wr + wi * wi) < 0.5;
    }
}

static void test_one_line_glitch(void)
{
    for (int pal = 0; pal < 2; pal++) {
        const double fsc = pal ? CVBS_STD_PAL_BG.fsc : CVBS_STD_NTSC_M.fsc;
        for (int deg = 0; deg <= 120; deg += 60) {
            const gen_t g = { pal ? &CVBS_STD_PAL_BG : &CVBS_STD_NTSC_M, 15.36e6, 0, 0.6, 0, 3 };
            glitch_t c = { 0 };
            bars = BARS_LOW;
            g_seed = 777u;
            g_glitch_every = deg ? 16 : 0;
            g_glitch_dt = deg / (360.0 * fsc);
            run(&g, (long)(0.4 * g.fs), glitch_rows, &c);
            g_glitch_every = 0;
            g_glitch_dt = 0.0;
            const double mean = c.rows ? c.sum / c.rows : 1.0;
            printf("%s one-line timing glitch %3d deg every 16 lines: %d fields, false colour worst row %.3f, mean %.4f, "
                   "grey rows %d of %d\n", std_name[pal], deg, c.n, c.worst, mean, c.grey, c.rows);
            CHECK(c.n >= (pal ? 7 : 10), "%s glitch %d deg: colour in %d fields", std_name[pal], deg, c.n);
            /* no row in false colour: the glitched line is grey or right, its comb neighbours stay right */
            CHECK(c.worst < 0.25, "%s glitch %d deg: a row %.2f of its chroma off the true hue", std_name[pal], deg, c.worst);
            /* only the glitched lines lose colour: at most one row in 16 (plus rounding), none on a clean signal */
            CHECK(deg ? c.grey * 14 <= c.rows : c.grey == 0, "%s glitch %d deg: %d of %d rows grey", std_name[pal], deg,
                  c.grey, c.rows);
        }
    }
}

int main(void)
{
    const cvbs_std_t *S[2] = { &CVBS_STD_NTSC_M, &CVBS_STD_PAL_BG };
    const char *name[2] = { "NTSC", "PAL" };
    test_smooth();
    for (int pal = 0; pal < 2; pal++) {
        for (int cnr = 10; cnr >= 6; cnr -= 2) {
            for (unsigned k = 0; k < 3; k++) {
                gen_t g = { S[pal], 15.36e6, cnr, 0.6, 0, 0 };
                lvl_t l = { 0, 0, 0, 0, S[pal] };
                g_seed = 777u + 1013u * k;
                run_t r = run(&g, (long)(0.3 * g.fs), levels, &l);
                printf("%s %2d dB run %u: %d fields, sync %.1f, blank %.1f\n", name[pal], cnr, k, r.fields,
                       l.n ? l.sync / l.n : 0.0, l.n ? l.blank / l.n : 0.0);
                CHECK(r.fields >= (pal ? 8 : 10), "%s at %d dB: %d fields", name[pal], cnr, r.fields);
                CHECK(l.std_ok == l.n, "%s at %d dB: wrong standard", name[pal], cnr);
                CHECK(r.par_ok >= r.par_seen - 2, "%s at %d dB: field order %d/%d", name[pal], cnr, r.par_ok, r.par_seen);
                CHECK(l.n && fabs(l.sync / l.n - 22.0) < 2.2 && fabs(l.blank / l.n + 29.0) < 2.2,
                      "%s at %d dB: levels", name[pal], cnr);
            }
        }
    }
    test_even_pictures();
    test_colour_holds();
    test_colour_stays_off();
    test_colour_ends_with_the_signal();
    test_one_line_glitch();
    for (unsigned k = 0; k < 8; k++) {                  /* no carrier: the picture must stay off */
        gen_t g = { S[k & 1], 15.36e6, -60, 0.6, 0, 0 };
        g_seed = 4242u + 7919u * k;
        run_t r = run(&g, (long)(0.4 * g.fs), NULL, NULL);
        CHECK(r.fields == 0, "noise run %u: %d false fields", k, r.fields);
    }
    printf(fails ? "cvbs weak: %d FAILED\n" : "cvbs weak: ALL PASS\n", fails);
    return fails != 0;
}
