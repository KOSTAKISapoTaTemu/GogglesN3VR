/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_neon_shim.h - host tests only: a plain C model of the AArch64 NEON intrinsics that cvbs_yuv_neon.h uses
 * (lane-by-lane, as the Arm ARM defines them), so the vector kernels run against their scalar references on x86.
 * Never included by the decoder itself. */
#ifndef TEST_NEON_SHIM_H
#define TEST_NEON_SHIM_H

#include <stdint.h>

typedef struct { uint8_t v[16]; } uint8x16_t;
typedef struct { uint8_t v[8]; } uint8x8_t;
typedef struct { uint16_t v[8]; } uint16x8_t;
typedef struct { int16_t v[8]; } int16x8_t;
typedef struct { int16x8_t val[2]; } int16x8x2_t;
typedef struct { uint8x16_t val[4]; } uint8x16x4_t;

#define SHIM_MAP(T, n, expr) do { for (int i_ = 0; i_ < (n); i_++) r.v[i_] = (expr); } while (0)

static inline uint8x16_t vld1q_u8(const uint8_t *p) { uint8x16_t r; SHIM_MAP(r, 16, p[i_]); return r; }
static inline void vst1q_u8(uint8_t *p, uint8x16_t a) { for (int i = 0; i < 16; i++) p[i] = a.v[i]; }
static inline uint8x8_t vld1_u8(const uint8_t *p) { uint8x8_t r; SHIM_MAP(r, 8, p[i_]); return r; }
static inline void vst1_u8(uint8_t *p, uint8x8_t a) { for (int i = 0; i < 8; i++) p[i] = a.v[i]; }
static inline int16x8_t vld1q_s16(const int16_t *p) { int16x8_t r; SHIM_MAP(r, 8, p[i_]); return r; }
static inline void vst1q_s16(int16_t *p, int16x8_t a) { for (int i = 0; i < 8; i++) p[i] = a.v[i]; }
static inline int16x8x2_t vld2q_s16(const int16_t *p)
{
    int16x8x2_t r;
    for (int i = 0; i < 8; i++) { r.val[0].v[i] = p[2 * i]; r.val[1].v[i] = p[2 * i + 1]; }
    return r;
}

static inline uint8x8_t vget_low_u8(uint8x16_t a) { uint8x8_t r; SHIM_MAP(r, 8, a.v[i_]); return r; }
static inline uint8x8_t vget_high_u8(uint8x16_t a) { uint8x8_t r; SHIM_MAP(r, 8, a.v[i_ + 8]); return r; }
static inline uint8x16_t vcombine_u8(uint8x8_t lo, uint8x8_t hi)
{
    uint8x16_t r;
    for (int i = 0; i < 8; i++) { r.v[i] = lo.v[i]; r.v[i + 8] = hi.v[i]; }
    return r;
}
static inline uint8x16_t vdupq_n_u8(uint8_t x) { uint8x16_t r; SHIM_MAP(r, 16, x); return r; }
static inline uint16x8_t vdupq_n_u16(uint16_t x) { uint16x8_t r; SHIM_MAP(r, 8, x); return r; }
static inline int16x8_t vdupq_n_s16(int16_t x) { int16x8_t r; SHIM_MAP(r, 8, x); return r; }
static inline int16x8_t vreinterpretq_s16_u16(uint16x8_t a) { int16x8_t r; SHIM_MAP(r, 8, (int16_t)a.v[i_]); return r; }

/* u8 */
static inline uint8x16_t vsubq_u8(uint8x16_t a, uint8x16_t b) { uint8x16_t r; SHIM_MAP(r, 16, (uint8_t)(a.v[i_] - b.v[i_])); return r; }
static inline uint8x16_t vrhaddq_u8(uint8x16_t a, uint8x16_t b) { uint8x16_t r; SHIM_MAP(r, 16, (uint8_t)((a.v[i_] + b.v[i_] + 1) >> 1)); return r; }
static inline uint8x16_t vbslq_u8(uint8x16_t m, uint8x16_t a, uint8x16_t b)
{
    uint8x16_t r;
    SHIM_MAP(r, 16, (uint8_t)((m.v[i_] & a.v[i_]) | (~m.v[i_] & b.v[i_])));
    return r;
}
static inline uint8x16_t vqtbl4q_u8(uint8x16x4_t t, uint8x16_t idx)
{
    uint8x16_t r;
    SHIM_MAP(r, 16, idx.v[i_] < 64 ? t.val[idx.v[i_] >> 4].v[idx.v[i_] & 15] : 0);
    return r;
}
static inline uint8x16_t vqtbx4q_u8(uint8x16_t a, uint8x16x4_t t, uint8x16_t idx)
{
    uint8x16_t r;
    SHIM_MAP(r, 16, idx.v[i_] < 64 ? t.val[idx.v[i_] >> 4].v[idx.v[i_] & 15] : a.v[i_]);
    return r;
}

