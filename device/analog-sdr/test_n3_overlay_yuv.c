/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n3_overlay_yuv.h must compose byte-identically to the per-pixel ARGB->YUV
 * compose_yuv_row it replaced in n3_analog_disp.c, and convert only what changed. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "n3_overlay_yuv.h"

#define DISP_W 1920u
#define DISP_H 1080u

/* The pre-cache implementation, verbatim apart from its name. */
static void ref_compose_yuv_row(uint8_t *out, int y, int chroma, const void *context)
{
    const yuv_overlay *overlay = context;
    const unsigned r0 = (unsigned)y / 3, r1 = ((unsigned)y + (unsigned)chroma) / 3;
    for (unsigned ri = 0; ri < overlay->count; ++ri) {
        const overlay_rect *r = &overlay->rect[ri];
        if (r0 >= r->end || r1 < r->first) continue;
        if (!chroma) {
            const uint32_t *row = overlay->canvas + r0 * CANVAS_W;
            for (unsigned x = r->left; x < r->right; ++x) {
                uint32_t p = row[x];
                if (!(p >> 24)) continue;
                unsigned red = (p >> 16) & 255, green = (p >> 8) & 255, blue = p & 255;
                unsigned luma = 16 + ((47*red + 157*green + 16*blue + 128) >> 8);
                out[3*x] = out[3*x + 1] = out[3*x + 2] = (uint8_t)luma;
            }
            continue;
        }
        for (unsigned x = (3*r->left) & ~1u; x < 3*r->right; x += 2) {
            int cb = 0, cr = 0, count = 0;
            for (unsigned vy = 0; vy < 2; ++vy) {
                unsigned row = vy ? r1 : r0;
                if (row < r->first || row >= r->end) continue;
                for (unsigned vx = 0; vx < 2; ++vx) {
                    unsigned col = (x + vx)/3;
                    if (col < r->left || col >= r->right) continue;
                    uint32_t p = overlay->canvas[row * CANVAS_W + col];
                    if (!(p >> 24)) continue;
                    int red = (p >> 16) & 255, green = (p >> 8) & 255, blue = p & 255;
                    cb += 128 + ((112*blue - 26*red - 86*green + 128) >> 8);
                    cr += 128 + ((112*red - 102*green - 10*blue + 128) >> 8);
                    ++count;
                }
            }
            if (count) {
                out[x] = (uint8_t)((cb + (4-count)*out[x] + 2) / 4);
                out[x+1] = (uint8_t)((cr + (4-count)*out[x+1] + 2) / 4);
            }
        }
    }
}

