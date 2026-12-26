/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host tests for n3_scale_yuv.h.
 *
 * The parity tests compare the header's output (scalar path on x86, NEON on
 * aarch64) against an independent plain per-pixel reference written here from
 * the fixed-point spec in the header comment:
 *   Catmull-Rom (a = -0.5) weights quantised to 1/128: n0 = round(-w0*128),
 *   p1 = round(w1*128), p2 = round(w2*128), n3 = round(-w3*128); residue
 *   128 - (p1 + p2 - n0 - n3) added to the larger of p1/p2.
 *   px = clamp((max(p1*s1 + p2*s2 - n0*s0 - n3*s3, 0) + 64) >> 7, 0, 255)
 *   Tap rows/columns are floor(at) - 1 .. floor(at) + 2, clamped (replicate).
 * Horizontal: Catmull-Rom luma + OSD stroke guard, bilinear chroma (1/128).
 * Vertical: Catmull-Rom luma and chroma.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "n3_scale_yuv.h"

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); exit(1); } } while (0)

enum { SRC_W = 1280, MAX_H = 576, OUT_BYTES = 1620 * 1920 };

/* ---------------------------------------------------------------- reference */

static int ref_clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int ref_floor(double at)
{
    int m = (int)at;
    if ((double)m > at) --m;
    return m;
}

/* Signed 1/128 Catmull-Rom weights for fractional t, summing to exactly 128. */
static void ref_cr_weights(double t, int w[4])
{
    double t2 = t * t, t3 = t2 * t;
    double a = -0.5 * t3 + t2 - 0.5 * t;          /* <= 0 on [0,1) */
    double b = 1.5 * t3 - 2.5 * t2 + 1.0;
    double c = -1.5 * t3 + 2.0 * t2 + 0.5 * t;
    double d = 0.5 * t3 - 0.5 * t2;               /* <= 0 on [0,1) */
    int n0 = (int)(-a * 128.0 + 0.5), n3 = (int)(-d * 128.0 + 0.5);
    int p1 = (int)(b * 128.0 + 0.5), p2 = (int)(c * 128.0 + 0.5);
    int err = 128 - (p1 + p2 - n0 - n3);
    if (p1 >= p2) p1 += err; else p2 += err;
    w[0] = -n0; w[1] = p1; w[2] = p2; w[3] = -n3;
    CHECK(w[0] + w[1] + w[2] + w[3] == 128);
}

static uint8_t ref_cr_px(const int s[4], const int w[4])
{
    int v = s[0] * w[0] + s[1] * w[1] + s[2] * w[2] + s[3] * w[3];
    if (v < 0) return 0;
    v = (v + 64) / 128;
    return (uint8_t)(v > 255 ? 255 : v);
}

/* 4-tap position: clamped tap indices and weights. */
static void ref_cr_at(double at, int extent, int idx[4], int w[4])
{
    int m = ref_floor(at);
    ref_cr_weights(at - m, w);
    for (int k = 0; k < 4; ++k) idx[k] = ref_clampi(m - 1 + k, 0, extent - 1);
}

/* Vertical position: Catmull-Rom, or two-tap bilinear when ref_vlinear is set. */
static int ref_vlinear;
static void ref_v_at(double at, int extent, int idx[4], int w[4])
{
    if (!ref_vlinear) { ref_cr_at(at, extent, idx, w); return; }
    int m = ref_floor(at), f = (int)((at - m) * 128.0 + 0.5);
    idx[0] = idx[1] = ref_clampi(m, 0, extent - 1);
    idx[2] = idx[3] = ref_clampi(m + 1, 0, extent - 1);
    w[0] = w[3] = 0; w[1] = 128 - f; w[2] = f;
}

/* OSD stroke mask of one source luma row: 1 = stroke, 2 = +-2 px dilation, 0 = none. */
static void ref_osd_mask(const uint8_t *src, uint8_t mask[640])
{
    memset(mask, 0, 640);
    for (int x = 0; x < 640; ++x) {
        if (src[x] < 188) continue;
        for (int xx = x - 3; xx <= x + 3; ++xx)
            if (xx >= 0 && xx < 640 && src[xx] <= 80) { mask[x] = 1; break; }
    }
    for (int x = 0; x < 640; ++x)
        if (mask[x] == 1)
            for (int xx = x - 2; xx <= x + 2; ++xx)
                if (xx >= 0 && xx < 640 && !mask[xx]) mask[xx] = 2;
}

