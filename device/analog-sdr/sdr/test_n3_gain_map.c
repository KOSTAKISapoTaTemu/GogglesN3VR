/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 nitinbngowda. See sdr/LICENSE. */
/* Host test for n3_gain_map.h: the steps as measured on the goggles, the request word, the display's attenuation,
 * and the template sweep on a copy of the L1C memory layout. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "n3_gain_map.h"
#include "n3_agc_step.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void test_steps(void)
{
    static const uint8_t shipped[14] = { 0x00, 0x02, 0x04, 0x06, 0x08, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x14, 0x16, 0x17 };
    CHECK(n3_gain_code(0) == 0x00u, "the least sensitive step must keep the shipped range for a near transmitter");
    CHECK(n3_gain_code(12) == 0x16u && n3_gain_code(13) == 0x17u, "the two most sensitive steps must not change");
    int worst = 0;
    for (int i = 1; i <= 13; i++) {
        const int d = (int)n3_gain_code(i) - (int)n3_gain_code(i - 1);
        /* On the goggles only bits 4:0 change the level, 2 to 3 dB per code: 0x14, 0x34 and 0x54 are the same gain. */
        CHECK(n3_gain_code(i) < 0x20u, "step %d uses bits that do nothing", i);
        CHECK(d == 1 || d == 2, "step %d -> %d moves %d codes", i - 1, i, d);
        CHECK(n3_gain_atten_db(i - 1, 1) > n3_gain_atten_db(i, 1), "attenuation not monotonic at %d", i);
        CHECK(n3_gain_atten_db(i - 1, 0) > n3_gain_atten_db(i, 0), "legacy attenuation not monotonic at %d", i);
        if (shipped[i] - shipped[i - 1] > worst) worst = shipped[i] - shipped[i - 1];
    }
    CHECK(n3_gain_atten_db(12, 1) == 0 && n3_gain_atten_db(13, 1) < 0, "reference");
    CHECK(n3_gain_atten_db(12, 0) == 0 && n3_gain_atten_db(13, 0) < 0, "legacy reference");
    CHECK(n3_gain_code(-5) == n3_gain_code(0) && n3_gain_code(99) == n3_gain_code(13), "clamp");
    CHECK(worst == 6, "premise: the shipped table jumps %d codes", worst);   /* 0x08 -> 0x0e, about 15 dB */
}

/* Displayed RSSI (audit 2026-12-20): the attenuation must follow the steps measured in ANALOG_RESEARCH 34.7, not
 * 2 dB per index. Steps idx-1 -> idx for 1..13, on a quiet channel with the in-band codes 00 02 .. 16 17. */
static void test_display_atten(void)
{
    static const double step[14] = { 0, 3.9, 4.1, 2.9, 3.6, 6.0, 4.9, 5.7, 5.2, 4.1, 4.5, 2.0, 2.1, 2.3 };
    for (int i = 0; i <= 13; i++) {
        double want = 0.0;   /* against index 12 */
        for (int k = i + 1; k <= 12; k++) want += step[k];
        if (i == 13) want = -step[13];
        const int got = n3_gain_atten_db(i, 1);
        CHECK(got >= want - 0.5 && got <= want + 0.5, "in-band index %d: %d dB, measured %.1f dB", i, got, want);
    }
    CHECK(n3_gain_atten_db(0, 1) == 49, "index 0 was shown 25 dB too strong");
    /* Older hooks map the bare index to their own codes (s2_ap_hook.c g_g3_gain_r25); measured codes must agree */
    static const uint8_t legacy[14] = { 0x00, 0x02, 0x04, 0x06, 0x08, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x14, 0x16, 0x17 };
    for (int i = 0; i <= 13; i++) {
        CHECK(n3_gain_code_legacy(i) == legacy[i], "legacy code %d", i);
        for (int j = 0; j <= 13; j++)
            if (n3_gain_code(j) == legacy[i])
                CHECK(n3_gain_atten_db(i, 0) == n3_gain_atten_db(j, 1), "same code 0x%02x, different dB", legacy[i]);
    }
    CHECK(n3_gain_atten_db(5, 0) == 18 && n3_gain_atten_db(5, 1) == 29, "index 5: code 0x0e vs 0x0a");
    CHECK(n3_gain_atten_db(-3, 1) == n3_gain_atten_db(0, 1) && n3_gain_atten_db(40, 0) == n3_gain_atten_db(13, 0), "clamp");
}

