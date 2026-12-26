/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n3_path_align.h - give the two DUAL antennas the same ring format (DJI Goggles N3 01.00.0900).
 *
 * The radio measures each antenna's delay at start-up and stores it as a whole number of samples
 * (the "path mode", 2 or 3) plus a 4-tap filter for the rest. When ANT2 and ANT3 get different
 * modes, the dump engine writes 16 bytes a sample instead of 8, which the combiner is too slow for.
 * A delay of 3 with taps (a b c d) is a delay of 2 with taps (0 a b c d), so the mode-3 antenna can
 * move to mode 2. There is no fifth tap: d joins c, which is why only a small d is accepted.
 *
 * Used only after the 16-byte format was seen (path_align_arm), applied before a channel switch
 * (the radio reads the table then), and put back before DJI gets the radio. RAM only.
 * Own code; the sources of the idea and the addresses are in docs/REFERENCES.md.
 */
#ifndef N3_PATH_ALIGN_H
#define N3_PATH_ALIGN_H

#include <stdint.h>

#ifndef PA_RD
#define PA_RD(a)    (*(volatile uint32_t *)(uintptr_t)(a))
#define PA_WR(a, v) (*(volatile uint32_t *)(uintptr_t)(a) = (v))
#endif

/* 5.8 GHz entries. Table: mode in byte 2, taps as 4 x int16 behind it. The measured result, which
 * the firmware copies into the table again: mode in byte 0, 4 x int32 taps, valid word at +0x20. */
#define PA_TABLE(ant)   (0x731d1c04u + (ant) * 0x1cu)
#define PA_RESULT(ant)  (0x73195d60u + (ant) * 0x24u)
#define PA_TABLE_WORDS  3u
#define PA_WORDS        8u      /* table words, then the result's mode and taps */
#define PA_TAP_MAX      511     /* 10-bit signed taps */

/* path_align_t.report, low byte */
enum {
    PA_IDLE = 0u,       /* never needed */
    PA_SAME,            /* both antennas already in one mode */
    PA_MOVED,
    PA_BAD_ENTRY,       /* table entry not calibrated, or an unknown mode */
    PA_BAD_COPY,        /* measured result does not match the table */
    PA_BAD_TAPS,        /* the filter cannot be moved without changing it */
    PA_NO_WRITE         /* a write did not stick; undone */
};

typedef struct {
    uint32_t report;            /* code | ANT2 mode << 8 | ANT3 mode << 16, modes as found */
    uint32_t armed;
    uint32_t ant;               /* moved antenna, 0 = none */
    uint32_t old[PA_WORDS];
    uint32_t now[PA_WORDS];
} path_align_t;

static inline uint32_t pa_addr(uint32_t ant, uint32_t i)
{
    return i < PA_TABLE_WORDS ? PA_TABLE(ant) + 4u * i : PA_RESULT(ant) + 4u * (i - PA_TABLE_WORDS);
}

/* Write words [from, to), last word first: each mode is written after its taps. */
static inline void pa_put(uint32_t ant, const uint32_t *w, uint32_t from, uint32_t to)
{
    for (uint32_t i = to; i-- > from; ) PA_WR(pa_addr(ant, i), w[i]);
}

static inline int pa_holds(uint32_t ant, const uint32_t *w, uint32_t from, uint32_t to)
{
    for (uint32_t i = from; i < to; i++) if (PA_RD(pa_addr(ant, i)) != w[i]) return 0;
    return 1;
}

static inline uint32_t pa_pack(int32_t lo, int32_t hi)
{
    return ((uint32_t)lo & 0xffffu) | ((uint32_t)hi << 16);
}

/* Fill old[] and now[] for one mode-3 antenna; PA_MOVED when the move is sound. */
static inline uint32_t pa_plan(path_align_t *pa, uint32_t ant)
{
    int32_t tap[4], sum = 0;
    for (uint32_t i = 0u; i < PA_WORDS; i++) pa->old[i] = PA_RD(pa_addr(ant, i));
    for (uint32_t i = 0u; i < 4u; i++) {
        tap[i] = (int16_t)(pa->old[1u + (i >> 1)] >> ((i & 1u) * 16u));
        sum += tap[i];
        if ((int32_t)pa->old[PA_TABLE_WORDS + 1u + i] != tap[i]) return PA_BAD_COPY;
    }
    if ((pa->old[PA_TABLE_WORDS] & 0xffu) != 3u || PA_RD(PA_RESULT(ant) + 0x20u) == 0u) return PA_BAD_COPY;

    const int32_t last = tap[2] + tap[3], d = tap[3] < 0 ? -tap[3] : tap[3];
    if (sum < 128 || d * 32 > sum || last > PA_TAP_MAX || last < -PA_TAP_MAX) return PA_BAD_TAPS;

    const int32_t moved[4] = { 0, tap[0], tap[1], last };
    pa->now[0] = (pa->old[0] & 0xff00ffffu) | 0x00020000u;
    pa->now[1] = pa_pack(moved[0], moved[1]);
    pa->now[2] = pa_pack(moved[2], moved[3]);
    pa->now[PA_TABLE_WORDS] = (pa->old[PA_TABLE_WORDS] & 0xffffff00u) | 2u;
    for (uint32_t i = 0u; i < 4u; i++) pa->now[PA_TABLE_WORDS + 1u + i] = (uint32_t)moved[i];
    return PA_MOVED;
}

static inline void path_align_arm(path_align_t *pa) { pa->armed = 1u; }

/* Right before a channel switch. Does nothing unless armed, or when the modes already match. */
static inline void path_align_apply(path_align_t *pa)
{
    if (!pa->armed) return;
    const uint32_t head[2] = { PA_RD(PA_TABLE(2u)), PA_RD(PA_TABLE(3u)) };
    const uint32_t mode[2] = { (head[0] >> 16) & 0xffu, (head[1] >> 16) & 0xffu };
    uint32_t code = PA_SAME;

    for (uint32_t i = 0u; i < 2u; i++)
        if ((head[i] & 0xffffu) != 0u || mode[i] < 2u || mode[i] > 3u) code = PA_BAD_ENTRY;
    if (code == PA_SAME && mode[0] == mode[1] && pa->ant) return;      /* still moved */
    if (code == PA_SAME && mode[0] != mode[1]) {
        const uint32_t ant = mode[0] == 3u ? 2u : 3u;
        pa->ant = 0u;
        code = pa_plan(pa, ant);
        if (code == PA_MOVED) {
            pa_put(ant, pa->now, 0u, PA_WORDS);
            if (pa_holds(ant, pa->now, 0u, PA_WORDS)) {
                pa->ant = ant;
            } else {
                pa_put(ant, pa->old, 0u, PA_WORDS);
                pa->armed = 0u;
                code = PA_NO_WRITE;
            }
        }
    }
    pa->report = code | (mode[0] << 8) | (mode[1] << 16);
}

/* Before DJI gets the radio. A part the radio has measured again since is left as it is. */
static inline void path_align_restore(path_align_t *pa)
{
    if (pa->ant) {
        if (pa_holds(pa->ant, pa->now, 0u, PA_TABLE_WORDS)) pa_put(pa->ant, pa->old, 0u, PA_TABLE_WORDS);
        if (pa_holds(pa->ant, pa->now, PA_TABLE_WORDS, PA_WORDS)) pa_put(pa->ant, pa->old, PA_TABLE_WORDS, PA_WORDS);
    }
    pa->ant = 0u;
    pa->armed = 0u;
}

#endif /* N3_PATH_ALIGN_H */
