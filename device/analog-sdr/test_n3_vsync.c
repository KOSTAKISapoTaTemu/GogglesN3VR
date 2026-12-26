/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n3_vsync.h: the vsync timeline estimate (exp_vsync), the exp_race flag file, and the beam-race rule, alone and
 * in a jittered NTSC simulation against an unlocked 60 Hz panel. Built and run by tests/test_analog_native.py
 * (suite vsync). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "n3_vsync.h"

/* Always evaluated (side effects inside), also under -DNDEBUG. */
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t g_rng = 0x9e3779b97f4a7c15ull;
static double urand(void)
{
    g_rng = g_rng * 6364136223846793005ull + 1442695040888963407ull;
    return (double)(g_rng >> 11) / 9007199254740992.0;
}

static void test_grid_locks(void)
{
    n3_vs v;
    n3_vs_init(&v);
    /* a 59.94 Hz panel, 120 us of wake jitter */
    const double p = 1e6 / 59.94;
    uint64_t now = 0;
    for (int i = 1; i <= 200; i++) {
        now = 5000000u + (uint64_t)(i * p) + (uint64_t)(urand() * 120.0);
        n3_vs_add(&v, now);
    }
    CHECK(v.n >= 190u);
    CHECK(n3_vs_period(&v) >= 16675u && n3_vs_period(&v) <= 16692u);
    CHECK(n3_vs_healthy(&v, now + 1000u));
    CHECK(v.jit_max_us <= 200u);
    /* stale: nothing for 5 refreshes */
    CHECK(!n3_vs_healthy(&v, now + 5u * 16683u));
    /* a missed wake (3 refreshes) still lands on the grid */
    const uint32_t n0 = v.n;
    CHECK(n3_vs_add(&v, v.last_us + 3u * n3_vs_period(&v) + 30u));
    CHECK(v.n == n0 + 1u);
}

static void test_short_returns_stop_the_probe(void)
{
    n3_vs v;
    n3_vs_init(&v);
    uint64_t t = 1000000u;
    for (int i = 0; i < 40; i++) {
        t += 16667u;
        n3_vs_add(&v, t);
    }
    CHECK(!n3_vs_dead(&v) && n3_vs_healthy(&v, t));
    for (unsigned i = 0; i < N3_VS_SHORT_MAX; i++) {
        t += 15u;   /* the wait returned at once */
        CHECK(!n3_vs_add(&v, t));
    }
    CHECK(n3_vs_dead(&v));
    CHECK(!n3_vs_healthy(&v, t));
}

static void test_off_grid_restarts(void)
{
    n3_vs v;
    n3_vs_init(&v);
    uint64_t t = 1000000u;
    for (int i = 0; i < 40; i++) { t += 16667u; n3_vs_add(&v, t); }
    CHECK(v.n == 39u);
    t += 16667u + 8000u;           /* half a refresh off: not this grid */
    CHECK(!n3_vs_add(&v, t));
    CHECK(v.n == 0u && v.last_us == t && !n3_vs_healthy(&v, t));
    t += 20u * 16667u;             /* longer than N3_VS_MAX_SKIP refreshes: new grid, no period update */
    CHECK(!n3_vs_add(&v, t));
    CHECK(n3_vs_period(&v) >= 16600u && n3_vs_period(&v) <= 16730u);
}

static void test_next_and_rows(void)
{
    CHECK(n3_vs_next_at(1000u, 16667u, 500u) == 1000u);
    CHECK(n3_vs_next_at(1000u, 16667u, 1000u) == 1000u);
    CHECK(n3_vs_next_at(1000u, 16667u, 1001u) == 17667u);
    CHECK(n3_vs_next_at(1000u, 16667u, 17667u) == 17667u);
    CHECK(n3_vs_next_at(1000u, 16667u, 17668u) == 34334u);
    /* 1080p60: row 0 starts 41 lines after the edge (607 us), the last row ends within the refresh */
    CHECK(n3_vs_row_us(16667u, 41u, 0u) == 607u);
    CHECK(n3_vs_row_us(16667u, 41u, 1079u) < 16667u);
    CHECK(n3_vs_row_us(16667u, 41u, 540u) == (uint32_t)((41ull + 540ull) * 16667ull / 1125ull));
}

