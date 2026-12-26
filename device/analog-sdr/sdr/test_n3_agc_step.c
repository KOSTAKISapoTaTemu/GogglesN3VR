/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host tests for n3_agc_step.h: acquisition speed while unlocked, and proof that the
 * locked behaviour is the one shipped before (compared against that code, epoch by epoch). */
#include <stdio.h>
#include <stdlib.h>
#include "n3_agc_step.h"

typedef unsigned long long u64;
#define PAL_US  81920ull
#define NTSC_US 66733ull

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

/* The loop as it was in s2_sdr_daemon_n3.c before this header, for comparison. */
struct old { u64 last; unsigned hi, lo; };
static int old_step(struct old *o, u64 now, unsigned pk, int idx)
{
    int cool = now >= o->last + 2500000ull;
    unsigned up_thr = (idx <= 6) ? 70u : ((idx == 12) ? 90u : 115u);
    unsigned up_cnt = (idx <= 6) ? 8u : 5u;
    unsigned dn_thr = (idx >= 13) ? 750u : 850u;
    if (pk >= 1200u && idx >= 7) {
        o->hi = o->lo = 0u; o->last = now; return idx - 2;
    } else if (cool && pk >= dn_thr && idx > 0) {
        o->lo = 0u;
        if (++o->hi >= 4u) { o->hi = 0u; o->last = now; return idx - 1; }
    } else if (cool && pk < up_thr && idx < 13) {
        o->hi = 0u;
        if (++o->lo >= up_cnt) { o->lo = 0u; o->last = now; return idx + 1; }
    } else {
        o->hi = o->lo = 0u;
    }
    return idx;
}

/* Relative gain per index, dB. Only needs to be monotonic: ~3.4 dB a notch, 44 dB in all. */
static double gain_db(int idx) { return 3.4 * idx; }
static double db2lin(double db)
{
    double r = 1.0, step = 1.0592537251772889; /* 10^(0.5/20) */
    int n = (int)(db * 2.0 + (db < 0 ? -0.5 : 0.5));
    while (n > 0) { r *= step; n--; }
    while (n < 0) { r /= step; n++; }
    return r;
}
/* Level the radio would report: signal at index 12, clipped at the ADC. */
static unsigned level(double pk12, int idx)
{
    double v = pk12 * db2lin(gain_db(idx) - gain_db(12));
    return v > 1800.0 ? 1800u : (unsigned)v;
}

struct run { int idx, steps, reversals; double t_first, t_settled; };

/* Feed n epochs. The header level is one epoch late, as on the radio. */
static struct run sim(double pk12, int idx0, int locked, u64 epoch, int n, u64 since_step)
{
    struct n3_agc a = {0};
    struct run r = { idx0, 0, 0, -1.0, 0.0 };
    u64 t = 100000000ull;
    unsigned prev = level(pk12, idx0);
    int dir = 0;
    a.last_step_us = t - since_step;
    for (int e = 0; e < n; e++) {
        t += epoch;
        int next = n3_agc_step(&a, t, prev, r.idx, locked);
        prev = level(pk12, r.idx); /* what this epoch measured, reported next time */
        if (next != r.idx) {
            int d = next > r.idx ? 1 : -1;
            if (dir && d != dir) r.reversals++;
            dir = d;
            r.steps++;
            r.t_settled = (double)((u64)(e + 1) * epoch) / 1e6;
            if (r.t_first < 0) r.t_first = r.t_settled;
            r.idx = next;
        }
        CHECK(r.idx >= 0 && r.idx <= 13);
    }
    return r;
}

static void test_strong_signal(void)
{
    /* Constant overload is the worst case for speed: every step has to be earned. */
    for (int pal = 0; pal < 2; pal++) {
        u64 ep = pal ? PAL_US : NTSC_US, t = 0;
        struct n3_agc a = {0};
        int idx = 12, epochs = 0;
        t = 100000000ull;
        a.last_step_us = t; /* just tuned: the old rule would sit out the cooldown here */
        while (idx > 3 && epochs < 1000) {
            t += ep; epochs++;
            idx = n3_agc_step(&a, t, 1500u, idx, 0);
        }
        printf("unlocked 12 -> 3 (%s): %d epochs, %.2f s\n", pal ? "PAL" : "NTSC", epochs, epochs * (double)ep / 1e6);
        CHECK(idx == 3 && epochs * ep <= 1000000ull);

        struct old o = { 100000000ull, 0, 0 };
        idx = 12; epochs = 0; t = 100000000ull;
        while (idx > 3 && epochs < 1000) { t += ep; epochs++; idx = old_step(&o, t, 1500u, idx); }
        printf("  before:             %d epochs, %.2f s\n", epochs, epochs * (double)ep / 1e6);
        CHECK(epochs * ep > 7000000ull);
    }
    /* With a level that falls as the gain falls it must stop in the usable range, not at 0. */
    struct run r = sim(6000.0, 12, 0, PAL_US, 200, 0);
    printf("near VTX: idx %d after %.2f s, %d steps, level %u\n", r.idx, r.t_settled, r.steps, level(6000.0, r.idx));
    CHECK(level(6000.0, r.idx) < 850u && level(6000.0, r.idx) > 115u);
    CHECK(r.t_settled <= 1.0 && r.reversals == 0);
}

