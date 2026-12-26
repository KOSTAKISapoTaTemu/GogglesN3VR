/* SPDX-License-Identifier: GPL-3.0-or-later */
/* path_prearm_check.c - Goal 2.2b design check, offline only: what n3_path_align.h does when it is armed at the
 * FIRST tune after a radio setup (a design that is NOT built into s2_ap_hook.c) instead of after a 16 B/sample
 * DUAL start (the shipped order: detect_dual_dup2 -> path_align_arm -> the daemon's dup=1 retune applies it).
 *
 * The radio's calibration memory is an array, as in device/analog-sdr/sdr/test_n3_path_align.c.
 *
 *   gcc -O2 -I device/analog-sdr/sdr tools/overnight/path_prearm_check.c -lm -o prearm && ./prearm
 *
 * Checks:
 *   1. Pre-armed, modes differ, calibration valid: the first apply writes exactly the words the shipped heal writes
 *      at its retune (same final memory), so the radio sees the table that the goggles ran 7 of 7 times (AR 28).
 *   2. Pre-armed, modes equal: nothing written. A later tune only writes if the modes then differ.
 *   3. Pre-armed before the radio's measured result is valid: refused with nothing written, still armed, and the
 *      shipped heal path (dup=1 -> arm -> retune) still moves the antenna afterwards.
 *   4. Not armed (a one-antenna session, or the daemon did not ask): no write at any tune.
 *   5. CMD_RESTORE_DIGITAL after a pre-armed move puts every word back.
 *   6. A failed write is undone and disarms, as in the shipped order.
 */
#include <stdint.h>
#include <stdio.h>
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

static void put(uint32_t ant, uint32_t mode, int f0, int f1, int f2, int f3, uint32_t valid)
{
    const int f[4] = { f0, f1, f2, f3 };
    mem[(PA_TABLE(ant) - MEM_BASE) / 4u]       = 0x5a000000u | (mode << 16);
    mem[(PA_TABLE(ant) + 4u - MEM_BASE) / 4u]  = ((uint32_t)f0 & 0xffffu) | ((uint32_t)f1 << 16);
    mem[(PA_TABLE(ant) + 8u - MEM_BASE) / 4u]  = ((uint32_t)f2 & 0xffffu) | ((uint32_t)f3 << 16);
    mem[(PA_TABLE(ant) + 20u - MEM_BASE) / 4u] = 0x01000100u;
    mem[(PA_RESULT(ant) - MEM_BASE) / 4u]      = 0xa5a50000u | mode;
    for (uint32_t i = 0u; i < 4u; i++) mem[(PA_RESULT(ant) + 4u + 4u * i - MEM_BASE) / 4u] = (uint32_t)f[i];
    mem[(PA_RESULT(ant) + 0x20u - MEM_BASE) / 4u] = valid;
}

/* Taps shaped like the goggles' (sum 512, AR 28: e.g. (-2 507 9 -2)). */
static void fresh(uint32_t mode2, uint32_t mode3, uint32_t valid)
{
    for (uint32_t i = 0u; i < MEM_SIZE / 4u; i++) mem[i] = 0xdead0000u + i;
    put(0u, 2u, -1, 505, 9, -1, 1u);   /* RX0/RX1 entries exist in the table; never touched */
    put(1u, 3u, -2, 506, 9, -1, 1u);
    put(2u, mode2, -2, 507, 9, -2, valid);
    put(3u, mode3, -1, 503, 12, -2, valid);
    memcpy(before, mem, sizeof mem);
    writes = 0u; stuck_addr = 0u;
}

static uint32_t changed(void)
{
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < MEM_SIZE / 4u; i++) n += mem[i] != before[i];
    return n;
}

static int entries_01_untouched(void)
{
    for (uint32_t ant = 0u; ant < 2u; ant++)
        for (uint32_t i = 0u; i < PA_WORDS; i++)
            if (fake_rd(pa_addr(ant, i)) != before[(pa_addr(ant, i) - MEM_BASE) / 4u]) return 0;
    return 1;
}

/* The shipped order: first tune (not armed), dup=1 seen at the stream start, arm, retune applies. */
static void shipped(uint32_t *out_mem, path_align_t *pa)
{
    memset(pa, 0, sizeof *pa);
    path_align_apply(pa);            /* first tune: not armed */
    path_align_arm(pa);              /* detect_dual_dup2 == 1 */
    path_align_apply(pa);            /* the daemon's dup=1 retune (tune_5g_sync) */
    memcpy(out_mem, mem, sizeof mem);
}

/* The design: armed before the first tune, applied by that tune. */
static void prearmed(uint32_t *out_mem, path_align_t *pa)
{
    memset(pa, 0, sizeof *pa);
    path_align_arm(pa);
    path_align_apply(pa);            /* first tune */
    memcpy(out_mem, mem, sizeof mem);
}

