/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 nitinbngowda. See sdr/LICENSE. */
/* Host test of n3_mem_guard.h: the L1C ITCM range the daemon's readmem and w32 debug commands refuse. */
#include <stdio.h>
#include <stdlib.h>

#include "n3_mem_guard.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void)
{
    /* w32 is one 4-byte word */
    CHECK(n3_l1c_itcm_overlaps(0x71000000u, 4u));
    CHECK(n3_l1c_itcm_overlaps(0x710f0000u, 4u));
    CHECK(n3_l1c_itcm_overlaps(0x711ffffcu, 4u));
    CHECK(!n3_l1c_itcm_overlaps(0x70fffffcu, 4u));
    CHECK(!n3_l1c_itcm_overlaps(0x71200000u, 4u));
    /* addresses the daemon and the bench notes do write or read */
    CHECK(!n3_l1c_itcm_overlaps(0x73029db0u, 4u)); /* slot hold */
    CHECK(!n3_l1c_itcm_overlaps(0x7124fff4u, 4u)); /* 4R request word */
    CHECK(!n3_l1c_itcm_overlaps(0x52080000u, 4u)); /* TX range: the hook's own filter */
    /* readmem ranges that start below and run into ITCM, or start inside and run past it */
    CHECK(n3_l1c_itcm_overlaps(0x70fff000u, 0x2000u));
    CHECK(!n3_l1c_itcm_overlaps(0x70fff000u, 0x1000u));
    CHECK(n3_l1c_itcm_overlaps(0x711ff000u, 0x2000u));
    CHECK(n3_l1c_itcm_overlaps(0x70000000u, 0x01000000u + 0x00200000u));
    /* zero length touches nothing */
    CHECK(!n3_l1c_itcm_overlaps(0x71000000u, 0u));
    /* a 32-bit sum would wrap here; the 64-bit sum must still see the overlap */
    CHECK(n3_l1c_itcm_overlaps(0x70000000u, 0x90000004u));
    CHECK(!n3_l1c_itcm_overlaps(0xfffffffcu, 8u));
    /* brute force against a byte-wise reference on a coarse grid */
    for (uint64_t a = 0x70f00000u; a < 0x71300000u; a += 0x10000u)
        for (uint32_t len = 0u; len <= 0x40000u; len += 0x8000u) {
            int ref = 0;
            for (uint64_t b = a; b < a + len && !ref; b += 0x1000u)
                ref = b >= N3_L1C_ITCM_BASE && b < N3_L1C_ITCM_END;
            CHECK(n3_l1c_itcm_overlaps((uint32_t)a, len) == ref);
        }
    /* w32: ITCM, the hook's TX ranges and the dump-base pointer are refused; the words the bench uses are not */
    CHECK(n3_w32_forbidden(0x71000000u) && n3_w32_forbidden(0x711ffffcu));
    CHECK(n3_w32_forbidden(0x52080000u) && n3_w32_forbidden(0x5209fffcu) && !n3_w32_forbidden(0x520a0000u));
    CHECK(n3_w32_forbidden(0x50013150u) && n3_w32_forbidden(0x5001315cu) && !n3_w32_forbidden(0x50013160u));
    CHECK(n3_w32_forbidden(0x71201ddcu) && n3_w32_forbidden(0x71201ddeu) && n3_w32_forbidden(0x71201dd9u));
    CHECK(!n3_w32_forbidden(0x71201dd8u) && !n3_w32_forbidden(0x71201de0u));
    CHECK(!n3_w32_forbidden(0x73029db0u) && !n3_w32_forbidden(0x7124fff4u) && !n3_w32_forbidden(0x50020000u));
    /* the CP control page: the CP hook stores at a job's dst unchecked, so no word of the page may be written,
     * including a word that only overlaps its first or last byte; its neighbours stay writable */
    CHECK(n3_w32_forbidden(0x611ff000u) && n3_w32_forbidden(0x611ff00cu) && n3_w32_forbidden(0x611ff050u));
    CHECK(n3_w32_forbidden(0x611ff06cu) && n3_w32_forbidden(0x611ffffcu));
    CHECK(n3_w32_forbidden(0x611feffdu) && n3_w32_forbidden(0x611fffffu));
    CHECK(!n3_w32_forbidden(0x611feffcu) && !n3_w32_forbidden(0x61200000u) && !n3_w32_forbidden(0x61180000u));
    /* every address the hook itself refuses is refused here too */
    for (uint32_t a = 0x52070000u; a < 0x520b0000u; a += 4u)
        CHECK(n3_w32_forbidden(a) == (a >= 0x52080000u && a < 0x520a0000u));
    if (fails) return 1;
    printf("n3_mem_guard: all tests passed\n");
    return 0;
}