static void test_word(void)
{
    for (int i = 0; i <= 13; i++) {
        const uint32_t w = n3_gain_pack(i);
        CHECK(n3_gain_unpack(w) == n3_gain_code(i), "round trip %d", i);
        CHECK(w != 4u && w != 5u && w != 0u, "an older hook must not read it as a bandwidth");
        CHECK(n3_gain_code(i) < 0x80u, "the hook's after-tune write masks with 0x7f");
        CHECK((n3_gain_usb_arg(i) & 0x80000000u) && ((n3_gain_usb_arg(i) >> 8) & 0xfeu) == 0x7cu &&
              (n3_gain_usb_arg(i) & 0x7fu) == n3_gain_code(i), "USB form %d", i);
    }
    /* Everything else is "no gain": old daemons (0, 4, 5), damaged words, codes outside the map. */
    CHECK(n3_gain_unpack(0u) == N3_GAIN_NONE && n3_gain_unpack(4u) == N3_GAIN_NONE && n3_gain_unpack(5u) == N3_GAIN_NONE, "legacy");
    int ok = 0;
    for (uint32_t v = 0u; v < 0x10000u; v++) ok += n3_gain_unpack(N3_GAIN_MARK | v) != N3_GAIN_NONE;
    CHECK(ok == 14, "%d of 65536 payloads accepted", ok);
    srand(2);
    for (int k = 0; k < 1000000; k++) {
        const uint32_t w = ((uint32_t)rand() << 17) ^ ((uint32_t)rand() << 3) ^ (uint32_t)rand();
        if ((w & 0xffff0000u) != N3_GAIN_MARK) CHECK(n3_gain_unpack(w) == N3_GAIN_NONE, "accepted %08x", w);
        if (fails) return;
    }
}

#define WORDS 14328u   /* 0x71266000..0x71273fe0 */
static uint32_t mem[WORDS], before[WORDS];
static void put(uint32_t at, uint32_t r25, uint32_t r2d)
{
    const uint32_t t[8] = { 0x780u, 0x7c00u, 0x2500u | r25, 0x2d00u | r2d, 0x780u, 0x7c00u, 0x2001u, 0x217du };
    memcpy(&mem[at], t, sizeof(t));
}
static void test_templates(void)
{
    static n3_gain_tpl_t st;
    srand(9);
    for (uint32_t i = 0u; i < WORDS; i++) mem[i] = (rand() & 7) ? (uint32_t)rand() : 0x2500u | ((uint32_t)rand() & 0xffu);
    put(0u, 0x26u, 0x47u);
    put(3425u, 0x26u, 0x47u);            /* 0x71269584 */
    put(N3_GAIN_TPL_SLICE - 4u, 0x48u, 0x47u);   /* across a slice border */
    put(WORDS - 8u, 0x16u, 0x15u);
    put(9000u, 0x26u, 0x47u); mem[9007] = 0x217cu;   /* a near miss stays */
    memcpy(before, mem, sizeof(mem));

    uint32_t epochs = 0u;
    for (; epochs < 200u && st.n < 4u; epochs++) n3_gain_tpl_sweep(&st, mem, WORDS, 0x0eu);
    CHECK(epochs <= WORDS / N3_GAIN_TPL_SLICE + 1u && st.n == 4u && st.fixes == 4u, "%u found after %u epochs", st.n, epochs);
    uint32_t diff = 0u;
    for (uint32_t i = 0u; i < WORDS; i++) diff += mem[i] != before[i];
    CHECK(diff == 8u, "%u words changed, 8 expected", diff);
    CHECK(mem[3427] == 0x250eu && mem[3428] == 0x2d0eu && mem[9002] == 0x2526u, "pattern");

    /* A gain step reaches all known ones at once, without a sweep. */
    n3_gain_tpl_known(&st, mem, 0x0cu);
    CHECK(mem[2] == 0x250cu && mem[3427] == 0x250cu && mem[WORDS - 5u] == 0x2d0cu, "known templates");

    /* L1C builds a new one over the first, and another kind of sequence over the second. */
    put(0u, 0x26u, 0x47u);
    memset(&mem[3425], 0, 8u * 4u);
    n3_gain_tpl_known(&st, mem, 0x0au);
    CHECK(mem[2] == 0x250au && mem[3427] == 0u && mem[3428] == 0u, "rebuilt memory");
    /* Back to DJI's values, except where L1C has written since. */
    n3_gain_tpl_restore(&st, mem);
    CHECK(mem[2] == 0x2526u && mem[3] == 0x2d47u && mem[WORDS - 6u] == 0x2516u && mem[WORDS - 5u] == 0x2d15u, "restore");
    CHECK(mem[N3_GAIN_TPL_SLICE - 2u] == 0x2548u && mem[3427] == 0u && st.n == 0u, "restore");
    for (uint32_t i = 0u; i < WORDS; i++) if (i < 3425u || i > 3432u) CHECK(mem[i] == before[i], "word %u", i);

    /* More templates than the list holds: the rest is left alone (it could not be restored). */
    memset(&st, 0, sizeof(st));
    for (uint32_t i = 0u; i + 8u <= WORDS; i += 8u) put(i, 0x26u, 0x47u);
    for (uint32_t e = 0u; e < 100u; e++) n3_gain_tpl_sweep(&st, mem, WORDS, 0x0eu);
    uint32_t left = 0u;
    for (uint32_t i = 2u; i < WORDS; i += 8u) left += mem[i] == 0x2526u;
    CHECK(st.n == N3_GAIN_TPL_MAX && left == WORDS / 8u - N3_GAIN_TPL_MAX, "%u kept, %u left", st.n, left);
    n3_gain_tpl_restore(&st, mem);
    for (uint32_t i = 2u; i < WORDS; i += 8u) if (mem[i] != 0x2526u || mem[i + 1u] != 0x2d47u) { CHECK(0, "lost at %u", i); break; }
}

