/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test for s2_bw5_v2.h: the opt-in 20 MHz read-loop rules of s2_ap_hook.c (FM flag 0x10000). */
#include <stdio.h>
#include <stdlib.h>
#include "s2_bw5_v2.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define RING 0x8a000u            /* IQ_BW5_MAX */
#define CHUNK_B (RING_SHORT_CHUNK << 4)
#define US_B(us) ((uint32_t)((us) * 245.76))   /* ring bytes in `us` microseconds at 30.72 MSPS x 8 B */

static void test_constants(void)
{
    const uint32_t v1 = ring_snap_short(RING), v2 = ring_snap_short_v2(RING), g = bw5v2_yield_guard(RING);
    CHECK(v1 == 253952u, "ring_snap_short %u", v1);
    CHECK(v2 == 311296u, "ring_snap_short_v2 %u", v2);
    CHECK(g == 188416u, "guard %u", g);
    CHECK(v2 > v1, "v2 must snap later");
    /* drain margin: while the reader drains from the threshold, the writer needs >= 1 tick to reach it */
    CHECK(RING - v2 >= BW5V2_TICK_B, "drain margin %u", RING - v2);
    /* a yield on a low backlog lands below the threshold with >= 150 us of wake latency to spare */
    CHECK(v2 > BW5V2_YIELD_LOW + BW5V2_TICK_B + US_B(150), "latency room %u", v2 - BW5V2_YIELD_LOW - BW5V2_TICK_B);
    /* the shipped threshold leaves < 40 us for the same yield, which is what loses blocks */
    CHECK(v1 < 24u * 246u + BW5V2_TICK_B + US_B(40), "v1 room");
    /* guard: a forced sleep from the guard still leaves two chunks before the writer laps */
    CHECK(g + BW5V2_TICK_B + 2u * CHUNK_B == RING, "guard arithmetic");
    CHECK(BW5V2_YIELD_EVERY - BW5V2_YIELD_EARLY >= 1u && BW5V2_YIELD_EVERY == 25u, "yield window");
    CHECK((BW5V2_FM_FLAG & 0xffffu) == 0u, "flag must not alias bits 0..15");
}

static void test_after_chunk(void)
{
    for (uint32_t since = 0u; since < 40u; since++) {
        for (uint32_t b = 0u; b < RING; b += 4096u) {
            for (uint32_t sw = 0u; sw <= 64u; sw += 64u) {
                const uint32_t a = bw5v2_after_chunk(since, b, sw);
                if (since >= 25u) CHECK(a == BW5V2_YIELD || a == BW5V2_YIELD_DUE, "late since=%u b=%u", since, b);
                if (a == BW5V2_YIELD) CHECK(b <= BW5V2_YIELD_LOW && since >= 20u, "unsafe yield since=%u b=%u", since, b);
                if (a == BW5V2_SWEEP) CHECK(b <= BW5V2_YIELD_LOW && sw, "sweep on backlog %u", b);
                if (since < 20u && sw == 0u) CHECK(a == BW5V2_RUN, "early action since=%u", since);
            }
        }
    }
}

/* Every yield the rules allow, with any wake latency up to 1 ms: the writer never passes the reader. A due
 * yield above the guard snaps to BW5V2_YIELD_LOW first, as the hook does. */
static void test_no_lap(void)
{
    for (uint32_t b = 0u; b < RING; b += 1024u) {
        uint32_t back = b;
        const uint32_t a = bw5v2_after_chunk(25u, back, 0u);
        if (a == BW5V2_YIELD_DUE && back > bw5v2_yield_guard(RING)) back -= ring_snap_skip(back, BW5V2_YIELD_LOW);
        for (uint32_t wake = 0u; wake <= 1000u; wake += 50u) {
            /* sleep from just after an edge: one tick + wake latency + one 4096-output chunk of CP time */
            const uint32_t after = back + BW5V2_TICK_B + US_B(wake) + US_B(146);
            if (a == BW5V2_YIELD || wake <= 250u) CHECK(after < RING, "lap b=%u back=%u wake=%u", b, back, wake);
        }
        if (fails > 20) return;
    }
}

static void test_backlog(void)
{
    CHECK(bw5v2_backlog(4096u, 0u, RING) == 4096u, "plain");
    CHECK(bw5v2_backlog(0u, RING - 4096u, RING) == 4096u, "wrap");
    CHECK(bw5v2_backlog(1024u, 1024u, RING) == 0u, "empty");
}

static void test_probe(void)
{
    CHECK(bw5v2_probe_again(0u, 1u) && bw5v2_probe_again(0u, 2u) && !bw5v2_probe_again(0u, 3u), "three probes");
    CHECK(!bw5v2_probe_again(1u, 1u) && !bw5v2_probe_again(2u, 1u), "a class ends the probes");
}

int main(void)
{
    test_constants();
    test_after_chunk();
    test_no_lap();
    test_backlog();
    test_probe();
    if (fails) { printf("%d failures\n", fails); return 1; }
    printf("bw5_v2: ok\n");
    return 0;
}
