/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the flight HUD shows: signal bars, one warning, the "no signal" card, and the
 * values read from DJI's log and the receiver's files. No drawing, files or clock. */
#ifndef N3_HUD_H
#define N3_HUD_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "n3_menu.h"

typedef enum { WARN_NONE, WARN_WEAK, WARN_NO_SIGNAL, WARN_NOTICE } hud_warn;   /* higher wins */
typedef struct {
    int locked_once;                                /* a picture locked since the last tuning */
    uint64_t good_since, bad_since, unlocked_since; /* 0: not so now */
    uint64_t tuned_at;
    int weak;
} hud_state;
/* gone: no picture for HUD_NO_SIGNAL_US; weak: the picture breaks up. Both also while a notice shows. */
typedef struct { int bars; hud_warn warn; int card, gone, weak; } hud_view;

/* Levels: first guesses from saved logs, to be set on a real drone signal. The only
 * place they are written. Lock is the decoder's hsync_score, 0..100. */
static const int k_hud_bars_db[4] = { -68, -62, -55, -45 };
#define HUD_LOCK_NONE 20u   /* below: no picture lock */
#define HUD_LOCK_WEAK 60u
#define HUD_LOCK_GOOD 80u
#define HUD_WEAK_US 1000000ULL
#define HUD_GOOD_US 2000000ULL
#define HUD_NO_SIGNAL_US 1000000ULL
#define HUD_CARD_US 3000000ULL
#define HUD_CARD_STRONG_US 12000000ULL /* something transmits: the receiver may need 8 s to lock */
#define HUD_STALE_US 150000ULL   /* the renderer turns the picture grey */
#define HUD_FROZEN_US 2000000ULL

/* Call at the start and after every change of channel. */
static void hud_tuned(hud_state *h, uint64_t now)
{
    *h = (hud_state){ .tuned_at = now };
}

static void hud_since(uint64_t *since, int so, uint64_t now)
{
    if (!so) *since = 0;
    else if (!*since) *since = now;
}

static int hud_for(uint64_t since, uint64_t now, uint64_t us)
{
    return since && now - since >= us;
}

static hud_view hud_update(hud_state *h, uint32_t lock, int db, uint64_t frame_age_us, int notice, uint64_t now)
{
    const int frozen = frame_age_us >= HUD_FROZEN_US;
    const int locked = frame_age_us < HUD_STALE_US && lock >= HUD_LOCK_NONE;
    if (locked) h->locked_once = 1;
    hud_since(&h->unlocked_since, !locked, now);
    const int gone = hud_for(h->unlocked_since, now, HUD_NO_SIGNAL_US);
    /* A picture that breaks up is bad between its gaps too. One that is gone starts over. */
    if (!h->locked_once || gone) h->weak = 0;
    hud_since(&h->bad_since, h->locked_once && !gone && (!locked || lock < HUD_LOCK_WEAK), now);
    hud_since(&h->good_since, locked && lock > HUD_LOCK_GOOD, now);
    if (hud_for(h->bad_since, now, HUD_WEAK_US)) h->weak = 1;
    if (hud_for(h->good_since, now, HUD_GOOD_US)) h->weak = 0;

    hud_view v = { 0, WARN_NONE, 0, gone, h->weak };
    for (int i = 0; locked && i < 4; i++) v.bars += db >= k_hud_bars_db[i];
    v.card = frozen || (!h->locked_once &&
                        now - h->tuned_at >= (db >= k_hud_bars_db[0] ? HUD_CARD_STRONG_US : HUD_CARD_US));
    if (notice) v.warn = WARN_NOTICE;
    else if (v.card) v.warn = WARN_NONE; /* the card says it */
    else if (gone) v.warn = WARN_NO_SIGNAL;
    else if (h->weak) v.warn = WARN_WEAK;
    return v;
}

/* ---- goggles battery ----
 * DJI's system log gets a "cur_vol:7945,...,capacity:87," line every 2 s. The HUD shows DJI's own
 * percentage, as DJI's screens do. It stayed at 87 for one whole saved session while the voltage
 * fell from 8.06 to 7.74 V: if the goggles show that again, HUD_BATT_FROM_MV 1 shows a percentage
 * from the voltage instead. A line counts as fresh once it differs from the one seen before: the
 * goggles clock may be wrong. */
#define BATT_OLD_US 120000000ULL
#define BATT_STAMP 18   /* "12-14 23:05:16.217" */
#ifndef HUD_BATT_FROM_MV
#define HUD_BATT_FROM_MV 0
#endif
/* pct: DJI's, -1 none. vpct: from the voltage for HUD_BATT_FROM_MV, moved 1 a reading; valid with mv. */
typedef struct { char stamp[24]; int mv, pct, vpct; uint64_t changed_at; int seen; } batt_state;

