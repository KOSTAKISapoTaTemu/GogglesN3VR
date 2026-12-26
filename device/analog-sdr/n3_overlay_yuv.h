/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARGB canvas overlay (quick menu, OSD pill, top info bar) composed onto
 * the scaled NV12 output rows of the HYBRID / YUV path.
 *
 * The canvas is 640x360 and each canvas pixel covers 3x3 display pixels.
 * Converting ARGB to Y/Cb/Cr inside the per-row callback cost up to four
 * conversions per UV pair per frame across the 340x300 menu box: with the
 * quick menu open scale_us went from 2.5 ms to 19-23 ms (34-45 FPS, flight
 * logs 2026-12-14). overlay_yuv_prepare() now converts each canvas pixel once,
 * when it changes, into a cached {Y, Cb, Cr, opaque} table, sums each canvas
 * row's two samples under every UV pair, and records each rect row's opaque
 * span. compose_yuv_row() is then lookups over that span: two row sums and one
 * branch-free blend per UV pair. Its output is byte-identical to the per-pixel
 * conversion it replaces (test_n3_overlay_yuv.c).
 *
 * Call overlay_yuv_prepare() on the thread that owns the canvas, after the
 * canvas is drawn and before any compose_yuv_row() for that frame; the render
 * helpers only read the cache. */
#ifndef N3_OVERLAY_YUV_H
#define N3_OVERLAY_YUV_H

#include <stdint.h>
#include <string.h>

#ifndef CANVAS_W
#define CANVAS_W 640u
#endif
#ifndef CANVAS_H
#define CANVAS_H 360u
#endif
#define OVERLAY_MAX_RECTS 4u /* the live view has one, the receiver's strip; its menu and HUD are in n3_ui_draw.h */
#define OVERLAY_PAIRS (3u * CANVAS_W / 2u) /* UV pairs per display row */

typedef struct {
    unsigned first, end, left, right; /* canvas rows [first,end), columns [left,right) */
} overlay_rect;
typedef struct {
    const uint32_t *canvas;
    overlay_rect rect[OVERLAY_MAX_RECTS];
    unsigned count;
} yuv_overlay;

typedef struct {
    uint8_t y, cb, cr, a; /* a: alpha != 0; y/cb/cr are only read when a is set */
} overlay_px;

/* Invariant: px[i] == overlay_px_of(argb[i]) for every canvas pixel. Both
 * start zeroed, and a zero ARGB pixel is transparent, so it holds from start. */
static struct {
    uint32_t argb[CANVAS_H * CANVAS_W];
    overlay_px px[CANVAS_H * CANVAS_W];
    uint32_t row_gen[CANVAS_H];
    /* Per canvas row and UV pair p (display columns 2p, 2p+1 -> canvas columns
     * 2p/3, (2p+1)/3): sum of the opaque samples' Cb and Cr, and their count. */
    uint32_t pair_gen[CANVAS_H];
    uint16_t pcb[CANVAS_H][OVERLAY_PAIRS], pcr[CANVAS_H][OVERLAY_PAIRS];
    uint8_t pn[CANVAS_H][OVERLAY_PAIRS];
    overlay_rect geom[OVERLAY_MAX_RECTS];
    uint32_t span_gen[OVERLAY_MAX_RECTS][CANVAS_H];
    uint16_t lo[OVERLAY_MAX_RECTS][CANVAS_H], hi[OVERLAY_MAX_RECTS][CANVAS_H];
    unsigned converted; /* pixels converted by the last prepare */
} overlay_cache;

static inline overlay_px overlay_px_of(uint32_t p)
{
    int red = (int)((p >> 16) & 255), green = (int)((p >> 8) & 255), blue = (int)(p & 255);
    overlay_px o;
    o.a = (uint8_t)((p >> 24) != 0);
    o.y = (uint8_t)(16 + ((47 * red + 157 * green + 16 * blue + 128) >> 8));
    o.cb = (uint8_t)(128 + ((112 * blue - 26 * red - 86 * green + 128) >> 8));
    o.cr = (uint8_t)(128 + ((112 * red - 102 * green - 10 * blue + 128) >> 8));
    return o;
}

static inline overlay_rect overlay_clamp(overlay_rect r)
{
    if (r.end > CANVAS_H) r.end = CANVAS_H;
    if (r.right > CANVAS_W) r.right = CANVAS_W;
    if (r.first > r.end) r.first = r.end;
    if (r.left > r.right) r.left = r.right;
    return r;
}

