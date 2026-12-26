/* SPDX-License-Identifier: GPL-3.0-or-later */
/* N3 AVC access units -> single track ISO BMFF, no B frames.
 *
 * Crash-safe layout (audit P0-10). A battery pull is how most FPV sessions
 * end, so the file is valid at every moment, not only after mp4_finish():
 *
 *   0            ftyp (28 bytes)
 *   28           free selector: its size skips to the active moov slot
 *   512 | 1 MiB  moov for the samples written so far, then a free box up to
 *   MP4_FRONT    mdat: size 0 (to end of file) while recording, exact at finish
 *
 * mp4_checkpoint() makes the sample data durable, writes a complete moov into
 * the slot the selector does not point at (inside a free box, so invisible),
 * makes that durable, and only then rewrites the 8-byte selector header. A cut
 * at any point leaves the previous or the new moov, each describing a prefix
 * of samples that is already on disk; bytes after that prefix sit inside the
 * size-0 mdat and are ignored. Each IDR sample also carries SPS and PPS in band,
 * so even a clip cut before its first checkpoint can be rebuilt from the mdat.
 *
 * Times are in MP4_TIMESCALE (90 kHz) ticks, from the capture timestamp. */
#ifndef N3_MP4_H
#define N3_MP4_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#define mp4_fsync(fd) _commit(fd)
#else
#include <unistd.h>
#define mp4_fsync(fd) fsync(fd)
#endif

#define MP4_MAX 54000u                  /* frames per file: 15 min at 60 fps */
#define MP4_BYTES_MAX (1u << 30)        /* sample bytes per file */
#define MP4_FRONT (2u * 1024u * 1024u)  /* two moov slots, worst case ~0.9 MiB each */
#define MP4_SLOT_A 512u
#define MP4_SLOT_B (MP4_FRONT / 2u)
#define MP4_TIMESCALE 90000u
#define MP4_SKIP 1                      /* mp4_nals: nothing written (waiting for an IDR, or no picture) */
typedef struct {
    FILE *file;
    unsigned count, bytes, nsps, npps, keys;
    unsigned saved;                     /* samples described by the on-disk moov */
    int slot;                           /* active moov slot: -1 none, 0 = A, 1 = B */
    uint32_t frame_ticks;               /* nominal frame duration, for the last sample */
    uint8_t sps[256], pps[256];
    uint32_t sizes[MP4_MAX], times[MP4_MAX], sync[MP4_MAX];
} n3_mp4;

