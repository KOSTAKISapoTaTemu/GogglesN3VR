/* SPDX-License-Identifier: GPL-3.0-or-later */
/* s2_ring_snap.h - RXDFE capture ring overrun snap arithmetic for s2_ap_hook.c.
 *
 * When the reader falls more than snap_at behind the DMA writer, the hook skips
 * ahead and marks the skipped span like a 6 ms O4 seize so the gap filler emits
 * matching markers. The G3 ring (1,265,664 B) always fits the fixed 737,280 B
 * (6.000 ms at 8 B/sample, 3.000 ms with dup2) skip. N3's ring is 0xcc000
 * (835,584 B): its snap point is capped to 573,440 B (dup2: 311,296 B), so a fixed
 * 737,280 B skip moved the reader past the writer, i.e. backwards by up to
 * 163,840 B, and underflowed `avail` (2026-12-14 audit P0-6).
 *
 * Freestanding: 32-bit integer math only (no libgcc 64-bit division on the M7).
 */
#ifndef S2_RING_SNAP_H
#define S2_RING_SNAP_H

#include <stdint.h>

#define RING_SNAP_SEIZE_BYTES 737280u /* 6.000 ms at 8 B/sample (3.000 ms at 16 B/sample) */
#define RING_SNAP_ALIGN       768u    /* lcm of every packer granule (32..192 B) and 256 B */

/* Reader lag (bytes) above which the hook snaps forward. */
static inline uint32_t ring_snap_threshold(uint32_t ring_len, uint32_t samp_shift)
{
    /* above 6 ms + 4096 samples (latency cap), never past the 2.1 ms lap margin */
    uint32_t snap_at = RING_SNAP_SEIZE_BYTES + (4096u << samp_shift);
    uint32_t lap = 32768u << samp_shift;
    if (lap < ring_len && snap_at > ring_len - lap) snap_at = ring_len - lap;
    return snap_at;
}

/* Short ring: the 20 MHz ring (0x8a000) at 16 B/sample fills in 2.3 ms, so the normal 2.1 ms lap
 * margin would leave 0.17 ms of usable backlog. With chunks capped to RING_SHORT_CHUNK output
 * samples the reader needs one chunk plus one 1 ms tick of yield between polls; the rest
 * (253,952 B, 1.03 ms) is the jitter this path tolerates before it skips ahead. */
#define RING_SHORT_CHUNK 4096u
static inline uint32_t ring_snap_short(uint32_t ring_len)
{
    return ring_len - (RING_SHORT_CHUNK << 4) - 245760u;
}

/* Bytes to skip: at most one seize, always leaving `keep` bytes unread so the
 * reader stays behind the writer, aligned to every packer granule. */
static inline uint32_t ring_snap_skip(uint32_t avail, uint32_t keep)
{
    uint32_t skip = (avail > keep) ? (avail - keep) : 0u;
    if (skip > RING_SNAP_SEIZE_BYTES) skip = RING_SNAP_SEIZE_BYTES;
    return skip - (skip % RING_SNAP_ALIGN);
}

/* Output bytes the gap filler must emit for `skip` ring bytes, pro rata to the
 * nominal 6 ms fill (fill_nom >> dup2 for a full RING_SNAP_SEIZE_BYTES skip).
 * skip / 256 <= 2880 and fill_nom <= 92160, so the product fits in 32 bits. */
static inline uint32_t ring_snap_fill(uint32_t skip, uint32_t fill_nom, uint32_t dup2)
{
    uint32_t full = fill_nom >> dup2;
    uint32_t fill = (full * (skip >> 8)) / (RING_SNAP_SEIZE_BYTES >> 8);
    return fill & ~3u;
}

#endif /* S2_RING_SNAP_H */
