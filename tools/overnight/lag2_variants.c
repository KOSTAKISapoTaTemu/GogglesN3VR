/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Offline comparison of cheap smoothing for the 20 MHz CP kernel (mode 6, lag-2), on the synthetic 30.72 MSPS
 * FM-CVBS signal, channel filter and metrics of device/analog-sdr/sdr/test_n3_lag2.c (included, so the numbers
 * come from the same harness as docs/ANALOG_RESEARCH.md section 34.1).
 *
 *   gcc -O2 -I device/analog-sdr/sdr tools/overnight/lag2_variants.c -lm -o lag2v && ./lag2v lut.bin
 *
 * Variants, all at one 15.36 MSPS output per two ring samples:
 *   lag2   shipped mode 6: angle from z[2k-2] to z[2k] (odd samples unused)
 *   avg    shadd16 pre-average: a[k] = (z[2k] + z[2k+1]) / 2, then the angle from a[k-1] to a[k]
 *   psum   angle of z[2k] z*[2k-1] + z[2k-1] z*[2k-2] (the two 30.72 MSPS products summed), doubled: 2 LUT codes
 *          per step, so its output is even
 *   lut32  lag2 through a 2,048 B LUT (64 x 32, dy folded by symmetry): what halving g_lut64 would cost
 * plus the measured atan2 error of the LUTs. */
#define main lag2_main
#include "test_n3_lag2.c"
#undef main

static int8_t g_lut32[2048];   /* [dx 6 bits][|dy| 5 bits]: dy >= 0 half, negated for dy < 0 */

static uint8_t disc_lut32(iq_t a, iq_t p)
{
    int32_t dx = (int32_t)((uint32_t)(a.i * p.i) + (uint32_t)(a.q * p.q));
    int32_t dy = (int32_t)((uint32_t)(p.i * a.q) - (uint32_t)(p.q * a.i));
    uint32_t m = (uint32_t)(dx ^ (dx >> 31)) | (uint32_t)(dy ^ (dy >> 31));
    int sh = 27 - __builtin_clz(m | 16u);
    int32_t x = dx >> sh, y = dy >> sh;          /* -32..31 */
    int neg = y < 0;
    uint32_t ay = (uint32_t)(neg ? -y : y);
    if (ay > 31u) ay = 31u;                      /* y = -32 only: one code of the 64 */
    int v = g_lut32[((uint32_t)x & 63u) | (ay << 6)];
    return (uint8_t)(neg ? -v : v);
}

static void run_variant(int which, const iq_t *z, int n, uint8_t *out)
{
    iq_t p = { 1, 0 }, pa = { 1, 0 };
    for (int k = 0; k < n / 2; k++) {
        const iq_t e = halve(z[2 * k], (iq_t){ 0, 0 });
        if (which == 0) { out[k] = disc(e, p, 0u, 0); p = e; }
        else if (which == 1) {
            const iq_t a = halve(mean2(z[2 * k], z[2 * k + 1]), (iq_t){ 0, 0 });
            out[k] = disc(a, pa, 0u, 0); pa = a;
        } else if (which == 2) {
            const iq_t o = halve(z[2 * k - (k ? 1 : 0)], (iq_t){ 0, 0 });
            /* sum of the two products z[2k] z*[2k-1] and z[2k-1] z*[2k-2], as smuad/smusdx + smlad/smlsdx */
            const int32_t dx = (int32_t)((uint32_t)(e.i * o.i + e.q * o.q) + (uint32_t)(o.i * p.i + o.q * p.q));
            const int32_t dy = (int32_t)((uint32_t)(o.i * e.q - o.q * e.i) + (uint32_t)(p.i * o.q - p.q * o.i));
            const uint32_t m = (uint32_t)(dx ^ (dx >> 31)) | (uint32_t)(dy ^ (dy >> 31));
            const int sh = 27 - __builtin_clz(m | 16u);
            const uint8_t c = (uint8_t)g_lut[((uint32_t)(dx >> sh) & 63u) | (((uint32_t)(dy >> sh) & 63u) << 6)];
            out[k] = (uint8_t)(c << 1);
            p = e;
        } else { out[k] = disc_lut32(e, p); p = e; }
    }
}