static void be32(FILE *f, uint32_t v) {
    const uint8_t b[] = {v >> 24, v >> 16, v >> 8, v};
    fwrite(b, 1, 4, f);
}
static void zeros(FILE *f, unsigned n) {
    while (n--)
        fputc(0, f);
}
static long box(FILE *f, const char *id) {
    long off = ftell(f);
    be32(f, 0);
    fwrite(id, 1, 4, f);
    return off;
}
static int end_box(FILE *f, long pos) {
    long end = ftell(f);
    if (pos < 0 || end < pos + 8 || fseek(f, pos, SEEK_SET))
        return -1;
    be32(f, (uint32_t)(end - pos));
    return fseek(f, end, SEEK_SET) || ferror(f) ? -1 : 0;
}
static int mp4_durable(FILE *f) {
    return fflush(f) || ferror(f) || mp4_fsync(fileno(f)) ? -1 : 0;
}
/* Shared by mp4_begin and mp4_next: the selector covers the whole front. */
static int mp4_layout(n3_mp4 *m) {
    FILE *f = m->file;
    if (fseek(f, 0, SEEK_SET))
        return -1;
    be32(f, 28);
    fwrite("ftypisom", 1, 8, f);
    be32(f, 512);
    fwrite("isomavc1mp41", 1, 12, f);
    be32(f, MP4_FRONT - 28);
    fwrite("free", 1, 4, f);
    if (fseek(f, MP4_FRONT, SEEK_SET))
        return -1;
    be32(f, 0); /* mdat runs to the end of the file until mp4_finish */
    fwrite("mdat", 1, 4, f);
    return ferror(f) ? -1 : 0;
}
static int mp4_begin(n3_mp4 *m, FILE *f) {
    memset(m, 0, sizeof *m);
    m->file = f;
    m->slot = -1;
    m->frame_ticks = MP4_TIMESCALE / 60u;
    return mp4_layout(m);
}
/* Next segment after a rollover: same stream, so keep SPS/PPS and frame rate. */
static int mp4_next(n3_mp4 *m, FILE *f) {
    unsigned nsps = m->nsps, npps = m->npps;
    uint32_t ticks = m->frame_ticks;
    uint8_t sps[256], pps[256];
    memcpy(sps, m->sps, sizeof sps);
    memcpy(pps, m->pps, sizeof pps);
    if (mp4_begin(m, f))
        return -1;
    m->nsps = nsps;
    m->npps = npps;
    m->frame_ticks = ticks;
    memcpy(m->sps, sps, sizeof sps);
    memcpy(m->pps, pps, sizeof pps);
    return 0;
}
static size_t annex_start(const uint8_t *p, size_t n, size_t i) {
    for (; i + 3 <= n; ++i)
        if (!p[i] && !p[i + 1] && (p[i + 2] == 1 || (!p[i + 2] && i + 3 < n && p[i + 3] == 1)))
            return i;
    return n;
}
/* 1 if this Annex B access unit holds an IDR slice. */
static int mp4_is_key(const uint8_t *p, size_t n) {
    for (size_t i = annex_start(p, n, 0); i < n;) {
        size_t a = i + (p[i + 2] == 1 ? 3 : 4);
        if (a < n && (p[a] & 31) == 5)
            return 1;
        i = annex_start(p, n, a);
    }
    return 0;
}
static int mp4_put_nal(n3_mp4 *m, const uint8_t *p, size_t len, unsigned *bytes) {
    be32(m->file, (uint32_t)len);
    if (fwrite(p, 1, len, m->file) != len)
        return -1;
    *bytes += 4 + (unsigned)len;
    return 0;
}
/* Caller supplies one complete frame or a config block. Returns 0 when the
 * frame was written, MP4_SKIP when a segment still waits for its first IDR or
 * the buffer holds no picture (no VCL NAL unit), -1 on a malformed unit, a full
 * file or a write error. */