/* Display rows above the topmost area, at most max: what may be scaled before the
 * overlay of a frame is known. Even, as the scaler works in row pairs. */
static int overlay_first_row(const overlay_rect *r, unsigned n, int max)
{
    for (unsigned i = 0; i < n; i++) {
        int y = (int)(r[i].first * 3) & ~1;
        if (y < max) max = y;
    }
    return max;
}

static void overlay_yuv_prepare(const yuv_overlay *ov)
{
    unsigned count = ov->count < OVERLAY_MAX_RECTS ? ov->count : OVERLAY_MAX_RECTS;
    overlay_cache.converted = 0;
    /* Convert what changed. Rects can share rows, so this pass runs over all of
     * them before any span is computed. */
    for (unsigned ri = 0; ri < count; ++ri) {
        overlay_rect r = overlay_clamp(ov->rect[ri]);
        size_t n = r.right - r.left;
        for (unsigned row = r.first; row < r.end && n; ++row) {
            const uint32_t *src = ov->canvas + (size_t)row * CANVAS_W + r.left;
            uint32_t *seen = overlay_cache.argb + (size_t)row * CANVAS_W + r.left;
            if (!memcmp(src, seen, n * sizeof *src)) continue;
            overlay_px *px = overlay_cache.px + (size_t)row * CANVAS_W + r.left;
            for (size_t x = 0; x < n; ++x) {
                if (src[x] == seen[x]) continue;
                seen[x] = src[x];
                px[x] = overlay_px_of(src[x]);
                overlay_cache.converted++;
            }
            overlay_cache.row_gen[row]++;
        }
    }
    /* Pair sums of every row that changed. */
    for (unsigned ri = 0; ri < count; ++ri) {
        overlay_rect r = overlay_clamp(ov->rect[ri]);
        for (unsigned row = r.first; row < r.end; ++row) {
            if (overlay_cache.pair_gen[row] == overlay_cache.row_gen[row]) continue;
            const overlay_px *px = overlay_cache.px + (size_t)row * CANVAS_W;
            for (unsigned p = 0; p < OVERLAY_PAIRS; ++p) {
                const overlay_px *a = &px[2 * p / 3], *b = &px[(2 * p + 1) / 3];
                overlay_cache.pcb[row][p] = (uint16_t)((a->a ? a->cb : 0) + (b->a ? b->cb : 0));
                overlay_cache.pcr[row][p] = (uint16_t)((a->a ? a->cr : 0) + (b->a ? b->cr : 0));
                overlay_cache.pn[row][p] = (uint8_t)(a->a + b->a);
            }
            overlay_cache.pair_gen[row] = overlay_cache.row_gen[row];
        }
    }
    /* Opaque span of every rect row, redone when its row or the rect changed. */
    for (unsigned ri = 0; ri < OVERLAY_MAX_RECTS; ++ri) {
        overlay_rect r = ri < count ? overlay_clamp(ov->rect[ri]) : (overlay_rect){0, 0, 0, 0};
        overlay_rect *g = &overlay_cache.geom[ri];
        int moved = g->first != r.first || g->end != r.end || g->left != r.left || g->right != r.right;
        *g = r;
        for (unsigned row = r.first; row < r.end; ++row) {
            if (!moved && overlay_cache.span_gen[ri][row] == overlay_cache.row_gen[row]) continue;
            const overlay_px *px = overlay_cache.px + (size_t)row * CANVAS_W;
            unsigned lo = r.left, hi = r.left;
            for (unsigned x = r.left; x < r.right; ++x)
                if (px[x].a) { lo = x; break; }
            for (unsigned x = r.right; x > lo; --x)
                if (px[x - 1].a) { hi = x; break; }
            overlay_cache.lo[ri][row] = (uint16_t)lo;
            overlay_cache.hi[ri][row] = (uint16_t)hi;
            overlay_cache.span_gen[ri][row] = overlay_cache.row_gen[row];
        }
    }
}

/* cubic_overlay callback: compose onto a cached output row (luma when chroma
 * is 0, the interleaved UV row of luma rows y and y+1 when it is 1). Rects are
 * applied in order, as before, so overlapping rects blend the same way. */