/* A percentage from the voltage of the goggles' 2S battery, for HUD_BATT_FROM_MV. -1: unknown. */
static int batt_pct_from_mv(int mv)
{
    static const int k[][2] = { { 8400, 100 }, { 8000, 85 }, { 7600, 60 }, { 7300, 35 }, { 7000, 15 }, { 6600, 0 } };
    if (mv <= 0) return -1;
    if (mv >= k[0][0]) return 100;
    for (unsigned i = 1; i < sizeof k / sizeof k[0]; i++)
        if (mv >= k[i][0]) {
            const int num = (mv - k[i][0]) * (k[i - 1][1] - k[i][1]), den = k[i - 1][0] - k[i][0];
            return k[i][1] + (2 * num + den) / (2 * den);
        }
    return 0;
}

/* The shown percentage moves 1 a reading towards the voltage's, so it never jumps about. */
static int batt_pct_step(int shown, int target)
{
    if (shown < 0 || target < 0) return target;
    return shown + (target > shown) - (target < shown);
}

/* tail: the end of the log, not necessarily from the start of a line; ends in a 0 byte. */
static void batt_feed(batt_state *b, const char *tail, size_t n, uint64_t now)
{
    static const char key[] = "cur_vol:";
    for (const char *end = tail + n; end > tail; ) {
        /* One line, newest first. A line without its line end is still being written. */
        const char *line = end;
        while (line > tail && line[-1] != '\n') line--;
        const char *next = line > tail ? line - 1 : tail;
        const size_t len = (size_t)(end - line);
        char text[256];
        if (*end == '\n' && len > BATT_STAMP && len < sizeof text) {
            memcpy(text, line, len);
            text[len] = 0;
            const char *p = strstr(text, key);
            char *stop;
            if (p && text[2] == '-' && text[5] == ' ') {
                long mv = strtol(p + sizeof key - 1, &stop, 10);
                if (*stop != ',' || mv < 5000 || mv > 10000) return;
                if (b->seen && memcmp(b->stamp, text, BATT_STAMP)) {
                    const char *c = strstr(p, "capacity:");
                    long pct = c ? strtol(c + 9, &stop, 10) : -1;
                    b->vpct = batt_pct_step(b->mv ? b->vpct : -1, batt_pct_from_mv((int)mv));
                    b->mv = (int)mv;
                    b->pct = c && stop != c + 9 && (*stop == ',' || *stop == 0) && pct >= 0 && pct <= 100 ? (int)pct : -1;
                    b->changed_at = now;
                }
                memcpy(b->stamp, text, BATT_STAMP);
                b->seen = 1;
                return;
            }
        }
        end = next;
    }
}

/* 0 when unknown or too old to show. */
static int batt_mv(const batt_state *b, uint64_t now)
{
    return b->mv && now - b->changed_at < BATT_OLD_US ? b->mv : 0;
}

/* DJI's percentage, 0..100; -1 when unknown or too old to show. */
static int batt_pct(const batt_state *b, uint64_t now)
{
    if (!batt_mv(b, now)) return -1;
    return HUD_BATT_FROM_MV ? b->vpct : b->pct;
}

/* ---- the signal trend after the dB ----
 * One sample each 250 ms over the last 2 s. Up or down once the oldest is 1.5 s old and 3 dB away.
 * Decided when a sample is taken and held until the next, so a reading near 3 dB can't blink it. */
#define HUD_TREND_US 2000000ULL
#define HUD_TREND_MIN_US 1500000ULL
#define HUD_TREND_STEP_US 250000ULL
typedef struct { int db[9]; uint64_t at[9]; unsigned n; int shown; } hud_trend;

static int hud_trend_step(hud_trend *t, int db, uint64_t now)
{
    if (t->n && now - t->at[t->n - 1] < HUD_TREND_STEP_US) return t->shown;
    unsigned drop = 0;
    while (drop < t->n && now - t->at[drop] > HUD_TREND_US) drop++;
    if (t->n - drop == sizeof t->db / sizeof t->db[0]) drop++;
    t->n -= drop;
    memmove(t->db, t->db + drop, t->n * sizeof t->db[0]);
    memmove(t->at, t->at + drop, t->n * sizeof t->at[0]);
    t->db[t->n] = db;
    t->at[t->n++] = now;
    const int d = db - t->db[0];
    t->shown = now - t->at[0] < HUD_TREND_MIN_US ? 0 : d >= 3 ? 1 : d <= -3 ? -1 : 0;
    return t->shown;
}

/* ---- the bottom left corner ----
 * Shown for 6 s after what it says changes (key: channel, antenna setting, bandwidth, antenna waves;
 * never which antenna Auto uses), and while the menu is open or the signal is weak. */