/* s2_bw5_v2.h sweeps in 64-word pieces inside a request: eight pieces must do exactly what one 512-word slice
 * does, over the wrap of the region too. */
static uint32_t mem2[WORDS];
static void test_sweep_pieces(void)
{
    static n3_gain_tpl_t a, b;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    srand(21);
    for (uint32_t i = 0u; i < WORDS; i++) mem[i] = (rand() & 7) ? (uint32_t)rand() : 0x2500u | ((uint32_t)rand() & 0xffu);
    for (uint32_t i = 0u; i + 8u <= WORDS; i += 8u * 37u) put(i, 0x26u, 0x47u);
    put(N3_GAIN_TPL_SLICE - 4u, 0x48u, 0x47u);
    put(WORDS - 8u, 0x16u, 0x15u);
    memcpy(mem2, mem, sizeof(mem));
    for (uint32_t e = 0u; e < 3u * (WORDS / N3_GAIN_TPL_SLICE + 1u); e++) {
        n3_gain_tpl_sweep(&a, mem, WORDS, 0x0eu);
        for (uint32_t k = 0u; k < N3_GAIN_TPL_SLICE / 64u; k++) n3_gain_tpl_sweep_n(&b, mem2, WORDS, 0x0eu, 64u);
        CHECK(a.pos == b.pos && a.n == b.n && a.fixes == b.fixes, "epoch %u: pos %u/%u n %u/%u", e, a.pos, b.pos, a.n, b.n);
    }
    CHECK(memcmp(mem, mem2, sizeof(mem)) == 0 && memcmp(&a, &b, sizeof(a)) == 0, "pieces differ from slices");
    CHECK(a.n > 10u, "%u templates", a.n);
}

/* An in-band step reaches the radio with the request after the queued one: two levels still belong to the old
 * gain. Replays a near VTX on a model with that delay. */
static int settle(int inband, int extra_stale, int *steps)
{
    struct n3_agc a;
    memset(&a, 0, sizeof(a));
    n3_agc_retune(&a);
    int idx = 12, in_force[4] = { 12, 12, 12, 12 };
    unsigned long long t = 1000000ull;
    *steps = 0;
    for (int e = 0; e < 60; e++) {
        t += 68000ull;
        const int measured = in_force[inband ? 2 : 1];
        double lvl = 3000.0;
        for (int d = 12; d > measured; d--) lvl *= 0.794;   /* 2 dB per step */
        const int n = n3_agc_step(&a, t, lvl > 1300.0 ? 1300u : (unsigned)lvl, idx, 0);
        if (n != idx) { (*steps)++; if (inband && extra_stale) n3_agc_inband(&a); }
        idx = n;
        in_force[3] = in_force[2]; in_force[2] = in_force[1]; in_force[1] = in_force[0]; in_force[0] = idx;
    }
    return idx;
}
static void test_agc_delay(void)
{
    int s0, s1, s2;
    const int usb = settle(0, 0, &s0), now = settle(1, 1, &s1), naive = settle(1, 0, &s2);
    CHECK(now == usb, "in-band settles at %d, USB at %d", now, usb);
    CHECK(naive < usb, "premise: without the extra epoch it overshoots (%d, %d)", naive, usb);
}

int main(void)
{
    test_steps();
    test_display_atten();
    test_word();
    test_templates();
    test_sweep_pieces();
    test_agc_delay();
    printf(fails ? "%d FAILED\n" : "test_n3_gain_map: OK\n", fails);
    return fails != 0;
}