static uint32_t rng = 0x2545f491u;
static uint32_t next(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

/* Menu-like canvas: opaque panel with transparent gaps, text speckle, edges
 * at odd columns so 3x chroma pairs straddle opaque/transparent pixels. */
static void draw(uint32_t *canvas, int variant)
{
    memset(canvas, 0, CANVAS_W * CANVAS_H * sizeof *canvas);
    for (unsigned y = 30; y < 330; ++y)
        for (unsigned x = 151 + (y & 3); x < 489 - (y % 5); ++x)
            if ((y / 20) % 4 != 3)
                canvas[y * CANVAS_W + x] = 0xff000000u | (next() & 0xffffffu);
    for (unsigned y = 30; y < 330; y += 7)
        for (unsigned x = 150; x < 490; x += 11) canvas[y * CANVAS_W + x] = 0;
    for (unsigned y = 337; y < 352; ++y)
        for (unsigned x = 13; x < 120 + 6u * (unsigned)variant; ++x)
            if ((x + y) % 9) canvas[y * CANVAS_W + x] = 0x80ffffffu - (x << 8);
    for (unsigned x = 0; x < CANVAS_W; x += 3)
        if (variant & 1) canvas[5 * CANVAS_W + x] = 0xffff4040u;
}

static void compare(const yuv_overlay *ov, const uint8_t *base)
{
    static uint8_t a[DISP_W], b[DISP_W];
    for (int chroma = 0; chroma < 2; ++chroma)
        for (unsigned y = 0; y < DISP_H; ++y) {
            if (chroma && (y & 1)) continue;
            memcpy(a, base + (size_t)y * DISP_W, DISP_W);
            memcpy(b, a, DISP_W);
            ref_compose_yuv_row(a, (int)y, chroma, ov);
            compose_yuv_row(b, (int)y, chroma, ov);
            if (memcmp(a, b, DISP_W)) {
                for (unsigned x = 0; x < DISP_W; ++x)
                    if (a[x] != b[x]) {
                        fprintf(stderr, "mismatch y=%u chroma=%d x=%u ref=%u new=%u\n",
                                y, chroma, x, a[x], b[x]);
                        break;
                    }
                abort();
            }
        }
}

static double frame_ms(void (*fn)(uint8_t *, int, int, const void *), const yuv_overlay *ov,
                       uint8_t *rows, int prepare)
{
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int rep = 0; rep < 20; ++rep) {
        if (prepare) overlay_yuv_prepare(ov);
        for (unsigned y = 0; y < DISP_H; ++y) {
            fn(rows + (size_t)y * DISP_W, (int)y, 0, ov);
            if (!(y & 1)) fn(rows + (size_t)(DISP_H + y / 2) * DISP_W, (int)y, 1, ov);
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return ((t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6) / 20.0;
}

int main(void)
{
    uint32_t *canvas = calloc(CANVAS_W * CANVAS_H, sizeof *canvas);
    uint8_t *base = malloc((size_t)DISP_H * DISP_W);
    uint8_t *rows = malloc((size_t)DISP_H * DISP_W * 3 / 2);
    assert(canvas && base && rows);
    for (size_t i = 0; i < (size_t)DISP_H * DISP_W; ++i) base[i] = (uint8_t)next();

    const overlay_rect menu = {30, 330, 150, 490}, osd = {337, 352, 10, 140}, bar = {0, 16, 0, 640};
    yuv_overlay ov = {.canvas = canvas};

    /* 1. Menu + OSD + overlapping top bar (rects 0 and 2 share no rows; 0 and 1 none). */
    draw(canvas, 1);
    ov.count = 0;
    ov.rect[ov.count++] = menu;
    ov.rect[ov.count++] = osd;
    ov.rect[ov.count++] = bar;
    overlay_yuv_prepare(&ov);
    assert(overlay_cache.converted > 0);
    compare(&ov, base);

    /* 2. Same canvas again: nothing to convert, same output. */
    overlay_yuv_prepare(&ov);
    assert(overlay_cache.converted == 0);
    compare(&ov, base);

    /* 3. Cursor-like change of a few rows: only those pixels are converted. */
    for (unsigned x = 160; x < 480; ++x) canvas[100 * CANVAS_W + x] ^= 0x00102030u;
    canvas[101 * CANVAS_W + 170] = 0;
    overlay_yuv_prepare(&ov);
    assert(overlay_cache.converted > 0 && overlay_cache.converted <= 321);
    compare(&ov, base);

    /* 4. Menu closed: rect order shifts (OSD becomes rect 0), wider OSD text. */
    draw(canvas, 2);
    ov.count = 0;
    ov.rect[ov.count++] = (overlay_rect){337, 352, 10, 152};
    overlay_yuv_prepare(&ov);
    compare(&ov, base);

    /* 5. Overlapping rects sharing rows blend in order, exactly as before. */
    draw(canvas, 3);
    ov.count = 0;
    ov.rect[ov.count++] = (overlay_rect){0, 40, 100, 300};
    ov.rect[ov.count++] = (overlay_rect){20, 60, 0, 640};
    ov.rect[ov.count++] = (overlay_rect){30, 330, 150, 490};
    overlay_yuv_prepare(&ov);
    compare(&ov, base);
    /* A pixel changed under one rect is seen by the other rect sharing its row. */
    canvas[35 * CANVAS_W + 50] = 0xff00ff00u;
    canvas[35 * CANVAS_W + 600] = 0xff0000ffu;
    overlay_yuv_prepare(&ov);
    compare(&ov, base);

    /* 5b. Panel, warning, bottom row and the receiver's strip: four areas. */
    draw(canvas, 1);
    ov.count = 0;
    ov.rect[ov.count++] = (overlay_rect){34, 300, 20, 292};
    ov.rect[ov.count++] = (overlay_rect){298, 320, 350, 561};
    ov.rect[ov.count++] = (overlay_rect){326, 350, 20, 620};
    ov.rect[ov.count++] = bar;
    assert(ov.count == OVERLAY_MAX_RECTS);
    overlay_yuv_prepare(&ov);
    compare(&ov, base);

    /* Display rows that may be prepared before the overlay is known. */
    assert(overlay_first_row(ov.rect, 3, 1010) == 102);
    assert(overlay_first_row(ov.rect + 2, 1, 1010) == 978);
    assert(overlay_first_row(&(overlay_rect){337, 352, 10, 140}, 1, 1080) == 1010); /* even */
    assert(overlay_first_row(ov.rect, 0, 1010) == 1010);
    assert(overlay_first_row(&(overlay_rect){350, 352, 10, 140}, 1, 1010) == 1010);

    /* 6. Fully transparent rect: no writes at all. */
    memset(canvas, 0, CANVAS_W * CANVAS_H * sizeof *canvas);
    ov.count = 0;
    ov.rect[ov.count++] = menu;
    overlay_yuv_prepare(&ov);
    compare(&ov, base);

    /* Timing, menu open (informational on the host; the target is ARM64). */
    draw(canvas, 1);
    ov.count = 0;
    ov.rect[ov.count++] = menu;
    ov.rect[ov.count++] = osd;
    overlay_yuv_prepare(&ov);
    memcpy(rows, base, (size_t)DISP_H * DISP_W);
    double ref = frame_ms(ref_compose_yuv_row, &ov, rows, 0);
    double now = frame_ms(compose_yuv_row, &ov, rows, 1);
    printf("overlay compose per frame (menu open): per-pixel %.3f ms, cached %.3f ms\n", ref, now);
    assert(now < ref);

    free(canvas);
    free(base);
    free(rows);
    puts("n3_overlay_yuv: OK");
    return 0;
}
