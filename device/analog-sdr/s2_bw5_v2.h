/* SPDX-License-Identifier: GPL-3.0-or-later */
/* s2_bw5_v2.h - opt-in read-loop rules for the 20 MHz ring (bw=5, 30.72 MSPS, one antenna) of s2_ap_hook.c.
 *
 * Off unless the daemon sets FM flag BW5V2_FM_FLAG in a3 of CMD_IQ_FIELD_FM, which it does only for a hook that
 * reports ODJI_CAP_BW5_V2 and only with /data/local/tmp/odji/exp_bw5_v2 (or analog.cmd set-bw5-v2 1). Without
 * the flag the hook runs the shipped loop unchanged.
 *
 * Why (tools/overnight/sim_bw5_ring.py, docs/overnight/2026-12-20-analog-limits-report.md):
 * at x2 the reader is always caught up (jobs of ~512 outputs, CP at ~63 %), and the shipped 25-tick yield
 * fires right after a tick edge, so it sleeps nearly a whole tick with ~24 us of data already waiting. That
 * lands at 1.0 ms + 24 us + the wake latency, against a snap threshold of 1.033 ms (ring_snap_short): ~9 us
 * of room. About one yield in ten snaps, ~4 lost blocks per second whatever the request length.
 *
 * v2 rules (32-bit integer math, freestanding):
 *  1. Sleep only on a low backlog. From tick BW5V2_YIELD_EVERY - BW5V2_YIELD_EARLY on, the 1-tick yield waits
 *     for a backlog of at most BW5V2_YIELD_LOW; at BW5V2_YIELD_EVERY it is due whatever the backlog (the AP soft
 *     watchdog needs it, s2_ap_hook.c), after a guard snap down to BW5V2_YIELD_LOW if the backlog is above
 *     bw5v2_yield_guard(). The gap between two yields never exceeds that of the shipped loop.
 *  2. Snap later. With no sleep above the low backlog, the snap threshold only has to keep one tick of drain
 *     margin: ring_snap_short_v2() = ring - 2 chunks - 1/2 tick (311,296 B, 1.267 ms for 0x8a000), which leaves
 *     ring - threshold = 1.033 ms before the writer can reach the oldest unread byte while the reader drains,
 *     and (threshold - BW5V2_YIELD_LOW - 1 tick) = 200 us of wake latency after a yield.
 *  3. Measure the rate again after a cold arm that gave no rate class (antenna change, docs section 34.7): up to
 *     BW5V2_PROBES probes of 3 ms before 0xe0000006.
 *  4. The 512-word gain template sweep runs in BW5V2_SWEEP_STEP-word pieces inside the request, each on a low
 *     backlog, instead of in one piece before the warm resume, where it added to the start lag.
 *  5. After a wait for a free TX slot (whole ticks), poll and snap again before reading: the ring holds 2.30 ms,
 *     so one tick on top of a backlog at the threshold is within ~30 us of a lap and two ticks lap silently.
 */
#ifndef S2_BW5_V2_H
#define S2_BW5_V2_H

#include <stdint.h>
#include "s2_ring_snap.h"

#define BW5V2_FM_FLAG     0x10000u  /* a3 bit 16 of CMD_IQ_FIELD_FM (bit 15 is N3_FAST_REQUEST in bench builds) */
#define BW5V2_TICK_B      245760u   /* ring bytes in one 1 ms tick: 30.72 MSPS x 8 B */
#define BW5V2_YIELD_EVERY 25u       /* ticks: the shipped limit, never stretched */
#define BW5V2_YIELD_EARLY 5u        /* the yield may come this many ticks early, on a low backlog */
#define BW5V2_YIELD_LOW   16384u    /* ring bytes (1,024 outputs, 67 us): sleeping is safe at or below this */
#define BW5V2_PROBES      3u        /* rate probes after a cold arm before 0xe0000006 */
#define BW5V2_SWEEP_STEP  64u       /* gain template words per piece */

/* Snap threshold of the short ring under rule 2. */
static inline uint32_t ring_snap_short_v2(uint32_t ring_len)
{
    return ring_len - 2u * (RING_SHORT_CHUNK << 4) - (BW5V2_TICK_B >> 1);
}

/* Highest backlog at which a forced 1-tick sleep keeps two chunks of margin to the writer. */
static inline uint32_t bw5v2_yield_guard(uint32_t ring_len)
{
    return ring_len - BW5V2_TICK_B - 2u * (RING_SHORT_CHUNK << 4);
}

/* Ring bytes between the reader and a fresh write offset (both 32-byte aligned offsets into the ring). */
static inline uint32_t bw5v2_backlog(uint32_t wr_off, uint32_t rd_off, uint32_t ring_len)
{
    return (wr_off >= rd_off) ? (wr_off - rd_off) : (ring_len - rd_off + wr_off);
}

#define BW5V2_RUN       0u  /* read on */
#define BW5V2_YIELD     1u  /* VTASK_DELAY(1) now */
#define BW5V2_YIELD_DUE 2u  /* yield at the top of the loop, after the guard snap */
#define BW5V2_SWEEP     3u  /* one piece of the gain template sweep */

/* What to do after a chunk: since = ticks since the last yield, backlog = fresh ring bytes unread. */
static inline uint32_t bw5v2_after_chunk(uint32_t since, uint32_t backlog, uint32_t sweep_left)
{
    if (since >= BW5V2_YIELD_EVERY - BW5V2_YIELD_EARLY && backlog <= BW5V2_YIELD_LOW) return BW5V2_YIELD;
    if (since >= BW5V2_YIELD_EVERY) return BW5V2_YIELD_DUE;
    if (sweep_left != 0u && backlog <= BW5V2_YIELD_LOW) return BW5V2_SWEEP;
    return BW5V2_RUN;
}

/* Rule 3: probe again after attempt `done` (1-based) gave rate class `cls`? */
static inline int bw5v2_probe_again(uint32_t cls, uint32_t done)
{
    return cls == 0u && done < BW5V2_PROBES;
}

#endif /* S2_BW5_V2_H */
