/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n3_vsync.h - the panel's refresh timeline and the beam-race present rule, for two opt-in renderer
 * experiments (both off unless their flag file exists; default behaviour is unchanged).
 *
 * exp_vsync (N3_VS_FLAG_PATH): a probe thread blocks in the display HAL's vsync wait and feeds each return
 * time to n3_vs_add(). The renderer reads the estimate (newest edge, period) and reports it on the shm3: line,
 * with the push-to-next-vsync wait.
 *
 * exp_race (N3_RACE_FLAG_PATH, starts the probe too): the renderer may push a field's surface before the field
 * is complete, when every row still to come is predicted to be in the surface before the scan beam reaches it
 * (n3_race_ok). VIDEO0 scans the surface itself (uncached ION, no copy at push), so a row written ahead of the
 * beam is shown in this refresh, up to one whole refresh earlier than a push after the last row. A row the beam
 * passes before it is written shows the surface's older content for that one refresh (a tear), counted as late.
 *
 * Prediction: the previous field's record of when each band of display rows was in the surface, moved on by
 * one field period, plus how late this field is running so far, plus a safety margin.
 *
 * Pure logic, no libc beyond <stdint.h>: built into n3_analog_disp.c and host-tested by test_n3_vsync.c
 * (tests/test_analog_native.py, suite vsync). Our own code: no receiver or radio sources. */
#ifndef N3_VSYNC_H
#define N3_VSYNC_H

#include <stddef.h>
#include <stdint.h>

#define N3_VS_FLAG_PATH     "/data/local/tmp/odji/exp_vsync"
#define N3_RACE_FLAG_PATH   "/data/local/tmp/odji/exp_race"

#define N3_VS_NOMINAL_US    16667u   /* 1920x1080 at 60.00 Hz */
#define N3_VS_PERIOD_MIN_US 12500u   /* 80 Hz */
#define N3_VS_PERIOD_MAX_US 21000u   /* 47.6 Hz */
#define N3_VS_MIN_GAP_US    2000u    /* a wait that returns sooner than this did not wait for a vsync */
#define N3_VS_MAX_SKIP      8u       /* a gap of more refreshes than this: start the grid again */
#define N3_VS_HEALTHY_N     32u      /* edges on one grid before the estimate is used */
#define N3_VS_SHORT_MAX     16u      /* short returns in a row: the wait does not block, the probe stops */
#define N3_VS_TOTAL_LINES   1125u    /* 1080 active + 45 blanking lines a refresh */
#define N3_VS_ACTIVE_LINES  1080u

typedef struct {
    uint64_t last_us;     /* newest accepted edge (0: none yet) */
    uint32_t period_q8;   /* period estimate, 1/256 us */
    uint32_t n;           /* edges accepted on the current grid */
    uint32_t short_run;   /* returns closer than N3_VS_MIN_GAP_US in a row */
    uint32_t bad;         /* returns rejected (too close, off the grid), this window */
    uint32_t jit_max_us;  /* largest |gap - k * period| accepted, this window */
} n3_vs;

static inline void n3_vs_init(n3_vs *v)
{
    v->last_us = 0u;
    v->period_q8 = N3_VS_NOMINAL_US << 8;
    v->n = 0u;
    v->short_run = 0u;
    v->bad = 0u;
    v->jit_max_us = 0u;
}

static inline uint32_t n3_vs_period(const n3_vs *v)
{
    return (v->period_q8 + 128u) >> 8;
}

/* One vsync wait returned at t_us. Returns 1 if it was taken as an edge. */
static inline int n3_vs_add(n3_vs *v, uint64_t t_us)
{
    if (v->last_us == 0u || t_us <= v->last_us) {
        if (v->last_us == 0u) v->last_us = t_us;
        return 0;
    }
    const uint64_t dt = t_us - v->last_us;
    if (dt < N3_VS_MIN_GAP_US) {
        v->short_run++;
        v->bad++;
        return 0;
    }
    v->short_run = 0u;
    const uint32_t p = n3_vs_period(v);
    uint64_t k = (dt + p / 2u) / p;
    if (k == 0u) k = 1u;
    if (k > N3_VS_MAX_SKIP) {          /* the probe was not scheduled for a while: new grid, same period */
        v->last_us = t_us;
        v->n = 0u;
        return 0;
    }
    const uint64_t on_grid = k * p;
    const uint64_t off = dt > on_grid ? dt - on_grid : on_grid - dt;
    if (off > p / 4u) {                /* neither this edge nor the next: start the grid here */
        v->bad++;
        v->last_us = t_us;
        v->n = 0u;
        return 0;
    }
    const uint64_t per_q8 = (dt << 8) / k;
    if (per_q8 >= ((uint64_t)N3_VS_PERIOD_MIN_US << 8) && per_q8 <= ((uint64_t)N3_VS_PERIOD_MAX_US << 8)) {
        const int64_t d = (int64_t)per_q8 - (int64_t)v->period_q8;
        v->period_q8 = (uint32_t)((int64_t)v->period_q8 + d / 16);   /* EWMA, 1/16 */
    }
    if (off > v->jit_max_us) v->jit_max_us = (uint32_t)off;
    v->last_us = t_us;
    v->n++;
    return 1;
}

