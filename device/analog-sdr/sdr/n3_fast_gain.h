/* SPDX-License-Identifier: GPL-3.0-or-later
 * Bench only. Both peers must explicitly opt in. The production AP and
 * daemon retain the original 16-bit mean and userspace AGC protocol. */
#ifndef N3_FAST_GAIN_H
#define N3_FAST_GAIN_H
#include <stdint.h>
#define N3_FAST_REQUEST 0x8000u
#define N3_FAST_ACK 0x80000000u
#define N3_FAST_ERROR 15u

typedef struct {
    uint32_t quiet_samples;
    uint8_t index, failed;
} n3_gain_state;

/* The 15.36 MS/s sample clock also covers partial slots and ring wraps.
 * Attack by about 3 LUT steps. Release one step after 16 ms continuously
 * quiet and every 2 ms thereafter. Actual dB per index needs bench data. */
static inline unsigned n3_gain_target(n3_gain_state *s, unsigned peak,
                                      unsigned samples, unsigned full_scale)
{
    const unsigned dwell = 245760, interval = 30720;
    unsigned idx = s->index;
    if (s->failed) return idx;
    if (peak * 4 >= full_scale * 3) {
        s->quiet_samples = 0;
        return idx > 3 ? idx - 3 : 0;
    }
    if (peak * 8 >= full_scale || !peak) {
        s->quiet_samples = 0;
    } else if (idx < 13) {
        s->quiet_samples += samples;
        if (s->quiet_samples >= dwell) {
            s->quiet_samples -= interval;
            return idx + 1;
        }
    }
    return idx;
}

static inline uint32_t n3_gain_reply(const n3_gain_state *s, unsigned mean)
{
    unsigned code = s->failed ? N3_FAST_ERROR : s->index;
    return N3_FAST_ACK | (code << 27) | ((mean > 2047 ? 2047 : mean) << 16);
}
#endif
