/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Which channel is on: our own changes, the PC app's, and what a search ends on.
 * No files or commands.
 *
 * The receiver's scan only measures strength, and its filter passes 5 MHz to each side: channels
 * near the drone's read alike, show its picture, and interference reads like a drone. So after a
 * scan the channels that stood out are tuned in turn until one shows a picture. The picture's black
 * level tells how far the drone is from there, but only from below: on the drone's channel and above
 * it the sync pulses lie outside the filter, and the reading is wrong by up to 1.6 MHz. So the
 * receiver is tuned 3 MHz lower to measure (docs/ANALOG_RESEARCH.md 32.3), and then to the channel
 * the drone is on. */
#ifndef N3_CHANNEL_H
#define N3_CHANNEL_H
#include "n3_hud.h"
#include "n3_menu.h"

/* The channel page's dots: the grid channels that stood out in the last search, bit band * 8 + ch.
 * H, L and the rest have no cell. */
static uint64_t scan_hit_bits(const scan_hit *h, int n)
{
    uint64_t bits = 0;
    for (int i = 0; i < n; i++) {
        const char *band = h[i].name[0] ? strchr("RFEBA", h[i].name[0]) : NULL;
        const int ch = h[i].name[1] - '1';
        if (band && ch >= 0 && ch < MENU_CHANNELS && !h[i].name[2])
            bits |= 1ULL << ((band - "RFEBA") * MENU_CHANNELS + ch);
    }
    return bits;
}

/* What the background reader last found. */
typedef struct {
    unsigned seq;                 /* one more with every read of the status file */
    int have;                     /* name and tuned are valid */
    char name[4];
    tuned_channel tuned;
    int sync;                     /* status_sync() */
    int has_offset, offset_khz;   /* status_offset() */
    unsigned scans;               /* how often scan-results.txt changed */
    int n_hits;                   /* channels that stood out in the last scan */
    scan_hit hits[SCAN_HITS];
    int goggles_mv;               /* 0: unknown */
    int wide_radio;               /* the receiver runs at 20 MHz (bw5_active) */
    int goggles_pct;              /* DJI's battery percentage; -1: unknown */
    char ant_active[12];          /* ant_active= of the status: QUAD4R, DUAL2+3, ANT2...; "": unknown */
} ui_readings;

typedef enum {
    CHAN_SAME,
    CHAN_OTHER,                   /* the receiver is on r->name: take it over with chan_own() */
    CHAN_TRY,                     /* tune to c->tried and look at its picture */
    CHAN_FOUND,                   /* the search ends on c->tried: tune to it, take it over */
    CHAN_BACK,                    /* a search found nothing: tune back to c->name */
    CHAN_SCAN_FAILED,             /* our scan never finished, or no picture came after it */
} chan_event;

#define CHAN_TRIES 6
#define CHAN_READS 4              /* the last readings with a picture; to measure, they have to agree */
typedef enum { CHAN_LOOKING, CHAN_MEASURING, CHAN_CHECKING } chan_step;
typedef struct {
    char name[4];                 /* the channel shown */
    unsigned mhz;
    uint64_t own_until;           /* until then the status file may still name the old channel */
    char other[4];                /* a different channel in the status file, and its reads in a row */
    int other_reads;
    unsigned seq;
    uint64_t scan_since;          /* our own scan; 0: none */
    unsigned scans;               /* scan reports dealt with */
    /* the channels to try after a scan */
    scan_hit tries[CHAN_TRIES + 1], tried;
    int n_tries, at;
    chan_step step;               /* with tries[at] */
    int measured;                 /* places next to seen that were used to measure */
    uint64_t try_since;
    int arrived, away;            /* the receiver was on it; reads since then on another one */
    int n_reads, sync[CHAN_READS], khz[CHAN_READS]; /* the last readings with a picture, a ring */
    scan_hit seen;                /* the channel that showed a picture */
    int best;                     /* and its share of good lines */
} chan_state;
#define CHAN_OWN_US 10000000ULL
#define CHAN_SCAN_US 60000000ULL
#define CHAN_TRY_US 4000000ULL    /* for a channel without a picture */
#define CHAN_JUMPY_US 9000000ULL  /* for readings that don't agree yet */
#define CHAN_AGREE_KHZ 600        /* from below, four readings in a row spread by up to 410 */
#define CHAN_SETTLE_US 1000000ULL
#define CHAN_SYNC_MIN 15          /* less is no picture */
#define CHAN_OWN_TRY 2            /* the old channel's place among the tries */
#define CHAN_BELOW_MHZ 3          /* measure from there ... */
#define CHAN_CLEAR_MIN 1000       /* ... and believe what lies between these */
#define CHAN_CLEAR_MAX 6500
#define CHAN_MEASURES 3
#define CHAN_LOW_KHZ 300          /* 1 MHz too low costs nothing, 1 MHz too high the sync pulses */

