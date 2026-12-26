/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * n3_mrc4_iq.h — Fixed-point coherent 4-antenna Maximal-Ratio Combining (MRC)
 * outputting combined 8-bit complex baseband I/Q (interleaved int8 I, int8 Q).
 *
 * Shared between the Sparrow2 CP Cortex-M7 hook (-nostdlib) and host unit tests.
 *
 * Input: 16-byte IQ8X4 ring slots (bytes 8..15 carry lag-0 aligned
 *   w0 = [I0, Q0, I1, Q1], w1 = [I2, Q2, I3, Q3] as signed int8).
 * Per-chain negated DC offsets come from quad_dc_probe() packed as int16x2:
 *   dc_w[0] = -(dcI0, dcI1), dc_w[1] = -(dcQ0, dcQ1),
 *   dc_w[2] = -(dcI2, dcI3), dc_w[3] = -(dcQ2, dcQ3).
 *
 * Coherent combining math (Brennan 1959):
 *   1. Estimate smoothed per-chain power P[c] = E[|z_c|^2] on strided probes.
 *   2. Choose reference chain ref = argmax_c P[c]. Another chain becomes the reference
 *      only once its power is over 2x the current one (3 dB hysteresis): each
 *      switch re-seeds C[c] and steps the carrier phase of the output.
 *      P[c] uses a 1/16 IIR and C[c] a 1/32 IIR (~17 ms at one update per
 *      533 us), so one update moves a weight's phase by well under a degree
 *      instead of producing an FM spike on H-sync or the colour burst.
 *   3. Estimate smoothed cross-correlation C[c] = E[z_ref * conj(z_c)].
 *      Multiplying z_c by W[c] = C[c] / norm aligns z_c's carrier phase to z_ref
 *      and weights it proportionally to its SNR.
 *   4. Normalize sum_c |W[c]| = 256 (Q8) so combined output stays on the same
 *      int8 dynamic range as the input chains without clipping.
 */
#ifndef N3_MRC4_IQ_H
#define N3_MRC4_IQ_H

#include <stdint.h>

typedef struct {
    int32_t  pwr[4];     /* smoothed per-chain signal power */
    int32_t  cr[4];      /* smoothed Re(z_ref * conj(z_c)) */
    int32_t  ci[4];      /* smoothed Im(z_ref * conj(z_c)) */
    uint32_t wr[2];      /* packed int16x2 Q8 real weights: [Wr0, Wr1], [Wr2, Wr3] */
    uint32_t wi[2];      /* packed int16x2 Q8 imag weights: [Wi0, Wi1], [Wi2, Wi3] */
    uint32_t ref;        /* active reference chain (0..3) */
    uint32_t seeded;     /* 0 until first block updates weights */
} n3_mrc4_state_t;

static inline void n3_mrc4_reset(n3_mrc4_state_t *st)
{
    for (uint32_t i = 0u; i < 4u; i++) {
        st->pwr[i] = 0;
        st->cr[i]  = 0;
        st->ci[i]  = 0;
    }
    st->wr[0]  = 0x00000100u; /* chain 0 = 1.0 (256 in Q8) until seeded */
    st->wr[1]  = 0u;
    st->wi[0]  = 0u;
    st->wi[1]  = 0u;
    st->ref    = 0u;
    st->seeded = 0u;
}

static inline int32_t n3_mrc4_abs32(int32_t v)
{
    return v < 0 ? -v : v;
}

static inline uint32_t n3_mrc4_pack16(int32_t lo, int32_t hi)
{
    return ((uint32_t)(uint16_t)(int16_t)lo) | (((uint32_t)(uint16_t)(int16_t)hi) << 16);
}

static inline int8_t n3_mrc4_sat8(int32_t v)
{
    if (v > 127)  return 127;
    if (v < -128) return -128;
    return (int8_t)v;
}

/* One IQ8X4 slot (words 2..3 at s) plus the negated DC nd = {ndI0..3, ndQ0..3} -> v = {I0..I3, Q0..Q3}.
 * Not inlined: both passes over the probe copy share it (the AP hook's ITCM is 24 KiB). */