static void test_mid_signal(void)
{
    /* 850..1199 at stock gain: one or two notches and stop. */
    struct run r = sim(1000.0, 12, 0, PAL_US, 200, 0);
    printf("mid VTX: idx %d after %.2f s\n", r.idx, r.t_settled);
    CHECK(r.idx == 11 && r.t_settled < 0.2 && r.reversals == 0);
    /* In the dead band between the thresholds nothing moves, locked or not. */
    for (int locked = 0; locked < 2; locked++) {
        r = sim(400.0, 12, locked, PAL_US, 400, 10000000ull);
        CHECK(r.steps == 0 && r.idx == 12);
    }
}

static void test_weak_signal(void)
{
    /* Noise or a far VTX: up one notch to 13 at the old pace, never down. */
    struct run u = sim(60.0, 12, 0, PAL_US, 400, 0);
    struct run l = sim(60.0, 12, 1, PAL_US, 400, 0);
    printf("weak: idx %d after %.2f s unlocked, idx %d after %.2f s locked\n", u.idx, u.t_settled, l.idx, l.t_settled);
    CHECK(u.idx == 13 && l.idx == 13 && u.reversals == 0);
    CHECK(u.t_settled == l.t_settled && u.t_settled > 2.5);

    /* The near VTX goes away after acquisition: climbing back is as slow as it was. */
    u = sim(60.0, 3, 0, PAL_US, 2000, 0);
    CHECK(u.idx == 13 && u.reversals == 0 && u.t_settled > 25.0);

    /* A single loud epoch (Wi-Fi burst) between quiet ones does not move an unlocked receiver. */
    struct n3_agc a = {0};
    int idx = 12;
    u64 t = 100000000ull;
    a.last_step_us = t;
    for (int e = 0; e < 25; e++) {
        t += PAL_US;
        idx = n3_agc_step(&a, t, (e % 3) == 0 ? 1000u : 200u, idx, 0);
    }
    CHECK(idx == 12);
}

static void test_stale_epoch(void)
{
    /* The epoch after an unlocked step still carries the old gain's level: not counted. */
    struct n3_agc a = {0};
    u64 t = 100000000ull;
    CHECK(n3_agc_step(&a, t += PAL_US, 1000u, 10, 0) == 10);
    CHECK(n3_agc_step(&a, t += PAL_US, 1000u, 10, 0) == 9);
    CHECK(n3_agc_step(&a, t += PAL_US, 1000u, 9, 0) == 9);  /* stale */
    CHECK(n3_agc_step(&a, t += PAL_US, 500u, 9, 0) == 9);   /* the new gain is fine */
    CHECK(n3_agc_step(&a, t += PAL_US, 500u, 9, 0) == 9);
    CHECK(a.hi == 0u && a.lo == 0u);
}

static void test_lock_transition(void)
{
    /* With a picture and one level in range, the next step needs the full 2.5 s and 4 epochs. */
    struct n3_agc a = {0};
    u64 t = 100000000ull, t_step;
    int idx = 5;
    a.last_step_us = 0;
    idx = n3_agc_step(&a, t += PAL_US, 900u, idx, 0);
    idx = n3_agc_step(&a, t += PAL_US, 900u, idx, 0);
    CHECK(idx == 4);
    t_step = t;
    idx = n3_agc_step(&a, t += PAL_US, 900u, idx, 1); /* stale */
    idx = n3_agc_step(&a, t += PAL_US, 500u, idx, 1); /* index 4 is in range */
    CHECK(idx == 4 && !a.fast);
    while (idx == 4) idx = n3_agc_step(&a, t += PAL_US, 900u, idx, 1);
    printf("after lock the next step down took %.2f s\n", (double)(t - t_step) / 1e6);
    CHECK(idx == 3 && t - t_step >= 2500000ull + 3ull * PAL_US);

    /* Locked means a good field in the last 0.5 s; a tune (0) and a lost VTX are not. */
    CHECK(!n3_agc_locked(0ull, 100000ull));
    CHECK(n3_agc_locked(1000000ull, 1000000ull) && n3_agc_locked(1000000ull, 1499999ull));
    CHECK(!n3_agc_locked(1000000ull, 1500000ull));
    /* The decoder stamps a field later than the AGC read its clock: still locked. */
    CHECK(n3_agc_locked(1000500ull, 1000000ull));
}