/* The estimate is good enough to time a push against at now_us. */
static inline int n3_vs_healthy(const n3_vs *v, uint64_t now_us)
{
    const uint32_t p = n3_vs_period(v);
    return v->n >= N3_VS_HEALTHY_N && v->short_run < N3_VS_SHORT_MAX && v->last_us != 0u &&
           now_us >= v->last_us && now_us - v->last_us < 4ull * p &&
           p >= N3_VS_PERIOD_MIN_US && p <= N3_VS_PERIOD_MAX_US;
}

/* The wait does not block: stop calling it. */
static inline int n3_vs_dead(const n3_vs *v)
{
    return v->short_run >= N3_VS_SHORT_MAX;
}

/* First edge at or after t_us on the grid (last_us, period_us). */
static inline uint64_t n3_vs_next_at(uint64_t last_us, uint32_t period_us, uint64_t t_us)
{
    if (period_us == 0u || t_us <= last_us) return last_us;
    const uint64_t k = (t_us - last_us + period_us - 1u) / period_us;
    return last_us + k * period_us;
}

/* When the beam starts display row `row`, counted from the vsync edge. */
static inline uint32_t n3_vs_row_us(uint32_t period_us, uint32_t scan_lines, uint32_t row)
{
    return (uint32_t)(((uint64_t)scan_lines + row) * period_us / N3_VS_TOTAL_LINES);
}

/* ---- exp_race ---- */

#define N3_RACE_MARGIN_DEFAULT_US 1000u
#define N3_RACE_MARGIN_MAX_US     8000u
#define N3_RACE_LATCH_DEFAULT_US  300u     /* a push this long before the edge is shown from that edge */
#define N3_RACE_LATCH_MAX_US      4000u
#define N3_RACE_SCAN_DEFAULT      41u      /* vsync to the first active line: sync 5 + back porch 36 */
#define N3_RACE_SCAN_MAX          200u
#define N3_RACE_DECIDE_US         300u     /* wake this long before the push deadline to decide */
#define N3_RACE_EV_MAX            16u
#define N3_RACE_FIELD_MIN_US      15000u   /* field period accepted for the estimate (60 and 50 Hz sources) */
#define N3_RACE_FIELD_MAX_US      21000u

typedef struct {
    uint32_t on;
    uint32_t margin_us;   /* added to every predicted time */
    uint32_t latch_us;    /* latest push before an edge that still shows from it */
    uint32_t scan_lines;  /* lines from the vsync edge to display row 0 */
} n3_race_cfg;

/* Next unsigned decimal in txt[*i..n); none: returns 0 and leaves *v. A '#' ends the file. */
static inline int n3_vs_next_uint(const char *txt, size_t n, size_t *i, uint32_t *v)
{
    while (*i < n && (txt[*i] < '0' || txt[*i] > '9')) {
        if (txt[*i] == '#') return 0;
        (*i)++;
    }
    if (*i >= n) return 0;
    uint64_t x = 0;
    while (*i < n && txt[*i] >= '0' && txt[*i] <= '9') {
        if (x < 100000000u) x = x * 10u + (uint64_t)(txt[*i] - '0');
        (*i)++;
    }
    *v = (uint32_t)x;
    return 1;
}

/* Flag file contents "[margin_us [latch_us [scan_lines]]]" (empty: defaults). present = 0: off. */
static inline n3_race_cfg n3_race_parse(int present, const char *txt, size_t n)
{
    n3_race_cfg c = { 0u, N3_RACE_MARGIN_DEFAULT_US, N3_RACE_LATCH_DEFAULT_US, N3_RACE_SCAN_DEFAULT };
    if (!present) return c;
    c.on = 1u;
    size_t i = 0;
    uint32_t v;
    if (!txt) return c;
    if (n3_vs_next_uint(txt, n, &i, &v)) c.margin_us = v > N3_RACE_MARGIN_MAX_US ? N3_RACE_MARGIN_MAX_US : v;
    else return c;
    if (n3_vs_next_uint(txt, n, &i, &v)) c.latch_us = v > N3_RACE_LATCH_MAX_US ? N3_RACE_LATCH_MAX_US : v;
    else return c;
    if (n3_vs_next_uint(txt, n, &i, &v)) c.scan_lines = v > N3_RACE_SCAN_MAX ? N3_RACE_SCAN_MAX : v;
    return c;
}

/* One field: when each band of display rows was in the surface. rows[] rises; the last band of a whole
 * field ends at N3_VS_ACTIVE_LINES. */
typedef struct {
    uint32_t n;
    uint32_t complete;
    uint64_t t[N3_RACE_EV_MAX];
    uint32_t rows[N3_RACE_EV_MAX];
} n3_race_field;

static inline void n3_race_field_reset(n3_race_field *f)
{
    f->n = 0u;
    f->complete = 0u;
}

