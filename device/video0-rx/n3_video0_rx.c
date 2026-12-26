/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * n3_video0_rx.c — Clean-room standalone low-latency H.264 receiver for
 * DJI Goggles N3 (e3t_zv300, fw 01.00.0900).
 *
 * Bypasses OpenMAX IL `extra_blending` by driving DJI's DUSS HAL directly:
 *   TCP 5572 ([u32 LE len][Annex-B AU]; 4-byte IDR back-channel, see v0_link.h)
 *     -> /dev/vdec0 (VC8000D, no_reorder=1, 256-byte stride)
 *     -> zero-copy /dev/ion0 NV12 frame descriptor
 *     -> /dev/dji_display VOP 0 plane 4 (VIDEO0)
 *
 * Runs purely from /data/local/tmp/odji/ with ZERO /vendor or /system writes.
 *
 * License: GPL-3.0-or-later, see LICENSE; linking permission in THIRD_PARTY_NOTICES.md 1.1.
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "v0_link.h"
#include "v0_rx_serve.h"

/* ----------------------------------------------------- DUSS HAL ABI types */

typedef struct {
    const char *name;
    void *attach;
    void *detach;
    void *rsv;
} duss_hal_dev_desc_t;

typedef struct __attribute__((packed)) {
    uint32_t codec;          /* 0 = H.264, 1 = HEVC */
    uint32_t one;            /* 1 */
    void *strm_empty_cb;
    void *frame_start_cb;
    void *frame_full_cb;
    void *error_cb;
    void *user[4];
    uint8_t pad[0x50 - 72];
} duss_vdec_open_cfg_t;      /* 0x50 bytes */

typedef struct {
    void **frames;
    void **strms;
    uint32_t nframes;
    uint32_t nstrm;
} duss_vdec_pool_t;

typedef struct __attribute__((packed)) {
    uint64_t z0;
    uint64_t z1;
    duss_vdec_pool_t *pool;
    uint32_t scale_w;
    uint32_t scale_h;
    uint32_t stride_align;
    uint32_t flag24;
    uint8_t  no_reorder;
    uint8_t  pad29[3];
    uint32_t val2c;
} duss_vdec_start_cfg_t;

typedef struct __attribute__((packed)) {
    uint8_t  enable;         /* 0x00: 1 */
    uint8_t  glb_alpha_en;   /* 0x01: 1 */
    uint8_t  pre_blend;      /* 0x02: 0 */
    uint8_t  pad0;           /* 0x03 */
    uint32_t glb_alpha_val;  /* 0x04: 255 */
    uint8_t  alg;            /* 0x08: 0 */
    uint8_t  order;          /* 0x09: 0 = VIDEO0 */
    uint8_t  pad1[2];        /* 0x0a */
    uint32_t pos;            /* 0x0c: 0 = free */
    int32_t  hoffset;        /* 0x10 */
    int32_t  voffset;        /* 0x14 */
} duss_disp_blend_t;         /* 0x18 bytes */

/* Descriptor sizes and field offsets (64-bit E3T DUSS HAL) */
#define STRM_DESC_SZ       0x1c8
#define FRM_DESC_SZ        0x330
#define STRM_BUF_BYTES     V0_MAX_AU_BYTES /* one stream buffer holds the largest AU */
#define N_STRM_BUFS        8
#define MAX_FRM_BUFS       16
#define MAX_HELD_SLOTS     32
_Static_assert(STRM_BUF_BYTES >= V0_MAX_AU_BYTES, "a stream buffer must hold V0_MAX_AU_BYTES");
#define DUSS_FMT_NV12      2
#define DUSS_FMT_ARGB8888  20015
#define PLANE_VIDEO0       4
#define PLANE_GFX1         6
#define ACQUIRE_MODE_DISP  6
#define OSD_W              384
#define OSD_H              38
#define OSD_BUFS           2

#define PUT_PTR(base, off, val) (*(void **)((uint8_t *)(base) + (off)) = (val))
#define PUT_U32(base, off, val) (*(uint32_t *)((uint8_t *)(base) + (off)) = (uint32_t)(val))
#define PUT_U64(base, off, val) (*(uint64_t *)((uint8_t *)(base) + (off)) = (uint64_t)(val))
#define GET_U32(base, off)      (*(const uint32_t *)((const uint8_t *)(base) + (off)))

/* Function pointers resolved via dlsym */
typedef int (*fn_hal_init_t)(duss_hal_dev_desc_t *);
typedef int (*fn_dev_open_t)(const char *, void *, void **);
typedef int (*fn_dev_start_t)(void *, void *);
typedef int (*fn_mem_alloc_t)(void *, void **, size_t, uint32_t, uint32_t, uint32_t);
typedef int (*fn_mem_map_t)(void *, void **);
typedef int (*fn_vdec_decstrm_t)(void *, void *req[2]);
typedef int (*fn_disp_open_t)(void *, void **, uint32_t);
typedef int (*fn_disp_acquire_t)(void *, uint32_t, int8_t *);
typedef int (*fn_disp_blend_t)(void *, int8_t, duss_disp_blend_t *);
typedef int (*fn_disp_reg_cb_t)(void *, int8_t, void *, void *);
typedef int (*fn_disp_push_t)(void *, int8_t, void *);

typedef struct {
    fn_hal_init_t     hal_init;
    fn_dev_open_t     dev_open;
    fn_dev_start_t    dev_start;
    fn_mem_alloc_t    mem_alloc;
    fn_mem_map_t      mem_map;
    fn_vdec_decstrm_t vdec_decstrm;
    fn_disp_open_t    disp_open;
    fn_disp_acquire_t disp_acquire;
    fn_disp_blend_t   disp_blend;
    fn_disp_reg_cb_t  disp_reg_cb;
    fn_disp_push_t    disp_push;
    void *attach_vdec, *detach_vdec;
    void *attach_ion, *detach_ion;
    void *attach_disp, *detach_disp;
} hal_syms_t;

typedef struct {
    int in_use;
    int frm_idx;
    uint64_t seq;
    void *fb;
} held_slot_t;