static void ref_h_luma(const uint8_t *src, int aspect, uint8_t *out /* ow */)
{
    const int ow = aspect ? 1920 : 1440;
    uint8_t mask[640];
    ref_osd_mask(src, mask);
    for (int x = 0; x < ow; ++x) {
        double at = (x + 0.5) * 640 / ow - 0.5;
        int idx[4], w[4], s[4];
        ref_cr_at(at, 640, idx, w);
        for (int k = 0; k < 4; ++k) s[k] = src[idx[k]];
        out[x] = ref_cr_px(s, w);
        double nr = at + 0.5;
        int near = ref_clampi(nr < 0.0 ? 0 : (int)nr, 0, 639);
        if (mask[near]) out[x] = src[near];
    }
}

static void ref_h_chroma(const uint8_t *src, int aspect, uint8_t *out /* ow, CbCr interleaved */)
{
    const int cw = (aspect ? 1920 : 1440) / 2;
    for (int x = 0; x < cw; ++x) {
        double at = (x + 0.5) * 320 / cw - 0.5;
        int b = ref_floor(at);
        int w1 = ref_clampi((int)((at - b) * 128.0 + 0.5), 0, 128), w0 = 128 - w1;
        int i0 = ref_clampi(b, 0, 319), i1 = ref_clampi(b + 1, 0, 319);
        for (int p = 0; p < 2; ++p) {
            const uint8_t *pl = src + 640 + 320 * p;
            out[2 * x + p] = (uint8_t)((pl[i0] * w0 + pl[i1] * w1 + 64) >> 7);
        }
    }
}

/* Full 1920x1080 NV12 frame (Y rows 0..1079, UV rows 1080..1619, stride 1920). */
static void ref_render(const uint8_t *src, int pitch, int h, int aspect, int field, int parity, uint8_t *dst)
{
    const int ow = aspect ? 1920 : 1440, x0 = (1920 - ow) / 2;
    uint8_t *hy = malloc((size_t)h * 1920), *hc = malloc((size_t)h * 1920);
    CHECK(hy && hc);
    for (int r = 0; r < h; ++r) {
        ref_h_luma(src + (size_t)r * pitch, aspect, hy + (size_t)r * 1920);
        ref_h_chroma(src + (size_t)r * pitch, aspect, hc + (size_t)r * 1920);
    }
    memset(dst, 16, 1080 * 1920);
    memset(dst + 1080 * 1920, 128, 540 * 1920);
    for (int y = 0; y < 1080; ++y) {
        double at = (y + 0.5) * h / 1080.0 - 0.5;
        if (field) at += 0.25 - 0.5 * (parity ? 1 : 0);
        int idx[4], w[4], s[4];
        ref_v_at(at, h, idx, w);
        for (int x = 0; x < ow; ++x) {
            for (int k = 0; k < 4; ++k) s[k] = hy[(size_t)idx[k] * 1920 + x];
            dst[(size_t)y * 1920 + x0 + x] = ref_cr_px(s, w);
        }
        if (y & 1) continue;
        ref_v_at(at + 0.5 * h / 1080.0, h, idx, w);
        for (int x = 0; x < ow; ++x) {
            for (int k = 0; k < 4; ++k) s[k] = hc[(size_t)idx[k] * 1920 + x];
            dst[(size_t)(1080 + y / 2) * 1920 + x0 + x] = ref_cr_px(s, w);
        }
    }
    free(hy);
    free(hc);
}

/* ---------------------------------------------------------------- fixtures */

static uint32_t rng = 0x12345678u;
static uint32_t rnd(void)
{
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    return rng;
}