/* Rows 0..rows were in the surface at t_us. More events than fit: the newest replaces the last (later, so
 * the predictions from it only err toward waiting). */
static inline void n3_race_note(n3_race_field *f, uint64_t t_us, uint32_t rows)
{
    if (rows > N3_VS_ACTIVE_LINES) rows = N3_VS_ACTIVE_LINES;
    if (f->n && rows <= f->rows[f->n - 1u]) return;
    const uint32_t k = f->n < N3_RACE_EV_MAX ? f->n++ : N3_RACE_EV_MAX - 1u;
    f->t[k] = t_us;
    f->rows[k] = rows;
    if (rows >= N3_VS_ACTIVE_LINES) f->complete = 1u;
}

/* Field period from the receiver's field stamps: deltas outside the accepted range (a dropped or doubled
 * field) leave it alone. */
static inline uint32_t n3_race_field_period(uint32_t est_us, uint64_t dt_us)
{
    if (dt_us < N3_RACE_FIELD_MIN_US || dt_us > N3_RACE_FIELD_MAX_US) return est_us;
    if (est_us == 0u) return (uint32_t)dt_us;
    const int64_t d = (int64_t)dt_us - (int64_t)est_us;
    return (uint32_t)((int64_t)est_us + d / 8);
}

/* Predicted time this field's band k is in the surface: last field's, one field later. */
static inline uint64_t n3_race_pred(const n3_race_field *prev, uint32_t k, uint32_t field_us)
{
    return prev->t[k] + field_us;
}

/* The first band of prev that reaches `rows` (prev->n if none). */
static inline uint32_t n3_race_band(const n3_race_field *prev, uint32_t rows)
{
    uint32_t k = 0;
    while (k < prev->n && prev->rows[k] < rows) k++;
    return k;
}

/* How much later than predicted this field is running at now_us (0 if on time or early); UINT32_MAX when
 * the record does not describe this field (more than half a field off). */
static inline uint32_t n3_race_lateness(const n3_race_field *prev, uint32_t field_us, const n3_race_field *cur,
                                        uint64_t now_us)
{
    int64_t late = 0;
    for (uint32_t j = 0; j < cur->n; j++) {
        const uint32_t k = n3_race_band(prev, cur->rows[j]);
        if (k >= prev->n) return UINT32_MAX;
        const int64_t d = (int64_t)cur->t[j] - (int64_t)n3_race_pred(prev, k, field_us);
        if (d > late) late = d;
        if (d < -(int64_t)(field_us / 2u)) return UINT32_MAX;
    }
    const uint32_t have = cur->n ? cur->rows[cur->n - 1u] : 0u;
    const uint32_t next = n3_race_band(prev, have + 1u);
    if (next < prev->n) {                       /* the next band is overdue: it is at least this late */
        const int64_t d = (int64_t)now_us - (int64_t)n3_race_pred(prev, next, field_us);
        if (d > late) late = d;
    }
    if (late > (int64_t)(field_us / 2u)) return UINT32_MAX;
    return (uint32_t)late;
}

/* 1: a push now is shown from edge v_us, and every band still to come is predicted in the surface before the
 * beam reaches its first row. prev: the last whole field; cur: this field so far (at least one band in). */
static inline int n3_race_ok(const n3_race_field *prev, uint32_t field_us, const n3_race_field *cur,
                             uint64_t now_us, uint64_t v_us, uint32_t vs_period_us, const n3_race_cfg *c)
{
    if (!c->on || !prev->complete || prev->n == 0u || cur->n == 0u || field_us == 0u) return 0;
    if (v_us < now_us + c->latch_us) return 0;
    const uint32_t have = cur->rows[cur->n - 1u];
    if (have >= N3_VS_ACTIVE_LINES) return 1;
    const uint32_t late = n3_race_lateness(prev, field_us, cur, now_us);
    if (late == UINT32_MAX) return 0;
    for (uint32_t k = n3_race_band(prev, have + 1u); k < prev->n; k++) {
        uint32_t first = k ? prev->rows[k - 1u] : 0u;
        if (first < have) first = have;
        const uint64_t ready = n3_race_pred(prev, k, field_us) + late + c->margin_us;
        const uint64_t beam = v_us + n3_vs_row_us(vs_period_us, c->scan_lines, first);
        if (ready > beam) return 0;
    }
    return 1;
}

/* After a raced field is whole: 1 if a band written after the push (from push_rows on) ended after the beam
 * reached its first row, i.e. some rows of it may have shown the older content for one refresh. */
static inline int n3_race_late(const n3_race_field *cur, uint32_t push_rows, uint64_t v_us, uint32_t vs_period_us,
                               uint32_t scan_lines)
{
    uint32_t below = 0;
    for (uint32_t j = 0; j < cur->n; j++) {
        if (cur->rows[j] > push_rows) {
            const uint32_t first = below > push_rows ? below : push_rows;
            if (cur->t[j] > v_us + n3_vs_row_us(vs_period_us, scan_lines, first)) return 1;
        }
        below = cur->rows[j];
    }
    return 0;
}

#endif /* N3_VSYNC_H */
