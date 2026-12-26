/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 nitinbngowda. See sdr/LICENSE. */
/* Host test for n3_scan_slot.h against a model of L1C's two scan slots: it moves to the other slot every 480 ms
 * while the hold is released, and takes the channel and the bandwidth of that slot. */
#include <stdio.h>
#include <stdlib.h>
#include "n3_scan_slot.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { uint32_t bw_word, slot0, slot1, t; uint32_t cur_nf, cur_bw; } l1c_t;
static void l1c_step(l1c_t *l)
{
    l->t++;
    if (l->t % 480u) return;
    const uint32_t s = (l->t / 480u) & 1u;
    l->cur_nf = s ? (l->slot1 & 0xffffu) : (l->slot0 >> 16);
    l->cur_bw = n3_slot_bw(l->bw_word, s);
}

/* The hook's tune: program both slots, wait for the channel. det = 0: both slots on nf, as shipped. */
static uint32_t tune(l1c_t *l, uint32_t nf, int det, uint32_t *ms)
{
    const uint32_t nf0 = det ? n3_slot0_nf(l->bw_word, nf, l->cur_nf) : nf;
    const uint32_t lim = n3_tune_wait_ms(nf0 != nf);
    l->slot0 = (l->slot0 & 0xffffu) | (nf0 << 16);
    l->slot1 = (l->slot1 & 0xffff0000u) | nf;
    for (*ms = 0u; *ms < lim && l->cur_nf != nf; (*ms)++) l1c_step(l);
    const uint32_t got = l->cur_nf;
    l->slot0 = (l->slot0 & 0xffffu) | (nf << 16);
    return got;
}

int main(void)
{
    /* Stock words of N3 01.00.0900: slot 0 = 0x0a00 at code 4, slot 1 = 0x0856 at code 5. */
    CHECK(n3_slot_bw(0x00050402u, 0u) == 4u && n3_slot_bw(0x00050402u, 1u) == 5u, "stock bandwidth word");
    CHECK(n3_slots_differ(0x00050402u) && !n3_slots_differ(0x00040402u), "slots_differ");

    /* 10 MHz: both slots carry nf, exactly as before. */
    for (uint32_t nf = 0x08ecu; nf <= 0x0adfu; nf++) {
        CHECK(n3_slot0_nf(0x00040402u, nf, 0x0a77u) == nf, "bw 4 changed slot 0 at %#x", nf);
        for (uint32_t cur = nf - 2u; cur <= nf + 2u; cur++) {   /* 20 MHz: a neighbour that cannot be mistaken */
            const uint32_t p = n3_slot0_nf(0x00050402u, nf, cur);
            CHECK(p != nf && p != cur && p >= 0x08ecu && p <= 0x0adfu && p + 2u >= nf && p <= nf + 2u, "park %#x for %#x", p, nf);
        }
    }
    CHECK(n3_tune_wait_ms(0) == 800u && n3_tune_wait_ms(1) >= 2u * 480u, "wait");

    /* 2,000 starts at a random phase, each with the daemon's hop (nf + 1, then nf). */
    int fast[2] = { 0, 0 }, n = 2000;
    srand(3);
    for (int det = 0; det < 2; det++) for (int k = 0; k < n; k++) {
        l1c_t l = { 0x00050402u, 0x0a000200u, 0x00010856u, (uint32_t)rand() % 960u, 0x0856u, 5u };
        const uint32_t nf = 0x08edu + (uint32_t)rand() % 0x1f0u;
        uint32_t ms;
        for (int j = rand() % 1500; j > 0; j--) l1c_step(&l);
        (void)tune(&l, nf + 1u, det, &ms);
        for (int j = rand() % 40; j > 0; j--) l1c_step(&l);
        const uint32_t got = tune(&l, nf, det, &ms);
        CHECK(got == nf && ms > 0u && ms < n3_tune_wait_ms(det), "start %d: nf %#x ms %u", k, got, ms);
        fast[det] += l.cur_bw == 5u;
    }
    printf("20 MHz slot reached: %d of %d before, %d of %d now\n", fast[0], n, fast[1], n);
    CHECK(fast[1] == n && fast[0] > n / 4 && fast[0] < 3 * n / 4, "not deterministic");
    printf(fails ? "%d FAILED\n" : "PASS\n", fails);
    return fails != 0;
}
