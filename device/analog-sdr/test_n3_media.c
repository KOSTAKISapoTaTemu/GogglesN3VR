/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Offline ABI/queue and mux/replay tests. No device libraries are loaded. */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define N3_AVC_TEST
#define N3_REPLAY_TEST
#include "n3_avc.h"
#include "n3_play.h"
#include "sdr/dvr_mjpeg.h"
#define N3_GUARD_TEST
#define N3_GUARD_ACK "analog-ack"
#include "n3_guard.h"
#include <stdio.h>

static int passes, pending;
static int query(void *a, void *b) {
    (void)a;
    (void)b;
    passes++;
    return 7;
}
static int drain(void *a, void *b) {
    (void)a;
    (void)b;
    return pending-- <= 0;
}
static int touch(void *a, void *b, void *c) {
    (void)c;
    return drain(a, b);
}
static void key(void *a, void *b, void *c, void *d) {
    assert(a == b && c == d);
    passes++;
}
static void tap(void *a, void *b, void *c, void *d, void *e) {
    assert(e == &pending);
    key(a, b, c, d);
}
static int panel(void *h, const uint32_t *p) {
    (void)p;
    (void)h;
    passes++;
    return 3;
}
static ui_blend observed;
static int blend(void *h, int8_t plane, ui_blend *p) {
    (void)h;
    (void)plane;
    observed = *p;
    return 0;
}
static int release(void *h, int8_t plane) {
    (void)h;
    return plane;
}
/* Lazy RTLD_NEXT resolution (audit P0-11): a wrapper called before
 * guard_resolve() must still reach the next definition. */
static int lookups, stock_suspends, stock_alarms, stock_sleeps, stock_savers;
static void lazy_suspend(void *a, void *b) {
    (void)a;
    (void)b;
    stock_suspends++;
}
static void lazy_alarm(void *a, void *b) {
    (void)a;
    (void)b;
    stock_alarms++;
}
static void lazy_sleep(void *a, void *b) {
    (void)a;
    (void)b;
    stock_sleeps++;
}
static int stock_motion_calls, stock_motion_last = -1;
static void lazy_motion(void *a, int v) {
    (void)a;
    stock_motion_calls++;
    stock_motion_last = v;
}
static void lazy_saver(void *a, void *b) {
    (void)a;
    (void)b;
    stock_savers++;
}
static int lazy_param(void *a, void *b) {
    (void)a;
    (void)b;
    return 11;
}
static void *guard_lookup(const char *name) {
    lookups++;
    if (!strcmp(name, "media_recorder_get_param"))
        return (void *)lazy_param;
    if (!strcmp(name, "DuPowerManagementIdleManager_onSuspendTimeOut"))
        return (void *)lazy_suspend;
    if (!strcmp(name, "MxPowerManagementIdleManager_onSleepAlarmTimeOut"))
        return (void *)lazy_alarm;
    if (!strcmp(name, "MxPowerManagementIdleManager_onSleepTimeOut"))
        return (void *)lazy_sleep;
    if (!strcmp(name, "MxPowerManagementIdleManager_onScreenSaverTimeout"))
        return (void *)lazy_saver;
    if (!strcmp(name, "MxPowerManagementIdleManager_OnSetGlassMotionState"))
        return (void *)lazy_motion;
    return NULL;
}
static void lazy_resolve_test(void) {
    uint32_t q[] = {16, 1}, power[] = {27, 0, 0};
    assert(!stock_param && media_recorder_get_param(q, q) == 11 && stock_param == lazy_param);
    int before = lookups;
    assert(media_recorder_get_param(q, q) == 11 && lookups == before); /* resolved once, cached */
    /* Unresolvable: stock answer is -1, exactly as before, and lookup retries later. */
    assert(duss_hal_display_panel_set_power(q, power) == -1 && !stock_power);
    assert(duss_hal_display_release_plane(q, 5) == -1);
    EwBspKeyEventProcess(NULL, NULL, NULL, NULL); /* no stock, not active: no crash */
    active = 1;
    EwBspKeyEventProcess(NULL, NULL, NULL, NULL); /* active but no drain symbol: no NULL call */
    active = 0;
    stock_param = NULL;
    /* IdleManager suspend timeout: stock outside guarded mode, skipped inside it. */
    DuPowerManagementIdleManager_onSuspendTimeOut(q, NULL);
    assert(stock_suspends == 1 && suspends == 0);
    active = 1;
    DuPowerManagementIdleManager_onSuspendTimeOut(q, NULL);
    assert(stock_suspends == 1 && suspends == 1);
    active = 0;
    DuPowerManagementIdleManager_onSuspendTimeOut(q, NULL);
    assert(stock_suspends == 2);
    suspends = 0;
    /* Screen-saver, sleep-alarm (-> 5) and deep-sleep (5 -> 6) timers: same rule. */
    MxPowerManagementIdleManager_onScreenSaverTimeout(q, NULL);
    MxPowerManagementIdleManager_onSleepAlarmTimeOut(q, NULL);
    MxPowerManagementIdleManager_onSleepTimeOut(q, NULL);
    assert(stock_savers == 1 && stock_alarms == 1 && stock_sleeps == 1);
    assert(savers == 0 && sleep_alarms == 0 && sleeps == 0);
    active = 1;
    MxPowerManagementIdleManager_onScreenSaverTimeout(q, NULL);
    MxPowerManagementIdleManager_onSleepAlarmTimeOut(q, NULL);
    MxPowerManagementIdleManager_onSleepTimeOut(q, NULL);
    MxPowerManagementIdleManager_onSleepTimeOut(q, NULL);
    assert(stock_savers == 1 && stock_alarms == 1 && stock_sleeps == 1);
    assert(savers == 1 && sleep_alarms == 1 && sleeps == 2);
    active = 0;
    MxPowerManagementIdleManager_onSleepTimeOut(q, NULL);
    assert(stock_sleeps == 2);
    savers = sleep_alarms = sleeps = 0;
    /* Glass motion: 1 = keep static (-> PM: suspend), 2 = keep shaky (-> deep sleep). */
    MxPowerManagementIdleManager_OnSetGlassMotionState(q, 1);
    assert(stock_motion_calls == 1 && stock_motion_last == 1 && motions == 0);
    active = 1;
    MxPowerManagementIdleManager_OnSetGlassMotionState(q, 1);
    MxPowerManagementIdleManager_OnSetGlassMotionState(q, 2);
    assert(stock_motion_calls == 1 && motions == 2);
    MxPowerManagementIdleManager_OnSetGlassMotionState(q, 0); /* reset passes */
    assert(stock_motion_calls == 2 && stock_motion_last == 0 && motions == 2);
    active = 0;
    MxPowerManagementIdleManager_OnSetGlassMotionState(q, 2);
    assert(stock_motion_calls == 3 && stock_motion_last == 2);
    motions = 0;
}
/* Lease liveness (audit P0-11): the renderer's flock ends a session at once
 * when it is seen free for a lease it was seen holding. */