typedef struct {
    hal_syms_t sym;
    void *ion;
    void *disp_dev;
    void *disp_inst;
    int8_t plane;
    void *vdec;

    int width, height, stride, nframes, max_queued;
    int enable_hud;
    void *osd_disp_inst;
    int8_t osd_plane;
    int osd_ready;
    void *osd_mem[OSD_BUFS];
    void *osd_va[OSD_BUFS];
    void *osd_desc[OSD_BUFS];
    pthread_t osd_thr;
    int osd_running;
    void *strm_mem[N_STRM_BUFS];
    void *strm_va[N_STRM_BUFS];
    void *strm_desc[N_STRM_BUFS];
    int   strm_busy[N_STRM_BUFS];

    void *frm_mem[MAX_FRM_BUFS];
    void *frm_va[MAX_FRM_BUFS];
    void *frm_desc[MAX_FRM_BUFS];
    duss_vdec_pool_t pool;

    /* Stream buffer availability */
    pthread_mutex_t strm_mtx;
    pthread_cond_t  strm_cv;

    /* Return-to-vdec queue (never call vdec_decstrm from inside callbacks) */
    pthread_mutex_t ret_mtx;
    pthread_cond_t  ret_cv;
    int ret_q[MAX_HELD_SLOTS];
    int ret_head, ret_tail, ret_count;
    pthread_t ret_thr;
    int ret_running;

    /* Display FIFO held-frame tracker for drop reclamation */
    pthread_mutex_t held_mtx;
    held_slot_t held[MAX_HELD_SLOTS];
    uint64_t next_seq;

    /* Latest-frame mailbox in front of the display FIFO. present_mtx serialises
     * every take+push so frames reach the display in decode order. */
    pthread_mutex_t present_mtx;
    v0_mbox_t mbox;
    int drain_pending;          /* set by on_disp_pop, served by return_worker */
    int dec_err_pending;        /* set by cb_vdec_error, served by the TCP loop */

    /* Stats */
    unsigned long st_decoded;
    unsigned long st_pushed;
    unsigned long st_popped;
    unsigned long st_reclaimed;
    unsigned long st_skipped;    /* decoded frames superseded in the mailbox */
    unsigned long st_errors;     /* decoder error callbacks */
    v0_rx_stats_t link;          /* TCP loop counters (TCP thread only) */
    uint64_t t0;                 /* stream timestamps are relative to this */
} rx_ctx_t;

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_stop_by_signal = 0;
static int g_sig_pipe[2] = { -1, -1 };

/* Dead-link detection. The sender re-encodes its last frame on every DXGI wait
 * timeout, so a live client always sends; 10 s of silence is a dead link. */
#define CLIENT_IDLE_MS   10000
#define ACCEPT_WAIT_MS   60000
#define CV_WAIT_MS       200
#define POLL_CAP_MS      500     /* no poll() ever waits longer than this */
#define STRM_STALL_MS    250     /* no free stream buffer for this long: drop the AU */
#define GRACE_MS_DEFAULT 3000

/* Wait on a condition variable for at most `ms` so a stop request (which a
 * signal handler cannot signal through a condition variable) is seen promptly. */
static void cv_wait_bounded(pthread_cond_t *cv, pthread_mutex_t *mtx, int ms)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += (long)ms * 1000000L;
    while (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    (void)pthread_cond_timedwait(cv, mtx, &ts);
}

/* Stub out DJI's optional codec debug_hub inotify watcher (which asserts under
 * u:r:su:s0 on /data/codec_debug_hub) via --export-dynamic symbol interposition.
 * debug_hub_init returns a non-NULL opaque handle on success. */
static char g_dummy_hub[256];
__attribute__((visibility("default"))) int debug_hub_init(void **out, void *cfg) {
    (void)cfg;
    if (out) *out = (void *)g_dummy_hub;
    return 0;
}
__attribute__((visibility("default"))) int debug_hub_deinit(void *h) { (void)h; return 0; }
__attribute__((visibility("default"))) int debug_hub_dump_stream_buffer(void *h) { (void)h; return 0; }
__attribute__((visibility("default"))) int debug_hub_dump_frame_buffer(void *h) { (void)h; return 0; }

static void on_sig(int s)
{
    (void)s;
    g_stop = 1;
    g_stop_by_signal = 1;
    if (g_sig_pipe[1] >= 0) {
        char b = 1;
        ssize_t r = write(g_sig_pipe[1], &b, 1);
        (void)r;
    }
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
    return (v + a - 1u) & ~(a - 1u);
}

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

static int find_frm_idx(rx_ctx_t *c, void *desc)
{
    for (int i = 0; i < c->nframes; i++) {
        if (c->frm_desc[i] == desc) return i;
    }
    return -1;
}

static void enqueue_return(rx_ctx_t *c, int frm_idx)
{
    if (frm_idx < 0 || frm_idx >= c->nframes) return;
    pthread_mutex_lock(&c->ret_mtx);
    if (c->ret_count < MAX_HELD_SLOTS) {
        c->ret_q[c->ret_tail] = frm_idx;
        c->ret_tail = (c->ret_tail + 1) % MAX_HELD_SLOTS;
        c->ret_count++;
        pthread_cond_signal(&c->ret_cv);
    }
    pthread_mutex_unlock(&c->ret_mtx);
}

/* Push parked mailbox frames while the display FIFO has room. Caller holds
 * present_mtx (never held_mtx: on_disp_pop takes held_mtx and may run inside
 * disp_push). */
static void present_drain_locked(rx_ctx_t *c)
{
    while (v0_mbox_has(&c->mbox)) {
        int slot = -1;
        int in_flight = 0;
        pthread_mutex_lock(&c->held_mtx);
        for (int i = 0; i < MAX_HELD_SLOTS; i++) {
            if (c->held[i].in_use) in_flight++;
            else if (slot < 0) slot = i;
        }
        if (slot < 0 || !v0_present_room(in_flight, c->max_queued)) {
            pthread_mutex_unlock(&c->held_mtx);
            return; /* stays parked until the next pop */
        }
        int idx = v0_mbox_take(&c->mbox);
        void *desc = c->frm_desc[idx];
        c->held[slot].in_use = 1;
        c->held[slot].frm_idx = idx;
        c->held[slot].seq = ++c->next_seq;
        c->held[slot].fb = desc;
        pthread_mutex_unlock(&c->held_mtx);

        int rc = c->sym.disp_push(c->disp_inst, c->plane, desc);
        if (rc != 0) {
            pthread_mutex_lock(&c->held_mtx);
            c->held[slot].in_use = 0;
            pthread_mutex_unlock(&c->held_mtx);
            enqueue_return(c, idx);
            __atomic_add_fetch(&c->st_errors, 1, __ATOMIC_RELAXED);
        } else {
            __atomic_add_fetch(&c->st_pushed, 1, __ATOMIC_RELAXED);
        }
    }
}

/* Offer a freshly decoded frame (idx >= 0) or just drain (idx < 0). The newest
 * frame always wins: an older parked frame is superseded and returned to vdec.
 * Decoding is untouched (the decoder keeps its own references), so dropping a
 * decoded picture here never breaks the H.264 reference chain. */
static void present_frame(rx_ctx_t *c, int idx)
{
    pthread_mutex_lock(&c->present_mtx);
    if (idx >= 0) {
        int evicted = v0_mbox_put(&c->mbox, idx);
        if (evicted >= 0) {
            enqueue_return(c, evicted);
            __atomic_add_fetch(&c->st_skipped, 1, __ATOMIC_RELAXED);
        }
    }
    present_drain_locked(c);
    pthread_mutex_unlock(&c->present_mtx);
}