/* widening u8 -> u16 */
static inline uint16x8_t vmovl_u8(uint8x8_t a) { uint16x8_t r; SHIM_MAP(r, 8, a.v[i_]); return r; }
static inline uint16x8_t vsubl_u8(uint8x8_t a, uint8x8_t b) { uint16x8_t r; SHIM_MAP(r, 8, (uint16_t)(a.v[i_] - b.v[i_])); return r; }
static inline uint16x8_t vsubl_high_u8(uint8x16_t a, uint8x16_t b) { return vsubl_u8(vget_high_u8(a), vget_high_u8(b)); }
static inline uint16x8_t vabdl_u8(uint8x8_t a, uint8x8_t b)
{
    uint16x8_t r;
    SHIM_MAP(r, 8, (uint16_t)(a.v[i_] > b.v[i_] ? a.v[i_] - b.v[i_] : b.v[i_] - a.v[i_]));
    return r;
}
static inline uint16x8_t vabdl_high_u8(uint8x16_t a, uint8x16_t b) { return vabdl_u8(vget_high_u8(a), vget_high_u8(b)); }

/* u16 */
static inline uint16x8_t vaddq_u16(uint16x8_t a, uint16x8_t b) { uint16x8_t r; SHIM_MAP(r, 8, (uint16_t)(a.v[i_] + b.v[i_])); return r; }
static inline uint16x8_t vminq_u16(uint16x8_t a, uint16x8_t b) { uint16x8_t r; SHIM_MAP(r, 8, a.v[i_] < b.v[i_] ? a.v[i_] : b.v[i_]); return r; }
static inline uint16x8_t vcltq_u16(uint16x8_t a, uint16x8_t b) { uint16x8_t r; SHIM_MAP(r, 8, a.v[i_] < b.v[i_] ? 0xffffu : 0u); return r; }
static inline uint8x8_t vmovn_u16(uint16x8_t a) { uint8x8_t r; SHIM_MAP(r, 8, (uint8_t)a.v[i_]); return r; }

/* s16 (wrapping like the hardware; vqdmulh saturates) */
static inline int16x8_t vaddq_s16(int16x8_t a, int16x8_t b) { int16x8_t r; SHIM_MAP(r, 8, (int16_t)(uint16_t)(a.v[i_] + b.v[i_])); return r; }
static inline int16x8_t vsubq_s16(int16x8_t a, int16x8_t b) { int16x8_t r; SHIM_MAP(r, 8, (int16_t)(uint16_t)(a.v[i_] - b.v[i_])); return r; }
static inline int16x8_t vmulq_s16(int16x8_t a, int16x8_t b) { int16x8_t r; SHIM_MAP(r, 8, (int16_t)(uint16_t)(a.v[i_] * b.v[i_])); return r; }
static inline int16x8_t vabsq_s16(int16x8_t a) { int16x8_t r; SHIM_MAP(r, 8, (int16_t)(uint16_t)(a.v[i_] < 0 ? -a.v[i_] : a.v[i_])); return r; }
static inline int16x8_t vminq_s16(int16x8_t a, int16x8_t b) { int16x8_t r; SHIM_MAP(r, 8, a.v[i_] < b.v[i_] ? a.v[i_] : b.v[i_]); return r; }
static inline int16x8_t vmaxq_s16(int16x8_t a, int16x8_t b) { int16x8_t r; SHIM_MAP(r, 8, a.v[i_] > b.v[i_] ? a.v[i_] : b.v[i_]); return r; }
static inline int16x8_t vshrq_n_s16(int16x8_t a, int n) { int16x8_t r; SHIM_MAP(r, 8, (int16_t)(a.v[i_] >> n)); return r; }
static inline int16x8_t vmulq_n_s16(int16x8_t a, int16_t b) { int16x8_t r; SHIM_MAP(r, 8, (int16_t)(uint16_t)(a.v[i_] * b)); return r; }
static inline int16x8_t vqdmulhq_n_s16(int16x8_t a, int16_t b)
{
    int16x8_t r;
    for (int i = 0; i < 8; i++) {
        int64_t p = (2 * (int64_t)a.v[i] * b) >> 16;
        r.v[i] = (int16_t)(p > 32767 ? 32767 : (p < -32768 ? -32768 : p));
    }
    return r;
}
static inline uint8x8_t vqmovun_s16(int16x8_t a) { uint8x8_t r; SHIM_MAP(r, 8, (uint8_t)(a.v[i_] < 0 ? 0 : (a.v[i_] > 255 ? 255 : a.v[i_]))); return r; }