/* Tune to a near VTX whose picture locks at index lock_at while the input is still too hot.
 * It clips the ADC down to index 7, stays above the threshold down to ok_at + 1 and is fine
 * at ok_at, as in the live starts. Returns the time to get there. */
static double acquire(int lock_at, int ok_at, unsigned first_pk, int quiet_epochs, u64 ep)
{
    struct n3_agc a = {0};
    u64 t = 100000000ull, t_on = 0;
    unsigned prev = first_pk;
    int idx = 12;
    a.last_step_us = t;
    n3_agc_retune(&a);
    for (int e = 0; e < 400; e++) {
        t += ep;
        const int on = e >= quiet_epochs;
        if (on && !t_on) t_on = t - ep;
        const int used = idx;
        idx = n3_agc_step(&a, t, prev, idx, on && idx <= lock_at);
        prev = !on ? 200u : (used >= 7 ? 1500u : used > ok_at ? 1000u : 500u);
        if (on && idx <= ok_at) return (double)(t - t_on) / 1e6;
    }
    return 99.0;
}

static void test_lock_while_overloaded(void)
{
    /* Live 2026-12-15: the first picture came at index 4..6, the input was still overloaded and
     * the other notches took 2.7 s each. 12 of 17 starts needed more than 2 s because of it. */
    double worst = 0.0;
    for (int lock_at = 3; lock_at <= 12; lock_at++)
        for (int pal = 0; pal < 2; pal++) {
            double s = acquire(lock_at, 3, 1500u, 0, pal ? PAL_US : NTSC_US);
            if (s > worst) worst = s;
        }
    printf("lock while overloaded, 12 -> 3: worst %.2f s\n", worst);
    CHECK(worst < 2.0);
    /* The first level after a tune belongs to the old channel: a low one must not end it. */
    CHECK(acquire(12, 3, 0u, 0, PAL_US) < 2.0);
    /* VTX switched on 10 s after tuning: the quiet wait must not use up the quick rule. */
    CHECK(acquire(6, 3, 200u, 120, PAL_US) < 2.0);
}

static void test_single_notches_all_the_way(void)
{
    /* Live 2026-12-15 (n4, n9, n11): the level stayed under the two-notch limit, so nearly
     * every step was a single notch of 3 epochs and 4 of 10 starts took 2.0..2.4 s. Once one
     * step was earned, a single fresh high level is enough for the next. */
    struct n3_agc a = {0};
    u64 t = 100000000ull;
    int idx = 12, epochs = 0;
    n3_agc_retune(&a);
    while (idx > 1 && epochs < 1000) { idx = n3_agc_step(&a, t += PAL_US, 1000u, idx, epochs > 6); epochs++; }
    printf("single notches 12 -> 1: %d epochs, %.2f s\n", epochs, (double)epochs * PAL_US / 1e6);
    CHECK(epochs * PAL_US < 2000000ull);

    /* The level right after a step is the old gain's and never counts; a good one ends the run. */
    struct n3_agc b = {0};
    CHECK(n3_agc_step(&b, t += PAL_US, 1000u, 10, 0) == 10); /* the first step still needs two */
    CHECK(n3_agc_step(&b, t += PAL_US, 1000u, 10, 0) == 9);
    CHECK(n3_agc_step(&b, t += PAL_US, 1000u, 9, 0) == 9);
    CHECK(n3_agc_step(&b, t += PAL_US, 1000u, 9, 0) == 8);
    CHECK(n3_agc_step(&b, t += PAL_US, 1000u, 8, 0) == 8);
    CHECK(n3_agc_step(&b, t += PAL_US, 500u, 8, 0) == 8);
    CHECK(n3_agc_step(&b, t += PAL_US, 1000u, 8, 0) == 8);   /* starts over: two again */
    CHECK(n3_agc_step(&b, t += PAL_US, 1000u, 8, 0) == 7);
}

static void test_quick_rule_ends_once_clear(void)
{
    /* One level under the threshold ends it: from then on a locked picture gets the shipped rule. */
    struct n3_agc a = {0};
    struct old o = {0};
    u64 t = 100000000ull;
    int ia = 6, io = 6;
    n3_agc_retune(&a);
    CHECK(n3_agc_step(&a, t += PAL_US, 500u, 6, 1) == 6); /* stale: the old channel */
    CHECK(a.fast);
    CHECK(n3_agc_step(&a, t += PAL_US, 500u, 6, 1) == 6);
    CHECK(!a.fast);
    o.last = a.last_step_us = t;
    for (int e = 0; e < 200; e++) {
        t += PAL_US;
        ia = n3_agc_step(&a, t, 1000u, ia, 1);
        io = old_step(&o, t, 1000u, io);
        CHECK(ia == io);
    }
    /* It never speeds up the way back up. */
    struct n3_agc b = {0};
    t = 100000000ull;
    b.last_step_us = t;
    n3_agc_retune(&b);
    int idx = 6, e = 0;
    while (idx == 6 && e < 100) { idx = n3_agc_step(&b, t += PAL_US, 50u, idx, 1); e++; }
    CHECK(idx == 7 && (u64)e * PAL_US > 2500000ull);
}