static void test_parse(void)
{
    n3_race_cfg c = n3_race_parse(0, "500", 3);
    CHECK(c.on == 0u);
    c = n3_race_parse(1, NULL, 0);
    CHECK(c.on && c.margin_us == N3_RACE_MARGIN_DEFAULT_US && c.latch_us == N3_RACE_LATCH_DEFAULT_US &&
          c.scan_lines == N3_RACE_SCAN_DEFAULT);
    c = n3_race_parse(1, "\n", 1);
    CHECK(c.on && c.margin_us == N3_RACE_MARGIN_DEFAULT_US);
    const char *t1 = "1500 450 36\n";
    c = n3_race_parse(1, t1, strlen(t1));
    CHECK(c.margin_us == 1500u && c.latch_us == 450u && c.scan_lines == 36u);
    const char *t2 = "99999 99999 99999";
    c = n3_race_parse(1, t2, strlen(t2));
    CHECK(c.margin_us == N3_RACE_MARGIN_MAX_US && c.latch_us == N3_RACE_LATCH_MAX_US &&
          c.scan_lines == N3_RACE_SCAN_MAX);
    const char *t3 = "700 # latch and scan left at their defaults 900 12";
    c = n3_race_parse(1, t3, strlen(t3));
    CHECK(c.margin_us == 700u && c.latch_us == N3_RACE_LATCH_DEFAULT_US && c.scan_lines == N3_RACE_SCAN_DEFAULT);
}

static void test_field_record(void)
{
    n3_race_field f;
    n3_race_field_reset(&f);
    n3_race_note(&f, 100u, 270u);
    n3_race_note(&f, 90u, 200u);     /* no new rows: ignored */
    n3_race_note(&f, 200u, 540u);
    CHECK(f.n == 2u && !f.complete);
    n3_race_note(&f, 300u, 5000u);   /* clamped to the active lines */
    CHECK(f.n == 3u && f.complete && f.rows[2] == N3_VS_ACTIVE_LINES);
    n3_race_field_reset(&f);
    for (uint32_t i = 1; i <= 40u; i++) n3_race_note(&f, i, i * 20u);
    CHECK(f.n == N3_RACE_EV_MAX && f.t[N3_RACE_EV_MAX - 1u] == 40u && f.rows[N3_RACE_EV_MAX - 1u] == 800u);
    /* field period: out-of-range deltas are ignored */
    CHECK(n3_race_field_period(0u, 16683u) == 16683u);
    CHECK(n3_race_field_period(16683u, 33366u) == 16683u);
    CHECK(n3_race_field_period(16683u, 9000u) == 16683u);
    uint32_t e = 16683u;
    for (int i = 0; i < 100; i++) e = n3_race_field_period(e, 20000u);
    CHECK(e >= 19990u && e <= 20000u);
}

/* prev: bands at 270/540/810 rows 12.6/8.4/4.2 ms before the field's commit, the rest 1 ms after it. */
static void make_prev(n3_race_field *f, uint64_t commit)
{
    n3_race_field_reset(f);
    n3_race_note(f, commit - 12600u, 270u);
    n3_race_note(f, commit - 8400u, 540u);
    n3_race_note(f, commit - 4200u, 810u);
    n3_race_note(f, commit + 1000u, 1080u);
}