static void fill_pattern(uint8_t *src, int h, int pitch, int osd_row)
{
    for (int y = 0; y < h; ++y) {
        uint8_t *row = src + (size_t)y * (size_t)pitch;
        for (int x = 0; x < 640; ++x)
            row[x] = (uint8_t)(24 + ((x * 5 + y * 3) % 140));
        for (int i = 0; i < 320; ++i) {
            row[640 + i] = (uint8_t)(80 + ((i + y) % 96));
            row[960 + i] = (uint8_t)(90 + ((i * 2 + y) % 80));
        }
        if (y == osd_row || y == osd_row + 1) {
            for (int x = 100; x < 120; ++x) row[x] = 24;
            row[110] = 240;
            row[111] = 240;
        }
    }
}

/* Noise + hard 0/255 vertical edges (exercises clamping) + OSD strokes. */
static void fill_stress(uint8_t *src, int h, int pitch)
{
    for (int y = 0; y < h; ++y) {
        uint8_t *row = src + (size_t)y * (size_t)pitch;
        int band = (y / 3) & 1;
        for (int x = 0; x < 1280; ++x) {
            uint32_t r = rnd();
            if (x < 160) row[x] = band ? 255 : 0;               /* luma: 3-row stripes */
            else if (x >= 640 && x < 720) row[x] = band ? 240 : 16;   /* Cb stripes */
            else if (x >= 960 && x < 1040) row[x] = band ? 16 : 240;  /* Cr stripes */
            else row[x] = (uint8_t)r;
        }
        if (y % 7 == 3) {                                       /* OSD-like strokes */
            for (int x = 300; x < 330; ++x) row[x] = 20;
            row[310] = row[311] = 250;
            row[639] = 250; row[636] = 10;                      /* right edge stroke */
        }
    }
}

/* ---------------------------------------------------------------- helpers */

static void render_full(cubic_geometry *g, const uint8_t *src, int pitch, uint8_t *dst)
{
    static cubic_rows c;
    cubic_cache_reset(&c);
    cubic_render_rows(g, &c, src, pitch, dst, 1920, 0, 1080, NULL, NULL);
}

/* Renderer-style split: each strip on its own freshly reset cache (helper threads). */
static void render_split(cubic_geometry *g, const uint8_t *src, int pitch, uint8_t *dst,
                         const int *cuts, int ncuts)
{
    static cubic_rows c;
    for (int i = 0; i + 1 < ncuts; ++i) {
        cubic_cache_reset(&c);
        cubic_render_rows(g, &c, src, pitch, dst, 1920, cuts[i], cuts[i + 1], NULL, NULL);
    }
}

static void check_frame(const uint8_t *got, const uint8_t *want, const char *what, int h, int aspect,
                        int field, int parity)
{
    if (memcmp(got, want, OUT_BYTES) == 0) return;
    for (int i = 0; i < OUT_BYTES; ++i) {
        if (got[i] != want[i]) {
            fprintf(stderr, "%s mismatch h=%d aspect=%d field=%d parity=%d at row %d col %d: %u != %u\n",
                    what, h, aspect, field, parity, i / 1920, i % 1920, got[i], want[i]);
            break;
        }
    }
    exit(1);
}

static double now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

/* ---------------------------------------------------------------- tests */

