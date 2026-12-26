/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Read only the two layouts produced by this project. */
#include "n3_mjdec.h"
#include "n3_mp4.h"
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#define REPLAY_AVI_MAX 54000u /* 15 min on the 60 fps AVI grid */
#define REPLAY_HOLD (-2)       /* AVI placeholder: keep the previous picture for *delay */
#define REPLAY_MAX_DELAY 3000000u
typedef struct {
    FILE *f;
    unsigned frames, index, fps, timescale;
    uint8_t *meta, *sizes, *timing;
    uint8_t config[528];
    unsigned config_size;
    unsigned period; /* MP4: delay of the last packet read, used for the pictures the decoder drains at the end */
} replay;
static unsigned read_be(const uint8_t *p) {
    return ((unsigned)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}
static int replay_open(replay *r, FILE *f) {
    uint8_t h[240];
    *r = (replay){.f = f};
    if (fread(h, 1, sizeof h, f) != sizeof h)
        return 0;
    if (!memcmp(h, "RIFF", 4) && !memcmp(h + 8, "AVI ", 4) && !memcmp(h + 188, "MJPG", 4) &&
        !memcmp(h + 236, "movi", 4) && mp4_le(h + 176) == 640 && mp4_le(h + 180) == 360) {
        r->fps = mp4_le(h + 132);
        r->frames = mp4_le(h + 140);
        return r->frames && r->frames <= REPLAY_AVI_MAX && r->fps && r->fps <= 120;
    }
    /* moov at 28 (older builds) or behind the checkpoint selector (n3_mp4.h). A clip
     * cut by a power loss plays up to its last checkpoint. */
    uint32_t bytes = 0;
    long at = memcmp(h + 4, "ftypisom", 8) ? 0 : mp4_locate(f, &bytes);
    if (!at || bytes < 256 || bytes > MP4_FRONT)
        return 0;
    r->meta = malloc(bytes);
    if (!r->meta || fseek(f, at, SEEK_SET) || fread(r->meta, 1, bytes, f) != bytes)
        return 0;
    uint8_t *p = r->meta, *end = p + bytes;
    /* Descend the single video track. Reject foreign sample layouts. */
    const char *path[] = {"moov", "trak", "mdia", "minf", "stbl"};
    r->timescale = 1000; /* builds before n3_mp4.h's 90 kHz clips */
    for (unsigned i = 0; i < 5; i++) {
        while (end - p >= 8 && memcmp(p + 4, path[i], 4)) {
            unsigned n = read_be(p);
            if (n < 8 || n > end - p)
                return 0;
            if (i == 3 && !memcmp(p + 4, "mdhd", 4) && n >= 24 && !p[8])
                r->timescale = read_be(p + 20);
            p += n;
        }
        if (end - p < 8 || read_be(p) < 8 || read_be(p) > end - p)
            return 0;
        end = p + read_be(p);
        p += 8;
    }
    unsigned times = 0, data = 0;
    if (!r->timescale || r->timescale > 1000000)
        return 0;
    while (end - p >= 8) {
        unsigned n = read_be(p);
        if (n < 8 || n > end - p)
            return 0;
        if (!memcmp(p + 4, "stsz", 4)) {
            if (n < 20 || read_be(p + 12))
                return 0;
            r->frames = read_be(p + 16);
            if (!r->frames || r->frames > MP4_MAX || n != 20 + 4 * r->frames)
                return 0;
            r->sizes = p + 20;
        } else if (!memcmp(p + 4, "stts", 4)) {
            if (n < 16)
                return 0;
            times = read_be(p + 12);
            if (!times || times > MP4_MAX || n != 16 + times * 8)
                return 0;
            r->timing = p + 16;
        } else if (!memcmp(p + 4, "stco", 4)) {
            if (n != 20 || read_be(p + 12) != 1)
                return 0;
            data = read_be(p + 16);
        } else if (!memcmp(p + 4, "stsd", 4)) {
            if (n < 120 || memcmp(p + 20, "avc1", 4) || memcmp(p + 106, "avcC", 4))
                return 0;
            unsigned a = 116;
            r->config_size = 0;
            for (int j = 0; j < 2; j++) {
                if (a + 2 > n)
                    return 0;
                unsigned len = (p[a] << 8) | p[a + 1];
                a += 2;
                if (!len || len > 255 || a + len > n || (p[a] & 31) != 7 + j)
                    return 0;
                memcpy(r->config + r->config_size, "\0\0\0\1", 4);
                r->config_size += 4;
                memcpy(r->config + r->config_size, p + a, len);
                r->config_size += len;
                a += len + 1;
            }
        }
        p += n;
    }
    return r->frames && times == r->frames && r->config_size && data >= 36 &&
           !fseek(f, (long)data, SEEK_SET);
}
static int replay_next(replay *r, uint8_t *dst, unsigned cap, unsigned *delay) {
    if (r->index >= r->frames)
        return 0;
    unsigned i = r->index++;
    if (r->fps) {
        uint8_t header[8];
        if (fread(header, 1, 8, r->f) != 8 || memcmp(header, "00dc", 4))
            return -1;
        unsigned n = mp4_le(header + 4);
        *delay = 1000000 / r->fps;
        if (!n) /* placeholder for a frame the recorder dropped: hold the picture */
            return REPLAY_HOLD;
        if (n < 4 || n > cap || fread(dst, 1, n, r->f) != n || dst[0] != 255 || dst[1] != 216 ||
            dst[n - 2] != 255 || dst[n - 1] != 217)
            return -1;
        if (n & 1)
            fgetc(r->f);
        return n;
    }
    unsigned n = read_be(r->sizes + i * 4), skip = i ? 0 : r->config_size;
    uint64_t ticks = read_be(r->timing + i * 8 + 4);
    if (!ticks || n < 5 || skip > cap || n > cap - skip)
        return -1;
    /* A long capture gap (scan, retune, radio recovery) is real time in the clip; the
     * player waits at most 3 s on it. */
    uint64_t us = ticks * 1000000u / r->timescale;
    *delay = us > REPLAY_MAX_DELAY ? REPLAY_MAX_DELAY : us ? (unsigned)us : 1;
    memcpy(dst, r->config, skip);
    dst += skip;
    if (fread(dst, 1, n, r->f) != n)
        return -1;
    for (unsigned a = 0; a < n;) {
        if (n - a < 5)
            return -1;
        unsigned len = read_be(dst + a);
        if (!len || len > n - a - 4)
            return -1;
        memcpy(dst + a, "\0\0\0\1", 4);
        a += 4 + len;
    }
    return n + skip;
}
/* ---- Real-time pacing (issue #46) ----
 * A picture more than one frame period behind the clip's clock is decoded but not drawn,
 * so the clip keeps 1.0x speed. At least every (REPLAY_MAX_DROPS + 1)th picture is drawn,
 * and more than REPLAY_RESYNC_US behind (an SD stall) the clock restarts from now.
 * The caller only asks once now >= *due. */
#define REPLAY_MAX_DROPS 3u
#define REPLAY_RESYNC_US 1000000u
static int replay_pace(uint64_t now, uint64_t *due, unsigned period, unsigned *dropped) {
    if (now - *due > REPLAY_RESYNC_US)
        *due = now;
    if (!period || now - *due <= period || *dropped >= REPLAY_MAX_DROPS) {
        *dropped = 0;
        return 1;
    }
    ++*dropped;
    return 0;
}

/* ---- Decoded 4:2:0 planes straight into an NV12 surface of the same size ----
 * What goes on top (the banner) is composed per row in ordinary memory and then copied:
 * the display surface is never read back (it is not cached). Same row convention as
 * render_rows: chroma row c is composed as display row 2c with chroma = 1. */
#define PLAY_NV12_MAX_W 1920u
typedef struct {
    int (*on_row)(const void *ctx, int y, int chroma);
    void (*compose)(uint8_t *row, int y, int chroma, const void *ctx);
    const void *ctx;
} play_overlay;
static void play_uv_row(uint8_t *dst, const uint8_t *u, const uint8_t *v, unsigned n) {
    unsigned x = 0;
#if defined(__aarch64__)
    for (; x + 16 <= n; x += 16) {
        uint8x16x2_t uv = {{vld1q_u8(u + x), vld1q_u8(v + x)}};
        vst2q_u8(dst + 2 * x, uv);
    }
#endif
    for (; x < n; x++) {
        dst[2 * x] = u[x];
        dst[2 * x + 1] = v[x];
    }
}
static int play_to_nv12(uint8_t *const plane[3], const int stride[3], unsigned w, unsigned h,
                        uint8_t *dst, unsigned dst_stride, const play_overlay *ov) {
    uint8_t row[PLAY_NV12_MAX_W];
    if (!w || w > PLAY_NV12_MAX_W || w > dst_stride || (w | h) & 1)
        return 0;
    uint8_t *uv = dst + (size_t)dst_stride * h;
    for (unsigned y = 0; y < h; y++) {
        const uint8_t *luma = plane[0] + (size_t)y * stride[0];
        if (ov && ov->on_row(ov->ctx, (int)y, 0)) {
            memcpy(row, luma, w);
            ov->compose(row, (int)y, 0, ov->ctx);
            luma = row;
        }
        memcpy(dst + (size_t)y * dst_stride, luma, w);
        if (!(y & 1))
            continue;
        unsigned c = y / 2;
        uint8_t *to = uv + (size_t)c * dst_stride;
        int top = ov && ov->on_row(ov->ctx, (int)y - 1, 1);
        play_uv_row(top ? row : to, plane[1] + (size_t)c * stride[1], plane[2] + (size_t)c * stride[2], w / 2);
        if (top) {
            ov->compose(row, (int)y - 1, 1, ov->ctx);
            memcpy(to, row, w);
        }
    }
    return 1;
}
#ifndef N3_REPLAY_TEST
/* ABI used by the N3 system libavcodec. AVPacket +0x18 is data, +0x2c is size. */
typedef struct {
    uint8_t *data[8];
    int stride[8];
    void *ext;
    int w, h, samples, format;
} frame_prefix;
static struct {
    void *lib, *ctx;
    frame_prefix *frame;
    void (*free_ctx)(void **);
    void (*free_frame)(frame_prefix **);
    void (*packet_init)(void *);
    int (*decode)(void *, frame_prefix *, int *, void *);
} av;
static void replay_close(replay *r) {
    if (av.frame)
        av.free_frame(&av.frame);
    if (av.ctx)
        av.free_ctx(&av.ctx);
    if (r->f)
        fclose(r->f);
    free(r->meta);
    *r = (replay){0};
}
/* AVDictionary helpers live in libavutil; a dlsym on libavcodec's handle also searches
 * its dependencies. Without them the decoder opens single-threaded as before. */
static void *av_util_sym(const char *name) {
    void *f = dlsym(av.lib, name);
    if (!f)
        f = dlsym(RTLD_DEFAULT, name);
    if (!f) {
        void *util = dlopen("libavutil.so", RTLD_NOW);
        if (util)
            f = dlsym(util, name); /* left open: libavcodec keeps it loaded anyway */
    }
    return f;
}
/* A single A55 decodes 1080p60 H.264 at ~20 fps (issue #46): ask for frame threads.
 * Options go through an AVDictionary by name, so no AVCodecContext offset is needed. */
#define REPLAY_DECODE_THREADS "3"
static int h264_open(void) {
    if (!av.lib)
        av.lib = dlopen("libavcodec.so", RTLD_NOW);
    if (!av.lib)
        return 0;
    void (*reg)(void) = dlsym(av.lib, "avcodec_register_all");
    void *(*find)(const char *) = dlsym(av.lib, "avcodec_find_decoder_by_name");
    void *(*alloc)(void *) = dlsym(av.lib, "avcodec_alloc_context3");
    int (*start)(void *, void *, void **) = dlsym(av.lib, "avcodec_open2");
    frame_prefix *(*frame)(void) = dlsym(av.lib, "av_frame_alloc");
    int (*dict_set)(void **, const char *, const char *, int) = av_util_sym("av_dict_set");
    void (*dict_free)(void **) = av_util_sym("av_dict_free");
    av.free_ctx = dlsym(av.lib, "avcodec_free_context");
    av.free_frame = dlsym(av.lib, "av_frame_free");
    av.decode = dlsym(av.lib, "avcodec_decode_video2");
    av.packet_init = dlsym(av.lib, "av_init_packet");
    if (!reg || !find || !alloc || !start || !frame || !av.free_ctx || !av.free_frame || !av.decode ||
        !av.packet_init)
        return 0;
    reg();
    void *decoder = find("h264");
    if (!decoder || !(av.ctx = alloc(decoder)) || !(av.frame = frame()))
        return 0;
    void *opts = NULL;
    int threaded = dict_set && dict_free && dict_set(&opts, "threads", REPLAY_DECODE_THREADS, 0) >= 0 &&
                   dict_set(&opts, "thread_type", "frame", 0) >= 0;
    if (!threaded && dict_free)
        dict_free(&opts);
    /* The display thread is pinned to core 3 and the decoder's threads, started in
     * avcodec_open2, inherit that: let them use cores 1-3 (never the USB core 0), then
     * put the display thread back. */
    cpu_set_t pinned, wide;
    int repin = threaded && !sched_getaffinity(0, sizeof pinned, &pinned);
    if (repin) {
        CPU_ZERO(&wide);
        for (int i = 1; i <= 3; i++)
            CPU_SET(i, &wide);
        repin = !sched_setaffinity(0, sizeof wide, &wide);
    }
    int rc = start(av.ctx, decoder, threaded ? &opts : NULL);
    if (repin)
        (void)sched_setaffinity(0, sizeof pinned, &pinned);
    if (dict_free)
        dict_free(&opts); /* avcodec_open2 leaves the options it did not take */
    fprintf(stderr, "Replay H.264 decoder: %s (rc=%d)\n",
            threaded ? REPLAY_DECODE_THREADS " frame threads" : "1 thread, no av_dict_set", rc);
    return !rc;
}
/* Decode the next picture. AVI (640x360 MJPEG): into canvas, returns 1. MP4 (1920x1080
 * H.264): straight into the NV12 surface nv12 with the overlay on top, returns 2; with
 * show == 0 the picture is decoded (later ones refer to it) but not drawn. 0: end or error.
 * Frame threads hand pictures back a few packets late (got == 0 at first); at the end of
 * the clip empty packets drain them, each shown for the period of the last packet read. */
static int replay_frame(replay *r, int show, uint32_t *canvas, uint8_t *nv12, unsigned nv12_stride,
                        const play_overlay *ov, unsigned *delay) {
    static uint8_t data[2097152 + 64];
    if (r->fps) {
        int len = replay_next(r, data, sizeof data - 64, delay);
        if (len == REPLAY_HOLD)
            return 1;
        return len > 0 && mjd_decode(data, len, canvas, 640, 360) == 0;
    }
    if (!av.ctx && !h264_open())
        return 0;
    frame_prefix *v = av.frame;
    for (int got = 0; !got;) {
        int len = replay_next(r, data, sizeof data - 64, delay);
        if (len < 0)
            return 0;
        struct {
            uint64_t prefix[3];
            uint8_t *data;
            int pad[3];
            int size;
            uint64_t rest[24];
        } pkt = {0};
        av.packet_init(&pkt);
        if (len) {
            memset(data + len, 0, 64);
            pkt.data = data;
            pkt.size = len;
            r->period = *delay;
        } else {
            *delay = r->period ? r->period : 16667;
        }
        if (av.decode(av.ctx, v, &got, &pkt) < 0 || (!len && !got))
            return 0;
    }
    if (v->w != 1920 || v->h != 1080 || (v->format != 0 && v->format != 12))
        return 0;
    for (int j = 0; j < 3; j++)
        if (!v->data[j] || v->stride[j] < (j ? 960 : 1920) || v->stride[j] > 8192)
            return 0;
    return !show || play_to_nv12(v->data, v->stride, 1920, 1080, nv12, nv12_stride, ov) ? 2 : 0;
}
#endif
