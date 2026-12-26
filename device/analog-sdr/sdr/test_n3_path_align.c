/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test for n3_path_align.h: the radio's calibration memory is an array here. */
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define MEM_BASE 0x73190000u
#define MEM_SIZE 0x00050000u
static uint32_t mem[MEM_SIZE / 4u];
static uint32_t writes, stuck_addr;
static uint32_t fake_rd(uint32_t a) { return mem[(a - MEM_BASE) / 4u]; }
static void fake_wr(uint32_t a, uint32_t v) { writes++; if (a != stuck_addr) mem[(a - MEM_BASE) / 4u] = v; }
#define PA_RD(a)    fake_rd(a)
#define PA_WR(a, v) fake_wr((a), (v))
#include "n3_path_align.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t before[MEM_SIZE / 4u];
static path_align_t pa;

static uint32_t tab(uint32_t ant)  { return 0x731d1b24u + 2u * 0x70u + ant * 0x1cu; }
static uint32_t copy(uint32_t ant) { return 0x73195a90u + 2u * 0x120u + ant * 0x24u + 0x90u; }

static void put(uint32_t ant, uint32_t mode, int f0, int f1, int f2, int f3)
{
    const int f[4] = { f0, f1, f2, f3 };
    mem[(tab(ant) - MEM_BASE) / 4u]       = 0x5a000000u | (mode << 16);
    mem[(tab(ant) + 4u - MEM_BASE) / 4u]  = ((uint32_t)f0 & 0xffffu) | ((uint32_t)f1 << 16);
    mem[(tab(ant) + 8u - MEM_BASE) / 4u]  = ((uint32_t)f2 & 0xffffu) | ((uint32_t)f3 << 16);
    mem[(tab(ant) + 20u - MEM_BASE) / 4u] = 0x01000100u;            /* DC control: not ours to change */
    mem[(copy(ant) - MEM_BASE) / 4u]      = 0xa5a50000u | mode;
    for (uint32_t i = 0u; i < 4u; i++) mem[(copy(ant) + 4u + 4u * i - MEM_BASE) / 4u] = (uint32_t)f[i];
    mem[(copy(ant) + 0x20u - MEM_BASE) / 4u] = 1u;                  /* valid */
}

static void fresh(uint32_t mode2, uint32_t mode3)
{
    for (uint32_t i = 0u; i < MEM_SIZE / 4u; i++) mem[i] = 0xdead0000u + i;
    put(2u, mode2, -3, 250, 10, -1);
    put(3u, mode3, 4, 246, 8, -2);
    memcpy(before, mem, sizeof mem);
    memset(&pa, 0, sizeof pa);
    writes = 0u; stuck_addr = 0u;
}

static uint32_t changed(void)
{
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < MEM_SIZE / 4u; i++) n += mem[i] != before[i];
    return n;
}

static int tap(uint32_t ant, uint32_t i)
{
    const uint32_t w = fake_rd(tab(ant) + 4u + 4u * (i >> 1));
    return (int16_t)(i & 1u ? w >> 16 : w & 0xffffu);
}

/* Response of "whole delay + 4 taps" at f cycles a sample. */
static void resp(uint32_t mode, const int *t, double f, double *re, double *im)
{
    *re = *im = 0.0;
    for (uint32_t i = 0u; i < 4u; i++) {
        *re += t[i] * cos(2.0 * M_PI * f * (mode + i));
        *im -= t[i] * sin(2.0 * M_PI * f * (mode + i));
    }
}

static void test_not_armed(void)
{
    fresh(2u, 3u);
    path_align_apply(&pa);
    CHECK(writes == 0u && changed() == 0u, "one-antenna sessions must not be touched (%u writes)", writes);
    path_align_restore(&pa);
    CHECK(writes == 0u, "nothing to put back");
}

static void test_same_mode(void)
{
    for (uint32_t m = 2u; m <= 3u; m++) {
        fresh(m, m);
        path_align_arm(&pa);
        path_align_apply(&pa);
        CHECK(writes == 0u && (pa.report & 0xffu) == PA_SAME, "mode %u: report %08x", m, pa.report);
    }
}

