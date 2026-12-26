/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 nitinbngowda. See sdr/LICENSE. */
/* n3_scan_slot.h - which of L1C's two scan slots a 20 MHz tune must land on (N3 01.00.0900).
 *
 * L1C alternates between two slots until the slot hold stops it. Each slot has its own channel
 * (0x71253324 high half, 0x71253328 low half) and its own bandwidth code in 0x7125331c:
 *   byte 0 = number of slots (2), byte 1 = slot 0, byte 2 = slot 1.
 * Stock is 0x00050402 with slot 0 on 0x0a00 and slot 1 on 0x0856. The Goggles 3 table has the same
 * two pairs spelled out (0x00040a00 and 0x00050856), and G3 1600 has 0x00040402 for two 10 MHz slots.
 *
 * The hook writes byte 2 only: byte 1 = 5 reset the radio in analog-n3. With both slots on the same
 * channel the hold then catches slot 0 (10 MHz, 15.36 MSPS) or slot 1 (20 MHz, 30.72 MSPS) by chance:
 * 3 and 4 of 7 bench starts. So at 20 MHz slot 0 gets a neighbour channel for the time of the tune,
 * and "CUR_NF reached nf" can only mean slot 1. No value is written that the radio has not had before.
 *
 * Derived from register values and bench captures, not from L1C code; live check: AR section 34. */
#ifndef N3_SCAN_SLOT_H
#define N3_SCAN_SLOT_H

#include <stdint.h>

static inline uint32_t n3_slot_bw(uint32_t bw_word, uint32_t slot) { return (bw_word >> (8u + 8u * slot)) & 0xffu; }
static inline int n3_slots_differ(uint32_t bw_word) { return n3_slot_bw(bw_word, 0u) != n3_slot_bw(bw_word, 1u); }

/* Channel for slot 0 while tuning to nf: nf itself at equal bandwidths (the 10 MHz default, unchanged),
 * else the nearest one in the 5.8 GHz band that is neither nf nor the channel L1C is on now. */
static inline uint32_t n3_slot0_nf(uint32_t bw_word, uint32_t nf, uint32_t cur)
{
    if (!n3_slots_differ(bw_word)) return nf;
    const uint32_t lo = (nf <= 0x0887u) ? 0x0810u : 0x08ecu, hi = (nf <= 0x0887u) ? 0x0887u : 0x0adfu;
    for (uint32_t d = 1u; d <= 2u; d++) {
        if (nf >= lo + d && nf - d != cur) return nf - d;
        if (nf + d <= hi && nf + d != cur) return nf + d;
    }
    return nf;   /* not reached: at most one of the candidates is cur, and one side always has two */
}

/* L1C changes slots every 480 ms. Reaching slot 1 from slot 1 takes two changes. */
static inline uint32_t n3_tune_wait_ms(int one_slot) { return one_slot ? 1600u : 800u; }

#endif /* N3_SCAN_SLOT_H */