static __attribute__((noinline)) void n3_mrc4_probe(const uint32_t *s, const int32_t nd[8], int32_t v[8])
{
    const uint32_t w0 = s[0], w1 = s[1];
    v[0] = (int8_t)(w0)       + nd[0];
    v[1] = (int8_t)(w0 >> 16) + nd[1];
    v[2] = (int8_t)(w1)       + nd[2];
    v[3] = (int8_t)(w1 >> 16) + nd[3];
    v[4] = (int8_t)(w0 >> 8)  + nd[4];
    v[5] = (int8_t)(w0 >> 24) + nd[5];
    v[6] = (int8_t)(w1 >> 8)  + nd[6];
    v[7] = (int8_t)(w1 >> 24) + nd[7];
}

/* Probes per weight update. The AP hook reads src from uncached SHARERAM, so each probe slot is read exactly once
 * (2 words into a 192 B stack copy) and both passes below read the copy. */
#define N3_MRC4_PROBES 24u

/* Update coherent MRC weights from N3_MRC4_PROBES strided IQ8X4 probes across [0, n_slots).
 * slot_words = 4 (16 B per IQ8X4 slot). Sums are unshifted (weak chains keep their low bits; the weights are
 * ratios, so only the norm < 16 floor sees the scale). Worst case |v| <= 255: 24 * 2 * 255^2 = 3.1e6 per sum,
 * x3 in the smoothing, far inside int32. */
static inline void n3_mrc4_update_weights(
    n3_mrc4_state_t *st, const uint32_t *src, uint32_t n_slots,
    const uint32_t dc_w[4], int cold_seed)
{
    if (n_slots == 0u) return;
    /* Unpack per-chain negated DC offsets into signed int32: nd[0..3] = I0..I3, nd[4..7] = Q0..Q3 */
    int32_t nd[8];
    for (uint32_t c = 0u; c < 4u; c++) {
        const uint32_t sh = (c & 1u) << 4;
        nd[c]      = (int16_t)(dc_w[c & 2u] >> sh);
        nd[4u + c] = (int16_t)(dc_w[(c & 2u) + 1u] >> sh);
    }
    int32_t v[8];

    /* Up to N3_MRC4_PROBES evenly-spaced probe slots across the chunk: the only reads of src */
    uint32_t step = n_slots / N3_MRC4_PROBES;
    if (step == 0u) step = 1u;
    uint32_t n_probes = n_slots / step;
    if (n_probes > N3_MRC4_PROBES) n_probes = N3_MRC4_PROBES;
    uint32_t pw[2u * N3_MRC4_PROBES];

    /* No aggregate initializers here or below: in the -nostdlib M7 hooks GCC turns them into memset calls. */
    int32_t p_acc[4], cr_acc[4], ci_acc[4];
    for (uint32_t c = 0u; c < 4u; c++) {
        p_acc[c] = 0;
        cr_acc[c] = 0;
        ci_acc[c] = 0;
    }

    /* Pass 1: copy each probe slot out of src once, then per-chain power from the copy */
    for (uint32_t k = 0u; k < n_probes; k++) {
        const uint32_t *s = src + (k * step) * 4u + 2u;
        pw[2u * k]      = s[0];
        pw[2u * k + 1u] = s[1];
        n3_mrc4_probe(pw + 2u * k, nd, v);
        for (uint32_t c = 0u; c < 4u; c++) {
            p_acc[c] += v[c] * v[c] + v[4u + c] * v[4u + c];
        }
    }

    const int reset = cold_seed || !st->seeded;
    for (uint32_t c = 0u; c < 4u; c++) {
        st->pwr[c] = reset ? p_acc[c] : (st->pwr[c] + ((p_acc[c] - st->pwr[c]) >> 4));
    }

    /* Select reference chain with 3 dB (2x power) hysteresis to avoid phase-jump chatter */
    uint32_t best = st->ref & 3u;
    int32_t best_p = st->pwr[best];
    int32_t thresh = best_p << 1;
    for (uint32_t c = 0u; c < 4u; c++) {
        if (st->pwr[c] > (reset ? best_p : thresh)) {
            best = c;
            best_p = st->pwr[c];
            thresh = best_p << 1;
        }
    }
    const int ref_changed = reset || (best != st->ref);
    st->ref = best;

    /* Pass 2 (stack copy): cross-correlation z_ref * conj(z_c) */
    for (uint32_t k = 0u; k < n_probes; k++) {
        n3_mrc4_probe(pw + 2u * k, nd, v);
        const int32_t ri = v[best], rq = v[4u + best];
        for (uint32_t c = 0u; c < 4u; c++) {
            cr_acc[c] += ri * v[c] + rq * v[4u + c];
            ci_acc[c] += rq * v[c] - ri * v[4u + c];
        }
    }

    int32_t norm = 0, max_other = 0;
    for (uint32_t c = 0u; c < 4u; c++) {
        st->cr[c] = ref_changed ? cr_acc[c] : (st->cr[c] + ((cr_acc[c] - st->cr[c]) >> 5));
        st->ci[c] = ref_changed ? ci_acc[c] : (st->ci[c] + ((ci_acc[c] - st->ci[c]) >> 5));
        if (c != best) {
            int32_t ar = n3_mrc4_abs32(st->cr[c]);
            int32_t ai = n3_mrc4_abs32(st->ci[c]);
            int32_t mag = (ar > ai) ? (ar + (ai >> 1)) : (ai + (ar >> 1));
            norm += mag;
            if (mag > max_other) max_other = mag;
        }
    }
    /* Reference chain c==best has E|z_ref|^2 = |h_r|^2 + sigma^2 (noise-biased at low SNR).
     * Use the strongest unbiased cross-correlation max_other as its weight when other chains
     * carry signal, falling back to cr[best] only when all other chains are silent. */
    const int32_t ref_w = (max_other > 0) ? max_other : st->cr[best];
    norm += n3_mrc4_abs32(ref_w);

    int32_t wr[4], wi[4];
    if (norm < 16) {
        for (uint32_t c = 0u; c < 4u; c++) {
            wr[c] = (c == best) ? 256 : 0;
            wi[c] = 0;
        }
    } else {
        /* Shift down to keep (cr * 256) inside int32 */
        int32_t div = norm;
        uint32_t sh = 0u;
        while (div > 0x7fffff) { div >>= 1; sh++; }
        for (uint32_t c = 0u; c < 4u; c++) {
            const int32_t rc = (c == best) ? ref_w : st->cr[c];
            wr[c] = ((rc >> sh) * 256) / div;
            wi[c] = (c == best) ? 0 : (((st->ci[c] >> sh) * 256) / div);
        }
    }

    st->wr[0]  = n3_mrc4_pack16(wr[0], wr[1]);
    st->wr[1]  = n3_mrc4_pack16(wr[2], wr[3]);
    st->wi[0]  = n3_mrc4_pack16(wi[0], wi[1]);
    st->wi[1]  = n3_mrc4_pack16(wi[2], wi[3]);
    st->seeded = 1u;
}

