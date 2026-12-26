/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n3_log_ring.h - hands log lines from one real-time thread to the background thread.
 *
 * The log is a file on /data. A write there can wait for the disk (analog-n3 032e1bb measured up to 147 ms),
 * and the video or USB thread would wait with it. Here the writer only copies the line and never waits: when
 * the ring is full the line is dropped and counted. One writer and one reader per ring. */
#ifndef N3_LOG_RING_H
#define N3_LOG_RING_H

#define N3_LOG_RING_SZ 16384u         /* power of two; a [perf] line is under 600 bytes every 2 s */

typedef struct {
    char     b[N3_LOG_RING_SZ];
    unsigned wr, rd;                  /* bytes written and read so far; they wrap at 2^32 */
    unsigned drops;                   /* lines that did not fit */
} n3_log_ring;

/* Writer: the whole line or nothing. Returns 1 if it went in. */
static inline int n3_log_put(n3_log_ring *r, const char *s, unsigned n)
{
    const unsigned wr = r->wr, used = wr - __atomic_load_n(&r->rd, __ATOMIC_ACQUIRE);
    if (n > N3_LOG_RING_SZ - used) {
        __atomic_fetch_add(&r->drops, 1u, __ATOMIC_RELAXED);
        return 0;
    }
    for (unsigned i = 0; i < n; i++) r->b[(wr + i) % N3_LOG_RING_SZ] = s[i];
    __atomic_store_n(&r->wr, wr + n, __ATOMIC_RELEASE);
    return 1;
}

/* Reader: the bytes that are ready, up to the end of the buffer. Give them back with n3_log_take. */
static inline unsigned n3_log_peek(n3_log_ring *r, const char **p)
{
    const unsigned rd = r->rd, at = rd % N3_LOG_RING_SZ;
    const unsigned n = __atomic_load_n(&r->wr, __ATOMIC_ACQUIRE) - rd;
    *p = r->b + at;
    return n < N3_LOG_RING_SZ - at ? n : N3_LOG_RING_SZ - at;
}

static inline void n3_log_take(n3_log_ring *r, unsigned n)
{
    __atomic_store_n(&r->rd, r->rd + n, __ATOMIC_RELEASE);
}
#endif
