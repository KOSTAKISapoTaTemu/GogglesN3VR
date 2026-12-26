/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n3_lat_stats.h - capture-to-push latency percentiles for the renderer's shm3: line.
 *
 * The receiver stamps each committed SHM3 slot (slot.ts_us) with the CLOCK_MONOTONIC time the field's
 * last samples arrived from Sparrow2. The renderer feeds push_us - ts_us for every pushed frame and
 * prints p50/p95 once per 2 s report. No malloc, no libc beyond <stdint.h>: one fixed array of
 * N3_LAT_CAP samples (2 s at 60 fps is 120), sorted in place at report time.
 *
 * Our own code (no receiver or radio sources): safe to include in n3_analog_disp.c. */
#ifndef N3_LAT_STATS_H
#define N3_LAT_STATS_H

#include <stdint.h>

#define N3_LAT_CAP 256u
/* A sample above this is not a latency (clock origin mismatch, stale slot): dropped, counted in bad. */
#define N3_LAT_MAX_US 1000000u
/* An arrival stamp older than this at commit time is not this field's (a reused table entry). */
#define N3_LAT_ARRIVAL_MAX_AGE_US 200000ull

typedef struct {
    uint32_t v[N3_LAT_CAP];
    uint32_t n;      /* valid samples in v (<= N3_LAT_CAP) */
    uint32_t total;  /* samples offered this window, valid ones; past N3_LAT_CAP the oldest are replaced */
    uint32_t bad;    /* samples rejected this window (no stamp, stamp in the future, > N3_LAT_MAX_US) */
} n3_lat_stats;

static inline void n3_lat_reset(n3_lat_stats *s)
{
    s->n = 0u;
    s->total = 0u;
    s->bad = 0u;
}

/* One frame: captured at cap_us (0: unknown), pushed at push_us. Returns 1 if the sample was kept. */
static inline int n3_lat_add(n3_lat_stats *s, uint64_t cap_us, uint64_t push_us)
{
    if (cap_us == 0u || push_us < cap_us || push_us - cap_us > (uint64_t)N3_LAT_MAX_US) {
        s->bad++;
        return 0;
    }
    const uint32_t d = (uint32_t)(push_us - cap_us);
    if (s->n < N3_LAT_CAP) s->v[s->n++] = d;
    else s->v[s->total % N3_LAT_CAP] = d;   /* ring past the cap: the window keeps its newest samples */
    s->total++;
    return 1;
}

/* Nearest-rank percentile (pct 0..100) of a sorted array of n > 0 values. */
static inline uint32_t n3_lat_rank(const uint32_t *sorted, uint32_t n, uint32_t pct)
{
    if (pct > 100u) pct = 100u;
    uint32_t r = (uint32_t)(((uint64_t)pct * n + 99u) / 100u);   /* ceil(pct/100 * n) */
    if (r == 0u) r = 1u;
    return sorted[r - 1u];
}

/* p50 and p95 of the window (0/0 if empty), then a fresh window. Returns the number of samples used.
 * Insertion sort: n <= 256, once per 2 s on the renderer's thread. */
static inline uint32_t n3_lat_report(n3_lat_stats *s, uint32_t *p50, uint32_t *p95)
{
    const uint32_t n = s->n;
    for (uint32_t i = 1u; i < n; i++) {
        const uint32_t x = s->v[i];
        uint32_t j = i;
        while (j > 0u && s->v[j - 1u] > x) { s->v[j] = s->v[j - 1u]; j--; }
        s->v[j] = x;
    }
    *p50 = n ? n3_lat_rank(s->v, n, 50u) : 0u;
    *p95 = n ? n3_lat_rank(s->v, n, 95u) : 0u;
    n3_lat_reset(s);
    return n;
}

/* Receiver side: the slot's capture stamp. arr_us is when the field's last samples arrived (0 if unknown,
 * e.g. a field closed late); falls back to now_us so the stamp is never 0 or in the future. */
static inline uint64_t n3_lat_capture_us(uint64_t arr_us, uint64_t now_us)
{
    if (arr_us == 0u || arr_us > now_us || now_us - arr_us >= N3_LAT_ARRIVAL_MAX_AGE_US) return now_us;
    return arr_us;
}

#endif /* N3_LAT_STATS_H */