static void compose_yuv_row(uint8_t *out, int y, int chroma, const void *context)
{
    const yuv_overlay *overlay = context;
    const unsigned r0 = (unsigned)y / 3, r1 = ((unsigned)y + (unsigned)chroma) / 3;
    unsigned count = overlay->count < OVERLAY_MAX_RECTS ? overlay->count : OVERLAY_MAX_RECTS;
    for (unsigned ri = 0; ri < count; ++ri) {
        const overlay_rect *r = &overlay_cache.geom[ri];
        if (r0 >= r->end || r1 < r->first) continue;
        if (!chroma) {
            const overlay_px *px = overlay_cache.px + (size_t)r0 * CANVAS_W;
            for (unsigned x = overlay_cache.lo[ri][r0], hi = overlay_cache.hi[ri][r0]; x < hi; ++x) {
                if (!px[x].a) continue;
                out[3 * x] = out[3 * x + 1] = out[3 * x + 2] = px[x].y;
            }
            continue;
        }
        const int in0 = r0 >= r->first && r0 < r->end, in1 = r1 >= r->first && r1 < r->end;
        /* Union of the two rows' opaque spans: every pair outside it has no
         * opaque sample, which the per-pixel loop would leave untouched too. */
        unsigned lo = CANVAS_W, hi = 0;
        for (unsigned vy = 0; vy < 2; ++vy) {
            unsigned row = vy ? r1 : r0;
            if (!(vy ? in1 : in0) || overlay_cache.lo[ri][row] >= overlay_cache.hi[ri][row]) continue;
            if (overlay_cache.lo[ri][row] < lo) lo = overlay_cache.lo[ri][row];
            if (overlay_cache.hi[ri][row] > hi) hi = overlay_cache.hi[ri][row];
        }
        if (lo >= hi) continue;
        const overlay_px *row0 = overlay_cache.px + (size_t)r0 * CANVAS_W;
        const overlay_px *row1 = overlay_cache.px + (size_t)r1 * CANVAS_W;
        /* Pairs whose two columns are both inside the rect use the row sums;
         * the at most two straddling its left or right edge are done per sample. */
        unsigned x = (3 * lo) & ~1u, end = 3 * hi;
        unsigned inner0 = 3 * r->left, inner1 = 3 * r->right - 1; /* x in [inner0, inner1) */
        if (inner0 & 1u) inner0++;
        for (; x < end; x += 2) {
            if (x >= inner0 && x < inner1) {
                unsigned p = x / 2, stop = end < inner1 ? end : inner1;
                const uint16_t *cb0 = overlay_cache.pcb[r0], *cr0 = overlay_cache.pcr[r0];
                const uint16_t *cb1 = overlay_cache.pcb[r1], *cr1 = overlay_cache.pcr[r1];
                const uint8_t *n0 = overlay_cache.pn[r0], *n1 = overlay_cache.pn[r1];
                const unsigned w0 = (unsigned)in0, w1 = (unsigned)in1;
                for (; x < stop; x += 2, ++p) {
                    /* n == 0 gives (4 * out + 2) / 4 == out: untouched, as before. */
                    unsigned n = w0 * n0[p] + w1 * n1[p];
                    unsigned cb = w0 * cb0[p] + w1 * cb1[p], cr = w0 * cr0[p] + w1 * cr1[p];
                    out[x] = (uint8_t)((cb + (4 - n) * out[x] + 2) >> 2);
                    out[x + 1] = (uint8_t)((cr + (4 - n) * out[x + 1] + 2) >> 2);
                }
                if (x >= end) break;
            }
            int cb = 0, cr = 0, n = 0;
            for (unsigned vy = 0; vy < 2; ++vy) {
                if (!(vy ? in1 : in0)) continue;
                const overlay_px *px = vy ? row1 : row0;
                for (unsigned vx = 0; vx < 2; ++vx) {
                    unsigned col = (x + vx) / 3;
                    if (col < r->left || col >= r->right || !px[col].a) continue;
                    cb += px[col].cb;
                    cr += px[col].cr;
                    ++n;
                }
            }
            if (n) {
                out[x] = (uint8_t)((cb + (4 - n) * out[x] + 2) / 4);
                out[x + 1] = (uint8_t)((cr + (4 - n) * out[x + 1] + 2) / 4);
            }
        }
    }
}

#endif /* N3_OVERLAY_YUV_H */