static void test_reference_parity(void)
{
    static cubic_geometry g;
    static cubic_rows c;
    const int heights[] = { 576, 480, 288, 240, 5, 2 };
    const int pitches[] = { 1280, 1344 };
    uint8_t *src = calloc(MAX_H, 1344), *poison = malloc((size_t)MAX_H * 1344);
    uint8_t *want = malloc(OUT_BYTES), *got = malloc(OUT_BYTES);
    CHECK(src && poison && want && got);
    int cases = 0;
    for (unsigned hi = 0; hi < sizeof heights / sizeof heights[0]; ++hi) {
        const int h = heights[hi];
        const int pitch = pitches[hi & 1];
        fill_stress(src, h, pitch);
        for (int mode = 0; mode < 6; ++mode) {            /* frame, field par 0/1; 3..5 vlinear */
            const int field = mode % 3 > 0, parity = mode % 3 == 2;
            ref_vlinear = g.vlinear = mode >= 3;
            for (int aspect = 0; aspect < 2; ++aspect) {
                g.height = 0;
                cubic_setup(&g, h, aspect, field, parity);
                ref_render(src, pitch, h, aspect, field, parity, want);

                /* a) single full pass */
                memset(got, 0xA5, OUT_BYTES);
                render_full(&g, src, pitch, got);
                check_frame(got, want, "full", h, aspect, field, parity);

                /* b) render_yuv_finish 3-way (42%/71%) and 2-way (62%) splits */
                int c3[] = { 0, (1080 * 42 / 100) & ~1, (1080 * 71 / 100) & ~1, 1080 };
                int c2[] = { 0, (1080 * 62 / 100) & ~1, 1080 };
                memset(got, 0xA5, OUT_BYTES);
                render_split(&g, src, pitch, got, c3, 4);
                check_frame(got, want, "split3", h, aspect, field, parity);
                memset(got, 0xA5, OUT_BYTES);
                render_split(&g, src, pitch, got, c2, 3);
                check_frame(got, want, "split2", h, aspect, field, parity);

                /* c) random even strip boundaries, separate caches */
                for (int rep = 0; rep < 3; ++rep) {
                    int cuts[16], n = 1;
                    cuts[0] = 0;
                    while (n < 15 && cuts[n - 1] < 1080) {
                        int next = cuts[n - 1] + 2 * (1 + (int)(rnd() % 120));
                        cuts[n++] = next > 1080 ? 1080 : next;
                    }
                    if (cuts[n - 1] != 1080) cuts[n++] = 1080;
                    memset(got, 0xA5, OUT_BYTES);
                    render_split(&g, src, pitch, got, cuts, n);
                    check_frame(got, want, "random-split", h, aspect, field, parity);
                }

                /* d) prestage: incremental rows_ready with unpublished source rows
                 *    poisoned, one shared cache, then a tail pass and an overlay-style
                 *    re-render of an already rendered range on the same cache. */
                memset(poison, 0x5A, (size_t)h * pitch);
                memset(got, 0xA5, OUT_BYTES);
                cubic_cache_reset(&c);
                int done = 0, steps[] = { 1, 7, 32 };
                for (int rr = 0; rr < h; rr += steps[rnd() % 3]) {
                    memcpy(poison, src, (size_t)rr * pitch);
                    int upto = cubic_out_rows_ready(&g, rr);
                    CHECK((upto & 1) == 0 && upto >= done && upto <= 1080);
                    if (upto > 1010) upto = 1010;
                    if (upto > done) {
                        cubic_render_rows(&g, &c, poison, pitch, got, 1920, done, upto, NULL, NULL);
                        done = upto;
                    }
                    /* a later frame row may change only after it is published: refresh poison */
                    memset(poison + (size_t)rr * pitch, 0x5A, (size_t)(h - rr) * pitch);
                }
                CHECK(cubic_out_rows_ready(&g, h) == 1080);
                cubic_render_rows(&g, &c, src, pitch, got, 1920, done, 1080, NULL, NULL);
                if (done > 40) cubic_render_rows(&g, &c, src, pitch, got, 1920, 10, 40, NULL, NULL);
                check_frame(got, want, "prestage", h, aspect, field, parity);
                ++cases;
            }
        }
    }
    ref_vlinear = 0;
    printf("reference parity: %d geometries x (full, 2 renderer splits, 3 random splits, prestage) exact\n",
           cases);
    free(src); free(poison); free(want); free(got);
}

static void test_vertical_weights(void)
{
    static cubic_geometry g;
    const int heights[] = { 576, 480, 288, 240 };
    for (unsigned hi = 0; hi < 4; ++hi) {
        for (int mode = 0; mode < 3; ++mode) {
            g.height = 0;
            cubic_setup(&g, heights[hi], 1, mode > 0, mode == 2);
            for (int y = 0; y < 1080; ++y) {
                for (int pass = 0; pass < 2; ++pass) {
                    if (pass && (y & 1)) continue;
                    const cubic_v4 *v = pass ? &g.dc[y / 2] : &g.dy[y];
                    CHECK(v->w[1] + v->w[2] - v->w[0] - v->w[3] == 128);
                    CHECK(v->w[0] <= 10 && v->w[3] <= 10);           /* a=-0.5 lobes <= 0.0741*128 */
                    for (int k = 0; k < 4; ++k) CHECK(v->row[k] < heights[hi]);
                    for (int k = 0; k < 3; ++k) CHECK(v->row[k + 1] >= v->row[k] && v->row[k + 1] - v->row[k] <= 1);
                    if (y > 1) {
                        const cubic_v4 *p = pass ? &g.dc[y / 2 - 1] : &g.dy[y - 1];
                        CHECK(v->row[3] >= p->row[3]);                 /* monotonic for out_rows_ready */
                    }
                }
            }
        }
    }
}

