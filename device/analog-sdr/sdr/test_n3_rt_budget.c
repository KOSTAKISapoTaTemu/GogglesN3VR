/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_n3_rt_budget.c - a decoder thread must not hold a core in the real-time class.
 *   cc -O2 test_n3_rt_budget.c -o t && ./t */
#include <stdio.h>
#include "n3_rt_budget.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("  FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

#define MS 1000ull
#define SLOT 2u                       /* ms simulated per step */
#define STEPS 30000u                  /* one minute */
static unsigned char rt_busy[STEPS];  /* ms of real-time CPU used in each step */
static int g_cap;                     /* 1 = the I/Q thread's budget */

/* load(ms) = CPU share wanted at that time, percent. Returns the most RT CPU seen in any 1 s, in ms. */
static unsigned simulate(unsigned (*load)(unsigned), n3_rt_budget *b)
{
    unsigned long long cpu = 0, wall = 5000 * MS;
    unsigned acc = 0, worst = 0, sum = 0;
    if (g_cap) n3_rt_budget_start_cap(b, wall, cpu, N3_RT_IQ_DRAIN_PCT, N3_RT_IQ_FULL_US);
    else       n3_rt_budget_start(b, wall, cpu);
    for (unsigned i = 0; i < STEPS; i++) {
        unsigned use = 0;
        acc += load(i * SLOT) * SLOT;
        if (acc >= 100u * SLOT) { use = SLOT; acc -= 100u * SLOT; }
        wall += SLOT * MS;
        cpu += use * MS;
        rt_busy[i] = (unsigned char)(b->rt ? use : 0u);
        if (n3_rt_budget_due(b, wall)) n3_rt_budget_tick(b, wall, cpu);
        sum += rt_busy[i];
        if (i >= 1000u / SLOT) sum -= rt_busy[i - 1000u / SLOT];
        if (sum > worst) worst = sum;
    }
    return worst;
}

static unsigned normal(unsigned t)  { (void)t; return 40; }
static unsigned heavy(unsigned t)   { return t % 5000 < 400 ? 100 : 45; }      /* a catch-up burst every 5 s */
static unsigned stuck(unsigned t)   { (void)t; return 100; }
static unsigned late_hog(unsigned t){ return t % 1700 < 300 ? 0 : 100; }       /* idle, then flat out across a 1 s edge */
static unsigned recover(unsigned t) { return t < 20000 ? 100 : 40; }
static unsigned startup72(unsigned t){ return t < 3000 ? 72 : 50; }            /* QUAD 10 MHz I/Q startup */

int main(void)
{
    n3_rt_budget b;
    unsigned w = simulate(normal, &b);
    CHECK(b.drops == 0 && b.rt, "a normal decode left the real-time class %u times (peak %u ms/s)", b.drops, w);
    w = simulate(heavy, &b);
    CHECK(b.drops == 0 && b.rt, "a short burst left the real-time class %u times (peak %u ms/s)", b.drops, w);
    w = simulate(stuck, &b);
    printf("stuck: peak %u ms/s in the real-time class, %u drops\n", w, b.drops);
    CHECK(w <= 900 && !b.rt, "a stuck thread used %u ms/s", w);
    CHECK(b.drops == 1, "a stuck thread went back to real time (%u drops)", b.drops);
    w = simulate(late_hog, &b);
    printf("idle, then flat out: peak %u ms/s, %u drops\n", w, b.drops);
    CHECK(w <= 900, "load across a window edge used %u ms/s", w);
    w = simulate(recover, &b);
    CHECK(b.rt && b.drops == 1, "no return to real time after the load went back to normal");

    /* The I/Q thread: 75 % drain, 120 ms bucket. A sustained 72 % startup load (over the 65 % default) stays
     * real-time; a stuck thread is still held under 900 ms/s and leaves the real-time class once. */
    g_cap = 1;
    w = simulate(startup72, &b);
    CHECK(b.drops == 0 && b.rt, "I/Q thread: a 72 %% load left the real-time class %u times (peak %u ms/s)", b.drops, w);
    w = simulate(stuck, &b);
    printf("I/Q thread stuck: peak %u ms/s in the real-time class, %u drops\n", w, b.drops);
    CHECK(w <= 900 && !b.rt && b.drops == 1, "I/Q thread: a stuck thread used %u ms/s (%u drops)", w, b.drops);
    w = simulate(late_hog, &b);
    CHECK(w <= 900, "I/Q thread: load across a window edge used %u ms/s", w);
    w = simulate(recover, &b);
    CHECK(b.rt && b.drops == 1, "I/Q thread: no return to real time after the load went back to normal");
    g_cap = 0;
    simulate(startup72, &b);
    CHECK(b.drops > 0, "the default budget should not hold a 72 %% load (drops %u)", b.drops);
    CHECK(N3_RT_IQ_DRAIN_PCT * 10 + N3_RT_IQ_FULL_US / 1000 + N3_RT_CHECK_US / 1000 < 900, "I/Q cap over 900 ms/s");

    /* asleep for a minute: the next check must not count it as use, and clocks that step back are ignored */
    n3_rt_budget_start(&b, 1000 * MS, 10 * MS);
    CHECK(n3_rt_budget_tick(&b, 61000 * MS, 11 * MS) == 0 && b.rt, "idle time counted");
    CHECK(n3_rt_budget_tick(&b, 60000 * MS, 5 * MS) == 0 && b.rt, "clock step");
    printf(fails ? "rt budget: %d FAILED\n" : "rt budget: ALL PASS\n", fails);
    return fails != 0;
}