/* atan2 error of a LUT over all 6-bit normalised (dx, dy) cells it is used for, in output codes */
static void lut_error(void)
{
    double w64 = 0, s64 = 0, w32 = 0, s32 = 0;
    int n = 0;
    for (int y = -32; y < 32; y++) for (int x = -32; x < 32; x++) {
        if (x * x + y * y < 64) continue;        /* clz normalisation: at least one of |x|,|y| >= 8 */
        const double want = atan2(y + 0.5, x + 0.5) * 128.0 / PI;
        const double e64 = fabs(wrap(g_lut[(x & 63) | ((y & 63) << 6)] - want));
        int ay = y < 0 ? -y : y; if (ay > 31) ay = 31;
        const int v = g_lut32[(x & 63) | (ay << 6)];
        const double e32 = fabs(wrap((y < 0 ? -v : v) - want));
        if (e64 > w64) w64 = e64;
        if (e32 > w32) w32 = e32;
        s64 += e64 * e64; s32 += e32 * e32; n++;
    }
    printf("LUT atan2 error vs cell centre (codes): 64x64 rms %.3f worst %.3f | 64x32 folded rms %.3f worst %.3f\n",
           sqrt(s64 / n), w64, sqrt(s32 / n), w32);
    int sym = 0, tot = 0;
    for (int y = 1; y < 32; y++) for (int x = -32; x < 32; x++, tot++)
        sym += g_lut[(x & 63) | ((y & 63) << 6)] == -g_lut[(x & 63) | (((-y) & 63) << 6)];
    printf("g_lut64 antisymmetric in dy for %d of %d cells (a bit-exact 2 KiB fold needs all)\n", sym, tot);
}

int main(int argc, char **argv)
{
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!f || fread(g_lut, 1, sizeof(g_lut), f) != sizeof(g_lut)) { printf("usage: lut.bin\n"); return 2; }
    fclose(f);
    for (int y = 0; y < 32; y++) for (int x = -32; x < 32; x++) g_lut32[(x & 63) | (y << 6)] = g_lut[(x & 63) | (y << 6)];
    lut_error();

    static double re[N], im[N], cr[N], ci[N], tr[N], ti[N];
    static iq_t z[N];
    static uint8_t out[4][N];
    double ph = 0;
    for (int n = 0; n < N; n++) {
        ph += 2 * PI * cvbs_codes(n) * CODE_HZ / FS;
        re[n] = 4000 * cos(ph); im[n] = 4000 * sin(ph);
    }
    static const char *name[4] = { "lag2", "avg", "psum", "lut32" };
    /* sample alignment of each variant's output k against the input (for measure()) */
    static const int lag_in[4] = { 0, 0, 0, 0 };
    channel(re, im, N, 0.34, cr, ci);
    for (int n = 0; n < N; n++) z[n] = quant(cr[n], ci[n]);
    printf("clean (sync 22.00 sent, burst %.2f ideal):\n", 11.0 * cos(PI * FSC / FS));
    for (int v = 0; v < 4; v++) {
        run_variant(v, z, N, out[v]);
        const meas_t m = measure(out[v], lag_in[v]);
        printf("  %-6s sync %6.2f burst %6.2f noise %5.2f clicks %d\n", name[v], m.sync, m.chroma, m.noise, m.clicks);
    }
    printf("cnr   noise: lag2    avg   psum  lut32   clicks: lag2     avg    psum   lut32   (of %d)\n", N / 2);
    for (int cnr = 24; cnr >= 3; cnr -= 3) {
        uint32_t seed = 11;
        const double sg = 4000 * pow(10, -cnr / 20.0) / sqrt(2 * 0.68);
        for (int n = 0; n < N; n++) { tr[n] = re[n] + sg * gauss(&seed); ti[n] = im[n] + sg * gauss(&seed); }
        channel(tr, ti, N, 0.34, cr, ci);
        for (int n = 0; n < N; n++) z[n] = quant(cr[n], ci[n]);
        meas_t m[4];
        for (int v = 0; v < 4; v++) { run_variant(v, z, N, out[v]); m[v] = measure(out[v], lag_in[v]); }
        printf("%2d dB      %6.2f %6.2f %6.2f %6.2f          %6d  %6d  %6d  %6d\n", cnr, m[0].noise, m[1].noise,
               m[2].noise, m[3].noise, m[0].clicks, m[1].clicks, m[2].clicks, m[3].clicks);
    }
    return 0;
}