static void test_flat_and_ramp(void)
{
    static cubic_geometry g;
    uint8_t *src = malloc((size_t)MAX_H * SRC_W), *dst = malloc(OUT_BYTES);
    CHECK(src && dst);
    /* Flat fields are preserved exactly (weights sum to 128, no OSD strokes). */
    const uint8_t levels[] = { 0, 16, 128, 235, 255 };
    for (unsigned i = 0; i < sizeof levels; ++i) {
        memset(src, levels[i], (size_t)MAX_H * SRC_W);
        g.height = 0;
        cubic_setup(&g, 576, 1, 0, 0);
        render_full(&g, src, SRC_W, dst);
        for (int k = 0; k < OUT_BYTES; ++k) CHECK(dst[k] == levels[i]);
    }
    /* Catmull-Rom reproduces a linear vertical ramp in the interior (within weight quantisation). */
    for (int y = 0; y < 480; ++y) {
        memset(src + (size_t)y * SRC_W, 20 + y * 200 / 479, 640);
        memset(src + (size_t)y * SRC_W + 640, 128, 640);
    }
    g.height = 0;
    cubic_setup(&g, 480, 1, 0, 0);
    render_full(&g, src, SRC_W, dst);
    for (int y = 8; y < 1072; ++y) {
        double at = (y + 0.5) * 480 / 1080.0 - 0.5;
        int m = (int)at;
        double ideal = (20 + m * 200 / 479) + (at - m) * ((20 + (m + 1) * 200 / 479) - (20 + m * 200 / 479));
        int v = dst[(size_t)y * 1920 + 960];
        CHECK(v >= (int)ideal - 2 && v <= (int)ideal + 2);
    }
    free(src); free(dst);
}