static void lease_test(void) {
    lease_seen seen = {{0}, 0};
    assert(lease_want(LEASE_UNKNOWN, 5, "b:1", 7, &seen));   /* no lock info: mtime rule */
    assert(lease_want(LEASE_FREE, 5, "b:1", 7, &seen));      /* never seen held: mtime rule */
    assert(!lease_want(LEASE_HELD, 70, "b:1", 7, &seen));    /* too old even if held */
    assert(lease_want(LEASE_HELD, 5, "b:1", 7, &seen));
    assert(!lease_want(LEASE_FREE, 5, "b:1", 7, &seen));     /* renderer exited */
    assert(lease_want(LEASE_UNKNOWN, 5, "b:1", 7, &seen));   /* probe failed: keep */
    assert(lease_want(LEASE_FREE, 5, "b:1", 8, &seen));      /* re-attach wrote a new lease file */
    assert(lease_want(LEASE_FREE, 5, "b:2", 7, &seen));      /* another session's token */
    assert(!lease_want(LEASE_FREE, -5, "b:1", 7, &seen));    /* clock went back */
}
static void guard_test(void) {
    lazy_resolve_test();
    lease_test();
    stock_key = key;
    stock_touch = tap;
    get_key = drain;
    get_touch = touch;
    stock_param = query;
    stock_power = stock_brightness = panel;
    stock_blend = blend;
    stock_release = release;
    armed = 1;
    ui_blend src = {.enable = 1, .alpha = 255, .order = 2};
    uint32_t q[] = {16, 1}, power[] = {27, 0, 0};
    EwBspKeyEventProcess(NULL, NULL, NULL, NULL);
    EwBspTouchEventProcess(NULL, NULL, NULL, NULL, &pending);
    assert(passes == 2 && media_recorder_get_param(q, q) == 7);
    assert(!duss_hal_display_plane_blending_set(q, 5, &src) && observed.alpha == 255);
    active = 1;
    pending = 3;
    EwBspKeyEventProcess(NULL, NULL, NULL, NULL);
    pending = 67;
    EwBspTouchEventProcess(NULL, NULL, NULL, NULL, NULL);
    assert(passes == 3 && keys == 3 && touches == 64);
    assert(media_recorder_get_param(q, q) == -1 && queries == 1);
    q[1] = 0;
    assert(media_recorder_get_param(q, q) == 7);
    q[1] = 1;
    q[0] = 17;
    assert(media_recorder_get_param(q, q) == 7);
    assert(media_recorder_get_param(q, NULL) == 7);
    assert(!duss_hal_display_panel_set_power(q, power));
    assert(!duss_hal_display_panel_set_brightness(q, power));
    power[2] = 1;
    assert(duss_hal_display_panel_set_power(q, power) == 3);
    assert(!duss_hal_display_plane_blending_set(q, 4, &src) && observed.alpha == 255);
    assert(!duss_hal_display_plane_blending_set(q, 5, &src) && observed.alpha == 0 && observed.global);
    assert(!memcmp(&saved, &src, sizeof src) && saved.alpha == 255);
    assert(duss_hal_display_release_plane(q, 5) == 5 && !display);
    active = 0;
    assert(duss_hal_display_panel_set_brightness(q, power) == 3);
}
/* Lease/ack lifecycle: transient misses never end a session, a guard
 * without GRAP0 never claims one, and only the owner removes the ack. */
