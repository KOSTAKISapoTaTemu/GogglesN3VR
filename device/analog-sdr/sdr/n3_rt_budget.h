/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n3_rt_budget.h - how much real-time CPU one decoder thread may use.
 *
 * The N3 kernel monitor kills a thread that uses about 950 ms of CPU per second in the real-time class, and a
 * thread that never sleeps there keeps DJI's services off its core. analog-n3 (d6a7d30) found this and limits
 * its threads per fixed 1 s window; this is a separate design without window edges: every microsecond of CPU
 * fills a bucket that drains at 65 % of real time. A full bucket means normal scheduling until it is empty.
 * Most real-time CPU in any one second: 650 + 200 + one check interval, under 900 ms. A normal decode uses
 * about 400 ms/s and never gets near it.
 *
 * The I/Q thread (FM_FLG_IQ_OUT) runs the IF filter and FM detector for QUAD 10 MHz at 30.72 MB/s; its startup
 * load can sit above 65 % for over a second, so it drains at 75 % with a smaller 120 ms bucket instead:
 * 750 + 120 + one check interval is still under 900 ms of real-time CPU in any one second. */
#ifndef N3_RT_BUDGET_H
#define N3_RT_BUDGET_H

#define N3_RT_DRAIN_PCT 65
#define N3_RT_FULL_US   200000
#define N3_RT_CHECK_US  20000ull
#define N3_RT_IQ_DRAIN_PCT 75
#define N3_RT_IQ_FULL_US   120000

typedef struct {
    unsigned long long wall, cpu;     /* at the last check, us */
    long long          fill;          /* us */
    long long          full;          /* bucket size, us */
    unsigned           drain_pct;     /* bucket drain, percent of real time */
    unsigned           drops;         /* times real time was given up */
    int                rt;            /* 1 = real-time class */
} n3_rt_budget;

/* drain_pct * 10 + full_us / 1000 + N3_RT_CHECK_US / 1000 must stay under 900 (ms of real-time CPU per second). */
static inline void n3_rt_budget_start_cap(n3_rt_budget *b, unsigned long long wall, unsigned long long cpu,
                                          unsigned drain_pct, long long full_us)
{
    b->wall = wall;
    b->cpu = cpu;
    b->fill = 0;
    b->full = full_us;
    b->drain_pct = drain_pct;
    b->drops = 0;
    b->rt = 1;
}

static inline void n3_rt_budget_start(n3_rt_budget *b, unsigned long long wall, unsigned long long cpu)
{
    n3_rt_budget_start_cap(b, wall, cpu, N3_RT_DRAIN_PCT, N3_RT_FULL_US);
}

static inline int n3_rt_budget_due(const n3_rt_budget *b, unsigned long long wall)
{
    return wall - b->wall >= N3_RT_CHECK_US;
}

/* wall / cpu: monotonic time and CPU time of the calling thread, us.
 * Returns -1: go to normal scheduling, 1: back to real time, 0: no change. */
static inline int n3_rt_budget_tick(n3_rt_budget *b, unsigned long long wall, unsigned long long cpu)
{
    const long long dt = (long long)(wall - b->wall), used = (long long)(cpu - b->cpu);
    b->wall = wall;
    b->cpu = cpu;
    if (dt < 0 || used < 0) return 0;
    b->fill += used - dt * (long long)b->drain_pct / 100;
    if (b->fill < 0) b->fill = 0;
    if (b->fill >= b->full) {
        b->fill = b->full;      /* no debt beyond a full bucket: back within ~1 s of a normal load */
        if (b->rt) {
            b->rt = 0;
            b->drops++;
            return -1;
        }
    } else if (!b->rt && b->fill == 0) {
        b->rt = 1;
        return 1;
    }
    return 0;
}
#endif