static void test_locked_is_the_shipped_rule(void)
{
    /* Random walks over every index and level region, including large gaps. */
    srand(1);
    for (int run = 0; run < 400; run++) {
        struct n3_agc a = {0};
        struct old o = {0};
        u64 t = 100000000ull;
        int ia = rand() % 14, io = ia;
        unsigned pk = 500u;
        for (int e = 0; e < 600; e++) {
            t += (rand() % 50) ? (run & 1 ? PAL_US : NTSC_US) : 3000000ull;
            if (rand() % 12 == 0) pk = (unsigned)(rand() % 1600);
            unsigned p = pk + (unsigned)(rand() % 40);
            ia = n3_agc_step(&a, t, p, ia, 1);
            io = old_step(&o, t, p, io);
            if (ia != io || a.last_step_us != o.last) { CHECK(!"locked rule differs"); return; }
        }
    }
    /* No hunting around either threshold while locked. */
    struct run r = sim(1000.0, 12, 1, PAL_US, 4000, 0);
    CHECK(r.reversals == 0 && r.idx == 11);
    r = sim(1000.0, 12, 0, PAL_US, 4000, 0);
    CHECK(r.reversals == 0);
    /* Every level settles without a single reversal, from any start index, locked or not. */
    for (int locked = 0; locked < 2; locked++)
        for (double pk12 = 20.0; pk12 < 40000.0; pk12 *= 1.3)
            for (int i0 = 0; i0 <= 13; i0++) {
                r = sim(pk12, i0, locked, PAL_US, 1500, 0);
                if (r.reversals > 1) { printf("hunting: pk12=%.0f from %d locked=%d: %d reversals\n", pk12, i0, locked, r.reversals); fails++; }
            }
}

/* In-band gain: a step reaches the radio one epoch later, because a request is already queued. */
static void test_inband_step(void)
{
    /* An overload in the two levels of the old gain must not earn further steps. */
    struct n3_agc a = {0};
    u64 t = 100000000ull;
    CHECK(n3_agc_step(&a, t += PAL_US, 1500u, 12, 0) == 10);
    n3_agc_inband(&a);
    CHECK(n3_agc_step(&a, t += PAL_US, 1500u, 10, 0) == 10);  /* the queued epoch */
    CHECK(a.stale == 1u);

    /* From every index and level it settles in range without hunting, and never further down than by
     * command: there the first stale level can earn a second two-notch step. */
    for (int locked = 0; locked < 2; locked++)
        for (double pk12 = 20.0; pk12 < 40000.0; pk12 *= 1.3)
            for (int i0 = 0; i0 <= 13; i0++) {
                struct run cmd = sim(pk12, i0, locked, PAL_US, 1500, 0);
                struct n3_agc b = {0};
                int idx = i0, queued = i0, reversals = 0, dir = 0, steps = 0;
                unsigned prev = level(pk12, i0);
                t = 100000000ull;
                b.last_step_us = t;
                for (int e = 0; e < 1500; e++) {
                    const int next = n3_agc_step(&b, t += PAL_US, prev, idx, locked);
                    prev = level(pk12, queued);       /* this epoch ran at the gain of its request */
                    queued = next;
                    if (next == idx) continue;
                    n3_agc_inband(&b);
                    const int d = next > idx ? 1 : -1;
                    if (dir && d != dir) reversals++;
                    dir = d;
                    idx = next;
                    steps++;
                }
                if (reversals > 1 || idx < cmd.idx || (idx > cmd.idx && level(pk12, idx) >= 850u)) {
                    printf("in-band: pk12=%.0f from %d locked=%d: idx %d/%d, %d reversals, %d/%d steps\n",
                           pk12, i0, locked, idx, cmd.idx, reversals, steps, cmd.steps);
                    fails++;
                }
            }
}

int main(void)
{
    test_strong_signal();
    test_mid_signal();
    test_weak_signal();
    test_stale_epoch();
    test_lock_transition();
    test_lock_while_overloaded();
    test_single_notches_all_the_way();
    test_quick_rule_ends_once_clear();
    test_locked_is_the_shipped_rule();
    test_inband_step();
    printf(fails ? "%d FAILED\n" : "all AGC tests passed\n", fails);
    return fails != 0;
}
