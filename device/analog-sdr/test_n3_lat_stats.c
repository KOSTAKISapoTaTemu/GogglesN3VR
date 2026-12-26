/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n3_lat_stats.h: the capture-to-push percentiles on the renderer's shm3: line (lat_us=p50/p95) and the
 * receiver's slot stamp (n3_lat_capture_us). n3_disp_policy.h: the exp_disp_latest queue rule, alone and
 * against a FIFO VOP model. Built and run by tests/test_analog_native.py (suite lat_stats). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "n3_lat_stats.h"
#include "n3_disp_policy.h"

/* Always evaluated (side effects inside), also under -DNDEBUG. */
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static int cmp_u32(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* Reference nearest-rank percentile with qsort and floating point. */
static uint32_t ref_pct(const uint32_t *v, uint32_t n, double pct)
{
    uint32_t *t = malloc(n * sizeof *t);
    memcpy(t, v, n * sizeof *t);
    qsort(t, n, sizeof *t, cmp_u32);
    uint32_t r = 0;
    while ((double)r < pct / 100.0 * (double)n - 1e-9) r++;   /* ceil without libm */
    if (r == 0) r = 1;
    const uint32_t out = t[r - 1];
    free(t);
    return out;
}

static void test_empty_window(void)
{
    n3_lat_stats s;
    memset(&s, 0xa5, sizeof s);
    n3_lat_reset(&s);
    uint32_t p50 = 1, p95 = 1;
    CHECK(n3_lat_report(&s, &p50, &p95) == 0u);
    CHECK(p50 == 0u && p95 == 0u);
}

static void test_known_percentiles(void)
{
    n3_lat_stats s;
    n3_lat_reset(&s);
    /* 1..100 ms in reverse order: p50 = 50 ms, p95 = 95 ms (nearest rank) */
    for (uint32_t i = 100; i >= 1; i--) CHECK(n3_lat_add(&s, 1000000u, 1000000u + i * 1000u));
    uint32_t p50, p95;
    CHECK(n3_lat_report(&s, &p50, &p95) == 100u);
    CHECK(p50 == 50000u && p95 == 95000u);
    /* the report starts a fresh window */
    CHECK(s.n == 0u && s.total == 0u && s.bad == 0u);
    /* one sample: both percentiles are it */
    CHECK(n3_lat_add(&s, 5u, 12345u));
    CHECK(n3_lat_report(&s, &p50, &p95) == 1u && p50 == 12340u && p95 == 12340u);
}

static void test_rejects_bad_samples(void)
{
    n3_lat_stats s;
    n3_lat_reset(&s);
    CHECK(!n3_lat_add(&s, 0u, 100u));                          /* no stamp */
    CHECK(!n3_lat_add(&s, 200u, 100u));                        /* stamp after the push */
    CHECK(!n3_lat_add(&s, 1u, 2u + N3_LAT_MAX_US));            /* over a second: not a latency */
    CHECK(n3_lat_add(&s, 1u, 1u + N3_LAT_MAX_US));             /* exactly the limit is kept */
    CHECK(n3_lat_add(&s, 7u, 7u));                             /* zero latency is a sample */
    CHECK(s.bad == 3u && s.n == 2u && s.total == 2u);
    uint32_t p50, p95;
    CHECK(n3_lat_report(&s, &p50, &p95) == 2u);
    CHECK(p50 == 0u && p95 == N3_LAT_MAX_US);
}

static void test_ring_keeps_newest(void)
{
    n3_lat_stats s;
    n3_lat_reset(&s);
    /* 256 samples of 1 ms, then 256 of 30 ms: the window holds only the newest */
    for (uint32_t i = 0; i < N3_LAT_CAP; i++) n3_lat_add(&s, 10u, 10u + 1000u);
    for (uint32_t i = 0; i < N3_LAT_CAP; i++) n3_lat_add(&s, 10u, 10u + 30000u);
    CHECK(s.n == N3_LAT_CAP && s.total == 2u * N3_LAT_CAP);
    uint32_t p50, p95;
    CHECK(n3_lat_report(&s, &p50, &p95) == N3_LAT_CAP);
    CHECK(p50 == 30000u && p95 == 30000u);
}

static void test_random_against_reference(void)
{
    uint32_t seed = 12345u;
    for (int run = 0; run < 400; run++) {
        n3_lat_stats s;
        n3_lat_reset(&s);
        seed = seed * 1664525u + 1013904223u;
        const uint32_t n = 1u + (seed >> 8) % N3_LAT_CAP;
        uint32_t v[N3_LAT_CAP];
        for (uint32_t i = 0; i < n; i++) {
            seed = seed * 1664525u + 1013904223u;
            v[i] = (seed >> 4) % 60000u;   /* 0..60 ms, ties likely */
            CHECK(n3_lat_add(&s, 1000000u, 1000000u + v[i]));
        }
        uint32_t p50, p95;
        CHECK(n3_lat_report(&s, &p50, &p95) == n);
        CHECK(p50 == ref_pct(v, n, 50.0));
        CHECK(p95 == ref_pct(v, n, 95.0));
    }
}

/* A 2 s window at 59.94 fields/s, capture-to-push latency 18 ms +- 3 ms plus 38% of frames 16.7 ms later. */
static void test_typical_window(void)
{
    n3_lat_stats s;
    n3_lat_reset(&s);
    uint32_t seed = 7u;
    uint64_t cap = 5000000u;
    for (int i = 0; i < 120; i++) {
        seed = seed * 1664525u + 1013904223u;
        uint64_t d = 15000u + (seed >> 8) % 6000u + (((seed >> 20) % 100u) < 38u ? 16683u : 0u);
        CHECK(n3_lat_add(&s, cap, cap + d));
        cap += 16683u;
    }
    uint32_t p50, p95;
    CHECK(n3_lat_report(&s, &p50, &p95) == 120u);
    CHECK(p50 >= 15000u && p50 < 21000u + 16683u && p95 > 31683u && p95 < 21000u + 16683u + 1u);
    printf("typical window: lat_us=%u/%u\n", p50, p95);
}

static void test_capture_stamp(void)
{
    const uint64_t now = 10000000u;
    CHECK(n3_lat_capture_us(0u, now) == now);                                  /* unknown: commit time */
    CHECK(n3_lat_capture_us(now - 8000u, now) == now - 8000u);                 /* the arrival */
    CHECK(n3_lat_capture_us(now, now) == now);
    CHECK(n3_lat_capture_us(now + 1u, now) == now);                            /* never in the future */
    CHECK(n3_lat_capture_us(now - N3_LAT_ARRIVAL_MAX_AGE_US, now) == now);     /* too old: another field's */
    CHECK(n3_lat_capture_us(now - N3_LAT_ARRIVAL_MAX_AGE_US + 1u, now) == now - N3_LAT_ARRIVAL_MAX_AGE_US + 1u);
}

/* ---- n3_disp_policy.h ---- */

static n3_dp_cfg parse_str(int present, const char *t)
{
    return n3_dp_parse(present, t, t ? strlen(t) : 0u);
}

static void test_policy_parse(void)
{
    n3_dp_cfg c = parse_str(0, "2 2000");
    CHECK(c.cap == 0u && c.wait_us == 0u);                                   /* no file: off */
    c = parse_str(1, "");
    CHECK(c.cap == N3_DP_CAP_DEFAULT && c.wait_us == N3_DP_WAIT_DEFAULT_US);  /* touch: defaults */
    c = n3_dp_parse(1, NULL, 0u);
    CHECK(c.cap == 2u && c.wait_us == 2000u);
    c = parse_str(1, "3\n");
    CHECK(c.cap == 3u && c.wait_us == N3_DP_WAIT_DEFAULT_US);
    c = parse_str(1, "1 0");
    CHECK(c.cap == 2u && c.wait_us == 0u);                                   /* cap 1 cannot work: 2 */
    c = parse_str(1, "0");
    CHECK(c.cap == 2u);                                                      /* the file means on */
    c = parse_str(1, "9 99999999999");
    CHECK(c.cap == 3u && c.wait_us == N3_DP_WAIT_MAX_US);
    c = parse_str(1, "cap=2 wait_us=500\n");
    CHECK(c.cap == 2u && c.wait_us == 500u);
    c = parse_str(1, "# 3 100\n");
    CHECK(c.cap == 2u && c.wait_us == 2000u);                                /* comment only: defaults */
    c = n3_dp_parse(1, "3 750 junk", 4u);                                    /* length honoured */
    CHECK(c.cap == 3u && c.wait_us == 75u);
}

static void test_policy_decide(void)
{
    const n3_dp_cfg off = { 0u, 0u }, on = { 2u, 2000u }, three = { 3u, 2000u };
    /* off: always today's behaviour */
    for (int32_t d = -1; d <= 4; d++) CHECK(n3_dp_decide(off, d, 1, 99999u, 0u) == N3_DP_PUSH);
    /* room in VOP: push */
    CHECK(n3_dp_decide(on, -3, 0, 0u, 0u) == N3_DP_PUSH);
    CHECK(n3_dp_decide(on, 0, 0, 0u, 0u) == N3_DP_PUSH);
    CHECK(n3_dp_decide(on, 1, 1, 0u, 0u) == N3_DP_PUSH);
    CHECK(n3_dp_decide(three, 2, 0, 0u, 0u) == N3_DP_PUSH);
    /* one already queued behind the scan-out: a newer field replaces this one at once */
    CHECK(n3_dp_decide(on, 2, 1, 0u, 0u) == N3_DP_DROP);
    CHECK(n3_dp_decide(three, 3, 1, 0u, 0u) == N3_DP_DROP);
    /* no newer field: wait for a late recycle callback, then drop */
    CHECK(n3_dp_decide(on, 2, 0, 0u, 0u) == N3_DP_WAIT);
    CHECK(n3_dp_decide(on, 2, 0, 1999u, 0u) == N3_DP_WAIT);
    CHECK(n3_dp_decide(on, 2, 0, 2000u, 0u) == N3_DP_DROP);
    CHECK(n3_dp_decide((n3_dp_cfg){ 2u, 0u }, 2, 0, 0u, 0u) == N3_DP_DROP);
    /* never two drops in a row: worst case 30 fps */
    CHECK(n3_dp_decide(on, 2, 1, 0u, 1u) == N3_DP_PUSH);
    CHECK(n3_dp_decide(on, 3, 0, 5000u, 1u) == N3_DP_PUSH);
    CHECK(n3_dp_decide(on, 2, 0, 0u, 1u) == N3_DP_PUSH);
}

/* FIFO VOP model: one frame scans out per 60.00 Hz refresh, the next queued one replaces it at the refresh.
 * Fields commit at 59.94 Hz, pushed after a render time that jumps between 2 and 13 ms. Returns the mean
 * commit-to-scan-out start (us) and counts drops and frames shown. */
typedef struct { double mean_us; uint32_t shown, dropped, max_depth; } fifo_result;

static fifo_result fifo_run(n3_dp_cfg cfg, uint32_t seed)
{
    enum { NF = 3600 };
    const double field = 1e6 / 59.94, vsync = 1e6 / 60.0;
    double q_commit[8];       /* commit times of the frames queued in VOP (index 0 is scanning) */
    uint32_t nq = 0, consec = 0;
    fifo_result r = { 0.0, 0u, 0u, 0u };
    double sum = 0.0, next_v = 3000.0;
    for (int i = 0; i < NF; i++) {
        const double commit = 1000.0 + i * field;
        seed = seed * 1664525u + 1013904223u;
        const double render = ((seed >> 16) % 100u) < 30u ? 13000.0 : 2000.0 + (double)((seed >> 8) % 2000u);
        const double ready = commit + render;
        /* refreshes up to the push: the queue advances, the frame scanned out shows its latency */
        while (next_v <= ready) {
            if (nq > 1u) {
                for (uint32_t k = 1; k < nq; k++) q_commit[k - 1] = q_commit[k];
                nq--;
                sum += next_v - q_commit[0];
                r.shown++;
            }
            next_v += vsync;
        }
        /* the policy, as the renderer runs it: a WAIT ends at the next refresh or after wait_us */
        const double next_commit = commit + field;
        double t = ready;
        n3_dp_action act;
        for (;;) {
            const int newer = t >= next_commit;
            act = n3_dp_decide(cfg, (int32_t)nq, newer, (uint64_t)(t - ready), consec);
            if (act != N3_DP_WAIT) break;
            const double step = (next_v < ready + cfg.wait_us) ? next_v : ready + cfg.wait_us;
            if (step <= t) { t += 1.0; continue; }
            if (step == next_v) {   /* refresh during the wait: the queue advances */
                if (nq > 1u) {
                    for (uint32_t k = 1; k < nq; k++) q_commit[k - 1] = q_commit[k];
                    nq--;
                    sum += next_v - q_commit[0];
                    r.shown++;
                }
                next_v += vsync;
            }
            t = step;
        }
        if (act == N3_DP_DROP) { r.dropped++; consec++; continue; }
        consec = 0;
        CHECK(nq < 8u);
        q_commit[nq++] = commit;
        if (nq > r.max_depth) r.max_depth = nq;
    }
    r.mean_us = r.shown ? sum / r.shown : 0.0;
    return r;
}

static void test_policy_against_fifo_model(void)
{
    const fifo_result base = fifo_run((n3_dp_cfg){ 0u, 0u }, 99u);
    const fifo_result dl = fifo_run((n3_dp_cfg){ 2u, 2000u }, 99u);
    printf("fifo model: today mean=%.0f us max_depth=%u shown=%u | exp_disp_latest mean=%.0f us max_depth=%u "
           "shown=%u dropped=%u\n", base.mean_us, base.max_depth, base.shown, dl.mean_us, dl.max_depth, dl.shown,
           dl.dropped);
    CHECK(base.max_depth == 3u);                 /* today: render-time jumps stack a frame behind the queue */
    CHECK(dl.max_depth <= 3u);                   /* only a forced push after a drop may reach 3 */
    CHECK(dl.mean_us + 1000.0 < base.mean_us);   /* the bounded queue is faster on average */
    CHECK(dl.dropped > 0u && dl.dropped < 3600u / 6u);   /* this render profile is harsh: 30 % slow frames */
    CHECK(dl.shown + dl.dropped >= 3500u);
}

int main(void)
{
    test_empty_window();
    test_known_percentiles();
    test_rejects_bad_samples();
    test_ring_keeps_newest();
    test_random_against_reference();
    test_typical_window();
    test_capture_stamp();
    test_policy_parse();
    test_policy_decide();
    test_policy_against_fifo_model();
    printf("test_n3_lat_stats: all passed\n");
    return 0;
}