#define HUD_LEFT_US 6000000ULL
typedef struct { char key[32]; uint64_t since; int have; } hud_left;

static int hud_left_shown(hud_left *s, const char *key, int panel_open, int weak, uint64_t now)
{
    if (!s->have || strncmp(s->key, key, sizeof s->key - 1)) {
        snprintf(s->key, sizeof s->key, "%s", key);
        s->since = now;
        s->have = 1;
    }
    return now - s->since < HUD_LEFT_US || panel_open || weak;
}

/* ---- the receiver's files ---- */

typedef struct { int band, ch; } tuned_channel; /* band in R F E B A, or -1; ch 0-based */

static int status_int(const char *status, const char *key, long *out)
{
    const char *p = strstr(status, key);
    char *end;
    if (!p) return 0;
    p += strlen(key);
    *out = strtol(p, &end, 10);
    return end != p;
}

static const uint32_t k_ui_mhz[MENU_BANDS][MENU_CHANNELS] = {   /* R F E B A */
    { 5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917 },
    { 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880 },
    { 5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945 },
    { 5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866 },
    { 5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725 },
};

static tuned_channel grid_place(const char *name)
{
    static const char grid[] = "RFEBA";
    const char *at = name[0] ? strchr(grid, name[0]) : NULL;
    return (tuned_channel){ at ? (int)(at - grid) : -1, name[0] ? name[1] - '1' : 0 };
}

/* Channel in analog.status: name "A1", and its place in the menu's grid. 0: not there. */
static int status_tuned(const char *status, char name[4], tuned_channel *out)
{
    static const char bands[] = "ABEFRLDUOHX";
    long b, c;
    if (!status_int(status, "tuned_band=", &b) || !status_int(status, "tuned_ch=", &c)) return 0;
    if (b < 0 || b >= (long)sizeof bands - 1 || c < 1 || c > 8) return 0;
    snprintf(name, 4, "%c%d", bands[b], (int)(c & 15));
    *out = grid_place(name);
    return 1;
}

/* The antenna the receiver runs now (ant_active=QUAD4R, DUAL2+3, ANT2, ANT3, RX0, RX1). */
static int status_ant(const char *status, char out[12])
{
    const char *p = strstr(status, "ant_active=");
    if (!p) return 0;
    p += 11;
    size_t n = strspn(p, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+");
    if (!n || n > 11 || (p[n] && p[n] != '\n' && p[n] != '\r' && p[n] != ' ')) return 0;
    memcpy(out, p, n);
    out[n] = 0;
    return 1;
}

/* Share of picture lines in step with the sync pulses, 0..100. 0: no picture. It says nothing about
 * the channel: 5 MHz below the right one it was 100 (bench, 2026-12-15). */
static int status_sync(const char *status)
{
    long v;
    return status_int(status, "hsync_on_time=", &v) && v >= 0 && v <= 100 ? (int)v : 0;
}

/* How far the transmitter's channel is above the tuned one, in kHz. 0: not known. */
static int status_offset(const char *status, int *khz)
{
    long v;
    if (!status_int(status, "carrier_khz=", &v) || v < -8000 || v > 8000) return 0;
    *khz = (int)v;
    return 1;
}

/* ---- scan-results.txt: one line per channel, ending in 1 when it stood out from the noise ---- */
#define SCAN_HITS 12
typedef struct { char name[4]; unsigned mhz, level; } scan_hit;

/* The channels that stood out, in the order of the file; the strongest when there are more. */
static int scan_hits(const char *results, scan_hit out[SCAN_HITS])
{
    int n = 0;
    for (const char *p = results; p && *p; p = strchr(p, '\n'), p += p != NULL) {
        char band, line[96];
        unsigned ch, mhz, whole, part;
        int hit = 0;
        snprintf(line, sizeof line, "%.*s", (int)strcspn(p, "\r\n"), p);
        if (sscanf(line, "%c %u %u %*x %u.%u %*d %d", &band, &ch, &mhz, &whole, &part, &hit) != 6 ||
            hit != 1 || band < 'A' || band > 'Z' || ch < 1 || ch > 8) continue;
        scan_hit h = { .mhz = mhz, .level = whole * 100 + part };
        snprintf(h.name, sizeof h.name, "%c%u", band, ch & 15);
        if (n == SCAN_HITS) {
            int low = 0;
            for (int i = 1; i < n; i++) if (out[i].level < out[low].level) low = i;
            if (out[low].level >= h.level) continue;
            memmove(out + low, out + low + 1, (size_t)(--n - low) * sizeof *out);
        }
        out[n++] = h;
    }
    return n;
}
#endif