static void *return_worker(void *arg)
{
    rx_ctx_t *c = (rx_ctx_t *)arg;
    for (;;) {
        pthread_mutex_lock(&c->ret_mtx);
        while (c->ret_count == 0 && !c->drain_pending && !g_stop) {
            cv_wait_bounded(&c->ret_cv, &c->ret_mtx, CV_WAIT_MS);
        }
        if (g_stop && c->ret_count == 0) {
            pthread_mutex_unlock(&c->ret_mtx);
            break;
        }
        int idx = -1;
        if (c->ret_count > 0) {
            idx = c->ret_q[c->ret_head];
            c->ret_head = (c->ret_head + 1) % MAX_HELD_SLOTS;
            c->ret_count--;
        }
        int drain = c->drain_pending;
        c->drain_pending = 0;
        pthread_mutex_unlock(&c->ret_mtx);

        if (idx >= 0) {
            void *req[2] = { c->frm_desc[idx], NULL };
            c->sym.vdec_decstrm(c->vdec, req);
        }
        if (drain) present_frame(c, -1);
    }
    return NULL;
}

/* -------------------------------------------------------------- Callbacks */

static int on_disp_pop(void *inst, int8_t plane, void *fb, void *user)
{
    (void)inst;
    (void)plane;
    rx_ctx_t *c = (rx_ctx_t *)user;
    if (!fb || !c) return 0;
    int to_ret[MAX_HELD_SLOTS];
    int n_ret = 0;

    pthread_mutex_lock(&c->held_mtx);
    uint64_t pop_seq = 0;
    int found = 0;
    for (int i = 0; i < MAX_HELD_SLOTS; i++) {
        if (c->held[i].in_use && c->held[i].fb == fb) {
            pop_seq = c->held[i].seq;
            to_ret[n_ret++] = c->held[i].frm_idx;
            c->held[i].in_use = 0;
            found = 1;
            __atomic_add_fetch(&c->st_popped, 1, __ATOMIC_RELAXED);
            break;
        }
    }
    if (found) {
        /* Reclaim any older frames silently dropped by the display FIFO */
        for (int i = 0; i < MAX_HELD_SLOTS; i++) {
            if (c->held[i].in_use && c->held[i].seq < pop_seq) {
                to_ret[n_ret++] = c->held[i].frm_idx;
                c->held[i].in_use = 0;
                __atomic_add_fetch(&c->st_reclaimed, 1, __ATOMIC_RELAXED);
            }
        }
    }
    pthread_mutex_unlock(&c->held_mtx);

    for (int i = 0; i < n_ret; i++) {
        enqueue_return(c, to_ret[i]);
    }
    if (found) {
        /* FIFO room opened: let the return worker push the parked frame. It is
         * not pushed from here because this may run inside disp_push. */
        pthread_mutex_lock(&c->ret_mtx);
        c->drain_pending = 1;
        pthread_cond_signal(&c->ret_cv);
        pthread_mutex_unlock(&c->ret_mtx);
    }
    return 0;
}

static int cb_strm_empty(void *user, void *desc)
{
    rx_ctx_t *c = (rx_ctx_t *)user;
    pthread_mutex_lock(&c->strm_mtx);
    for (int i = 0; i < N_STRM_BUFS; i++) {
        if (c->strm_desc[i] == desc) {
            c->strm_busy[i] = 0;
            pthread_cond_signal(&c->strm_cv);
            break;
        }
    }
    pthread_mutex_unlock(&c->strm_mtx);
    return 0;
}

static int cb_frame_start(void *user, void *desc)
{
    (void)user;
    (void)desc;
    return 0;
}

static int cb_frame_full(void *user, void *desc)
{
    rx_ctx_t *c = (rx_ctx_t *)user;
    int idx = find_frm_idx(c, desc);
    if (idx < 0) return 0;

    uint32_t va = GET_U32(desc, 0x50);
    uint32_t vb = GET_U32(desc, 0x6c);
    if (!va || !vb) {
        enqueue_return(c, idx);
        return 0;
    }

    __atomic_add_fetch(&c->st_decoded, 1, __ATOMIC_RELAXED);

    /* Latest-frame mailbox: push now if the display FIFO (capped at max_queued
     * to keep startup bursts from building a latency backlog) has room, else park
     * it, superseding any older parked frame. */
    present_frame(c, idx);
    return 0;
}

static int cb_vdec_error(void *user, void *desc)
{
    (void)desc;
    rx_ctx_t *c = (rx_ctx_t *)user;
    __atomic_add_fetch(&c->st_errors, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&c->dec_err_pending, 1, __ATOMIC_RELAXED);
    return 0;
}

/* ----------------------------------------------------------- HAL bring-up */

static void *must_sym(void *lib, const char *name)
{
    void *p = dlsym(lib, name);
    if (!p) fprintf(stderr, "missing symbol: %s (%s)\n", name, dlerror());
    return p;
}

static int load_hal(rx_ctx_t *c)
{
    void *h_hal = dlopen("libduml_hal.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h_hal) {
        fprintf(stderr, "dlopen libduml_hal.so failed: %s\n", dlerror());
        return -1;
    }
    void *h_vc = dlopen("libduml_vcodec.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h_vc) {
        fprintf(stderr, "dlopen libduml_vcodec.so failed: %s\n", dlerror());
        return -1;
    }

    c->sym.hal_init     = (fn_hal_init_t)must_sym(h_hal, "duss_hal_initialize");
    c->sym.dev_open     = (fn_dev_open_t)must_sym(h_hal, "duss_hal_device_open");
    c->sym.dev_start    = (fn_dev_start_t)must_sym(h_hal, "duss_hal_device_start");
    c->sym.mem_alloc    = (fn_mem_alloc_t)must_sym(h_hal, "duss_hal_mem_alloc");
    c->sym.mem_map      = (fn_mem_map_t)must_sym(h_hal, "duss_hal_mem_map");
    c->sym.disp_open    = (fn_disp_open_t)must_sym(h_hal, "duss_hal_display_open");
    c->sym.disp_acquire = (fn_disp_acquire_t)must_sym(h_hal, "duss_hal_display_aquire_plane");
    c->sym.disp_blend   = (fn_disp_blend_t)must_sym(h_hal, "duss_hal_display_plane_blending_set");
    c->sym.disp_reg_cb  = (fn_disp_reg_cb_t)must_sym(h_hal, "duss_hal_display_register_frame_cycle_callback");
    c->sym.disp_push    = (fn_disp_push_t)must_sym(h_hal, "duss_hal_display_push_frame");
    c->sym.attach_ion   = must_sym(h_hal, "duss_hal_attach_ion_mem");
    c->sym.detach_ion   = must_sym(h_hal, "duss_hal_detach_ion_mem");
    c->sym.attach_disp  = must_sym(h_hal, "duss_hal_attach_disp");
    c->sym.detach_disp  = must_sym(h_hal, "duss_hal_detach_disp");

    c->sym.vdec_decstrm = (fn_vdec_decstrm_t)must_sym(h_vc, "duss_hal_vdec_decstrm");
    c->sym.attach_vdec  = must_sym(h_vc, "duss_hal_attach_vdec");
    c->sym.detach_vdec  = must_sym(h_vc, "duss_hal_detach_vdec");

    if (!c->sym.hal_init || !c->sym.dev_open || !c->sym.dev_start ||
        !c->sym.mem_alloc || !c->sym.mem_map || !c->sym.disp_open ||
        !c->sym.disp_acquire || !c->sym.disp_blend || !c->sym.disp_reg_cb ||
        !c->sym.disp_push || !c->sym.vdec_decstrm ||
        !c->sym.attach_ion || !c->sym.attach_disp || !c->sym.attach_vdec) {
        return -1;
    }

    static duss_hal_dev_desc_t devs[4];
    devs[0] = (duss_hal_dev_desc_t){ "/dev/vdec0", c->sym.attach_vdec, c->sym.detach_vdec, NULL };
    devs[1] = (duss_hal_dev_desc_t){ "/dev/ion0", c->sym.attach_ion, c->sym.detach_ion, NULL };
    devs[2] = (duss_hal_dev_desc_t){ "/dev/dji_display", c->sym.attach_disp, c->sym.detach_disp, NULL };
    devs[3] = (duss_hal_dev_desc_t){ NULL, NULL, NULL, NULL };

    int rc = c->sym.hal_init(devs);
    fprintf(stderr, "hal: initialize ret=%d\n", rc);
    return rc == 0 ? 0 : -1;
}

