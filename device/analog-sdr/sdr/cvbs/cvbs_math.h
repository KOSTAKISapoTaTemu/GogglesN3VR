/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cvbs_math.h - freestanding math (the daemon links without libc/libm). */
#ifndef CVBS_MATH_H
#define CVBS_MATH_H

#include <stdint.h>

#define CVBS_PI   3.14159265358979323846
#define CVBS_2PI  6.28318530717958647692

static inline float m_sqrtf(float x)
{
    if (x <= 0.0f) return 0.0f;
#if defined(__aarch64__)
    float r;
    __asm__("fsqrt %s0, %s1" : "=w"(r) : "w"(x));
    return r;
#else
    return __builtin_sqrtf(x);
#endif
}

static inline double m_floor(double x)
{
    int64_t i = (int64_t)x;
    return (double)(i - (x < (double)i));
}
static inline double m_round(double x) { return m_floor(x + 0.5); }
static inline double m_fabs(double x) { return x < 0.0 ? -x : x; }
static inline float  m_fabsf(float x) { return x < 0.0f ? -x : x; }

/* x - nearest multiple of m, in [-m/2, m/2) */
static inline double m_rem_sym(double x, double m) { return x - m * m_floor(x / m + 0.5); }

/* sin/cos, |err| < 2e-8 on any argument (range reduced to [-pi/4, pi/4]) */
static inline void m_sincos(double x, double *s, double *c)
{
    double q = m_floor(x * (2.0 / CVBS_PI) + 0.5);
    double r = x - q * (CVBS_PI / 2.0);
    double r2 = r * r;
    double sn = r * (1.0 + r2 * (-1.0 / 6 + r2 * (1.0 / 120 + r2 * (-1.0 / 5040 + r2 * (1.0 / 362880)))));
    double cs = 1.0 + r2 * (-0.5 + r2 * (1.0 / 24 + r2 * (-1.0 / 720 + r2 * (1.0 / 40320))));
    switch ((int64_t)q & 3) {
    case 0: *s = sn;  *c = cs;  break;
    case 1: *s = cs;  *c = -sn; break;
    case 2: *s = -sn; *c = -cs; break;
    default: *s = -cs; *c = sn; break;
    }
}

/* atan2, |err| < 1e-5 rad */
static inline double m_atan2(double y, double x)
{
    double ax = m_fabs(x), ay = m_fabs(y);
    if (ax == 0.0 && ay == 0.0) return 0.0;
    double a = (ay > ax) ? ax / ay : ay / ax;
    /* atan(a), a in [0,1]: reduce around 0.5 with atan(a) = atan(0.5) + atan((a-0.5)/(1+0.5a)) */
    double b = (a - 0.5) / (1.0 + 0.5 * a), b2 = b * b;
    double r = 0.46364760900080611621 + b * (1.0 + b2 * (-1.0 / 3 + b2 * (1.0 / 5 + b2 * (-1.0 / 7 + b2 * (1.0 / 9)))));
    if (ay > ax) r = CVBS_PI / 2.0 - r;
    if (x < 0.0) r = CVBS_PI - r;
    return y < 0.0 ? -r : r;
}

#define CVBS_LN2  0.69314718055994530942

/* natural log, x > 0 (|rel err| < 1e-15): x = m 2^e, m in [1, 2), ln m = 2 atanh((m - 1) / (m + 1)) */
static inline double m_ln(double x)
{
    if (x <= 0.0) return -1e300;
    int e = 0;
    while (x >= 2.0) { x *= 0.5; e++; }
    while (x < 1.0) { x *= 2.0; e--; }
    double z = (x - 1.0) / (x + 1.0), z2 = z * z, t = z, s = 0.0;
    for (int k = 1; k < 40; k += 2) { s += t / k; t *= z2; }
    return 2.0 * s + e * CVBS_LN2;
}

/* e^x for |x| < 700 (|rel err| < 1e-15): x = e ln2 + r, |r| <= ln2 / 2 */
static inline double m_exp(double x)
{
    int e = (int)m_floor(x / CVBS_LN2 + 0.5);
    double r = x - e * CVBS_LN2, t = 1.0, s = 1.0;
    for (int k = 1; k < 20; k++) { t *= r / k; s += t; }
    for (; e > 0; e--) s *= 2.0;
    for (; e < 0; e++) s *= 0.5;
    return s;
}

static inline void m_zero(void *p, uint64_t n)
{
    /* p may be only 4-byte aligned (arrays of float). */
    typedef uint64_t __attribute__((aligned(1))) word;
    word *w = (word *)p;
    for (uint64_t i = 0; i < n / 8; i++) w[i] = 0;
    for (uint64_t i = n & ~7ULL; i < n; i++) ((uint8_t *)p)[i] = 0;
}

static inline void m_copy32(uint32_t *d, const uint32_t *s, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) d[i] = s[i];
}

#endif
