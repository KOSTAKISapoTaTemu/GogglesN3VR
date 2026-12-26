/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_VIDEO_LOCK_H
#define N3_VIDEO_LOCK_H

#include <stdint.h>

typedef struct {
    uint64_t window_start;
    uint64_t last_field;
    uint64_t held_until;
    unsigned sum;
    unsigned fields;
    int qualified;
} n3_video_lock;

static inline void n3_video_lock_field(n3_video_lock *lock, uint64_t now, uint64_t epoch,
                                       unsigned on_time)
{
    if (now - epoch < 1000000u) return;
    if (!lock->window_start || now - lock->last_field > 50000u) {
        lock->window_start = now;
        lock->fields = lock->sum = 0;
        lock->qualified = 0;
    }
    lock->last_field = now;
    lock->sum += on_time;
    lock->fields++;
    if (now - lock->window_start >= 2000000u) {
        lock->qualified = lock->sum >= 50u * lock->fields;
        lock->window_start = now;
        lock->fields = lock->sum = 0;
    }
    if (lock->qualified && on_time >= 50) lock->held_until = now + 250000u;
}

static inline int n3_video_lock_recent(const n3_video_lock *lock, uint64_t now)
{
    return lock->held_until && now <= lock->held_until;
}

#endif