static int init_pipeline(rx_ctx_t *c)
{
    uint32_t zero = 0;
    int rc;

    /* 1. ION */
    rc = c->sym.dev_open("/dev/ion0", &zero, &c->ion);
    if (rc != 0) { fprintf(stderr, "ion open ret=%d\n", rc); return -1; }
    rc = c->sym.dev_start(c->ion, &zero);
    if (rc != 0) { fprintf(stderr, "ion start ret=%d\n", rc); return -1; }
    fprintf(stderr, "ion: open+start ok\n");

    /* 2. Display VOP 0 -> plane 4 (VIDEO0) BEFORE vdec */
    rc = c->sym.dev_open("/dev/dji_display", &zero, &c->disp_dev);
    if (rc != 0) { fprintf(stderr, "disp dev_open ret=%d\n", rc); return -1; }
    rc = c->sym.disp_open(c->disp_dev, &c->disp_inst, 0);
    if (rc != 0) { fprintf(stderr, "disp open VOP0 ret=%d\n", rc); return -1; }
    c->plane = PLANE_VIDEO0;
    rc = c->sym.disp_acquire(c->disp_inst, ACQUIRE_MODE_DISP, &c->plane);
    if (rc != 0) { fprintf(stderr, "disp acquire plane 4 ret=%d\n", rc); return -1; }

    duss_disp_blend_t bl;
    memset(&bl, 0, sizeof bl);
    bl.enable = 1;
    bl.glb_alpha_en = 1;
    bl.glb_alpha_val = 255;
    bl.alg = 0;
    bl.order = 0;
    bl.pos = 0;
    bl.hoffset = (1920 - c->width) / 2;
    bl.voffset = (1080 - c->height) / 2;
    rc = c->sym.disp_blend(c->disp_inst, c->plane, &bl);
    if (rc != 0) { fprintf(stderr, "disp blend ret=%d\n", rc); return -1; }

    rc = c->sym.disp_reg_cb(c->disp_inst, c->plane, (void *)on_disp_pop, c);
    if (rc != 0) { fprintf(stderr, "disp reg_cb ret=%d\n", rc); return -1; }
    fprintf(stderr, "disp: VOP0 plane=%d VIDEO0 enabled & callback registered\n", c->plane);

    /* 3. Allocate ION stream + frame pools */
    uint32_t w16 = align_up((uint32_t)c->width, 16);
    uint32_t h16 = align_up((uint32_t)c->height, 16);
    c->stride = (int)align_up(w16, 256);
    size_t fsize = align_up((uint32_t)((size_t)c->stride * h16 * 3 / 2 + 4096), 4096);

    for (int i = 0; i < N_STRM_BUFS; i++) {
        rc = c->sym.mem_alloc(c->ion, &c->strm_mem[i], STRM_BUF_BYTES, 0x80, 0, 0);
        if (rc != 0) { fprintf(stderr, "ion alloc strm[%d] ret=%d\n", i, rc); return -1; }
        rc = c->sym.mem_map(c->strm_mem[i], &c->strm_va[i]);
        if (rc != 0) { fprintf(stderr, "ion map strm[%d] ret=%d\n", i, rc); return -1; }
        c->strm_desc[i] = calloc(1, STRM_DESC_SZ);
        if (!c->strm_desc[i]) return -1;
        PUT_PTR(c->strm_desc[i], 0x20, c->strm_mem[i]);
        PUT_U32(c->strm_desc[i], 0x30, c->width);
        PUT_U32(c->strm_desc[i], 0x34, c->height);
    }

    for (int i = 0; i < c->nframes; i++) {
        rc = c->sym.mem_alloc(c->ion, &c->frm_mem[i], fsize, 0x80, 0, 0);
        if (rc != 0) { fprintf(stderr, "ion alloc frm[%d] ret=%d\n", i, rc); return -1; }
        rc = c->sym.mem_map(c->frm_mem[i], &c->frm_va[i]);
        if (rc != 0) { fprintf(stderr, "ion map frm[%d] ret=%d\n", i, rc); return -1; }
        c->frm_desc[i] = calloc(1, FRM_DESC_SZ);
        if (!c->frm_desc[i]) return -1;
        PUT_PTR(c->frm_desc[i], 0x20, c->frm_mem[i]);
        PUT_U32(c->frm_desc[i], 0x28, DUSS_FMT_NV12);
        PUT_U32(c->frm_desc[i], 0x38, c->width);
        PUT_U32(c->frm_desc[i], 0x3c, c->height);
        PUT_U32(c->frm_desc[i], 0x40, c->stride);
        PUT_U32(c->frm_desc[i], 0x4c, c->height);
        PUT_U32(c->frm_desc[i], 0x5c, c->stride);
        PUT_U32(c->frm_desc[i], 0x60, (uint32_t)c->height * (uint32_t)c->stride);
        PUT_U32(c->frm_desc[i], 0x68, c->height / 2);
        PUT_U32(c->frm_desc[i], 0xb0, 2);
    }
    fprintf(stderr, "ion: allocated %d strm (%d KiB) + %d frm (%zu KiB, stride=%d)\n",
            N_STRM_BUFS, (int)(STRM_BUF_BYTES / 1024), c->nframes, fsize / 1024, c->stride);

    /* 4. Open & start /dev/vdec0 */
    duss_vdec_open_cfg_t oc;
    memset(&oc, 0, sizeof oc);
    oc.codec = 0; /* H.264 */
    oc.one = 1;
    oc.strm_empty_cb  = (void *)cb_strm_empty;
    oc.frame_start_cb = (void *)cb_frame_start;
    oc.frame_full_cb  = (void *)cb_frame_full;
    oc.error_cb       = (void *)cb_vdec_error;
    for (int i = 0; i < 4; i++) oc.user[i] = c;

    rc = c->sym.dev_open("/dev/vdec0", &oc, &c->vdec);
    if (rc != 0) { fprintf(stderr, "vdec open ret=%d\n", rc); return -1; }

    c->pool.frames  = c->frm_desc;
    c->pool.strms   = c->strm_desc;
    c->pool.nframes = (uint32_t)c->nframes;
    c->pool.nstrm   = N_STRM_BUFS;

    duss_vdec_start_cfg_t sc;
    memset(&sc, 0, sizeof sc);
    sc.pool         = &c->pool;
    sc.stride_align = 256;
    sc.no_reorder   = 1;

    rc = c->sym.dev_start(c->vdec, &sc);
    if (rc != 0) { fprintf(stderr, "vdec start ret=%d\n", rc); return -1; }

    /* Start return worker & prime all decoder output frames */
    c->ret_running = 1;
    if (pthread_create(&c->ret_thr, NULL, return_worker, c) != 0) {
        fprintf(stderr, "pthread_create return_worker failed\n");
        return -1;
    }
    for (int i = 0; i < c->nframes; i++) {
        void *req[2] = { c->frm_desc[i], NULL };
        rc = c->sym.vdec_decstrm(c->vdec, req);
        if (rc != 0) {
            fprintf(stderr, "vdec prime frm[%d] ret=%d\n", i, rc);
            return -1;
        }
    }
    fprintf(stderr, "vdec: started (no_reorder=1, stride=256) & primed %d frames\n", c->nframes);
    return 0;
}

