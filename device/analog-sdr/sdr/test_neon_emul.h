/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * test_neon_emul.h — host-only plain-C model of the AArch64 NEON intrinsics that n3_iq_demod.h uses,
 * lane by lane per the Arm ACLE definitions. Tests build n3_iq_demod.h with -DN3_IQ_NEON -include this file
 * on x86 so the NEON path can be compared byte for byte with the scalar path (no aarch64 runner on the host).
 * Never included by device code.
 */
#ifndef TEST_NEON_EMUL_H
#define TEST_NEON_EMUL_H

#include <stdint.h>

typedef struct { int8_t   v[8];  } int8x8_t;
typedef struct { int8_t   v[16]; } int8x16_t;
typedef struct { int8x16_t val[2]; } int8x16x2_t;
typedef struct { int16_t  v[4];  } int16x4_t;
typedef struct { int16_t  v[8];  } int16x8_t;
typedef struct { uint16_t v[4];  } uint16x4_t;
typedef struct { uint16_t v[8];  } uint16x8_t;
typedef struct { int32_t  v[4];  } int32x4_t;
typedef struct { uint32_t v[4];  } uint32x4_t;

static inline int8x16x2_t vld2q_s8(const int8_t *p)
{ int8x16x2_t r; for (int i = 0; i < 16; i++) { r.val[0].v[i] = p[2 * i]; r.val[1].v[i] = p[2 * i + 1]; } return r; }
static inline void vst1q_s8(int8_t *p, int8x16_t a) { for (int i = 0; i < 16; i++) p[i] = a.v[i]; }
static inline int8x8_t vld1_s8(const int8_t *p) { int8x8_t r; for (int i = 0; i < 8; i++) r.v[i] = p[i]; return r; }
static inline int16x8_t vmovl_s8(int8x8_t a) { int16x8_t r; for (int i = 0; i < 8; i++) r.v[i] = a.v[i]; return r; }
static inline int16x8_t vaddq_s16(int16x8_t a, int16x8_t b)
{ int16x8_t r; for (int i = 0; i < 8; i++) r.v[i] = (int16_t)(a.v[i] + b.v[i]); return r; }
static inline int16x8_t vabsq_s16(int16x8_t a)
{ int16x8_t r; for (int i = 0; i < 8; i++) r.v[i] = (int16_t)(a.v[i] < 0 ? -a.v[i] : a.v[i]); return r; }
static inline int16x8_t vld1q_s16(const int16_t *p) { int16x8_t r; for (int i = 0; i < 8; i++) r.v[i] = p[i]; return r; }
static inline void vst1q_s16(int16_t *p, int16x8_t a) { for (int i = 0; i < 8; i++) p[i] = a.v[i]; }
static inline void vst1q_u16(uint16_t *p, uint16x8_t a) { for (int i = 0; i < 8; i++) p[i] = a.v[i]; }
static inline int16x4_t vget_low_s16(int16x8_t a) { int16x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[i]; return r; }
static inline int16x4_t n3e_high_s16(int16x8_t a) { int16x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[4 + i]; return r; }
static inline int16x8_t vcombine_s16(int16x4_t a, int16x4_t b)
{ int16x8_t r; for (int i = 0; i < 4; i++) { r.v[i] = a.v[i]; r.v[4 + i] = b.v[i]; } return r; }
static inline uint16x8_t vcombine_u16(uint16x4_t a, uint16x4_t b)
{ uint16x8_t r; for (int i = 0; i < 4; i++) { r.v[i] = a.v[i]; r.v[4 + i] = b.v[i]; } return r; }
static inline uint16x8_t vreinterpretq_u16_s16(int16x8_t a)
{ uint16x8_t r; for (int i = 0; i < 8; i++) r.v[i] = (uint16_t)a.v[i]; return r; }