static uint32_t m_a[MEM_SIZE / 4u], m_b[MEM_SIZE / 4u];

static void check_same_writes(void)
{
    for (uint32_t odd = 2u; odd <= 3u; odd++) {
        path_align_t a, b;
        fresh(odd == 2u ? 3u : 2u, odd == 3u ? 3u : 2u, 1u);
        shipped(m_a, &a);
        const uint32_t w_shipped = writes;
        fresh(odd == 2u ? 3u : 2u, odd == 3u ? 3u : 2u, 1u);
        prearmed(m_b, &b);
        CHECK(memcmp(m_a, m_b, sizeof m_a) == 0, "odd antenna %u: pre-armed memory differs from the shipped heal", odd);
        CHECK(writes == w_shipped && writes == PA_WORDS, "odd %u: %u writes, shipped %u", odd, writes, w_shipped);
        CHECK((b.report & 0xffu) == PA_MOVED && b.ant == odd, "odd %u: report %08x ant %u", odd, b.report, b.ant);
        CHECK(entries_01_untouched(), "RX0/RX1 entries changed");
        /* later tunes in the same session: "still moved", no writes */
        const uint32_t w = writes;
        path_align_apply(&b);
        path_align_apply(&b);
        CHECK(writes == w, "odd %u: a later tune wrote again", odd);
    }
}

static void check_same_mode(void)
{
    for (uint32_t m = 2u; m <= 3u; m++) {
        path_align_t pa;
        fresh(m, m, 1u);
        prearmed(m_b, &pa);
        CHECK(writes == 0u && changed() == 0u && (pa.report & 0xffu) == PA_SAME, "mode %u: %u writes report %08x",
              m, writes, pa.report);
        /* the radio measures again (a new start-up) with different modes: the next tune moves, as a dup=1 heal would */
        put(3u, m == 2u ? 3u : 2u, -1, 503, 12, -2, 1u);
        memcpy(before, mem, sizeof mem);
        path_align_apply(&pa);
        CHECK((pa.report & 0xffu) == PA_MOVED, "mode %u then differ: report %08x", m, pa.report);
    }
}

static void check_not_yet_valid(void)
{
    path_align_t pa;
    fresh(3u, 2u, 0u);                          /* measured result not valid at the first tune */
    prearmed(m_b, &pa);
    CHECK(writes == 0u && changed() == 0u, "invalid result: %u writes", writes);
    CHECK((pa.report & 0xffu) == PA_BAD_COPY && pa.armed == 1u, "invalid result: report %08x armed %u", pa.report, pa.armed);
    /* the radio finishes its measurement; dup=1 is seen; the shipped heal retune moves the antenna */
    mem[(PA_RESULT(2u) + 0x20u - MEM_BASE) / 4u] = 1u;
    mem[(PA_RESULT(3u) + 0x20u - MEM_BASE) / 4u] = 1u;
    memcpy(before, mem, sizeof mem);
    path_align_arm(&pa);
    path_align_apply(&pa);
    CHECK((pa.report & 0xffu) == PA_MOVED && pa.ant == 2u && writes == PA_WORDS, "heal after refusal: report %08x",
          pa.report);
}

static void check_not_armed(void)
{
    path_align_t pa;
    memset(&pa, 0, sizeof pa);
    fresh(3u, 2u, 1u);
    for (int t = 0; t < 5; t++) path_align_apply(&pa);
    path_align_restore(&pa);
    CHECK(writes == 0u && changed() == 0u, "not armed: %u writes", writes);
}

static void check_restore(void)
{
    path_align_t pa;
    fresh(2u, 3u, 1u);
    prearmed(m_b, &pa);
    CHECK(changed() > 0u, "nothing moved");
    path_align_restore(&pa);
    CHECK(changed() == 0u && pa.armed == 0u && pa.ant == 0u, "restore left %u words", changed());
}

static void check_failed_write(void)
{
    path_align_t pa;
    fresh(3u, 2u, 1u);
    stuck_addr = PA_TABLE(2u);
    prearmed(m_b, &pa);
    CHECK(changed() == 0u && (pa.report & 0xffu) == PA_NO_WRITE && pa.armed == 0u, "stuck word: %u changed report %08x",
          changed(), pa.report);
}

int main(void)
{
    check_same_writes();
    check_same_mode();
    check_not_yet_valid();
    check_not_armed();
    check_restore();
    check_failed_write();
    printf(fails ? "path_prearm_check: %d FAIL\n" : "path_prearm_check: ALL PASS\n", fails);
    return fails != 0;
}