/* ------------------------------------------- Native On-Goggles GFX1 OSD */

static void glyph_5x7(char ch, uint8_t rows[7])
{
    static const uint8_t sp[7] = {0,0,0,0,0,0,0};
    memcpy(rows, sp, 7);
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    switch (ch) {
    case '0': { static const uint8_t g[7]={0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}; memcpy(rows,g,7); break; }
    case '1': { static const uint8_t g[7]={0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}; memcpy(rows,g,7); break; }
    case '2': { static const uint8_t g[7]={0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}; memcpy(rows,g,7); break; }
    case '3': { static const uint8_t g[7]={0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E}; memcpy(rows,g,7); break; }
    case '4': { static const uint8_t g[7]={0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}; memcpy(rows,g,7); break; }
    case '5': { static const uint8_t g[7]={0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}; memcpy(rows,g,7); break; }
    case '6': { static const uint8_t g[7]={0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}; memcpy(rows,g,7); break; }
    case '7': { static const uint8_t g[7]={0x1F,0x01,0x02,0x04,0x08,0x08,0x08}; memcpy(rows,g,7); break; }
    case '8': { static const uint8_t g[7]={0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}; memcpy(rows,g,7); break; }
    case '9': { static const uint8_t g[7]={0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}; memcpy(rows,g,7); break; }
    case 'A': { static const uint8_t g[7]={0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}; memcpy(rows,g,7); break; }
    case 'B': { static const uint8_t g[7]={0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}; memcpy(rows,g,7); break; }
    case 'C': { static const uint8_t g[7]={0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}; memcpy(rows,g,7); break; }
    case 'N': { static const uint8_t g[7]={0x11,0x19,0x15,0x13,0x11,0x11,0x11}; memcpy(rows,g,7); break; }
    case 'O': { static const uint8_t g[7]={0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}; memcpy(rows,g,7); break; }
    case 'S': { static const uint8_t g[7]={0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}; memcpy(rows,g,7); break; }
    case 'T': { static const uint8_t g[7]={0x1F,0x04,0x04,0x04,0x04,0x04,0x04}; memcpy(rows,g,7); break; }
    case 'V': { static const uint8_t g[7]={0x11,0x11,0x11,0x11,0x11,0x0A,0x04}; memcpy(rows,g,7); break; }
    case '%': { static const uint8_t g[7]={0x18,0x19,0x02,0x04,0x08,0x13,0x03}; memcpy(rows,g,7); break; }
    case '.': { static const uint8_t g[7]={0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}; memcpy(rows,g,7); break; }
    case '-': { static const uint8_t g[7]={0x00,0x00,0x00,0x1F,0x00,0x00,0x00}; memcpy(rows,g,7); break; }
    case ':': { static const uint8_t g[7]={0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}; memcpy(rows,g,7); break; }
    default: break;
    }
}

static void osd_draw_pill(uint32_t *px, const char *text, uint32_t fg)
{
    const uint32_t bg = 0xD80D1117u;
    const uint32_t bd = 0xFF30363Du;
    for (int y = 0; y < OSD_H; y++) {
        for (int x = 0; x < OSD_W; x++) {
            int edge = (x == 0 || y == 0 || x == OSD_W - 1 || y == OSD_H - 1);
            px[y * OSD_W + x] = edge ? bd : bg;
        }
    }
    int cx = 12;
    const int cy = 12; /* 7*2=14px tall centered in 38px */
    for (size_t i = 0; text[i] && cx + 10 < OSD_W - 8; i++) {
        uint8_t rows[7];
        glyph_5x7(text[i], rows);
        for (int r = 0; r < 7; r++) {
            for (int col = 0; col < 5; col++) {
                if (rows[r] & (1u << (4 - col))) {
                    int x0 = cx + col * 2;
                    int y0 = cy + r * 2;
                    px[(y0 + 0) * OSD_W + (x0 + 0)] = fg;
                    px[(y0 + 0) * OSD_W + (x0 + 1)] = fg;
                    px[(y0 + 1) * OSD_W + (x0 + 0)] = fg;
                    px[(y0 + 1) * OSD_W + (x0 + 1)] = fg;
                }
            }
        }
        cx += 12;
    }
}

static int read_soc_temp_c(void)
{
    int max_c = -1;
    char path[128];
    for (int i = 0; i < 6; i++) {
        snprintf(path, sizeof path, "/sys/devices/platform/soc/f8100000.apb/f8046000.omc/temp%d", i);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        long v = 0;
        if (fscanf(f, "%ld", &v) == 1 && v > 0) {
            int c = (v > 1000) ? (int)((v + 500) / 1000) : (int)v;
            if (c > max_c) max_c = c;
        }
        fclose(f);
    }
    return max_c;
}

static void read_battery_info(int *out_pct, int *out_mv)
{
    FILE *f = fopen("/blackbox/system/system.log", "rb");
    if (!f) return;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return; }
    long sz = ftell(f);
    long want = 4 * 1024 * 1024;
    long off = (sz > want) ? (sz - want) : 0;
    if (fseek(f, off, SEEK_SET) != 0) { fclose(f); return; }

    char line[512];
    int pct = -1, mv = -1;
    while (fgets(line, sizeof line, f)) {
        char *p = strstr(line, "cur_vol:");
        if (!p) continue;
        int v = atoi(p + 8);
        if (v > 0) mv = v;
        char *q = strstr(p, "capacity:");
        if (q) pct = atoi(q + 9);
    }
    fclose(f);
    if (pct >= 0 && pct <= 100) *out_pct = pct;
    if (mv > 0) *out_mv = mv;
}

