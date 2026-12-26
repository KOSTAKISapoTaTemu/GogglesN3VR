/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test for s2_dcf.h on a synthetic FM carrier: DC steps like the radio's (two per ms, half of it
 * ramping away in 0.14 ms) and the circle shrinking at sync level (Sparrow2's 10 MHz filter skirt). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "s2_dcf.h"

#define R     860.0
#define N     (15360 * 8)
#define SEG   512
#define LINE  976
#define TWO_PI 6.283185307179586
enum { PICTURE, VSYNC, GREY, NOISE };

static uint32_t src[N * 4];
static double dcx[N], dcy[N], amp[N], errv[N];
static uint32_t rs;
static double uni(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs / 4294967296.0; }
static double gauss(void) { double s = -6.0; for (int i = 0; i < 12; i++) s += uni(); return s; }
static int cmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void make(int kind, double noise, double step, uint32_t ws)
{
    double ph = 1.0, sx = 0, sy = 0, hx = 20, hy = -15, lvl = 0;
    rs = 12345u;
    for (int k = 0; k < N; k++) {
        int line = k / LINE, x = k % LINE, ms = k % 15360;
        if (ms == 32 || ms == 4685) {                       /* the radio's two steps per ms */
            double a = uni() * TWO_PI, s = step * R;
            sx = 0.5 * s * cos(a); sy = 0.5 * s * sin(a);
            hx = 20 + sx; hy = -15 + sy;
        }
        sx *= 1.0 - 1.0 / 700.0; sy *= 1.0 - 1.0 / 700.0;
        dcx[k] = hx + sx; dcy[k] = hy + sy;
        double f;                                           /* level in FM LSB, 128 = half the sample rate */
        if (kind == GREY) f = 0.0;
        else if (kind == VSYNC) f = (x % (LINE / 2)) < 416 ? -86.0 : -32.0;
        else if (x < 72) f = -86.0;
        else if (x < 160) f = -32.0;
        else { if (x % 80 == 0) lvl = -25.0 + 65.0 * uni(); f = lvl + 3.0 * sin(line + x * 0.02); }
        amp[k] = kind == NOISE ? 0.0 : (f < -70.0 ? 0.2 * R : R);
        ph += f / 128.0 * TWO_PI / 2.0;
        if (ph > TWO_PI) ph -= TWO_PI; else if (ph < -TWO_PI) ph += TWO_PI;
        double i = dcx[k] + amp[k] * cos(ph) + noise * R * gauss(), q = dcy[k] + amp[k] * sin(ph) + noise * R * gauss();
        for (uint32_t w = 0; w < ws; w++) src[(uint32_t)k * ws + w] = 0x7fff8000u;   /* other words must not be read */
        src[(uint32_t)k * ws] = (uint32_t)(uint16_t)(int16_t)lround(i) | ((uint32_t)(uint16_t)(int16_t)lround(q) << 16);
    }
}

/* DC error at the p-quantile over all samples behind the first two segments; rel: in units of the local radius */
static uint32_t lng = DCF_LONG;
static double run(uint32_t ws, uint32_t seg, double p, int rel, uint32_t *ma)
{
    int32_t i10 = 20 << 10, q10 = -(15 << 10);
    uint32_t idle = 0u;
    int n = 0;
    *ma = 0u;
    for (uint32_t k = 0; k < N; k += seg) {
        uint32_t len = N - k < seg ? N - k : seg;
        uint32_t d = dcf_update(src + k * ws, ws, len, lng, &i10, &q10, ma, &idle);
        if (k < 1024u) continue;
        for (uint32_t j = k; j < k + len; j++)
            errv[n++] = hypot((int16_t)(d & 0xffffu) - dcx[j], (int16_t)(d >> 16) - dcy[j]) / (rel ? amp[j] : R);
    }
    qsort(errv, (size_t)n, sizeof(errv[0]), cmp);
    return errv[(int)(p * (n - 1))];
}

/* The DC after ms milliseconds that start with it `off` away, in LSB. carrier, noise: radius and sigma in LSB */
static double from_afar(double carrier, double noise, double off, int ms, uint32_t *ma)
{
    int32_t i10 = (int32_t)((20.0 + off) * 1024.0), q10 = -(15 << 10);
    uint32_t idle = 0u;
    double ph = 0.0, lvl = 0.0;
    rs = 4711u;
    *ma = (uint32_t)(off * 0.64) + 1u;
    for (int s = 0; s < 30 * ms; s++) {
        for (int k = 0; k < SEG; k++) {
            if (k % 80 == 0) lvl = -40.0 + 80.0 * uni();
            ph += lvl / 128.0 * TWO_PI / 2.0;
            src[k * 2] = (uint32_t)(uint16_t)(int16_t)lround(20.0 + carrier * cos(ph) + noise * gauss())
                       | ((uint32_t)(uint16_t)(int16_t)lround(-15.0 + carrier * sin(ph) + noise * gauss()) << 16);
        }
        (void)dcf_update(src, 2u, SEG, lng, &i10, &q10, ma, &idle);
    }
    return hypot(i10 / 1024.0 - 20.0, q10 / 1024.0 + 15.0);
}

int main(void)
{
    uint32_t ma, idle = 0u;
    double e;

    make(PICTURE, 0.02, 0.5, 2u);                           /* picture with large steps */
    e = run(2u, SEG, 0.5, 0, &ma);  CHECK(e < 0.02, "steps: median error %.3f R", e);
    e = run(2u, SEG, 0.90, 0, &ma); CHECK(e < 0.06, "steps: 90%% error %.3f R", e);
    CHECK(ma > 400u && ma < 620u, "envelope %u, expected about 2/pi of %.0f", ma, R);

    /* one call from a DC that is 0.6 R off lands on the new one */
    make(PICTURE, 0.005, 0.0, 2u);
    for (uint32_t k = 2048u; k < 2048u + 4u * SEG; k += SEG) {
        int32_t i10 = (int32_t)((dcx[k] + 0.6 * R) * 1024.0), q10 = (int32_t)(dcy[k] * 1024.0);
        uint32_t d = dcf_update(src + k * 2u, 2u, SEG, lng, &i10, &q10, &ma, &idle);
        e = hypot((int16_t)(d & 0xffffu) - dcx[k], (int16_t)(d >> 16) - dcy[k]) / R;
        CHECK(e < 0.02, "single call after a step: error %.3f R", e);
    }

    make(PICTURE, 0.02, 0.5, 4u);                           /* dup2 stride: only every 4th word is read */
    e = run(4u, SEG, 0.5, 0, &ma);  CHECK(e < 0.02, "stride 4: median error %.3f R", e);

    make(PICTURE, 0.02, 0.5, 2u);                           /* small jobs */
    e = run(2u, 132u, 0.5, 0, &ma); CHECK(e < 0.05, "132-sample segments: median error %.3f R", e);
    e = run(2u, 8u, 0.5, 0, &ma);   CHECK(e < 1.0, "8-sample segments: median error %.3f R", e);

    make(VSYNC, 0.005, 0.3, 2u);                            /* broad pulses: circle at 20 % size */
    e = run(2u, SEG, 0.5, 1, &ma);  CHECK(e < 0.04, "V-sync: median error %.3f of the local radius", e);
    e = run(2u, SEG, 0.90, 1, &ma); CHECK(e < 0.20, "V-sync: 90%% error %.3f of the local radius", e);

    /* carrier standing still: nothing to fit, hold. Video never stands still for longer than a line, so this
     * lasts for DCF_IDLE segments only */
    make(GREY, 0.05, 0.0, 2u);
    {
        int32_t i10 = 20 << 10, q10 = -(15 << 10);
        uint32_t idl = 0u;
        ma = 0u; e = 0.0;
        for (uint32_t k = 0; k < (DCF_IDLE - 1u) * SEG; k += SEG) {
            uint32_t d = dcf_update(src + k * 2u, 2u, SEG, lng, &i10, &q10, &ma, &idl);
            const double x = hypot((int16_t)(d & 0xffffu) - dcx[k], (int16_t)(d >> 16) - dcy[k]) / R;
            if (x > e) e = x;
        }
        CHECK(e < 0.10, "standing carrier: error %.3f R", e);
    }

    /* A DC that is many times the size of what is received sees only a short arc and nothing to fit. It must
     * not stay there: the goggles showed -51 dB without a transmitter (docs/ANALOG_RESEARCH.md 33.5). */
    {
        static const double noise[] = { 10.0, 30.0, 100.0 }, off[] = { 10.0, 30.0 };
        for (int i = 0; i < 6; i++) {
            const double s = noise[i % 3], o = off[i / 3] * s;
            e = from_afar(0.0, s, o, 4, &ma);
            CHECK(e < s && ma < 2u * (uint32_t)s, "noise of %.0f, DC %.0f away: still %.0f, envelope %u", s, o, e, ma);
        }
        e = from_afar(30.0, 7.5, 300.0, 4, &ma);   CHECK(e < 6.0, "carrier of 30, DC 300 away: still %.0f", e);
        e = from_afar(60.0, 15.0, 900.0, 4, &ma);  CHECK(e < 12.0, "carrier of 60, DC 900 away: still %.0f", e);
        e = from_afar(300.0, 75.0, 2000.0, 4, &ma); CHECK(e < 60.0, "carrier of 300, DC 2000 away: still %.0f", e);
    }

    make(PICTURE, 0.35, 0.1, 2u);                           /* weak signal: the noise must not drive the DC */
    e = run(2u, SEG, 0.5, 0, &ma);  CHECK(e < 0.07, "weak signal: median error %.3f R", e);

    make(NOISE, 0.35, 0.0, 2u);                             /* no carrier */
    e = run(2u, SEG, 0.99, 0, &ma); CHECK(e < 0.35, "noise only: 99%% error %.3f R", e);

    lng = DCF_LEAN;                                         /* half the probes, used while the reader is behind */
    make(PICTURE, 0.02, 0.5, 2u);
    e = run(2u, SEG, 0.5, 0, &ma);  CHECK(e < 0.03, "lean, steps: median error %.3f R", e);
    e = run(2u, SEG, 0.90, 0, &ma); CHECK(e < 0.09, "lean, steps: 90%% error %.3f R", e);
    make(VSYNC, 0.005, 0.3, 2u);
    e = run(2u, SEG, 0.5, 1, &ma);  CHECK(e < 0.06, "lean, V-sync: median error %.3f of the local radius", e);
    make(NOISE, 0.35, 0.0, 2u);
    e = run(2u, SEG, 0.99, 0, &ma); CHECK(e < 0.5, "lean, noise only: 99%% error %.3f R", e);
    lng = DCF_LONG;

    /* both antennas in one call: the same as one call each, in both ring formats and for any length */
    for (uint32_t ws = 2u; ws <= 4u; ws += 2u) {
        const uint32_t b = ws == 4u ? 3u : 1u;
        static const uint32_t lens[] = { 512u, 636u, 132u, 8u, 4u, 516u };
        make(PICTURE, 0.02, 0.5, ws);
        for (uint32_t k = 0; k < N; k++) src[k * ws + b] = src[((k + 5000u) % N) * ws];   /* ANT3: another DC */
        int32_t q1[4] = { 0, 0, 0, 0 }, q2[4] = { 0, 0, 0, 0 };
        uint32_t m1[2] = { 0u, 0u }, m2[2] = { 0u, 0u }, l1[2] = { 0u, 0u }, l2[2] = { 0u, 0u }, bad = 0u, differ = 0u;
        for (uint32_t k = 0, i = 0; k + 640u <= N; k += lens[i % 6u], i++) {
            uint32_t d[2];
            const uint32_t len = lens[i % 6u], l = i & 8u ? DCF_LEAN : DCF_LONG, *s = src + k * ws;
            const uint32_t da = dcf_update(s, ws, len, l, &q1[0], &q1[1], &m1[0], &l1[0]);
            const uint32_t db = dcf_update(s + b, ws, len, l, &q1[2], &q1[3], &m1[1], &l1[1]);
            dcf_update2(s, ws, b, len, l, q2, m2, l2, d);
            bad += d[0] != da || d[1] != db || m1[0] != m2[0] || m1[1] != m2[1] || l1[0] != l2[0] || l1[1] != l2[1];
            for (int j = 0; j < 4; j++) bad += q1[j] != q2[j];
            differ += da != db;
        }
        CHECK(bad == 0u && differ > 100u, "two antennas, stride %u: %u differences, %u distinct", ws, bad, differ);
    }

    for (uint32_t k = 0; k < N * 2; k++)                    /* full-scale garbage: no overflow (UBSan), DC stays int16 */
        src[k] = (k * 2654435761u) & 0x80008000u ? 0x80007fffu : 0x7fff8000u;
    int32_t i10 = 0, q10 = 0;
    for (uint32_t k = 0; k < N; k += SEG) (void)dcf_update(src + k * 2u, 2u, SEG, lng, &i10, &q10, &ma, &idle);
    CHECK(abs(i10) <= (32767 << 10) && abs(q10) <= (32767 << 10), "full scale: DC %d %d", i10 >> 10, q10 >> 10);

    /* the shift back has to happen in 64 bits: a value with bit 63 set needs a shift of 32 */
    CHECK(dcf_ratio(1ull << 63, 1u) == 1ull << 63, "ratio of 2^63: %llx", (unsigned long long)dcf_ratio(1ull << 63, 1u));
    CHECK(dcf_ratio(3ull << 40, 3u) == 1ull << 40, "ratio of 3 * 2^40: %llx", (unsigned long long)dcf_ratio(3ull << 40, 3u));

    if (fails) return 1;
    printf("s2_dcf: all checks passed\n");
    return 0;
}
