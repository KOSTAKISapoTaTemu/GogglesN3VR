/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test for s2_ring_snap.h (s2_ap_hook.c RXDFE overrun snap, audit P0-6). */
#include <stdio.h>
#include <stdlib.h>
#include "s2_ring_snap.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* Replays the hook's snap step over every reachable lag and checks that the
 * reader never passes the writer and never underflows `avail`. */
static void check_ring(const char *name, uint32_t ring_len, uint32_t dup2)
{
    const uint32_t samp_shift = dup2 ? 4u : 3u;
    const uint32_t keep = 4096u << samp_shift;
    const uint32_t snap_at = ring_snap_threshold(ring_len, samp_shift);
    CHECK(snap_at < ring_len, "%s dup2=%u snap_at=%u ring=%u", name, dup2, snap_at, ring_len);
    CHECK(snap_at > keep, "%s dup2=%u snap_at=%u keep=%u", name, dup2, snap_at, keep);
    for (uint32_t avail = snap_at + 1u; avail < ring_len; avail += 64u) {
        for (uint32_t rd_off = 0u; rd_off < ring_len; rd_off += 0x11000u) {
            uint32_t prev_wr = rd_off + avail;
            if (prev_wr >= ring_len) prev_wr -= ring_len;
            const uint32_t skip = ring_snap_skip(avail, keep);
            CHECK(skip > 0u, "%s avail=%u: no progress", name, avail);
            CHECK(skip <= RING_SNAP_SEIZE_BYTES, "%s avail=%u skip=%u", name, avail, skip);
            CHECK(skip % RING_SNAP_ALIGN == 0u, "%s skip=%u not granule aligned", name, skip);
            CHECK(avail - skip >= keep, "%s avail=%u skip=%u leaves < keep", name, avail, skip);
            uint32_t rd = rd_off + skip;
            if (rd >= ring_len) rd -= ring_len;
            /* recompute avail from the moved reader exactly as the hook does next poll */
            const uint32_t again = (prev_wr >= rd) ? (prev_wr - rd) : (ring_len - rd + prev_wr);
            CHECK(again == avail - skip, "%s reader passed writer: avail=%u skip=%u again=%u",
                  name, avail, skip, again);
            if (fails > 20) return;
        }
    }
}

int main(void)
{
    /* N3 (0xcc000 < 737,280 + lap margin) and G3 (0x135000) rings, both strides. */
    check_ring("n3", 0x000cc000u, 0u);
    check_ring("n3", 0x000cc000u, 1u);
    check_ring("g3", 0x00135000u, 0u);
    check_ring("g3", 0x00135000u, 1u);

    /* G3 at 8 B/sample keeps the exact 6.000 ms snap it was measured with. */
    CHECK(ring_snap_threshold(0x00135000u, 3u) == 737280u + 32768u, "g3 threshold changed");
    CHECK(ring_snap_skip(ring_snap_threshold(0x00135000u, 3u) + 1u, 32768u) == 737280u, "g3 skip changed");

    /* The old fixed 737,280 B step was larger than any lag N3 can snap at. */
    const uint32_t n3_snap = ring_snap_threshold(0x000cc000u, 3u);
    CHECK(n3_snap == 0x000cc000u - 262144u, "n3 threshold %u", n3_snap);
    CHECK(n3_snap + 1u < 737280u, "n3 regression premise");

    /* Gap filler is pro rata: a full seize skip emits the nominal fill. */
    const uint32_t noms[3] = { 92160u, 61440u, 46080u };
    for (int k = 0; k < 3; k++) {
        for (uint32_t dup2 = 0u; dup2 <= 1u; dup2++) {
            const uint32_t full = noms[k] >> dup2;
            CHECK(ring_snap_fill(RING_SNAP_SEIZE_BYTES, noms[k], dup2) == full, "full fill %u", noms[k]);
            const uint32_t half = ring_snap_fill(RING_SNAP_SEIZE_BYTES / 2u, noms[k], dup2);
            CHECK(half <= full / 2u && half + 4u >= full / 2u, "half fill %u -> %u", full, half);
            CHECK(ring_snap_fill(0u, noms[k], dup2) == 0u, "zero fill");
        }
    }
    if (fails) {
        printf("test_ring_snap: %d failure(s)\n", fails);
        return 1;
    }
    printf("test_ring_snap: OK\n");
    return 0;
}