static void *osd_thread_fn(void *arg)
{
    rx_ctx_t *c = (rx_ctx_t *)arg;
    int slot = 0;
    int bat_pct = -1, bat_mv = -1;
    while (!g_stop) {
        int soc_c = read_soc_temp_c();
        read_battery_info(&bat_pct, &bat_mv);

        char txt[64];
        if (bat_pct >= 0 && bat_mv > 0 && soc_c >= 0) {
            snprintf(txt, sizeof txt, "N3 BAT %d%% %d.%dV  SOC %dC",
                     bat_pct, bat_mv / 1000, (bat_mv % 1000) / 100, soc_c);
        } else if (bat_pct >= 0 && soc_c >= 0) {
            snprintf(txt, sizeof txt, "N3 BAT %d%%  SOC %dC", bat_pct, soc_c);
        } else if (soc_c >= 0) {
            snprintf(txt, sizeof txt, "N3 BAT --%%  SOC %dC", soc_c);
        } else {
            snprintf(txt, sizeof txt, "N3 BAT --%%  SOC --C");
        }

        uint32_t fg = 0xFFF0F6FCu;
        if ((bat_pct >= 0 && bat_pct <= 15) || soc_c >= 85) {
            fg = 0xFFF85149u; /* red */
        } else if ((bat_pct >= 0 && bat_pct <= 25) || soc_c >= 75) {
            fg = 0xFFD29922u; /* amber */
        }

        osd_draw_pill((uint32_t *)c->osd_va[slot], txt, fg);
        c->sym.disp_push(c->osd_disp_inst, c->osd_plane, c->osd_desc[slot]);
        slot ^= 1;

        for (int s = 0; s < 30 && !g_stop; s++) usleep(100000);
    }
    return NULL;
}

static void init_osd(rx_ctx_t *c)
{
    if (!c->enable_hud) return;
    int rc = c->sym.disp_open(c->disp_dev, &c->osd_disp_inst, 0);
    if (rc != 0 || !c->osd_disp_inst) {
        fprintf(stderr, "osd: disp_open VOP0 ret=%d — continuing without HUD\n", rc);
        return;
    }
    const int8_t candidates[2] = { PLANE_GFX1, 5 };
    int acquired = 0;
    for (int i = 0; i < 2; i++) {
        c->osd_plane = candidates[i];
        rc = c->sym.disp_acquire(c->osd_disp_inst, ACQUIRE_MODE_DISP, &c->osd_plane);
        if (rc == 0 && c->osd_plane == candidates[i]) {
            acquired = 1;
            break;
        }
        fprintf(stderr, "osd: acquire plane %d ret=%d (got %d)\n", candidates[i], rc, c->osd_plane);
    }
    if (!acquired) {
        fprintf(stderr, "osd: no GFX plane available — continuing without HUD\n");
        return;
    }

    duss_disp_blend_t bl;
    memset(&bl, 0, sizeof bl);
    bl.enable = 1;
    bl.glb_alpha_en = 0; /* per-pixel ARGB alpha */
    bl.pre_blend = 0;
    bl.glb_alpha_val = 255;
    bl.alg = 0;
    bl.order = 2; /* above VIDEO0 (order 0) */
    bl.pos = 0;
    bl.hoffset = 1920 - OSD_W - 24;
    bl.voffset = 1080 - OSD_H - 24;
    rc = c->sym.disp_blend(c->osd_disp_inst, c->osd_plane, &bl);
    if (rc != 0) {
        fprintf(stderr, "osd: blending_set ret=%d — continuing without HUD\n", rc);
        return;
    }

    size_t stride = align_up((uint32_t)(OSD_W * 4), 256);
    size_t bytes = align_up((uint32_t)(stride * OSD_H + 4096u), 4096u);
    for (int i = 0; i < OSD_BUFS; i++) {
        if (c->sym.mem_alloc(c->ion, &c->osd_mem[i], bytes, 0x80, 0, 0) != 0 ||
            c->sym.mem_map(c->osd_mem[i], &c->osd_va[i]) != 0) {
            fprintf(stderr, "osd: ION alloc/map failed — continuing without HUD\n");
            return;
        }
        c->osd_desc[i] = calloc(1, FRM_DESC_SZ);
        if (!c->osd_desc[i]) return;
        PUT_PTR(c->osd_desc[i], 0x20, c->osd_mem[i]);
        PUT_U32(c->osd_desc[i], 0x28, DUSS_FMT_ARGB8888);
        PUT_U32(c->osd_desc[i], 0x38, OSD_W);
        PUT_U32(c->osd_desc[i], 0x3c, OSD_H);
        PUT_U32(c->osd_desc[i], 0x40, stride);
        PUT_U32(c->osd_desc[i], 0x4c, OSD_H);
        PUT_U32(c->osd_desc[i], 0x50, stride * OSD_H);
        PUT_U32(c->osd_desc[i], 0xb0, 1);
    }

    c->osd_ready = 1;
    c->osd_running = 1;
    pthread_create(&c->osd_thr, NULL, osd_thread_fn, c);
    fprintf(stderr, "osd: native on-goggles GFX1 HUD active (%dx%d at +%d+%d)\n",
            OSD_W, OSD_H, bl.hoffset, bl.voffset);
}

/* ------------------------------------------------------------- TCP server */

/* The framing loop itself (read_exact, discard_exact, serve_client) lives in
 * v0_rx_serve.h so the host test drives the same code over real sockets. */
static v0_rx_io_t rx_io(void)
{
    v0_rx_io_t io;
    io.stop = &g_stop;
    io.sig_fd = g_sig_pipe[0];
    io.idle_ms = CLIENT_IDLE_MS;
    io.poll_cap_ms = POLL_CAP_MS;
    return io;
}

/* Stream buffer index, -1 on stop, -2 when the decoder held every buffer for
 * stall_ms (the caller then drops the AU and resyncs on an IDR). */
static int acquire_strm_buf(rx_ctx_t *c, int stall_ms)
{
    uint64_t deadline = now_us() + (uint64_t)stall_ms * 1000ULL;
    pthread_mutex_lock(&c->strm_mtx);
    for (;;) {
        for (int i = 0; i < N_STRM_BUFS; i++) {
            if (!c->strm_busy[i]) {
                c->strm_busy[i] = 1;
                pthread_mutex_unlock(&c->strm_mtx);
                return i;
            }
        }
        if (g_stop) {
            pthread_mutex_unlock(&c->strm_mtx);
            return -1;
        }
        uint64_t t = now_us();
        if (t >= deadline) {
            pthread_mutex_unlock(&c->strm_mtx);
            return -2;
        }
        uint64_t left_ms = (deadline - t + 999ULL) / 1000ULL;
        cv_wait_bounded(&c->strm_cv, &c->strm_mtx, left_ms < CV_WAIT_MS ? (int)left_ms : CV_WAIT_MS);
    }
}

static void log_stats(rx_ctx_t *c, const char *tag)
{
    fprintf(stderr, "%s: sub=%lu dec=%lu push=%lu pop=%lu reclaim=%lu skip=%lu err=%lu "
            "drop=%lu gated=%lu oversize=%lu hb=%lu idr_req=%lu\n",
            tag, c->link.submitted,
            __atomic_load_n(&c->st_decoded, __ATOMIC_RELAXED),
            __atomic_load_n(&c->st_pushed, __ATOMIC_RELAXED),
            __atomic_load_n(&c->st_popped, __ATOMIC_RELAXED),
            __atomic_load_n(&c->st_reclaimed, __ATOMIC_RELAXED),
            __atomic_load_n(&c->st_skipped, __ATOMIC_RELAXED),
            __atomic_load_n(&c->st_errors, __ATOMIC_RELAXED) + c->link.submit_errors,
            c->link.dropped, c->link.gated, c->link.oversize, c->link.heartbeats,
            c->link.idr_req);
    fflush(stderr);
}