static void guard_lease_test(void) {
    unsigned misses = 0;
    assert(guard_decide(0, 1, 0, 0, 1, &misses) == GUARD_KEEP);     /* duplicate: no display */
    assert(guard_decide(0, 1, 0, 1, 0, &misses) == GUARD_KEEP);     /* another ack is live */
    assert(guard_decide(0, 1, 0, 1, 1, &misses) == GUARD_ACTIVATE);
    assert(guard_decide(1, 1, 1, 1, 1, &misses) == GUARD_KEEP && misses == 0);
    assert(guard_decide(1, 0, 0, 1, 1, &misses) == GUARD_KEEP && misses == 1);
    assert(guard_decide(1, 1, 1, 1, 1, &misses) == GUARD_KEEP && misses == 0);
    assert(guard_decide(1, 0, 0, 1, 1, &misses) == GUARD_KEEP);
    assert(guard_decide(1, 1, 0, 1, 1, &misses) == GUARD_KEEP);     /* other session's lease */
    assert(guard_decide(1, 0, 0, 1, 1, &misses) == GUARD_RELEASE);
    misses = 0;
    assert(guard_decide(1, 1, 1, 0, 1, &misses) == GUARD_RELEASE);  /* GRAP0 handle lost */

    FILE *f = fopen(N3_GUARD_ACK, "wb");
    assert(f && fputs("boot:42\n", f) >= 0 && !fclose(f));
    assert(guard_ack_busy());
    assert(!guard_drop_ack("boot:41\n") && !access(N3_GUARD_ACK, F_OK));
    assert(!guard_drop_ack("boot:42") && !access(N3_GUARD_ACK, F_OK));
    assert(guard_drop_ack("boot:42\n") && access(N3_GUARD_ACK, F_OK));
    assert(!guard_ack_busy() && !guard_drop_ack("boot:42\n"));
}
static void avc_test(void) {
    assert(!space_for_sample(0, 4096) && !space_for_sample(259, 1 << 20) &&
           space_for_sample(260, 1 << 20));
    avc_event(NULL, NULL, OMX_EventCmdComplete, OMX_CommandStateSet, OMX_StateIdle, NULL);
    assert(enc.state == OMX_StateIdle);
    uint8_t data[48] = {0, 0, 0,    1,   0x65, 1,  2, 3, 40,  0,  0, 0,    1, 0, 0,
                        0, 1, 0,    0,   0,    1,  0, 0, 127, 15, 0, 0,    0, 0, 0,
                        0, 1, 0x67, 100, 0,    52, 1, 0, 0,   0,  1, 0x68, 1};
    buffer b = {.pBuffer = data,
                .nAllocLen = 48,
                .nFilledLen = 8,
                .nTimeStamp = 1000,
                .nFlags = OMX_BUFFERFLAG_EXTRADATA};
    enc.in[1] = &b;
    avc_empty(NULL, NULL, &b);
    assert(enc.ready[1] && !enc.ready[0]);
    for (int i = 0; i < 8; i++)
        avc_fill(NULL, NULL, &b);
    assert(!enc.error && enc.tail == 8);
    avc_fill(NULL, NULL, &b);
    assert(enc.error);
    FILE *f = fopen("roundtrip.mp4", "wb+");
    assert(f && !mp4_begin(&enc.movie, f));
    assert(mp4_finish(&enc.movie) < 0);
    b.nAllocLen = 39;
    assert(avc_write(&b) < 0);
    b.nAllocLen = 48;
    assert(!avc_write(&b));
    b.nTimeStamp = 19000;
    b.nFlags = 0;
    data[4] = 0x61;
    assert(!avc_write(&b));
    assert(enc.movie.keys == 1 && enc.movie.count == 2 && !mp4_finish(&enc.movie));
    rewind(f);
    replay r;
    assert(replay_open(&r, f) && r.frames == 2 && r.timescale == MP4_TIMESCALE);
    unsigned delay;
    uint8_t dst[128];
    /* IDR sample: SPS + PPS in band (P0-10), then the slice; the player also
     * prepends avcC's copy to the first sample. 90 kHz: 1620 ticks = 18 ms. */
    assert(replay_next(&r, dst, sizeof dst, &delay) == 15 + 23 && delay == 18000);
    assert(dst[4] == 0x67 && dst[13] == 0x68 && dst[19] == 0x67 && dst[28] == 0x68 && dst[34] == 0x65);
    assert(replay_next(&r, dst, sizeof dst, &delay) == 8 && dst[4] == 0x61);
    assert(!replay_next(&r, dst, sizeof dst, &delay));
    free(r.meta);
    fclose(f);
}

