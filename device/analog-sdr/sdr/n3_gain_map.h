/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 nitinbngowda. See sdr/LICENSE. */
/* n3_gain_map.h - receive gain of the N3 (01.00.0900), shared by s2_ap_hook.c and the daemon.
 *
 * Gain registers are r25 (ANT2) and r2d (ANT3) on page 0 of each RF chip; r7c selects the page and is not a
 * gain itself. DJI's table writes a code as coarse << 5 | fine.
 *
 * Steps. Measured on the goggles at 5.8 GHz: only the fine part changes the level, 2 to 3 dB per code (0x14,
 * 0x34 and 0x54 are the same gain). The shipped steps jump from 0x08 to 0x0e, 15 to 17 dB. These move two
 * codes at a time, 4 to 6 dB, and one code at a time at the top; 0, 12 and 13 are unchanged. The index keeps
 * its meaning for the gain loop, the menu and the config file. The display counts the measured dB of each code
 * (n3_gain_atten_db).
 *
 * Delivery. The gain travels in a2 of CMD_IQ_FIELD_FM, with every request, and the hook acts when it changes.
 * An older hook reads a2 only as bandwidth 4 or 5 and ignores it; the daemon still sends it only to a hook
 * that reports ODJI_CAP_GAIN_V2.
 *
 * Templates. L1C replays prepared register sequences that carry DJI's gain (0x26/0x47), and prepares new ones
 * all the time, so a gain written once does not last. analog-n3 (GPL-3.0-or-later, TamairNV) found this on the
 * same firmware and rewrites them a slice per epoch. This is our own version of that: it remembers what it
 * changed, so a step reaches the known ones at once and digital mode gets DJI's values back. 0x48 is included:
 * CMD_SET_RX_GAIN leaves it alone as a Goggles 3 calibration value, but here it is a gain from DJI's table. */
#ifndef N3_GAIN_MAP_H
#define N3_GAIN_MAP_H

#include <stdint.h>

#define N3_GAIN_MARK  0x20470000u    /* high half of a2: this request carries a gain */
#define N3_GAIN_NONE  0xffffffffu
#define N3_GAIN_R21   0x7cu          /* stays as DJI sets it: bit 6 keeps the I/Q mixer linear */

static inline uint32_t n3_gain_code(int idx)
{
    static const uint8_t code[14] = { 0x00, 0x02, 0x04, 0x06, 0x08, 0x0a, 0x0c, 0x0e, 0x10, 0x12, 0x14, 0x15, 0x16, 0x17 };
    return code[idx < 0 ? 0 : idx > 13 ? 13 : idx];
}

/* The index -> code table of hooks without ODJI_CAP_GAIN_V2, which get the bare index in CMD_SET_RX_GAIN
 * (s2_ap_hook.c g_g3_gain_r25). */
static inline uint32_t n3_gain_code_legacy(int idx)
{
    static const uint8_t code[14] = { 0x00, 0x02, 0x04, 0x06, 0x08, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x14, 0x16, 0x17 };
    return code[idx < 0 ? 0 : idx > 13 ? 13 : idx];
}

/* Displayed RSSI only: attenuation of a code in 0.1 dB against 0x16 (index 12), from the steps measured on a quiet
 * channel in ANALOG_RESEARCH 34.7 (the display used to count 2 dB per index, up to 25 dB off at low gain). The odd
 * codes 0x0f, 0x11 and 0x13 (old hooks only) and the codes no table uses were not measured: midpoint of their
 * neighbours. */
static inline int n3_gain_code_atten_tenths(uint32_t code)
{
    static const int16_t t[24] = { 490, 470, 451, 430, 410, 396, 381, 363, 345, 315, 285, 260,
                                   236, 207, 179, 153, 127, 107,  86,  64,  41,  21,   0, -23 };
    return code < 24u ? t[code] : -23;
}

/* Displayed RSSI only: whole dB against index 12, for the code the hook really uses (in_band = ODJI_CAP_GAIN_V2). */
static inline int n3_gain_atten_db(int idx, int in_band)
{
    const int t = n3_gain_code_atten_tenths(in_band ? n3_gain_code(idx) : n3_gain_code_legacy(idx));
    return t >= 0 ? (t + 5) / 10 : -((5 - t) / 10);
}