/* ------------------------------------------------- v0_rx_sink_t over vdec0 */

static int sink_acquire(void *user, uint8_t **buf, size_t *cap)
{
    rx_ctx_t *c = (rx_ctx_t *)user;
    int i = acquire_strm_buf(c, STRM_STALL_MS);
    if (i >= 0) {
        *buf = (uint8_t *)c->strm_va[i];
        *cap = STRM_BUF_BYTES;
    }
    return i;
}

static void sink_release(void *user, int idx)
{
    rx_ctx_t *c = (rx_ctx_t *)user;
    cb_strm_empty(c, c->strm_desc[idx]);
}

static int sink_submit(void *user, int idx, uint32_t len)
{
    rx_ctx_t *c = (rx_ctx_t *)user;
    PUT_U32(c->strm_desc[idx], 0x40, len);
    PUT_U64(c->strm_desc[idx], 0x1c0, now_us() - c->t0);
    void *req[2] = { NULL, c->strm_desc[idx] };
    return c->sym.vdec_decstrm(c->vdec, req);
}

static int sink_take_decode_error(void *user)
{
    rx_ctx_t *c = (rx_ctx_t *)user;
    return __atomic_exchange_n(&c->dec_err_pending, 0, __ATOMIC_RELAXED) != 0;
}

static void sink_log(void *user, const char *tag)
{
    log_stats((rx_ctx_t *)user, tag);
}

/* Serve one client. Returns 1 if another client is already waiting (handover). */
static int serve_client(rx_ctx_t *c, int cfd, int lfd)
{
    int one = 1;
    setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    /* RNDIS unplug leaves no FIN: let TCP keepalive notice a vanished peer too. */
    int ka_idle = 3, ka_intvl = 1, ka_cnt = 3;
    setsockopt(cfd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
    setsockopt(cfd, IPPROTO_TCP, TCP_KEEPIDLE, &ka_idle, sizeof ka_idle);
    setsockopt(cfd, IPPROTO_TCP, TCP_KEEPINTVL, &ka_intvl, sizeof ka_intvl);
    setsockopt(cfd, IPPROTO_TCP, TCP_KEEPCNT, &ka_cnt, sizeof ka_cnt);

    /* Hello, IDR gate, heartbeats, oversize drain and the hard cap are all in
     * v0_rx_serve_client (v0_rx_serve.h). */
    const v0_rx_io_t io = rx_io();
    const v0_rx_sink_t sink = {
        .user = c,
        .acquire = sink_acquire,
        .release = sink_release,
        .submit = sink_submit,
        .take_decode_error = sink_take_decode_error,
        .log = sink_log,
    };
    return v0_rx_serve_client(&io, &sink, &c->link, cfd, lfd) == V0_W_HANDOVER;
}

/* Accept clients until the grace period after the last one runs out (or the
 * first one never arrives, or a stop). Returns 1 if the caller should hand
 * VIDEO0 back to the stock UI. */
static int serve_tcp(rx_ctx_t *c, int port, int grace_ms, int restore_ui)
{
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) { perror("socket"); return restore_ui && !g_stop_by_signal; }
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

    /* INADDR_ANY on purpose: the PC reaches this port over two interfaces,
     * RNDIS (192.168.60.2, "rndis-tcp") and the loopback end of `adb forward`
     * ("usb-adb", PC side 127.0.0.1). Binding one address would break the
     * other mode.
     * A new connection also takes over from the current client (V0_W_HANDOVER in
     * v0_rx_wait) on purpose: a sender that reconnects means the old link
     * is dead even when TCP has not noticed yet, so waiting for it to time out
     * would leave VIDEO0 frozen for seconds. */
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = INADDR_ANY;
    sa.sin_port = htons((uint16_t)port);
    if (bind(lfd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(lfd, 2) < 0) {
        perror("bind/listen");
        close(lfd);
        return restore_ui && !g_stop_by_signal;
    }
    /* Non-blocking accept: a connection aborted between poll() and accept()
     * must not block the loop. Accepted sockets stay blocking. */
    fcntl(lfd, F_SETFL, fcntl(lfd, F_GETFL, 0) | O_NONBLOCK);

    fprintf(stderr, "listening on 0.0.0.0:%d (VIDEO0 zero-copy, reconnect grace %d ms)\n", port, grace_ms);
    fflush(stderr);

    c->t0 = now_us();
    const v0_rx_io_t io = rx_io();
    v0_sess_t s;
    v0_sess_init(&s, c->t0, ACCEPT_WAIT_MS);
    int act = V0_ACT_EXIT_NO_RESTORE;
    int handover = 0;
    for (;;) {
        if (!handover) {
            int wait_ms = 0;
            act = v0_sess_next(&s, now_us(), g_stop, g_stop_by_signal, restore_ui, POLL_CAP_MS, &wait_ms);
            if (act != V0_ACT_ACCEPT_WAIT) break;
            int w = v0_rx_wait(&io, lfd, V0_SOCK_NONE, wait_ms);
            if (w == V0_W_TIMEOUT) continue;
            if (w != V0_W_READY) {
                if (!g_stop) { /* poll failure: do not spin, give the UI back */
                    act = restore_ui ? V0_ACT_RESTORE_EXIT : V0_ACT_EXIT_NO_RESTORE;
                    break;
                }
                continue;
            }
        }
        handover = 0;
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) {
            if (!g_stop && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK &&
                errno != ECONNABORTED) {
                perror("accept");
            }
            continue;
        }
        fcntl(cfd, F_SETFL, fcntl(cfd, F_GETFL, 0) & ~O_NONBLOCK);
        v0_sess_on_accept(&s);
        fprintf(stderr, "client connected (session %u, reconnects %u)\n", s.sessions, s.reconnects);
        fflush(stderr);
        handover = serve_client(c, cfd, lfd);
        close(cfd);
        v0_sess_on_client_gone(&s, now_us(), (uint32_t)grace_ms);
        if (!handover && !g_stop) {
            fprintf(stderr, "client gone: holding VIDEO0 for a %d ms reconnect grace period\n", grace_ms);
            fflush(stderr);
        }
    }
    close(lfd);
    if (act == V0_ACT_RESTORE_EXIT && !g_stop) {
        if (s.sessions) fprintf(stderr, "no client within the %d ms reconnect grace period\n", grace_ms);
        else fprintf(stderr, "no client within %d ms\n", ACCEPT_WAIT_MS);
    }
    return act == V0_ACT_RESTORE_EXIT;
}

/* Asks the menu supervisor for the DJI UI, so that it returns with Settings > Analog.
 * Same text as MENU_UI_SH in src/openn3display/device.py, which explains it. */