static int mp4_nals(n3_mp4 *m, const uint8_t *p, size_t n, uint32_t ticks, int config) {
    if (m->count >= MP4_MAX || !n || n > 4096 * 1024 || m->bytes > MP4_BYTES_MAX - n - 1024 ||
        annex_start(p, n, 0) != 0)
        return -1;
    /* Pass 1: validate, keep parameter sets, classify. */
    unsigned key = 0, vcl = 0;
    for (size_t i = 0; i < n;) {
        size_t a = i + (p[i + 2] == 1 ? 3 : 4);
        i = annex_start(p, n, a);
        if (i <= a)
            return -1;
        size_t len = i - a;
        int type = p[a] & 31;
        if (type == 7 || type == 8) {
            if (len > 255 || (type == 7 && len < 4))
                return -1;
            uint8_t *buf = type == 7 ? m->sps : m->pps;
            unsigned *saved = type == 7 ? &m->nsps : &m->npps;
            if (*saved && (*saved != len || memcmp(buf, p + a, len)))
                return -1;
            memcpy(buf, p + a, len);
            *saved = (unsigned)len;
        }
        key |= type == 5;
        vcl |= type == 1 || type == 5;
    }
    if (config)
        return 0;
    /* Valid NAL units but no picture (SEI, AUD, parameter sets): nothing to write.
     * The parameter sets were kept above for the next IDR. */
    if (!vcl)
        return MP4_SKIP;
    if (!m->nsps || !m->npps || (m->count && ticks <= m->times[m->count - 1]))
        return -1;
    if (!m->count && !key)
        return MP4_SKIP;
    /* Pass 2: an IDR sample starts with SPS and PPS; the frame's own copies are dropped. */
    unsigned bytes = 0;
    if (key && (mp4_put_nal(m, m->sps, m->nsps, &bytes) || mp4_put_nal(m, m->pps, m->npps, &bytes)))
        return -1;
    for (size_t i = 0; i < n;) {
        size_t a = i + (p[i + 2] == 1 ? 3 : 4);
        i = annex_start(p, n, a);
        int type = p[a] & 31;
        if (type != 7 && type != 8 && mp4_put_nal(m, p + a, i - a, &bytes))
            return -1;
    }
    if (key)
        m->sync[m->keys++] = m->count + 1;
    m->times[m->count] = ticks;
    m->sizes[m->count++] = bytes;
    m->bytes += bytes;
    return 0;
}
static uint32_t mp4_le(const uint8_t *p) {
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}
static int mp4_extra(n3_mp4 *m, const uint8_t *p, size_t n) {
    while (n >= 20) {
        uint32_t size = mp4_le(p), type = mp4_le(p + 12), len = mp4_le(p + 16);
        /* The end mark first, whatever its size field says: avc_extra_size (n3_avc.h) accepts it the
         * same way, so a list the ring took is never refused here. */
        if (!type)
            return 0;
        if (size < 20 || size > n || len > size - 20)
            return -1;
        if (type == 0x7f000001)
            return mp4_nals(m, p + 20, len, 0, 1);
        p += size;
        n -= size;
    }
    return -1;
}
static void mp4_matrix(FILE *f) {
    be32(f, 65536);
    zeros(f, 12);
    be32(f, 65536);
    zeros(f, 12);
    be32(f, 0x40000000);
}
/* Complete moov for the first n samples at the current position. */
static int mp4_moov(n3_mp4 *m, unsigned n) {
    FILE *f = m->file;
    uint32_t duration = m->times[n - 1] - m->times[0] + m->frame_ticks;
#define BOX(name) long name = box(f, #name)
#define END(name)                                                                                      \
    if (end_box(f, name))                                                                              \
    return -1
    BOX(moov);
    be32(f, 21);
    fwrite("freeOpenN3Display", 1, 17, f); /* marker at moov + 16 (browse) */
    BOX(mvhd);
    zeros(f, 12);
    be32(f, MP4_TIMESCALE);
    be32(f, duration);
    be32(f, 65536);
    be32(f, 0x01000000);
    zeros(f, 8);
    mp4_matrix(f);
    zeros(f, 24);
    be32(f, 2);
    END(mvhd);
    BOX(trak);
    BOX(tkhd);
    be32(f, 7);
    zeros(f, 8);
    be32(f, 1);
    be32(f, 0);
    be32(f, duration);
    zeros(f, 16);
    mp4_matrix(f);
    be32(f, 1920 << 16);
    be32(f, 1080 << 16);
    END(tkhd);
    BOX(mdia);
    BOX(mdhd);
    zeros(f, 12);
    be32(f, MP4_TIMESCALE);
    be32(f, duration);
    be32(f, 0x55c40000);
    END(mdhd);
    BOX(hdlr);
    zeros(f, 8);
    fwrite("vide", 1, 4, f);
    zeros(f, 12);
    fwrite("Video", 1, 6, f);
    END(hdlr);
    BOX(minf);
    BOX(vmhd);
    be32(f, 1);
    zeros(f, 8);
    END(vmhd);
    BOX(dinf);
    BOX(dref);
    be32(f, 0);
    be32(f, 1);
    be32(f, 12);
    fwrite("url ", 1, 4, f);
    be32(f, 1);
    END(dref);
    END(dinf);
    BOX(stbl);
    BOX(stsd);
    be32(f, 0);
    be32(f, 1);
    BOX(avc1);
    zeros(f, 7);
    fputc(1, f);
    zeros(f, 16);
    be32(f, (1920 << 16) | 1080);
    be32(f, 72 << 16);
    be32(f, 72 << 16);
    zeros(f, 5);
    fputc(1, f);
    zeros(f, 32);
    be32(f, 0x0018ffff);
    BOX(avcC);
    fputc(1, f);
    fwrite(m->sps + 1, 1, 3, f);
    fputc(255, f);
    fputc(225, f);
    fputc(0, f);
    fputc(m->nsps, f);
    fwrite(m->sps, 1, m->nsps, f);
    fputc(1, f);
    fputc(0, f);
    fputc(m->npps, f);
    fwrite(m->pps, 1, m->npps, f);
    END(avcC);
    END(avc1);
    END(stsd);
    BOX(stts);
    be32(f, 0);
    be32(f, n);
    for (unsigned i = 0; i < n; i++) {
        be32(f, 1);
        be32(f, i + 1 < n ? m->times[i + 1] - m->times[i] : m->frame_ticks);
    }
    END(stts);
    unsigned keys = 0;
    while (keys < m->keys && m->sync[keys] <= n)
        keys++;
    BOX(stss);
    be32(f, 0);
    be32(f, keys);
    for (unsigned i = 0; i < keys; i++)
        be32(f, m->sync[i]);
    END(stss);
    BOX(stsc);
    be32(f, 0);
    be32(f, 1);
    be32(f, 1);
    be32(f, n);
    be32(f, 1);
    END(stsc);
    BOX(stsz);
    zeros(f, 8);
    be32(f, n);
    for (unsigned i = 0; i < n; i++)
        be32(f, m->sizes[i]);
    END(stsz);
    BOX(stco);
    be32(f, 0);
    be32(f, 1);
    be32(f, MP4_FRONT + 8);
    END(stco);
    END(stbl);
    END(minf);
    END(mdia);
    END(trak);
    END(moov);
#undef BOX
#undef END
    return 0;
}
/* Make every written sample playable after a power cut (see the top comment). */
static int mp4_checkpoint(n3_mp4 *m) {
    FILE *f = m->file;
    unsigned n = m->count;
    if (!n || n == m->saved)
        return 0;
    if (mp4_durable(f)) /* samples before the moov that names them */
        return -1;
    int target = m->slot == 0 ? 1 : 0;
    long at = target ? MP4_SLOT_B : MP4_SLOT_A, limit = target ? MP4_FRONT : MP4_SLOT_B;
    if (fseek(f, at, SEEK_SET) || mp4_moov(m, n))
        return -1;
    long stop = ftell(f);
    if (stop < 0 || stop + 8 > limit) /* never into the active slot */
        return -1;
    be32(f, (uint32_t)(MP4_FRONT - stop));
    fwrite("free", 1, 4, f);
    if (mp4_durable(f) || fseek(f, 28, SEEK_SET))
        return -1;
    be32(f, (uint32_t)(at - 28)); /* the switch: one 8-byte header in the first sector */
    fwrite("free", 1, 4, f);
    if (mp4_durable(f) || fseek(f, (long)MP4_FRONT + 8 + (long)m->bytes, SEEK_SET))
        return -1;
    m->slot = target;
    m->saved = n;
    return 0;
}
/* Exact mdat size, final moov. The caller truncates to MP4_FRONT + 8 + bytes. */
static int mp4_finish(n3_mp4 *m) {
    FILE *f = m->file;
    if (!m->count || ferror(f) || fseek(f, MP4_FRONT, SEEK_SET))
        return -1;
    be32(f, 8 + m->bytes);
    if (ferror(f) || fseek(f, (long)MP4_FRONT + 8 + (long)m->bytes, SEEK_SET))
        return -1;
    m->saved = 0; /* rewrite even if no sample was added since the last checkpoint */
    return mp4_checkpoint(m);
}
static uint32_t mp4_be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
/* Offset of the moov box (0 if there is none) and its size. Reads both
 * layouts: moov at 28 (single-moov builds) or behind the free selector. */
static long mp4_locate(FILE *f, uint32_t *size) {
    uint8_t h[8];
    long at = 28;
    for (int hop = 0; hop < 2; hop++) {
        if (fseek(f, at, SEEK_SET) || fread(h, 1, 8, f) != 8)
            return 0;
        uint32_t n = mp4_be(h);
        if (!memcmp(h + 4, "moov", 4)) {
            if (n < 8 || n > MP4_FRONT)
                return 0;
            *size = n;
            return at;
        }
        if (hop || memcmp(h + 4, "free", 4) || n < 8 || at + n >= (long)MP4_FRONT)
            return 0;
        at += n;
    }
    return 0;
}
#endif