/* Low half: the code and its complement, so that a stray word cannot pass for a gain. */
static inline uint32_t n3_gain_pack(int idx)
{
    const uint32_t c = n3_gain_code(idx);
    return N3_GAIN_MARK | ((c ^ 0xffu) << 8) | c;
}

/* The code, or N3_GAIN_NONE for anything but the 14 words above: nothing else reaches the RF chips. */
static inline uint32_t n3_gain_unpack(uint32_t a2)
{
    if ((a2 & 0xffff0000u) != N3_GAIN_MARK) return N3_GAIN_NONE;
    for (int i = 0; i < 14; i++) if (a2 == n3_gain_pack(i)) return a2 & 0xffu;
    return N3_GAIN_NONE;
}

/* The same gain for CMD_SET_RX_GAIN (after a tune or a radio reset). Every hook knows this raw form. */
static inline uint32_t n3_gain_usb_arg(int idx) { return 0x80000000u | (N3_GAIN_R21 << 8) | n3_gain_code(idx); }

#define N3_GAIN_TPL_SLICE 512u   /* words per epoch: analog-n3 saw holes when it swept the whole region at once */
#define N3_GAIN_TPL_MAX   128u

typedef struct {
    uint32_t n, pos, fixes;
    struct { uint32_t at; uint16_t w25, w2d; } e[N3_GAIN_TPL_MAX];   /* DJI's words, for the restore */
} n3_gain_tpl_t;

/* w = the 25xx word of "0780 7c00 25xx 2dxx 0780 7c00 2001 217d" */
static inline int n3_gain_is_tpl(const volatile uint32_t *w)
{
    return (w[0] >> 8) == 0x25u && (w[1] >> 8) == 0x2du && w[-2] == 0x780u && w[-1] == 0x7c00u &&
           w[2] == 0x780u && w[3] == 0x7c00u && w[4] == 0x2001u && w[5] == 0x217du;
}

/* One slice of `slice` words from where the last one stopped (s2_bw5_v2.h runs it in 64-word pieces). */
static inline void n3_gain_tpl_sweep_n(n3_gain_tpl_t *t, volatile uint32_t *mem, uint32_t words, uint32_t code,
                                       uint32_t slice)
{
    if (t->pos < 2u || t->pos + 6u > words) t->pos = 2u;
    uint32_t end = t->pos + slice;
    if (end + 5u > words) end = words - 5u;
    for (uint32_t i = t->pos; i < end; i++) {
        const uint32_t w = mem[i];
        if ((w >> 8) != 0x25u || w == (0x2500u | code) || !n3_gain_is_tpl(&mem[i])) continue;
        uint32_t k = 0u;
        while (k < t->n && t->e[k].at != i) k++;
        if (k == N3_GAIN_TPL_MAX) continue;
        if (k == t->n) t->n++;
        t->e[k].at  = i;
        t->e[k].w25 = (uint16_t)w;
        t->e[k].w2d = (uint16_t)mem[i + 1u];
        mem[i]      = 0x2500u | code;
        mem[i + 1u] = 0x2d00u | code;
        t->fixes++;
    }
    t->pos = end;
}

static inline void n3_gain_tpl_sweep(n3_gain_tpl_t *t, volatile uint32_t *mem, uint32_t words, uint32_t code)
{
    n3_gain_tpl_sweep_n(t, mem, words, code, N3_GAIN_TPL_SLICE);
}

/* A new gain for the templates found so far. Memory that L1C has used for something else is left alone. */
static inline void n3_gain_tpl_known(n3_gain_tpl_t *t, volatile uint32_t *mem, uint32_t code)
{
    for (uint32_t k = 0u; k < t->n; k++) {
        volatile uint32_t *w = &mem[t->e[k].at];
        if (!n3_gain_is_tpl(w)) continue;
        w[0] = 0x2500u | code;
        w[1] = 0x2d00u | code;
    }
}

static inline void n3_gain_tpl_restore(n3_gain_tpl_t *t, volatile uint32_t *mem)
{
    for (uint32_t k = 0u; k < t->n; k++) {
        volatile uint32_t *w = &mem[t->e[k].at];
        if (!n3_gain_is_tpl(w)) continue;
        w[0] = t->e[k].w25;
        w[1] = t->e[k].w2d;
    }
    t->n = 0u;
    t->pos = 0u;
}

#endif /* N3_GAIN_MAP_H */