#define MENU_UI_SH \
    "sock() { grep -c 0x1c00 /proc/net/unix; }\n" \
    "menu_ui() {\n" \
    "cd /data/local/tmp/odji 2>/dev/null && [ -f /vendor/mod_n3_menu.so ] && [ ! -e no_menu ] || return 1\n" \
    "[ \"$(getprop init.svc.dji_glasses)\" != running ] || return 1\n" \
    "b=$(cat /proc/sys/kernel/random/boot_id); hb=\n" \
    "[ ! -e menu_helper.lock ] || read hb _ < menu_helper.lock\n" \
    "{ [ -s menu_helper.pid ] && [ \"$hb\" = \"$b\" ]; } || { [ -s menu_supervisor.pid ] && [ -e \"boot_$b.done\" ]; } || return 1\n" \
    "i=0\n" \
    "while [ \"$(sock)\" != 0 ]; do\n" \
    "[ $i -lt 25 ] || { [ \"$(sock)\" = 1 ]; return; }\n" \
    "sleep 0.2; i=$((i+1))\n" \
    "done\n" \
    "[ -e glasses_start ] || [ -e glasses_launch.lock ] || echo 1 > glasses_start\n" \
    "i=0\n" \
    "while [ $i -lt 110 ]; do\n" \
    "sleep 0.2; i=$((i+1))\n" \
    "[ ! -e glasses_start ] && [ \"$(sock)\" = 1 ] || continue\n" \
    "sleep 3; break\n" \
    "done\n" \
    "rm -f glasses_start\n" \
    "[ \"$(sock)\" = 1 ]\n" \
    "}\n"

/* Bring the DJI UI back after this process exits, without the PC.
 * The child closes every inherited descriptor and immediately execs a small
 * shell (dropping all ION/display mappings), which waits for the receiver to
 * exit and release VIDEO0, then asks for the UI with the Analog menu, or runs
 * `setprop dji.glasses_service 1` if there is none. Its argv[0] is "n3_v0_restore"
 * so a new host start can cancel it (`pkill -f`).
 * Only used when the session ended on its own (no client came back within the
 * reconnect grace period, or none ever connected): a SIGTERM/SIGINT means the
 * host is driving the teardown and restores the UI itself (a self-restore there
 * would race a new host start that has just stopped the stock UI). */
static void spawn_stock_ui_restore(void)
{
    char ppid[16];
    snprintf(ppid, sizeof ppid, "%d", (int)getpid());
    pid_t pid = fork();
    if (pid != 0) return; /* parent (or fork failure): just exit */
    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    setsid();
    for (int fd = 3; fd < 1024; fd++) close(fd);
    execl("/system/bin/sh", "sh", "-c",
          "i=0; while [ -d /proc/$1 ] && [ $i -lt 60 ]; do usleep 50000 2>/dev/null || sleep 1; i=$((i+1)); done; "
          "usleep 300000 2>/dev/null; "
          MENU_UI_SH "menu_ui || setprop dji.glasses_service 1",
          "n3_v0_restore", ppid, (char *)NULL);
    _exit(127);
}

static int parse_int_range(const char *s, int lo, int hi, int *out)
{
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || !end || end == s || *end != '\0' || v < lo || v > hi) {
        return -1;
    }
    *out = (int)v;
    return 0;
}

int main(int argc, char **argv)
{
    int port = 5572;
    int width = 1920;
    int height = 1080;
    int nframes = 8;
    int max_queued = 3;
    int enable_hud = 0;
    int smoke_test = 0;
    int restore_ui = 1;
    int grace_ms = GRACE_MS_DEFAULT;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            if (parse_int_range(argv[++i], 1, 65535, &port) != 0) {
                fprintf(stderr, "invalid --port (must be 1..65535)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            if (parse_int_range(argv[++i], 320, 3840, &width) != 0 || (width & 1)) {
                fprintf(stderr, "invalid --width (must be even 320..3840)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            if (parse_int_range(argv[++i], 240, 2160, &height) != 0 || (height & 1)) {
                fprintf(stderr, "invalid --height (must be even 240..2160)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--nframes") == 0 && i + 1 < argc) {
            if (parse_int_range(argv[++i], 4, MAX_FRM_BUFS, &nframes) != 0) {
                fprintf(stderr, "invalid --nframes (must be 4..%d)\n", MAX_FRM_BUFS);
                return 2;
            }
        } else if (strcmp(argv[i], "--max-queued") == 0 && i + 1 < argc) {
            if (parse_int_range(argv[++i], 0, MAX_FRM_BUFS, &max_queued) != 0 ||
                !v0_max_queued_ok(max_queued, MAX_FRM_BUFS)) {
                fprintf(stderr, "invalid --max-queued (must be 0 for no cap, or 2..%d)\n", MAX_FRM_BUFS);
                return 2;
            }
        } else if (strcmp(argv[i], "--hud") == 0) {
            enable_hud = 1;
        } else if (strcmp(argv[i], "--smoke-test") == 0) {
            smoke_test = 1;
        } else if (strcmp(argv[i], "--reconnect-grace-ms") == 0 && i + 1 < argc) {
            if (parse_int_range(argv[++i], 0, 60000, &grace_ms) != 0) {
                fprintf(stderr, "invalid --reconnect-grace-ms (must be 0..60000)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--no-restore-ui") == 0) {
            restore_ui = 0; /* configuration opt-out flag for bench tests */
        } else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (pipe(g_sig_pipe) == 0) {
        fcntl(g_sig_pipe[0], F_SETFL, O_NONBLOCK);
        fcntl(g_sig_pipe[1], F_SETFL, O_NONBLOCK);
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sig;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* Do NOT set SA_RESTART so accept()/read() unblock immediately */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    rx_ctx_t *c = calloc(1, sizeof *c);
    if (!c) return 1;
    c->width = width;
    c->height = height;
    c->nframes = nframes;
    c->max_queued = max_queued;
    c->enable_hud = enable_hud;
    pthread_mutex_init(&c->strm_mtx, NULL);
    pthread_cond_init(&c->strm_cv, NULL);
    pthread_mutex_init(&c->ret_mtx, NULL);
    pthread_cond_init(&c->ret_cv, NULL);
    pthread_mutex_init(&c->held_mtx, NULL);
    pthread_mutex_init(&c->present_mtx, NULL);
    v0_mbox_init(&c->mbox);

    if (load_hal(c) != 0) _exit(2);
    if (init_pipeline(c) != 0) _exit(3);
    init_osd(c);

    if (smoke_test) {
        /* Intentional live hardware HAL/VDEC/VIDEO0 init verification.
         * _exit(0) skips DJI DUSS C++ destructors (which hang on teardown);
         * the Linux kernel automatically closes /dev/ion and /dev/dji_display fds. */
        fprintf(stderr, "SMOKE_TEST_OK\n");
        fflush(stderr);
        _exit(0);
    }

    if (serve_tcp(c, port, grace_ms, restore_ui) && !g_stop_by_signal) {
        fprintf(stderr, "session ended without the host: restoring the stock UI\n");
        fflush(stderr);
        spawn_stock_ui_restore();
    }
    /* Use _exit() to skip DJI HAL framework destructors on teardown */
    _exit(0);
}