/* Reference scalar 15.36 MSPS coherent 4-ant MRC -> interleaved int8 (I, Q). */
static inline void n3_mrc4_combine_15m_ref(
    const n3_mrc4_state_t *st, const uint32_t *src, int8_t *dst_iq,
    uint32_t n_out, const uint32_t dc_w[4])
{
    const int32_t ndi[4] = {
        (int16_t)(dc_w[0] & 0xffffu), (int16_t)(dc_w[0] >> 16),
        (int16_t)(dc_w[2] & 0xffffu), (int16_t)(dc_w[2] >> 16)
    };
    const int32_t ndq[4] = {
        (int16_t)(dc_w[1] & 0xffffu), (int16_t)(dc_w[1] >> 16),
        (int16_t)(dc_w[3] & 0xffffu), (int16_t)(dc_w[3] >> 16)
    };
    const int32_t wr[4] = {
        (int16_t)(st->wr[0] & 0xffffu), (int16_t)(st->wr[0] >> 16),
        (int16_t)(st->wr[1] & 0xffffu), (int16_t)(st->wr[1] >> 16)
    };
    const int32_t wi[4] = {
        (int16_t)(st->wi[0] & 0xffffu), (int16_t)(st->wi[0] >> 16),
        (int16_t)(st->wi[1] & 0xffffu), (int16_t)(st->wi[1] >> 16)
    };
    for (uint32_t k = 0u; k < n_out; k++) {
        const uint32_t w0 = src[k * 4u + 2u];
        const uint32_t w1 = src[k * 4u + 3u];
        const int32_t vi[4] = {
            (int8_t)(w0) + ndi[0], (int8_t)(w0 >> 16) + ndi[1],
            (int8_t)(w1) + ndi[2], (int8_t)(w1 >> 16) + ndi[3]
        };
        const int32_t vq[4] = {
            (int8_t)(w0 >> 8) + ndq[0], (int8_t)(w0 >> 24) + ndq[1],
            (int8_t)(w1 >> 8) + ndq[2], (int8_t)(w1 >> 24) + ndq[3]
        };
        int32_t oi = 0, oq = 0;
        for (uint32_t c = 0u; c < 4u; c++) {
            oi += wr[c] * vi[c] - wi[c] * vq[c];
            oq += wi[c] * vi[c] + wr[c] * vq[c];
        }
        dst_iq[2u * k]      = n3_mrc4_sat8(oi >> 8);
        dst_iq[2u * k + 1u] = n3_mrc4_sat8(oq >> 8);
    }
}

