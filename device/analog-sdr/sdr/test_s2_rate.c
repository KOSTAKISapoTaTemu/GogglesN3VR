/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test for s2_rate.h (ring rate meter) and the short-ring snap. */
#include <stdio.h>
#include <stdlib.h>
#include "s2_rate.h"
#include "../s2_ring_snap.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define RING_20M 0x0008a000u

/* Bytes a chain writes in cyc cycles at msps_x100 / 100 MSPS and 8 B per sample. */
static uint32_t flow(uint32_t cyc, uint32_t msps_x100)
{
    return (uint32_t)(((uint64_t)cyc * msps_x100 * 8u) / 62400u);
}

static void test_meter(void)
{
    /* Epoch lengths the hook sees, from the 8 ms minimum to 430 ms. */
    static const uint32_t cyc[] = { 5120000u, 10400000u, 12480000u, 20000000u, 51200000u, 268435455u };
    for (unsigned i = 0u; i < sizeof cyc / sizeof cyc[0]; i++) {
        for (uint32_t m = 1536u; m <= 3072u; m += 1536u) {
            const uint32_t b = flow(cyc[i], m), got = rate_meas_q20(b, cyc[i], 5120000u);
            const double want = (double)b * 1048576.0 / cyc[i];
            CHECK(got <= want + 1.0 && got >= want * 0.9999, "cyc=%u m=%u got=%u want=%.1f", cyc[i], m, got, want);
            CHECK(rate_class(got) == (m == 1536u ? 1u : 2u), "class cyc=%u m=%u got=%u", cyc[i], m, got);
        }
    }
    CHECK(rate_meas_q20(1000u, 5119999u, 5120000u) == 0u, "short flow must not be reported");
    CHECK(rate_meas_q20(1000u, 0u, 0u) == 0u, "no cycles");
    /* probe window: 3 ms */
    CHECK(rate_class(rate_meas_q20(flow(1870000u, 3072u), 1870000u, RATE_CYC_PER_MS)) == 2u, "3 ms probe");

    /* Regression: the old limit (meas < 2 x nominal) sat on the true 30.72 MSPS rate. */
    const uint32_t r30 = 412977u;
    CHECK(r30 >= (RATE_NOM_Q20 << 1), "premise: 30.72 MSPS is at or above the old limit");
    CHECK(r30 - 5u < (RATE_NOM_Q20 << 1), "premise: a 12 ppm lower reading passed the old limit");
    CHECK(rate_class(r30) == 2u && rate_class(r30 - 5u) == 2u, "both readings are the same class now");
    CHECK(rate_ema(206490u, r30 - 5u, RATE_NOM_Q20) == 206490u, "a 2x reading must not move the 1x average");
    CHECK(rate_ema(0u, r30, RATE_NOM_Q20 << 1) == r30, "first 2x reading seeds the 2x slot");
    CHECK(rate_ema(r30, 206490u, RATE_NOM_Q20) == 206490u, "a stored value of another class restarts");
    uint32_t e = 200000u;
    for (int k = 0; k < 100; k++) e = rate_ema(e, 206500u, RATE_NOM_Q20);
    CHECK(e > 206400u && e < 206600u, "average converges: %u", e);

    /* neither class */
    CHECK(rate_class(0u) == 0u && rate_class(RATE_NOM_Q20 >> 1) == 0u, "half rate");
    CHECK(rate_class(RATE_NOM_Q20 * 4u) == 0u, "two-chain 30.72");
    for (uint32_t m = 0u; m < 900000u; m += 7u)
        CHECK(!(rate_in_band(m, RATE_NOM_Q20) && rate_in_band(m, RATE_NOM_Q20 << 1)), "overlap at %u", m);
}

/* Reader/writer race on the 20 MHz ring with a worst-case poll gap: one full chunk
 * of work plus one 1 ms tick. The writer must never lap the reader unnoticed. */
static void test_short_ring(void)
{
    const uint32_t snap_at = ring_snap_short(RING_20M), keep = RING_SHORT_CHUNK << 4;
    CHECK(RING_20M % RING_SNAP_ALIGN == 0u && RING_20M % 4096u == 0u && RING_20M % 96u == 0u, "ring granule");
    CHECK(0x73280000u + RING_20M <= 0x7330c000u, "ring leaves the window proven clean at 10 MHz");
    CHECK(0x73280000u > 0x73277fffu, "ring overlaps the bw=5 stock buffers");
    CHECK(snap_at == 253952u, "snap_at=%u", snap_at);
    CHECK(snap_at + keep + 245760u <= RING_20M, "one chunk + 1 ms would lap");
    CHECK(ring_snap_threshold(RING_20M, 4u) < keep, "premise: the normal threshold is unusable here");
    for (uint32_t avail = snap_at + 1u; avail < RING_20M; avail += 32u) {
        const uint32_t skip = ring_snap_skip(avail, keep);
        CHECK(skip > 0u && skip % RING_SNAP_ALIGN == 0u && avail - skip >= keep, "avail=%u skip=%u", avail, skip);
        if (fails > 20) return;
    }
    /* 3 ms of 16 B samples = 46,080 outputs: the fill must match the skipped samples */
    for (uint32_t skip = 0u; skip < RING_20M; skip += RING_SNAP_ALIGN)
        CHECK(ring_snap_fill(skip, 92160u, 1u) == ((skip / 16u) & ~3u), "fill for %u", skip);

    /* warm resume: rate_bytes is exact enough, and 1 ms after a small backlog is not a lap */
    const uint32_t r = RATE_NOM_Q20 << 1;
    CHECK(rate_bytes(RATE_CYC_PER_MS, r) > 245700u && rate_bytes(RATE_CYC_PER_MS, r) < 245820u, "bytes per ms");
    CHECK(!rate_ring_lapped(8192u, rate_bytes(RATE_CYC_PER_MS, r), RING_20M), "1 ms gap resumes");
    CHECK(rate_ring_lapped(8192u, rate_bytes(2u * RATE_CYC_PER_MS + 62400u, r), RING_20M), "2.1 ms gap restarts at live");
    for (uint32_t c = 0u; c < 40u * RATE_CYC_PER_MS; c += 9973u) {
        const uint32_t since = rate_bytes(c, r);
        if (8192u + since >= RING_20M) CHECK(rate_ring_lapped(8192u, since, RING_20M), "missed lap at %u", c);
    }
    CHECK(rate_ring_lapped(0xffff0000u, 0x7fffffffu, RING_20M), "no wrap-around on huge gaps");
}

int main(void)
{
    test_meter();
    test_short_ring();
    if (fails) {
        printf("test_s2_rate: %d failure(s)\n", fails);
        return 1;
    }
    printf("test_s2_rate: OK\n");
    return 0;
}