static void test_legacy(void)
{
    static cubic_geometry g0, g1, g43;
    static cubic_rows c_full, c_strip;
    uint8_t *src = calloc(480u, 1280u);
    uint8_t *dst_full = calloc(1620u, 1920u);
    uint8_t *dst_strip = calloc(1620u, 1920u);
    CHECK(src && dst_full && dst_strip);

    fill_pattern(src, 480, 1280, 120);

    /* 1. Full-frame vs incremental strip rendering must be bit-identical. */
    cubic_setup(&g0, 480, 1, 0, 0);
    cubic_cache_reset(&c_full);
    cubic_render_rows(&g0, &c_full, src, 1280, dst_full, 1920, 0, 1080, NULL, NULL);

    cubic_cache_reset(&c_strip);
    int done = 0;
    for (int rr = 0; rr <= 480; rr += 32) {
        int upto = cubic_out_rows_ready(&g0, rr);
        CHECK((upto & 1) == 0);
        CHECK(upto >= done && upto <= 1080);
        if (upto > done) {
            cubic_render_rows(&g0, &c_strip, src, 1280, dst_strip, 1920, done, upto, NULL, NULL);
            done = upto;
        }
    }
    CHECK(done == 1080);
    CHECK(memcmp(dst_full, dst_strip, 1620u * 1920u) == 0);

    /* 2. Exact 3x horizontal centre phase maps to the source column. */
    for (int x = 0; x < 640; ++x) CHECK(g0.y_near[3 * x + 1] == (uint16_t)x);

    /* 3. OSD stroke on source rows 120..121 (Y=240 inside a Y=24 outline box).
     * With 2-tap bilinear vertical the output row between rows 120 and 121
     * was exactly 240 / 24. The 4-tap Catmull-Rom vertical also weighs rows 119
     * and 122 (ordinary picture, no stroke) with small negative weights, so the
     * stroke legitimately overshoots (brighter, saturating at 255) and the
     * outline undershoots (darker, clamped at 0): assert that direction. */
    int osd_out_y = -1;
    for (int y = 0; y < 1080; ++y) {
        if (g0.dy[y].row[1] == 120 && g0.dy[y].row[2] == 121) { osd_out_y = y; break; }
    }
    CHECK(osd_out_y >= 0);
    CHECK(dst_full[osd_out_y * 1920 + 330] >= 240);
    CHECK(dst_full[osd_out_y * 1920 + 335] >= 240);
    CHECK(dst_full[osd_out_y * 1920 + 327] <= 24);

    /* 4. 4:3 pillar borders exact (Y=16, UV=128). */
    cubic_setup(&g43, 480, 0, 0, 0);
    CHECK(g43.x == 240 && g43.w == 1440);
    cubic_cache_reset(&c_full);
    cubic_render_rows(&g43, &c_full, src, 1280, dst_full, 1920, 0, 1080, NULL, NULL);
    for (int y = 0; y < 1080; ++y) {
        const uint8_t *yr = dst_full + y * 1920;
        for (int x = 0; x < 240; ++x) CHECK(yr[x] == 16 && yr[1680 + x] == 16);
        if (!(y & 1)) {
            const uint8_t *cr = dst_full + (1080 + y / 2) * 1920;
            for (int x = 0; x < 240; ++x) CHECK(cr[x] == 128 && cr[1680 + x] == 128);
        }
    }

    /* 5. FIELD parity=0 vs parity=1 distinction & monotonic out_rows_ready. */
    cubic_setup(&g0, 240, 1, 1, 0);
    cubic_setup(&g1, 240, 1, 1, 1);
    int diff = 0;
    for (int y = 0; y < 1080; ++y) {
        if (memcmp(&g0.dy[y], &g1.dy[y], sizeof g0.dy[y]) != 0) diff++;
    }
    CHECK(diff > 100);
    CHECK(cubic_out_rows_ready(&g0, 240) == 1080);

    free(src); free(dst_full); free(dst_strip);
}

/* Single-thread timing: scalar path on x86, NEON on aarch64. */
static void bench(void)
{
    static cubic_geometry g;
    static cubic_rows c;
    uint8_t *src = malloc((size_t)MAX_H * SRC_W), *dst = malloc(OUT_BYTES);
    CHECK(src && dst);
    for (int i = 0; i < MAX_H * SRC_W; ++i) src[i] = (uint8_t)rnd();
    const struct { int h, aspect, field, par, vlinear; const char *name; } cfg[] = {
        { 576, 1, 0, 0, 0, "PAL frame 16:9" }, { 480, 1, 0, 0, 0, "NTSC frame 16:9" },
        { 288, 1, 1, 1, 0, "PAL field 16:9" }, { 240, 0, 1, 0, 0, "NTSC field 4:3" },
        { 480, 1, 0, 0, 1, "NTSC rec 16:9" }, { 480, 0, 0, 0, 1, "NTSC rec 4:3" },
    };
    for (unsigned k = 0; k < sizeof cfg / sizeof cfg[0]; ++k) {
        g.height = 0;
        g.vlinear = cfg[k].vlinear;
        cubic_setup(&g, cfg[k].h, cfg[k].aspect, cfg[k].field, cfg[k].par);
        double best = 1e30;
        for (int rep = 0; rep < 15; ++rep) {
            cubic_cache_reset(&c);
            double t0 = now_us();
            cubic_render_rows(&g, &c, src, SRC_W, dst, 1920, 0, 1080, NULL, NULL);
            double dt = now_us() - t0;
            if (dt < best) best = dt;
        }
        #ifdef N3_SCALE_NEON
        const char *path = "NEON";
#else
        const char *path = "scalar";
#endif
        printf("bench %-16s %6.0f us/frame (%s, 1 thread, best of 15)\n", cfg[k].name, best, path);
    }
    free(src); free(dst);
}

int main(void)
{
    test_legacy();
    test_vertical_weights();
    test_flat_and_ramp();
    test_reference_parity();
    bench();
    printf("test_n3_scale_yuv: all checks passed\n");
    return 0;
}