/* Also ends a search. */
static void chan_own(chan_state *c, const char *name, unsigned mhz, uint64_t now)
{
    char keep[4];                 /* name may be in c */
    snprintf(keep, sizeof keep, "%.3s", name);
    *c = (chan_state){ .mhz = mhz, .own_until = now + CHAN_OWN_US, .seq = c->seq,
                        .scans = c->scans, .tried = c->tried };
    memcpy(c->name, keep, sizeof keep);
}

static void chan_scan(chan_state *c, const ui_readings *r, uint64_t now)
{
    c->scan_since = now;
    c->scans = r->scans;
    c->n_tries = 0;
}

/* Searching, or trying what the search found: the channel may change at any time. */
static int chan_busy(const chan_state *c)
{
    return c->scan_since || c->n_tries;
}

/* Fills c->tries, the strongest first. Of two names for one frequency the one in use stays.
 * The old channel is tried as well: its drone may have been switched on after the scan. */
static void chan_plan(chan_state *c, const ui_readings *r)
{
    int used[SCAN_HITS] = { 0 };
    c->n_tries = c->best = 0;
    while (c->n_tries < CHAN_TRIES) {
        int pick = -1;
        for (int i = 0; i < r->n_hits; i++)
            if (!used[i] && (pick < 0 || r->hits[i].level > r->hits[pick].level)) pick = i;
        if (pick < 0) break;
        scan_hit h = r->hits[pick];
        for (int i = 0; i < r->n_hits; i++) {
            if (r->hits[i].mhz != h.mhz) continue;
            used[i] = 1;
            if (!strcmp(r->hits[i].name, c->name)) h = r->hits[i];
        }
        c->tries[c->n_tries++] = h;
    }
    if (!c->n_tries || !c->mhz) return;
    for (int i = 0; i < c->n_tries; i++)
        if (c->tries[i].mhz == c->mhz) return;
    int i = c->n_tries++;
    for (; i > CHAN_OWN_TRY; i--) c->tries[i] = c->tries[i - 1];
    c->tries[i] = (scan_hit){ .mhz = c->mhz };
    memcpy(c->tries[i].name, c->name, sizeof c->name);
}

/* The channel of the menu's grid nearest to khz, or the one with the picture if none is nearer. */
static scan_hit chan_nearest(const chan_state *c, int khz)
{
    scan_hit best = c->seen;
    int apart = abs((int)best.mhz * 1000 - khz);
    for (int i = 0; i < MENU_BANDS * MENU_CHANNELS; i++) {
        const unsigned mhz = k_ui_mhz[i / MENU_CHANNELS][i % MENU_CHANNELS];
        const int d = abs((int)mhz * 1000 - khz);
        char name[4] = { "RFEBA"[i / MENU_CHANNELS], (char)('1' + i % MENU_CHANNELS), 0 };
        if (d > apart || (d == apart && (mhz == c->seen.mhz || strcmp(name, c->name)))) continue;
        apart = d;
        best = (scan_hit){ .mhz = mhz };
        memcpy(best.name, name, sizeof name);
    }
    return best;
}

static chan_event chan_try(chan_state *c, chan_step step, scan_hit h, uint64_t now)
{
    c->step = step;
    c->tried = h;
    c->try_since = now;
    c->arrived = c->away = c->n_reads = 0;
    return CHAN_TRY;
}

static chan_event chan_back(chan_state *c, uint64_t now)
{
    chan_own(c, c->name, c->mhz, now);
    return CHAN_BACK;
}

/* The file is read more often than it is written, so the same values again are no new reading. */
static void chan_reading(chan_state *c, int sync, int khz)
{
    const int last = (c->n_reads + CHAN_READS - 1) % CHAN_READS;
    if (c->n_reads && c->sync[last] == sync && c->khz[last] == khz) return;
    c->sync[c->n_reads % CHAN_READS] = sync;
    c->khz[c->n_reads++ % CHAN_READS] = khz;
}

/* How far apart the last readings are; *khz and *sync: their middle and average. */
static int chan_spread(const chan_state *c, int *khz, int *sync)
{
    const int n = c->n_reads < CHAN_READS ? c->n_reads : CHAN_READS;
    int lo = c->khz[0], hi = lo, sum = 0, good = 0;
    for (int i = 0; i < n; i++) {
        if (c->khz[i] < lo) lo = c->khz[i];
        if (c->khz[i] > hi) hi = c->khz[i];
        sum += c->khz[i];
        good += c->sync[i];
    }
    *khz = n > 2 ? (sum - lo - hi) / (n - 2) : sum / n;
    *sync = good / n;
    return hi - lo;
}