static void test_race_rule(void)
{
    const uint32_t F = 16683u, P = 16667u;
    n3_race_cfg c = n3_race_parse(1, NULL, 0);
    n3_race_field prev, cur;
    make_prev(&prev, 100000u);
    const uint64_t commit = 100000u + F;
    n3_race_field_reset(&cur);
    /* no band of this field yet: never */
    CHECK(!n3_race_ok(&prev, F, &cur, commit - 13000u, commit, P, &c));
    n3_race_note(&cur, commit - 12600u, 270u);
    /* the edge where the last band (rows 810.., commit + 1 ms + margin) is just ahead of the beam at row 810 */
    const uint64_t need = commit + 1000u + c.margin_us - n3_vs_row_us(P, c.scan_lines, 810u);
    const uint64_t now = need - c.latch_us - 100u;
    CHECK(now > commit - 12600u);
    CHECK(n3_race_ok(&prev, F, &cur, now, need, P, &c));
    CHECK(n3_race_ok(&prev, F, &cur, now, need + P, P, &c));
    CHECK(!n3_race_ok(&prev, F, &cur, now, need - 1u, P, &c));
    /* a push too close to the edge misses it */
    CHECK(!n3_race_ok(&prev, F, &cur, need - c.latch_us + 1u, need, P, &c));
    /* this field runs 2 ms late: the threshold moves 2 ms later */
    n3_race_field late;
    n3_race_field_reset(&late);
    n3_race_note(&late, commit - 12600u + 2000u, 270u);
    const uint64_t now_l = commit - 12600u + 2100u;
    CHECK(n3_race_lateness(&prev, F, &late, now_l) == 2000u);
    CHECK(!n3_race_ok(&prev, F, &late, now_l, need + 1999u, P, &c));
    CHECK(n3_race_ok(&prev, F, &late, now_l, need + 2000u, P, &c));
    /* the band at 540 not in 3 ms after it was due: the field is at least 3 ms late */
    CHECK(n3_race_lateness(&prev, F, &cur, commit - 8400u + 3000u) == 3000u);
    /* overdue by more than half a field: the record does not describe this field */
    CHECK(n3_race_lateness(&prev, F, &cur, commit - 8400u + 9000u) == UINT32_MAX);
    CHECK(!n3_race_ok(&prev, F, &cur, commit - 8400u + 9000u, need + 3u * P, P, &c));
    /* a stale record (one field dropped: this field is a whole field behind it) */
    n3_race_field_reset(&late);
    n3_race_note(&late, commit + F - 12600u, 270u);
    CHECK(!n3_race_ok(&prev, F, &late, commit + F - 12000u, need + F + 20000u, P, &c));
    /* an incomplete previous field */
    n3_race_field part;
    n3_race_field_reset(&part);
    n3_race_note(&part, 1000u, 270u);
    CHECK(!n3_race_ok(&part, F, &cur, now, need + P, P, &c));
    /* off */
    n3_race_cfg off = n3_race_parse(0, NULL, 0);
    CHECK(!n3_race_ok(&prev, F, &cur, now, need, P, &off));
    /* late check after the fact */
    n3_race_field done = cur;
    n3_race_note(&done, commit - 8400u, 540u);
    n3_race_note(&done, commit - 4200u, 810u);
    n3_race_note(&done, commit + 1000u, 1080u);
    const uint64_t v = need;
    CHECK(!n3_race_late(&done, 270u, v, P, c.scan_lines));
    n3_race_field bad = cur;
    n3_race_note(&bad, commit - 8400u, 540u);
    n3_race_note(&bad, commit - 4200u, 810u);
    n3_race_note(&bad, commit + 4000u + c.margin_us, 1080u);   /* a 3 ms spike past the margin */
    CHECK(n3_race_late(&bad, 270u, v, P, c.scan_lines));
}

/* Jittered NTSC fields against an unlocked 60 Hz panel: how often the rule races, how often a raced band lands
 * behind the beam, and how much earlier the last row is shown than with a push after the last band. */
