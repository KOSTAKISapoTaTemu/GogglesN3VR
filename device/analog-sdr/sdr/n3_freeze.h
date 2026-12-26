/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n3_freeze.h - counts visible pauses of the picture and names the part that was slow.
 *
 * A freeze is more than 100 ms (six fields) between two finished pictures while the stream and the signal were
 * there. The decode worker notes its longest single wait, decode step and picture-file write in between; the
 * longest of them is the cause. The picture file is on the /data disk, so a write to it can wait for the disk
 * (analog-n3 032e1bb: 290-520 ms, twice in 30 min).
 *
 * Not freezes: a lost signal, and restarts of the stream (retune, antenna check, radio recovery), which are
 * counted apart. */
#ifndef N3_FREEZE_H
#define N3_FREEZE_H

#define N3_FREEZE_US  100000ull
#define N3_BLOCKED_US  50000ull       /* a single call this long explains a pause */

enum { N3_FREEZE_NONE, N3_FREEZE_FILE, N3_FREEZE_STREAM, N3_FREEZE_DECODE, N3_FREEZE_OTHER };

typedef struct {
    unsigned long long last;              /* when the last picture was finished, us; 0 = no picture up */
    unsigned long long wait, dec, file;   /* longest single call since then, us */
    int                lost;              /* the signal was lost since then */
    unsigned           count, last_ms, longest_ms, restarts;
} n3_freeze;

static inline void n3_freeze_max(unsigned long long *m, unsigned long long us)
{
    if (us > *m) *m = us;
}

static inline void n3_freeze_clear(n3_freeze *f, unsigned long long last)
{
    f->last = last;
    f->wait = f->dec = f->file = 0;
    f->lost = 0;
}

/* A new stream epoch. */
static inline void n3_freeze_restart(n3_freeze *f)
{
    if (f->last) f->restarts++;
    n3_freeze_clear(f, 0);
}

/* After every finished picture: picture = 1 for video, 0 for static. Returns the cause if a freeze just ended.
 * Clears wait, dec and file for the next one, so copy the struct first to print them. */
static inline int n3_freeze_shown(n3_freeze *f, unsigned long long now, int picture)
{
    int cause = N3_FREEZE_NONE;
    if (f->last && now - f->last > N3_FREEZE_US) {
        unsigned long long top = f->wait;
        cause = N3_FREEZE_STREAM;
        if (f->dec > top)  { top = f->dec;  cause = N3_FREEZE_DECODE; }
        if (f->file > top) { top = f->file; cause = N3_FREEZE_FILE; }
        if (top < N3_BLOCKED_US) cause = f->lost ? N3_FREEZE_NONE : N3_FREEZE_OTHER;
    }
    if (cause) {
        f->count++;
        f->last_ms = (unsigned)((now - f->last) / 1000u);
        if (f->last_ms > f->longest_ms) f->longest_ms = f->last_ms;
    }
    n3_freeze_clear(f, picture ? now : 0);
    return cause;
}
#endif