/* Reference scalar 30.72 -> 15.36 MSPS pair-averaged coherent 4-ant MRC -> int8 (I, Q).
 * Consumes 2 * n_out IQ8X4 slots (32 B per output sample). Exact 16-bit pair sum before
 * coherent weighting (zero >>1 quantization loss on low-amplitude samples). */
static inline void n3_mrc4_combine_30m_ref(
    const n3_mrc4_state_t *st, const uint32_t *src, int8_t *dst_iq,
    uint32_t n_out, const uint32_t dc_w[4])
{
    const int32_t ndi2[4] = {
        2 * (int16_t)(dc_w[0] & 0xffffu), 2 * (int16_t)(dc_w[0] >> 16),
        2 * (int16_t)(dc_w[2] & 0xffffu), 2 * (int16_t)(dc_w[2] >> 16)
    };
    const int32_t ndq2[4] = {
        2 * (int16_t)(dc_w[1] & 0xffffu), 2 * (int16_t)(dc_w[1] >> 16),
        2 * (int16_t)(dc_w[3] & 0xffffu), 2 * (int16_t)(dc_w[3] >> 16)
    };
    const int32_t wr[4] = {
        (int16_t)(st->wr[0] & 0xffffu), (int16_t)(st->wr[0] >> 16),
        (int16_t)(st->wr[1] & 0xffffu), (int16_t)(st->wr[1] >> 16)
    };
    const int32_t wi[4] = {
        (int16_t)(st->wi[0] & 0xffffu), (int16_t)(st->wi[0] >> 16),
        (int16_t)(st->wi[1] & 0xffffu), (int16_t)(st->wi[1] >> 16)
    };
    for (uint32_t k = 0u; k < n_out; k++) {
        const uint32_t a0 = src[(2u * k) * 4u + 2u],      a1 = src[(2u * k) * 4u + 3u];
        const uint32_t b0 = src[(2u * k + 1u) * 4u + 2u], b1 = src[(2u * k + 1u) * 4u + 3u];
        const int32_t vi[4] = {
            (int8_t)(a0) + (int8_t)(b0) + ndi2[0],
            (int8_t)(a0 >> 16) + (int8_t)(b0 >> 16) + ndi2[1],
            (int8_t)(a1) + (int8_t)(b1) + ndi2[2],
            (int8_t)(a1 >> 16) + (int8_t)(b1 >> 16) + ndi2[3]
        };
        const int32_t vq[4] = {
            (int8_t)(a0 >> 8) + (int8_t)(b0 >> 8) + ndq2[0],
            (int8_t)(a0 >> 24) + (int8_t)(b0 >> 24) + ndq2[1],
            (int8_t)(a1 >> 8) + (int8_t)(b1 >> 8) + ndq2[2],
            (int8_t)(a1 >> 24) + (int8_t)(b1 >> 24) + ndq2[3]
        };
        int32_t oi = 0, oq = 0;
        for (uint32_t c = 0u; c < 4u; c++) {
            oi += wr[c] * vi[c] - wi[c] * vq[c];
            oq += wi[c] * vi[c] + wr[c] * vq[c];
        }
        dst_iq[2u * k]      = n3_mrc4_sat8(oi >> 9);
        dst_iq[2u * k + 1u] = n3_mrc4_sat8(oq >> 9);
    }
}

#endif /* N3_MRC4_IQ_H */