/* widening multiply (accumulate): 32-bit lanes wrap modulo 2^32 like the hardware */
static inline int32x4_t vmull_s16(int16x4_t a, int16x4_t b)
{ int32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (int32_t)a.v[i] * b.v[i]; return r; }
static inline int32x4_t vmlal_s16(int32x4_t acc, int16x4_t a, int16x4_t b)
{ for (int i = 0; i < 4; i++) acc.v[i] = (int32_t)((uint32_t)acc.v[i] + (uint32_t)((int32_t)a.v[i] * b.v[i])); return acc; }
static inline int32x4_t vmlsl_s16(int32x4_t acc, int16x4_t a, int16x4_t b)
{ for (int i = 0; i < 4; i++) acc.v[i] = (int32_t)((uint32_t)acc.v[i] - (uint32_t)((int32_t)a.v[i] * b.v[i])); return acc; }
static inline int32x4_t vmull_high_s16(int16x8_t a, int16x8_t b) { return vmull_s16(n3e_high_s16(a), n3e_high_s16(b)); }
static inline int32x4_t vmlal_high_s16(int32x4_t acc, int16x8_t a, int16x8_t b)
{ return vmlal_s16(acc, n3e_high_s16(a), n3e_high_s16(b)); }
static inline int32x4_t vmlsl_high_s16(int32x4_t acc, int16x8_t a, int16x8_t b)
{ return vmlsl_s16(acc, n3e_high_s16(a), n3e_high_s16(b)); }
static inline int16x4_t n3e_dup4(int16_t s) { int16x4_t r; for (int i = 0; i < 4; i++) r.v[i] = s; return r; }
static inline int32x4_t vmull_n_s16(int16x4_t a, int16_t s) { return vmull_s16(a, n3e_dup4(s)); }
static inline int32x4_t vmull_high_n_s16(int16x8_t a, int16_t s) { return vmull_s16(n3e_high_s16(a), n3e_dup4(s)); }
static inline int32x4_t vmlal_n_s16(int32x4_t acc, int16x4_t a, int16_t s) { return vmlal_s16(acc, a, n3e_dup4(s)); }
static inline int32x4_t vmlal_high_n_s16(int32x4_t acc, int16x8_t a, int16_t s)
{ return vmlal_s16(acc, n3e_high_s16(a), n3e_dup4(s)); }

/* rounding shift right narrow: the rounding add does not overflow (computed wide), result truncated to 16 bits */
static inline int16x4_t n3e_rshrn(int32x4_t a, int n)
{ int16x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (int16_t)(((int64_t)a.v[i] + (1ll << (n - 1))) >> n); return r; }
#define vrshrn_n_s32(a, n) n3e_rshrn((a), (n))

static inline uint32x4_t vdupq_n_u32(uint32_t s) { uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = s; return r; }
static inline int32x4_t vdupq_n_s32(int32_t s) { int32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = s; return r; }
static inline uint32x4_t vpadalq_u16(uint32x4_t acc, uint16x8_t a)
{ for (int i = 0; i < 4; i++) acc.v[i] += (uint32_t)a.v[2 * i] + a.v[2 * i + 1]; return acc; }
static inline uint32_t vaddvq_u32(uint32x4_t a) { return a.v[0] + a.v[1] + a.v[2] + a.v[3]; }

static inline uint32x4_t vreinterpretq_u32_s32(int32x4_t a)
{ uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (uint32_t)a.v[i]; return r; }
static inline int32x4_t vreinterpretq_s32_u32(uint32x4_t a)
{ int32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (int32_t)a.v[i]; return r; }
static inline int32x4_t vorrq_s32(int32x4_t a, int32x4_t b)
{ int32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[i] | b.v[i]; return r; }
static inline int32x4_t veorq_s32(int32x4_t a, int32x4_t b)
{ int32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[i] ^ b.v[i]; return r; }
static inline int32x4_t vaddq_s32(int32x4_t a, int32x4_t b)
{ int32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (int32_t)((uint32_t)a.v[i] + (uint32_t)b.v[i]); return r; }
static inline uint32x4_t vorrq_u32(uint32x4_t a, uint32x4_t b)
{ uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[i] | b.v[i]; return r; }
static inline uint32x4_t vandq_u32(uint32x4_t a, uint32x4_t b)
{ uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[i] & b.v[i]; return r; }
static inline uint32x4_t vcltq_u32(uint32x4_t a, uint32x4_t b)
{ uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[i] < b.v[i] ? 0xffffffffu : 0u; return r; }
static inline uint32x4_t vclzq_u32(uint32x4_t a)
{ uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[i] ? (uint32_t)__builtin_clz(a.v[i]) : 32u; return r; }
static inline int32x4_t n3e_shrq_s32(int32x4_t a, int n)   /* n in 1..32: arithmetic */
{ int32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = n >= 32 ? (a.v[i] >> 31) : (a.v[i] >> n); return r; }
#define vshrq_n_s32(a, n) n3e_shrq_s32((a), (n))
static inline uint32x4_t n3e_shlq_n_u32(uint32x4_t a, int n)
{ uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[i] << n; return r; }
#define vshlq_n_u32(a, n) n3e_shlq_n_u32((a), (n))
/* SSHL: signed count from the low byte of each lane; negative = arithmetic shift right */
static inline int32x4_t vshlq_s32(int32x4_t a, int32x4_t b)
{
    int32x4_t r;
    for (int i = 0; i < 4; i++) {
        const int s = (int8_t)(b.v[i] & 0xff);
        if (s >= 32)       r.v[i] = 0;
        else if (s >= 0)   r.v[i] = (int32_t)((uint32_t)a.v[i] << s);
        else if (s <= -32) r.v[i] = a.v[i] >> 31;
        else               r.v[i] = a.v[i] >> -s;
    }
    return r;
}
static inline uint16x4_t vmovn_u32(uint32x4_t a)
{ uint16x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (uint16_t)a.v[i]; return r; }

#endif /* TEST_NEON_EMUL_H */