static void test_simulation(void)
{
    const double F = 1e6 / 59.94, P = 1e6 / 60.0;
    const uint32_t Fu = 16683u, Pu = 16667u;
    n3_race_cfg c = n3_race_parse(1, NULL, 0);
    const double phase = 4321.0;
    n3_race_field prev, cur;
    n3_race_field_reset(&prev);
    const int N = 20000;
    int races = 0, lates = 0, fields = 0;
    double gain = 0.0, shown_norm = 0.0, shown_race = 0.0;
    for (int i = 0; i < N; i++) {
        const double commit = 1e6 + i * F;
        double t[4];
        t[0] = commit - 12600.0 + urand() * 400.0;
        t[1] = commit - 8400.0 + urand() * 400.0;
        t[2] = commit - 4200.0 + urand() * 400.0;
        t[3] = commit + 750.0 + urand() * 500.0 + (urand() < 0.02 ? 4000.0 : 0.0);
        const uint32_t rows[4] = { 270u, 540u, 810u, 1080u };
        n3_race_field_reset(&cur);
        /* decision points, in time order: each band's arrival and the decide point of every edge, until the
         * last band is in (then the field is pushed the normal way) */
        uint64_t raced_v = 0;
        uint32_t raced_rows = 0;
        int b = 0;
        const double lead = (double)c.latch_us + N3_RACE_DECIDE_US;
        double d = phase + P * (double)(int64_t)((t[0] + lead - phase) / P) - lead;
        if (d < t[0]) d += P;
        while (!raced_v) {
            const int band = b < 3 && t[b] <= d;
            const double when = band ? t[b] : d;
            if (when >= t[3]) break;
            if (band) {
                n3_race_note(&cur, (uint64_t)t[b], rows[b]);
                b++;
            } else {
                d += P;
            }
            if (cur.n == 0u) continue;
            const uint64_t v = n3_vs_next_at((uint64_t)phase, Pu, (uint64_t)when + c.latch_us);
            if (n3_race_ok(&prev, Fu, &cur, (uint64_t)when, v, Pu, &c)) {
                raced_v = v;
                raced_rows = cur.rows[cur.n - 1u];
            }
        }
        for (; b < 4; b++) n3_race_note(&cur, (uint64_t)t[b], rows[b]);
        /* normal path: pushed after the last band, shown from the next edge */
        const double v_norm = (double)n3_vs_next_at((uint64_t)phase, Pu, (uint64_t)t[3] + c.latch_us);
        const double last_row = n3_vs_row_us(Pu, c.scan_lines, 1079u);
        if (i >= 10) {
            fields++;
            shown_norm += v_norm + last_row - commit;
            if (raced_v) {
                races++;
                const int late = n3_race_late(&cur, raced_rows, raced_v, Pu, c.scan_lines);
                lates += late;
                /* a late race shows the field whole one edge after the race edge */
                const double v_show = late ? (double)raced_v + P : (double)raced_v;
                shown_race += v_show + last_row - commit;
                gain += v_norm - v_show;
            } else {
                shown_race += v_norm + last_row - commit;
            }
        }
        if (cur.complete) prev = cur;
    }
    const double race_pct = 100.0 * races / fields, late_pct = 100.0 * lates / fields;
    printf("vsync sim: fields=%d race=%.1f%% late=%.2f%% shown_norm=%.2f ms shown_race=%.2f ms gain/race=%.2f ms\n",
           fields, race_pct, late_pct, shown_norm / fields / 1000.0, shown_race / fields / 1000.0,
           races ? gain / races / 1000.0 : 0.0);
    CHECK(race_pct > 50.0);
    CHECK(late_pct < 2.5);                                  /* mostly the 2 % last-band spikes */
    CHECK(shown_race / fields < shown_norm / fields - 5000.0);
}

int main(void)
{
    test_grid_locks();
    test_short_returns_stop_the_probe();
    test_off_grid_restarts();
    test_next_and_rows();
    test_parse();
    test_field_record();
    test_race_rule();
    test_simulation();
    printf("test_n3_vsync: OK\n");
    return 0;
}