static chan_event chan_found(chan_state *c, scan_hit h)
{
    c->tried = h;
    c->n_tries = 0;
    return CHAN_FOUND;
}

/* Below drone_mhz or, if that is not known (0) or was wrong, next to the channel with the picture:
 * 3 MHz below it, on it, and 3 MHz above it. Together they reach every drone it can have shown.
 * The status file keeps that channel's name meanwhile. */
static chan_event chan_measure(chan_state *c, unsigned drone_mhz, uint64_t now)
{
    scan_hit h = c->seen;
    if (drone_mhz) h.mhz = drone_mhz - CHAN_BELOW_MHZ;
    else h.mhz += (unsigned)(c->measured++ - 1) * CHAN_BELOW_MHZ;
    return chan_try(c, CHAN_MEASURING, h, now);
}

static chan_event chan_look(chan_state *c, const ui_readings *r, uint64_t now)
{
    if (r->have && r->seq != c->seq) {
        c->seq = r->seq;
        if (strcmp(r->name, c->tried.name)) {
            if (c->arrived && ++c->away == 2) { /* the PC app picked another channel */
                c->n_tries = 0;
                return CHAN_OTHER;
            }
        } else {
            c->arrived = 1;
            c->away = 0;
            if (now - c->try_since >= CHAN_SETTLE_US && r->has_offset && r->sync >= CHAN_SYNC_MIN)
                chan_reading(c, r->sync, r->offset_khz);
        }
    }
    const int some = c->n_reads >= CHAN_READS / 2;
    const int timeout = now - c->try_since >= (some ? CHAN_JUMPY_US : CHAN_TRY_US);
    int khz = 0, sync = 0;
    const int spread = some ? chan_spread(c, &khz, &sync) : 0;
    const int agree = some && spread <= CHAN_AGREE_KHZ && (c->n_reads >= CHAN_READS || timeout);
    const int clear = khz >= CHAN_CLEAR_MIN && khz <= CHAN_CLEAR_MAX;
    const int at = (int)c->tried.mhz * 1000 + khz;
    switch (c->step) {
    case CHAN_LOOKING:
        if (some) {
            c->seen = c->tried;
            c->best = sync;
            return chan_measure(c, clear ? (unsigned)(at + 500) / 1000 : 0, now);
        }
        if (!timeout) return CHAN_SAME;
        return ++c->at < c->n_tries ? chan_try(c, CHAN_LOOKING, c->tries[c->at], now) : chan_back(c, now);
    case CHAN_MEASURING:
        if (!agree && !timeout) return CHAN_SAME;
        if (agree && clear) return chan_try(c, CHAN_CHECKING, chan_nearest(c, at - CHAN_LOW_KHZ), now);
        return c->measured == CHAN_MEASURES ? chan_found(c, c->seen) : chan_measure(c, 0, now);
    case CHAN_CHECKING:
        if (some) c->best = sync;
        return some ? chan_found(c, c->tried) : timeout ? chan_found(c, c->seen) : CHAN_SAME;
    }
    return CHAN_SAME;
}

/* live: the receiver is sending pictures of one channel, not scanning. */
static chan_event chan_poll(chan_state *c, const ui_readings *r, int live, uint64_t now)
{
    if (c->scan_since && (!live || r->scans == c->scans)) {
        if (now - c->scan_since < CHAN_SCAN_US) return CHAN_SAME;
        c->scan_since = 0;
        return CHAN_SCAN_FAILED;
    }
    if (live && r->scans != c->scans) { /* also a report that came late, or the PC app's */
        c->scans = r->scans;
        c->scan_since = 0;
        chan_plan(c, r);
        c->at = c->measured = 0;
        return c->n_tries ? chan_try(c, CHAN_LOOKING, c->tries[0], now) : chan_back(c, now);
    }
    if (c->n_tries) return chan_look(c, r, now);
    if (!live || !r->have || r->seq == c->seq) return CHAN_SAME;
    c->seq = r->seq;
    if (!strcmp(r->name, c->name)) {
        c->own_until = 0;
        c->other_reads = 0;
        return CHAN_SAME;
    }
    if (now < c->own_until) return CHAN_SAME;
    if (strcmp(r->name, c->other)) c->other_reads = 0;
    memcpy(c->other, r->name, sizeof c->other);
    return ++c->other_reads < 2 ? CHAN_SAME : CHAN_OTHER;
}
#endif