static void test_moves_only_the_odd_one(void)
{
    for (uint32_t odd = 2u; odd <= 3u; odd++) {
        fresh(odd == 2u ? 3u : 2u, odd == 3u ? 3u : 2u);
        int old[4], now[4];
        for (uint32_t i = 0u; i < 4u; i++) old[i] = tap(odd, i);
        path_align_arm(&pa);
        path_align_apply(&pa);
        CHECK((pa.report & 0xffu) == PA_MOVED, "report %08x", pa.report);
        for (uint32_t i = 0u; i < 4u; i++) now[i] = tap(odd, i);
        CHECK(((fake_rd(tab(odd)) >> 16) & 0xffu) == 2u && (fake_rd(tab(odd)) >> 24) == 0x5au, "head %08x", fake_rd(tab(odd)));
        CHECK(now[0] == 0 && now[1] == old[0] && now[2] == old[1] && now[3] == old[2] + old[3], "taps %d %d %d %d", now[0], now[1], now[2], now[3]);
        CHECK(fake_rd(copy(odd)) == 0xa5a50002u, "copy mode %08x", fake_rd(copy(odd)));
        for (uint32_t i = 0u; i < 4u; i++) CHECK((int)fake_rd(copy(odd) + 4u + 4u * i) == now[i], "copy tap %u", i);
        CHECK(changed() <= 8u, "%u words changed", changed());
        CHECK(fake_rd(tab(odd) + 20u) == 0x01000100u, "DC word changed");
        /* The same delay and level: under 0.1 dB and 1 degree over the 10 MHz channel. */
        for (double f = 0.0; f <= 5.0 / 15.36; f += 0.02) {
            double a, b, c, d;
            resp(3u, old, f, &a, &b);
            resp(2u, now, f, &c, &d);
            const double db = 10.0 * log10((c * c + d * d) / (a * a + b * b));
            const double deg = atan2(d * a - c * b, c * a + d * b) * 180.0 / M_PI;
            CHECK(fabs(db) < 0.1 && fabs(deg) < 1.0, "f=%.2f: %.3f dB %.2f deg", f, db, deg);
        }
        /* a second tune changes nothing more, and still reports the move */
        const uint32_t w = writes;
        path_align_apply(&pa);
        CHECK(writes == w && (pa.report & 0xffu) == PA_MOVED, "second tune: report %08x", pa.report);
        path_align_restore(&pa);
        CHECK(changed() == 0u, "%u words not put back", changed());
        path_align_apply(&pa);
        CHECK(changed() == 0u, "still armed after the return to DJI");
    }
}

static void test_refuses_what_it_does_not_know(void)
{
    struct { const char *what; uint32_t addr, value; uint32_t want; } bad[] = {
        { "busy or uncalibrated entry", tab(3u), 0x5a030001u, PA_BAD_ENTRY },
        { "unknown mode",               tab(3u), 0x5a040000u, PA_BAD_ENTRY },
        { "unknown mode on the other",  tab(2u), 0x5a010000u, PA_BAD_ENTRY },
        { "copy not valid",             copy(3u) + 0x20u, 0u, PA_BAD_COPY },
        { "copy of another mode",       copy(3u), 0xa5a50002u, PA_BAD_COPY },
        { "copy of other taps",         copy(3u) + 8u, 245u, PA_BAD_COPY },
    };
    for (uint32_t i = 0u; i < sizeof bad / sizeof bad[0]; i++) {
        fresh(2u, 3u);
        mem[(bad[i].addr - MEM_BASE) / 4u] = bad[i].value;
        path_align_arm(&pa);
        path_align_apply(&pa);
        CHECK(writes == 0u && (pa.report & 0xffu) == bad[i].want, "%s: %u writes, report %08x", bad[i].what, writes, pa.report);
    }
    static const int taps[][4] = { { 0, 0, 0, 0 }, { 0, 100, 100, 60 }, { 0, 250, 505, 20 } };
    for (uint32_t i = 0u; i < 3u; i++) {
        fresh(2u, 3u);
        put(3u, 3u, taps[i][0], taps[i][1], taps[i][2], taps[i][3]);
        path_align_arm(&pa);
        path_align_apply(&pa);
        CHECK(writes == 0u && (pa.report & 0xffu) == PA_BAD_TAPS, "taps %u: %u writes, report %08x", i, writes, pa.report);
    }
}

static void test_failed_write_is_undone(void)
{
    fresh(2u, 3u);
    stuck_addr = tab(3u) + 8u;
    path_align_arm(&pa);
    path_align_apply(&pa);
    CHECK(changed() == 0u && (pa.report & 0xffu) == PA_NO_WRITE, "%u words left changed, report %08x", changed(), pa.report);
}

static void test_restore_leaves_a_new_calibration(void)
{
    fresh(2u, 3u);
    path_align_arm(&pa);
    path_align_apply(&pa);
    put(3u, 3u, 1, 240, 14, 0);                 /* the radio measured again */
    memcpy(before, mem, sizeof mem);
    path_align_restore(&pa);
    CHECK(changed() == 0u, "overwrote %u words of a newer calibration", changed());
}

int main(void)
{
    test_not_armed();
    test_same_mode();
    test_moves_only_the_odd_one();
    test_refuses_what_it_does_not_know();
    test_failed_write_is_undone();
    test_restore_leaves_a_new_calibration();
    printf(fails ? "%d failed\n" : "path align: all tests passed\n", fails);
    return fails ? 1 : 0;
}