/* ---- Crash-safe MP4 (audit P0-10) ---- */
static const uint8_t T_SPS[] = {0x67, 100, 0, 52, 1};
static const uint8_t T_PPS[] = {0x68, 1};
/* One Annex B access unit; frame index i is stored in the slice payload. */
static size_t t_au(uint8_t *p, int key, int with_sets, unsigned i) {
    size_t n = 0;
    if (with_sets) {
        memcpy(p + n, "\0\0\0\1", 4), n += 4, memcpy(p + n, T_SPS, sizeof T_SPS), n += sizeof T_SPS;
        memcpy(p + n, "\0\0\0\1", 4), n += 4, memcpy(p + n, T_PPS, sizeof T_PPS), n += sizeof T_PPS;
    }
    memcpy(p + n, "\0\0\0\1", 4), n += 4;
    p[n++] = key ? 0x65 : 0x41;
    p[n++] = 0x88;
    p[n++] = (uint8_t)(i >> 8);
    p[n++] = (uint8_t)i;
    p[n++] = 0x80;
    return n;
}
static n3_mp4 mov;
static int t_frame(n3_mp4 *m, unsigned i, int key) {
    uint8_t au[64];
    size_t n = t_au(au, key, key, i);
    return mp4_nals(m, au, n, 1500u * (i + 1), 0);
}
static long t_size(FILE *f) {
    fflush(f);
    fseek(f, 0, SEEK_END);
    return ftell(f);
}
/* Copy of the first n bytes of src: what a power cut leaves on the card. */
static FILE *t_cut(FILE *src, long n, const char *name) {
    static uint8_t buf[1 << 16];
    FILE *d = fopen(name, "wb+");
    assert(d);
    fflush(src);
    fseek(src, 0, SEEK_SET);
    while (n > 0) {
        size_t k = n > (long)sizeof buf ? sizeof buf : (size_t)n;
        k = fread(buf, 1, k, src);
        assert(k > 0 && fwrite(buf, 1, k, d) == k);
        n -= (long)k;
    }
    fflush(d);
    rewind(d);
    return d;
}
/* Plays every frame of a clip; each sample's slice carries its index. */
static unsigned t_play(FILE *f, unsigned expect) {
    replay r;
    if (!replay_open(&r, f)) {
        free(r.meta);
        return 0;
    }
    assert(r.frames == expect);
    static uint8_t dst[4096];
    unsigned delay, played = 0;
    int n;
    while ((n = replay_next(&r, dst, sizeof dst, &delay)) > 0) {
        assert(n >= 9 && dst[n - 5] == (played % 10 ? 0x41 : 0x65));
        assert(((unsigned)dst[n - 3] << 8 | dst[n - 2]) == played);
        assert(delay == 16666);
        played++;
    }
    assert(n == 0);
    free(r.meta);
    return played;
}
static void mp4_crash_test(void) {
    FILE *f = fopen("cut.mp4", "wb+");
    assert(f && !mp4_begin(&mov, f));
    uint8_t head[36];
    fflush(f);
    rewind(f);
    assert(fread(head, 1, 36, f) == 36);
    assert(avc_orphan(head, 36, (uint64_t)t_size(f), 0)); /* no moov yet: removable */
    assert(fseek(f, MP4_FRONT + 8, SEEK_SET) == 0);
    /* No checkpoint yet: nothing playable, and nothing is lost but this. */
    uint8_t au[64];
    assert(mp4_nals(&mov, au, t_au(au, 0, 0, 0), 1500, 0) == -1); /* no SPS/PPS seen */
    assert(t_frame(&mov, 0, 1) == 0);
    FILE *c = t_cut(f, t_size(f), "cut0.mp4");
    assert(!t_play(c, 0));
    fclose(c);
    for (unsigned i = 1; i < 30; i++)
        assert(t_frame(&mov, i, i % 10 == 0) == 0);
    assert(!mp4_checkpoint(&mov) && mov.slot == 0 && mov.saved == 30);
    fflush(f);
    rewind(f);
    assert(fread(head, 1, 36, f) == 36 && !avc_orphan(head, 36, (uint64_t)t_size(f), 0));
    unsigned at30 = mov.bytes;
    for (unsigned i = 30; i < 50; i++)
        assert(t_frame(&mov, i, i % 10 == 0) == 0);
    /* Cut after 50 frames, last checkpoint at 30: the first 30 play. */
    c = t_cut(f, t_size(f), "cut1.mp4");
    assert(t_play(c, 30) == 30);
    fclose(c);
    /* Cut in the middle of sample 31: still the first 30. */
    c = t_cut(f, (long)MP4_FRONT + 8 + at30 + 5, "cut2.mp4");
    assert(t_play(c, 30) == 30);
    fclose(c);
    /* Cut after the new moov reached slot B but before the selector moved. */
    long pos = ftell(f);
    assert(!fseek(f, MP4_SLOT_B, SEEK_SET) && !mp4_moov(&mov, mov.count));
    c = t_cut(f, t_size(f), "cut3.mp4");
    assert(t_play(c, 30) == 30);
    fclose(c);
    assert(!fseek(f, pos, SEEK_SET));
    assert(!mp4_checkpoint(&mov) && mov.slot == 1 && mov.saved == 50);
    c = t_cut(f, t_size(f), "cut4.mp4");
    assert(t_play(c, 50) == 50);
    fclose(c);
    /* The next checkpoint goes back to slot A, never over the live slot B. */
    for (unsigned i = 50; i < 60; i++)
        assert(t_frame(&mov, i, i % 10 == 0) == 0);
    /* Issue #27: buffers without a picture in an active recording (SEI, AUD, parameter sets
     * alone) are skipped, not an error; nothing is written and the parameter sets stay. */
    static const uint8_t sei[] = {0, 0, 0, 1, 0x06, 0x05, 0x01, 0x00, 0x80};
    static const uint8_t aud[] = {0, 0, 1, 0x09, 0xf0};
    uint8_t sets[64];
    size_t nsets = 0;
    memcpy(sets + nsets, "\0\0\0\1", 4), nsets += 4, memcpy(sets + nsets, T_SPS, sizeof T_SPS), nsets += sizeof T_SPS;
    memcpy(sets + nsets, "\0\0\0\1", 4), nsets += 4, memcpy(sets + nsets, T_PPS, sizeof T_PPS), nsets += sizeof T_PPS;
    const unsigned count60 = mov.count, bytes60 = mov.bytes;
    assert(mp4_nals(&mov, sei, sizeof sei, 1500u * 60, 0) == MP4_SKIP);
    assert(mp4_nals(&mov, aud, sizeof aud, 1500u * 60, 0) == MP4_SKIP);
    assert(mp4_nals(&mov, sets, nsets, 0, 0) == MP4_SKIP); /* no timestamp check without a picture */
    assert(mov.count == count60 && mov.bytes == bytes60 && mov.nsps == sizeof T_SPS && mov.npps == sizeof T_PPS);
    assert(!memcmp(mov.sps, T_SPS, sizeof T_SPS) && !memcmp(mov.pps, T_PPS, sizeof T_PPS));
    sets[4 + 1] ^= 1; /* a changed SPS in the same stream is still refused */
    assert(mp4_nals(&mov, sets, nsets, 0, 0) == -1 && !memcmp(mov.sps, T_SPS, sizeof T_SPS));
    sets[4 + 1] ^= 1;
    assert(!mp4_checkpoint(&mov) && mov.slot == 0 && !mp4_checkpoint(&mov));
    /* Finalised: exact mdat size, plays the same way. */
    assert(!mp4_finish(&mov));
    c = t_cut(f, (long)MP4_FRONT + 8 + mov.bytes, "final.mp4");
    uint8_t m8[8];
    assert(!fseek(c, MP4_FRONT, SEEK_SET) && fread(m8, 1, 8, c) == 8 && !memcmp(m8 + 4, "mdat", 4) &&
           mp4_be(m8) == 8 + mov.bytes);
    rewind(c);
    assert(t_play(c, 60) == 60);
    fclose(c);
    /* Browse marker: found behind the selector. */
    uint32_t size = 0;
    long moov = mp4_locate(f, &size);
    char mark[13];
    assert(moov == MP4_SLOT_B && mov.slot == 1 && size > 256 && !fseek(f, moov + 16, SEEK_SET) && fread(mark, 1, 13, f) == 13 &&
           !memcmp(mark, "OpenN3Display", 13));

    /* Rollover: same SPS/PPS; the new file drops frames until its first IDR. */
    unsigned keep_sps = mov.nsps;
    FILE *g = fopen("next.mp4", "wb+");
    assert(g && !mp4_next(&mov, g) && mov.count == 0 && mov.nsps == keep_sps && mov.slot == -1);
    assert(!fseek(g, MP4_FRONT + 8, SEEK_SET));
    assert(mp4_nals(&mov, au, t_au(au, 0, 0, 0), 1500, 0) == MP4_SKIP && mov.count == 0);
    assert(mp4_nals(&mov, sei, sizeof sei, 1500, 0) == MP4_SKIP && mov.count == 0);
    assert(mp4_nals(&mov, au, t_au(au, 1, 0, 0), 3000, 0) == 0); /* IDR without its own SPS/PPS */
    assert(mov.sizes[0] == 4 + sizeof T_SPS + 4 + sizeof T_PPS + 4 + 5 && mov.sync[0] == 1);
    assert(!mp4_finish(&mov));
    rewind(g);
    replay r;
    assert(replay_open(&r, g) && r.frames == 1);
    free(r.meta);
    fclose(g);
    /* Timestamps must increase; a repeat is an error, never a broken file. */
    assert(mp4_nals(&mov, au, t_au(au, 0, 0, 1), 3000, 0) == -1);
    fclose(f);
}
/* The full 54,000-sample table fits each moov slot even with every frame a key. */
static void mp4_worst_case_test(void) {
    FILE *f = fopen("worst.mp4", "wb+");
    assert(f && !mp4_begin(&mov, f));
    memcpy(mov.sps, T_SPS, sizeof T_SPS), mov.nsps = sizeof T_SPS;
    memcpy(mov.pps, T_PPS, sizeof T_PPS), mov.npps = sizeof T_PPS;
    for (unsigned i = 0; i < MP4_MAX; i++) {
        mov.times[i] = 1500u * i;
        mov.sizes[i] = 100;
        mov.sync[i] = i + 1;
    }
    mov.count = mov.keys = MP4_MAX;
    mov.bytes = 100u * MP4_MAX;
    assert(!mp4_checkpoint(&mov) && mov.slot == 0);
    long end_a = ftell(f);
    mov.saved = 0;
    assert(!mp4_checkpoint(&mov) && mov.slot == 1);
    uint32_t size = 0;
    assert(mp4_locate(f, &size) == MP4_SLOT_B && size < MP4_FRONT - MP4_SLOT_B - 8);
    assert(end_a > 0 && size < MP4_SLOT_B - MP4_SLOT_A - 8);
    rewind(f);
    replay r;
    assert(replay_open(&r, f) && r.frames == MP4_MAX);
    free(r.meta);
    fclose(f);
    printf("worst-case moov %u bytes of %u per slot\n", size, MP4_SLOT_B - MP4_SLOT_A);
}
/* Clips from builds before the selector: moov at 28, millisecond timescale. */
static void mp4_old_layout_test(void) {
    FILE *f = fopen("old.mp4", "wb+");
    assert(f && !mp4_begin(&mov, f));
    assert(!fseek(f, MP4_FRONT + 8, SEEK_SET));
    assert(t_frame(&mov, 0, 1) == 0 && t_frame(&mov, 1, 0) == 0);
    assert(!fseek(f, 28, SEEK_SET) && !mp4_moov(&mov, 2));
    fflush(f);
    static uint8_t buf[4096];
    assert(!fseek(f, 0, SEEK_SET) && fread(buf, 1, sizeof buf, f) == sizeof buf);
    uint8_t *mdhd = NULL;
    for (unsigned i = 0; i + 4 < sizeof buf; i++)
        if (!memcmp(buf + i, "mdhd", 4)) {
            mdhd = buf + i - 4;
            break;
        }
    assert(mdhd && mp4_be(mdhd + 20) == MP4_TIMESCALE);
    mdhd[20] = 0, mdhd[21] = 0, mdhd[22] = 0x03, mdhd[23] = 0xe8; /* 1000 */
    assert(!fseek(f, 0, SEEK_SET) && fwrite(buf, 1, sizeof buf, f) == sizeof buf);
    rewind(f);
    replay r;
    unsigned delay;
    static uint8_t dst[256];
    assert(replay_open(&r, f) && r.frames == 2 && r.timescale == 1000);
    assert(replay_next(&r, dst, sizeof dst, &delay) > 0 && delay == 1500000); /* 1500 ticks of 1 ms */
    free(r.meta);
    fclose(f);
}
static void avc_policy_test(void) {
    assert(avc_ticks(0) == 0 && avc_ticks(1000000) == 90000 && avc_ticks(16667) == 1500);
    avc_rate pal = avc_frame_rate(576, 0), pal_f = avc_frame_rate(288, SHM3_FMT_FIELD);
    avc_rate ntsc = avc_frame_rate(480, 0), ntsc_f = avc_frame_rate(240, SHM3_FMT_FIELD);
    assert(pal.q16 == 50u << 16 && pal.ticks == 1800 && pal_f.q16 == pal.q16);
    assert(ntsc.q16 == 3928227u && ntsc.ticks == 1502 && ntsc_f.q16 == ntsc.q16);
    assert(avc_capture_us(5000000, 4000000) == 5000000);
    assert(avc_capture_us(4000000, 4000000) == 4001000); /* repeated timestamp */
    assert(avc_capture_us(3000000, 4000000) == 4001000); /* went back */
    /* A 2 s (or 20 s) capture gap is no stall: nothing is waiting in the encoder. */
    assert(!avc_stalled(0, 20000000, 0) && !avc_stalled(2, 4000000, 0) && avc_stalled(1, 5000001, 0));
    assert(!avc_keep(0) && avc_keep(1));
    static n3_mp4 m;
    memset(&m, 0, sizeof m);
    assert(avc_roll_due(&m, 1, 1000) == 0);
    m.count = AVC_ROLL_FRAMES - 1;
    assert(avc_roll_due(&m, 1, 1000) == 0);
    m.count = AVC_ROLL_FRAMES;
    assert(avc_roll_due(&m, 0, 1000) == 0 && avc_roll_due(&m, 1, 1000) == 1);
    m.count = MP4_MAX;
    assert(avc_roll_due(&m, 0, 1000) == 2);
    m.count = 10, m.bytes = AVC_ROLL_BYTES;
    assert(avc_roll_due(&m, 0, 1000) == 0 && avc_roll_due(&m, 1, 1000) == 1);
    m.bytes = MP4_BYTES_MAX - 9000;
    assert(avc_roll_due(&m, 0, 1000) == 2);
    /* Orphans: only our own never-checkpointed layout, or an empty bench file. */
    uint8_t head[36] = {0};
    assert(avc_orphan(head, 36, 0, 1) && !avc_orphan(head, 36, 0, 0));
    assert(!avc_orphan(head, 36, 4096, 1));
    uint8_t dji[36] = {0, 0, 0, 24, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm'};
    assert(!avc_orphan(dji, 36, 1 << 20, 0));
}

static void avi_test(void) {
    static uint32_t pixels[640 * 360];
    static uint8_t jpg[DVR_JPEG_CAP];
    unsigned n = dvr_encode_jpeg_argb(pixels, 640, 360, jpg, sizeof jpg);
    assert(n > 0);
    uint8_t hdr[240], chunk[8] = {'0', '0', 'd', 'c'};
    dvr_build_avi_header(hdr, 640, 360, 40, 1, n + 8, 0);
    dvr_le32(chunk + 4, n);
    FILE *f = fopen("roundtrip.avi", "wb+");
    assert(f);
    fwrite(hdr, 1, 240, f);
    fwrite(chunk, 1, 8, f);
    fwrite(jpg, 1, n, f);
    rewind(f);
    replay r;
    assert(replay_open(&r, f));
    unsigned delay;
    assert(replay_next(&r, jpg, sizeof jpg, &delay) == (int)n && delay == 25000);
    assert(!mjd_decode(jpg, n, pixels, 640, 360));
    assert((pixels[100] & 255) < 5);
    assert(mjd_decode(jpg, 12, pixels, 640, 360) < 0);
    uint8_t bad[] = {255, 216, 255, 196, 0, 3, 0};
    assert(mjd_decode(bad, sizeof bad, pixels, 640, 360) < 0);
    fclose(f);
}
/* DRI (Issue #29 #9): restart markers are not supported, so a non-zero interval
 * is refused in mjd_parse instead of being decoded into garbage. */
static void mjd_dri_test(void) {
    static uint32_t pixels[640 * 360];
    static uint8_t jpg[DVR_JPEG_CAP], dri[DVR_JPEG_CAP + 6];
    unsigned n = dvr_encode_jpeg_argb(pixels, 640, 360, jpg, sizeof jpg);
    assert(n > 4 && jpg[0] == 0xff && jpg[1] == 0xd8);
    const uint8_t seg[6] = {0xff, 0xdd, 0, 4, 0, 1}; /* DRI, interval 1 MCU */
    memcpy(dri, jpg, 2);
    memcpy(dri + 2, seg, 6);
    memcpy(dri + 8, jpg + 2, n - 2);
    mjd_ctx_t c = {0};
    assert(mjd_parse(&c, dri, n + 6) == -8);
    assert(mjd_decode(dri, n + 6, pixels, 640, 360) == -8);
    dri[7] = 0; /* DRI with interval 0 means "no restarts": still decodes */
    assert(mjd_decode(dri, n + 6, pixels, 640, 360) == 0);
}
/* Truncated and bit-flipped JPEG and AVI input (Issue #29 #3): every call must
 * return cleanly. Run under ASan/UBSan in CI via N3_TEST_CFLAGS. */
static uint32_t t_rng = 0x2545f491u;
static uint32_t t_next(void) {
    t_rng = t_rng * 1664525u + 1013904223u;
    return t_rng >> 8;
}
static void t_replay_bytes(const uint8_t *data, unsigned len, uint32_t *pixels) {
    static uint8_t dst[DVR_JPEG_CAP];
    FILE *f = fopen("fuzz.avi", "wb+");
    assert(f && fwrite(data, 1, len, f) == len);
    rewind(f);
    replay r;
    unsigned delay;
    int k;
    if (replay_open(&r, f))
        while ((k = replay_next(&r, dst, sizeof dst, &delay)) != 0 && k != -1)
            if (k > 0)
                (void)mjd_decode(dst, (mjd_u32)k, pixels, 640, 360);
    free(r.meta);
    fclose(f);
}
static void media_fuzz_test(void) {
    static uint32_t pixels[640 * 360];
    static uint8_t jpg[DVR_JPEG_CAP], avi[DVR_JPEG_CAP + 256], buf[DVR_JPEG_CAP + 256];
    for (unsigned i = 0; i < 640 * 360; i++) /* gradient: exercises many Huffman codes */
        pixels[i] = 0xff000000u | ((i % 640 * 2) & 255) << 16 | ((i / 640 * 3) & 255) << 8 | (i % 251);
    unsigned n = dvr_encode_jpeg_argb(pixels, 640, 360, jpg, sizeof jpg);
    assert(n > 700 && !mjd_decode(jpg, n, pixels, 640, 360));
    for (unsigned len = 0; len < n; len += len < 700 ? 1 : (n >> 6) | 1) /* every header cut */
        (void)mjd_decode(jpg, len, pixels, 640, 360);
    for (int i = 0; i < 300; i++) {
        memcpy(buf, jpg, n);
        for (int flips = 1 + i % 4; flips; flips--)
            buf[t_next() % (i & 1 ? 700 : n)] ^= (uint8_t)(1u << (t_next() & 7)); /* odd: headers */
        (void)mjd_decode(buf, n, pixels, 640, 360);
    }
    /* One-frame AVI as the recorder writes it. */
    unsigned total = 240 + 8 + n + (n & 1);
    dvr_build_avi_header(avi, 640, 360, 50, 1, n + 8, 0);
    memcpy(avi + 240, "00dc", 4);
    dvr_le32(avi + 244, n);
    memcpy(avi + 248, jpg, n);
    avi[248 + n] = 0;
    t_replay_bytes(avi, total, pixels);
    for (unsigned len = 0; len < total; len += len < 300 ? 1 : (total >> 6) | 1)
        t_replay_bytes(avi, len, pixels);
    for (int i = 0; i < 200; i++) {
        memcpy(buf, avi, total);
        for (int flips = 1 + i % 3; flips; flips--)
            buf[t_next() % (i & 1 ? 248 : total)] ^= (uint8_t)(1u << (t_next() & 7)); /* odd: header */
        t_replay_bytes(buf, total, pixels);
    }
}
/* ---- AVI timeline and write errors (audit P1-8) ---- */
static int fail_after = -1;
static int t_write(void *ctx, const void *buf, dvr_u32 len) {
    if (fail_after >= 0 && (dvr_u32)fail_after < len)
        return -1;
    if (fail_after >= 0)
        fail_after -= (int)len;
    return fwrite(buf, 1, len, (FILE *)ctx) == len ? 0 : -1;
}
static void avi_grid_test(void) {
    assert(DVR_MAX_FRAMES == 54000u);
    assert(dvr_grid_fps(576, 0) == 50 && dvr_grid_fps(288, 1) == 50 && dvr_grid_fps(480, 0) == 60 &&
           dvr_grid_fps(240, 1) == 60);
    dvr_grid_t g = {0};
    assert(dvr_grid_place(&g, 50, 1000000) == 0 && g.base_us == 1000000);
    g.nframes = 1;
    assert(dvr_grid_place(&g, 50, 1020000) == 0); /* on time */
    g.nframes = 2;
    assert(dvr_grid_place(&g, 50, 1100000) == 3); /* slots 2, 3, 4 empty */
    g.nframes = 6;
    assert(dvr_grid_place(&g, 50, 1105000) == -1 && g.dropped == 1); /* slot 5 already filled */
    assert(dvr_grid_place(&g, 50, 900000) == -1 && g.dropped == 2);
    /* 100 s outage: padded 10 s, then the grid restarts at the next frame. */
    assert(dvr_grid_place(&g, 50, 101000000) == 500);
    g.nframes = 507;
    assert(dvr_grid_place(&g, 50, 101020000) == 0);

    /* A clip with dropped frames still plays in real time: zero-size chunks hold. */
    static uint32_t pixels[640 * 360];
    static uint8_t jpg[DVR_JPEG_CAP], dst[DVR_JPEG_CAP];
    static dvr_idx_entry_t idx[8];
    unsigned n = dvr_encode_jpeg_argb(pixels, 640, 360, jpg, sizeof jpg);
    FILE *f = fopen("grid.avi", "wb+");
    uint8_t hdr[240];
    assert(f && fwrite(hdr, 1, 240, f) == 240);
    dvr_grid_t w = {.fps = 50};
    assert(!dvr_avi_put(&w, idx, 8, jpg, n, t_write, f));
    assert(!dvr_avi_put(&w, idx, 8, NULL, 0, t_write, f) && !dvr_avi_put(&w, idx, 8, NULL, 0, t_write, f));
    assert(!dvr_avi_put(&w, idx, 8, jpg, n, t_write, f));
    assert(w.nframes == 4 && w.placeholders == 2 && idx[1].size == 0 && idx[1].offset == 4 + 8 + ((n + 1) & ~1u));
    assert(dvr_idx_flags(&idx[0]) == 0x10 && dvr_idx_flags(&idx[1]) == 0);
    dvr_build_avi_header(hdr, 640, 360, w.fps, w.nframes, w.movi_bytes, 0);
    assert(!fseek(f, 0, SEEK_SET) && fwrite(hdr, 1, 240, f) == 240);
    rewind(f);
    replay r;
    unsigned delay;
    assert(replay_open(&r, f) && r.frames == 4 && r.fps == 50);
    assert(replay_next(&r, dst, sizeof dst, &delay) == (int)n && delay == 20000);
    assert(replay_next(&r, dst, sizeof dst, &delay) == REPLAY_HOLD && delay == 20000);
    assert(replay_next(&r, dst, sizeof dst, &delay) == REPLAY_HOLD);
    assert(replay_next(&r, dst, sizeof dst, &delay) == (int)n);
    assert(!replay_next(&r, dst, sizeof dst, &delay));
    /* A failed write is reported and does not count the frame. */
    fail_after = 4;
    assert(dvr_avi_put(&w, idx, 8, jpg, n, t_write, f) == -1 && w.nframes == 4);
    fail_after = 8;
    assert(dvr_avi_put(&w, idx, 8, jpg, n, t_write, f) == -1 && w.nframes == 4);
    fail_after = -1;
    fclose(f);
}
/* Issue #46: MP4 replay writes the decoded 4:2:0 planes straight into the NV12 surface. */
static int ov_on_row(const void *ctx, int y, int chroma) {
    (void)ctx;
    return y + chroma >= 2 && y < 4; /* an item on display rows 2-3, as ui_on_row reports it */
}
static int ov_calls;
static void ov_compose(uint8_t *row, int y, int chroma, const void *ctx) {
    assert(ctx == &ov_calls && y >= 1 && y <= 3);
    ov_calls++;
    memset(row, chroma ? 0xc0 : 0xe0, 4);
}
static void play_nv12_test(void) {
    enum { W = 64, H = 8, SY = 72, SC = 40, DS = 96 };
    static uint8_t y[SY * H], u[SC * H / 2], v[SC * H / 2], dst[DS * H * 3 / 2];
    for (unsigned i = 0; i < sizeof y; i++)
        y[i] = (uint8_t)(i * 7 + 1);
    for (unsigned i = 0; i < sizeof u; i++) {
        u[i] = (uint8_t)(i * 3 + 100);
        v[i] = (uint8_t)(i * 5 + 200);
    }
    uint8_t *plane[3] = {y, u, v};
    const int stride[3] = {SY, SC, SC};
    for (int pass = 0; pass < 2; pass++) {
        play_overlay ov = {ov_on_row, ov_compose, &ov_calls};
        memset(dst, 0x5a, sizeof dst);
        ov_calls = 0;
        assert(play_to_nv12(plane, stride, W, H, dst, DS, pass ? &ov : NULL));
        for (unsigned r = 0; r < H; r++)
            for (unsigned x = 0; x < DS; x++) {
                uint8_t want = x >= W ? 0x5a : pass && (r == 2 || r == 3) && x < 4 ? 0xe0 : y[r * SY + x];
                assert(dst[r * DS + x] == want);
            }
        for (unsigned c = 0; c < H / 2; c++)
            for (unsigned x = 0; x < DS; x++) {
                uint8_t want = x >= W                       ? 0x5a
                               : pass && c == 1 && x < 4    ? 0xc0 /* chroma row of display rows 2-3 */
                               : x & 1                      ? v[c * SC + x / 2]
                                                            : u[c * SC + x / 2];
                assert(dst[DS * H + c * DS + x] == want);
            }
        assert(ov_calls == (pass ? 3 : 0)); /* luma 2 and 3, chroma 1: no other row was composed */
    }
    /* Widths the surface cannot take are refused before anything is written. */
    memset(dst, 0x5a, sizeof dst);
    assert(!play_to_nv12(plane, stride, W + 1, H, dst, DS, NULL));
    assert(!play_to_nv12(plane, stride, W, H, dst, W - 2, NULL));
    assert(!play_to_nv12(plane, stride, PLAY_NV12_MAX_W + 2, H, dst, 4096, NULL));
    assert(dst[0] == 0x5a);
    printf("n3_media: play_to_nv12 ok\n");
}
/* Issue #46: late pictures are decoded but not drawn so a clip keeps 1.0x speed. */
static void replay_pace_test(void) {
    const unsigned period = 16667;
    uint64_t due = 5000000;
    unsigned dropped = 0;
    assert(replay_pace(due + 40000, &due, 0, &dropped) && dropped == 0); /* first picture: always */
    assert(replay_pace(due, &due, period, &dropped));                    /* on time */
    assert(replay_pace(due + period, &due, period, &dropped));           /* within a frame */
    for (unsigned i = 1; i <= REPLAY_MAX_DROPS; i++) {
        assert(!replay_pace(due + period + 1, &due, period, &dropped));
        assert(dropped == i);
    }
    assert(replay_pace(due + period + 1, &due, period, &dropped) && dropped == 0); /* every 4th drawn */
    /* A 60 fps clip whose drawn pictures take 19 ms (14 ms decode + the copy into the
     * surface): some are dropped, the clip clock never restarts (no slow motion) and
     * playback ends on time. */
    uint64_t now = 0;
    unsigned shown = 0, total = 600, restarts = 0;
    due = 0;
    dropped = 0;
    for (unsigned i = 0; i < total; i++) {
        if (now < due)
            now = due;
        uint64_t before = due;
        int show = replay_pace(now, &due, period, &dropped);
        restarts += due != before;
        shown += show;
        now += show ? 19000 : 14000;
        due += period;
    }
    assert(!restarts && due == (uint64_t)total * period);
    assert(now <= due + 2 * period && shown < total && shown > total / 2);
    /* Over a second behind (SD stall): the clock restarts and the picture is drawn. */
    due = 1000;
    dropped = 2;
    assert(replay_pace(due + REPLAY_RESYNC_US + 1, &due, period, &dropped));
    assert(due == 1000 + REPLAY_RESYNC_US + 1 && dropped == 0);
    printf("n3_media: replay_pace ok (%u of %u drawn at 19 ms each)\n", shown, total);
}

int main(void) {
    guard_test();
    guard_lease_test();
    avc_test();
    mp4_crash_test();
    mp4_worst_case_test();
    mp4_old_layout_test();
    avc_policy_test();
    avi_test();
    mjd_dri_test();
    media_fuzz_test();
    avi_grid_test();
    play_nv12_test();
    replay_pace_test();
    printf("n3_media: all tests passed\n");
    return 0;
}
