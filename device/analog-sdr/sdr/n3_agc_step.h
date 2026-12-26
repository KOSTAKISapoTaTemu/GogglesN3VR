/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_AGC_STEP_H
#define N3_AGC_STEP_H

/* One decision of the RFIC gain loop per stream epoch (4 fields: ~82 ms PAL, ~68 ms NTSC).
 *
 * pk is the mean |IQ| the radio reports for the epoch, idx the gain index in force
 * (0..13, 12 = stock). The result is the index to use from now on.
 *
 * Locked: one notch at a time, no more often than every 2.5 s and only after 4 high or
 * 5..8 low epochs, so a moving head or a passing obstacle does not make the gain hunt.
 *
 * Not locked: there is no picture to disturb, and an overloaded front end is what keeps
 * the sync from being found. A near VTX (index 12 -> 3) took 8.6 s with the locked rule.
 * Stepping down therefore skips the 2.5 s wait and needs 2 high epochs, or 1 right after
 * another step down. The level in the
 * header is measured one epoch behind, so the first epoch after a step still describes
 * the old gain and is not counted. Stepping up keeps the locked rule in both states: a
 * gain raised on noise would overload as soon as the VTX is switched on.
 *
 * A near VTX often locks while the input is still overloaded (live 2026-12-15: index 4..6,
 * then 2.7 s for each remaining notch). The quick rule for stepping down therefore stays on
 * after the lock until one level of the current gain is under the threshold. It starts with
 * a tune, and again when the input overloads while there is no picture, which covers a VTX
 * that is switched on later. Once it has ended, a locked picture gets the locked rule.
 *
 * Both states keep the two-notch step at 1200 for a level near the ADC limit. */

#define N3_AGC_COOL_US     2500000ull
#define N3_AGC_LOCK_US      500000ull /* a good field this recent counts as locked */
#define N3_AGC_IDX_MAX     13
#define N3_AGC_PK_OVERLOAD 1200u

struct n3_agc {
    unsigned long long last_step_us;
    unsigned hi, lo;   /* consecutive high / low epochs */
    unsigned stale;    /* epochs whose level still belongs to the previous gain */
    int fast;          /* overload not cleared yet: step down quickly even when locked */
};

static inline void n3_agc_reset_streaks(struct n3_agc *a)
{
    a->hi = a->lo = a->stale = 0u;
}

/* After a tune. The next level still belongs to the old channel. */
static inline void n3_agc_retune(struct n3_agc *a)
{
    n3_agc_reset_streaks(a);
    a->stale = 1u;
    a->fast = 1;
}

/* last_good_us: time of the last field decoded with sync (0: none on this channel). */
static inline int n3_agc_locked(unsigned long long last_good_us, unsigned long long now_us)
{
    return last_good_us != 0ull && now_us < last_good_us + N3_AGC_LOCK_US;
}

static inline int n3_agc_stepped(struct n3_agc *a, unsigned long long now_us, int idx, unsigned hi)
{
    a->hi = hi;
    a->lo = 0u;
    a->stale = 1u;
    a->last_step_us = now_us;
    return idx;
}

/* After a step whose gain travels with the stream request: the request already queued still runs
 * at the old gain, so one more level belongs to it, and an overload in it earns no second step. */
static inline void n3_agc_inband(struct n3_agc *a)
{
    a->stale++;
}

static inline int n3_agc_step(struct n3_agc *a, unsigned long long now_us, unsigned pk, int idx, int locked)
{
    const int cool = now_us >= a->last_step_us + N3_AGC_COOL_US;
    const unsigned up_thr = (idx <= 6) ? 70u : ((idx == 12) ? 90u : 115u);
    const unsigned up_cnt = (idx <= 6) ? 8u : 5u;
    const unsigned dn_thr = (idx >= 13) ? 750u : 850u;
    const unsigned stale = a->stale;

    a->stale = stale ? stale - 1u : 0u;
    if (!stale && pk < dn_thr) a->fast = 0;
    else if (!stale && !locked) a->fast = 1;
    const int quick = !locked || a->fast;
    const unsigned again = quick ? 1u : 0u; /* a step already earned counts as the first high epoch */
    if (pk >= N3_AGC_PK_OVERLOAD && idx >= 7 && stale < 2u) return n3_agc_stepped(a, now_us, idx - 2, again);
    if (pk >= dn_thr && idx > 0 && (cool || quick)) {
        a->lo = 0u;
        if (quick && stale) return idx;
        if (++a->hi >= (quick ? 2u : 4u)) return n3_agc_stepped(a, now_us, idx - 1, again);
    } else if (cool && pk < up_thr && idx < N3_AGC_IDX_MAX) {
        a->hi = 0u;
        if (++a->lo >= up_cnt) return n3_agc_stepped(a, now_us, idx + 1, 0u);
    } else {
        a->hi = a->lo = 0u;
    }
    return idx;
}

#endif