/* chroma_smooth kernels (cs_vert_row_neon, cs_core_row_neon) */
typedef struct { int16_t v[4]; } int16x4_t;
typedef struct { int32_t v[4]; } int32x4_t;
static inline uint8x16_t vabdq_u8(uint8x16_t a, uint8x16_t b)
{
    uint8x16_t r;
    SHIM_MAP(r, 16, (uint8_t)(a.v[i_] > b.v[i_] ? a.v[i_] - b.v[i_] : b.v[i_] - a.v[i_]));
    return r;
}
static inline uint16x8_t vpaddlq_u8(uint8x16_t a) { uint16x8_t r; SHIM_MAP(r, 8, (uint16_t)(a.v[2 * i_] + a.v[2 * i_ + 1])); return r; }
static inline uint16x8_t vaddl_u8(uint8x8_t a, uint8x8_t b) { uint16x8_t r; SHIM_MAP(r, 8, (uint16_t)(a.v[i_] + b.v[i_])); return r; }
static inline uint16x8_t vmull_u8(uint8x8_t a, uint8x8_t b) { uint16x8_t r; SHIM_MAP(r, 8, (uint16_t)(a.v[i_] * b.v[i_])); return r; }
static inline uint16x8_t vmlal_u8(uint16x8_t a, uint8x8_t b, uint8x8_t c) { uint16x8_t r; SHIM_MAP(r, 8, (uint16_t)(a.v[i_] + b.v[i_] * c.v[i_])); return r; }
static inline uint16x8_t vshrq_n_u16(uint16x8_t a, int n) { uint16x8_t r; SHIM_MAP(r, 8, (uint16_t)(a.v[i_] >> n)); return r; }
static inline uint16x8_t vbslq_u16(uint16x8_t m, uint16x8_t a, uint16x8_t b)
{
    uint16x8_t r;
    SHIM_MAP(r, 8, (uint16_t)((m.v[i_] & a.v[i_]) | (~m.v[i_] & b.v[i_])));
    return r;
}
static inline void vst1q_u16(uint16_t *p, uint16x8_t a) { for (int i = 0; i < 8; i++) p[i] = a.v[i]; }
static inline int16x8_t veorq_s16(int16x8_t a, int16x8_t b) { int16x8_t r; SHIM_MAP(r, 8, (int16_t)(a.v[i_] ^ b.v[i_])); return r; }
/* rounding shift: the sum is formed wider than 16 bits (no overflow), as SRSHR does */
static inline int16x8_t vrshrq_n_s16(int16x8_t a, int n) { int16x8_t r; SHIM_MAP(r, 8, (int16_t)(((int32_t)a.v[i_] + (1 << (n - 1))) >> n)); return r; }
static inline int16x4_t vget_low_s16(int16x8_t a) { int16x4_t r; SHIM_MAP(r, 4, a.v[i_]); return r; }
static inline int16x4_t vget_high_s16(int16x8_t a) { int16x4_t r; SHIM_MAP(r, 4, a.v[i_ + 4]); return r; }
static inline int16x8_t vcombine_s16(int16x4_t lo, int16x4_t hi)
{
    int16x8_t r;
    for (int i = 0; i < 4; i++) { r.v[i] = lo.v[i]; r.v[i + 4] = hi.v[i]; }
    return r;
}
static inline int32x4_t vmull_s16(int16x4_t a, int16x4_t b) { int32x4_t r; SHIM_MAP(r, 4, (int32_t)a.v[i_] * b.v[i_]); return r; }
static inline int32x4_t vaddq_s32(int32x4_t a, int32x4_t b) { int32x4_t r; SHIM_MAP(r, 4, (int32_t)((uint32_t)a.v[i_] + (uint32_t)b.v[i_])); return r; }
static inline int32x4_t vdupq_n_s32(int32_t x) { int32x4_t r; SHIM_MAP(r, 4, x); return r; }
static inline int32x4_t vshrq_n_s32(int32x4_t a, int n) { int32x4_t r; SHIM_MAP(r, 4, a.v[i_] >> n); return r; }
static inline int16x4_t vmovn_s32(int32x4_t a) { int16x4_t r; SHIM_MAP(r, 4, (int16_t)(uint16_t)(uint32_t)a.v[i_]); return r; }

#undef SHIM_MAP
#endif
