/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * test_video0_rx_framing.c — Drives the receiver's real framing loop
 * (v0_rx_serve.h: v0_rx_read_exact, v0_rx_discard_exact, v0_rx_serve_client)
 * over a real loopback TCP connection with the decoder stubbed. A server thread
 * runs the loop; the main thread plays the sender and reads the back-channel.
 *
 * Builds on Linux (gcc/clang, -pthread) and Windows (MinGW, -lws2_32):
 * tests/test_wave4_pcstream.py compiles and runs it.
 *
 * License: GPL-3.0-or-later, see LICENSE.
 */
#include "v0_rx_serve.h"

#ifdef _WIN32
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <pthread.h>
#  include <unistd.h>
#endif
#include <stdlib.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_fail++; } } while (0)

/* ------------------------------------------------------------ platform glue */

#ifdef _WIN32
typedef HANDLE t_thread_t;
typedef int t_socklen_t;
#  define T_SHUT_WR SD_SEND
#  define T_SEND_FLAGS 0
static void t_close(v0_sock_t s) { closesocket(s); }
static void t_sleep_ms(int ms) { Sleep((DWORD)ms); }
#else
typedef pthread_t t_thread_t;
typedef socklen_t t_socklen_t;
#  define T_SHUT_WR SHUT_WR
#  ifdef MSG_NOSIGNAL
#    define T_SEND_FLAGS MSG_NOSIGNAL
#  else
#    define T_SEND_FLAGS 0
#  endif
static void t_close(v0_sock_t s) { close(s); }
static void t_sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}
#endif

/* ------------------------------------------------------------- decoder stub */

#define STUB_BUFS 3
#define STUB_MAX_AUS 64

typedef struct {
    uint8_t *buf[STUB_BUFS];
    volatile int busy[STUB_BUFS];
    volatile int stall;        /* acquire reports a decoder stall (-2) */
    volatile int fail_submit;  /* submit refuses every AU */
    volatile unsigned submitted;
    uint32_t lens[STUB_MAX_AUS];
    int kinds[STUB_MAX_AUS];
    unsigned acquired, released, logs;
    int bad_payload;
} stub_t;

static int stub_acquire(void *u, uint8_t **buf, size_t *cap)
{
    stub_t *s = (stub_t *)u;
    if (s->stall) return -2;
    for (int i = 0; i < STUB_BUFS; i++) {
        if (!s->busy[i]) {
            s->busy[i] = 1;
            s->acquired++;
            *buf = s->buf[i];
            *cap = V0_MAX_AU_BYTES;
            return i;
        }
    }
    return -2;
}

static void stub_release(void *u, int idx)
{
    stub_t *s = (stub_t *)u;
    CHECK(idx >= 0 && idx < STUB_BUFS && s->busy[idx]);
    s->busy[idx] = 0;
    s->released++;
}

/* The decoder "decodes" at once: check the payload and free the buffer. */
static int stub_submit(void *u, int idx, uint32_t len)
{
    stub_t *s = (stub_t *)u;
    if (s->fail_submit) return -1;
    const uint8_t *b = s->buf[idx];
    for (uint32_t i = 5; i < len; i++) {
        if (b[i] != 0xAB) { s->bad_payload++; break; }
    }
    unsigned n = s->submitted;
    if (n < STUB_MAX_AUS) {
        s->lens[n] = len;
        s->kinds[n] = v0_au_kind(b, len);
    }
    s->busy[idx] = 0;
    s->submitted = n + 1;
    return 0;
}

static int stub_take_decode_error(void *u) { (void)u; return 0; }
static void stub_log(void *u, const char *tag) { (void)tag; ((stub_t *)u)->logs++; }

static void stub_init(stub_t *s)
{
    memset(s, 0, sizeof *s);
    for (int i = 0; i < STUB_BUFS; i++) {
        s->buf[i] = (uint8_t *)malloc(V0_MAX_AU_BYTES);
        if (!s->buf[i]) { fprintf(stderr, "out of memory\n"); exit(2); }
    }
}

static void stub_free(stub_t *s)
{
    for (int i = 0; i < STUB_BUFS; i++) {
        CHECK(!s->busy[i]); /* every buffer came back */
        free(s->buf[i]);
    }
    CHECK(s->bad_payload == 0);
}

/* ------------------------------------------------------------- server thread */

typedef struct {
    volatile sig_atomic_t stop;
    v0_rx_io_t io;
    v0_rx_sink_t sink;
    v0_rx_stats_t st;
    stub_t stub;
    v0_sock_t lfd, srv, cli;
    uint16_t port;
    t_thread_t thr;
    volatile int result;
    volatile int done;
    uint8_t bc[1024];
    size_t bc_len;
} job_t;

static void job_run(job_t *j)
{
    j->result = v0_rx_serve_client(&j->io, &j->sink, &j->st, j->srv, j->lfd);
    j->done = 1;
}

#ifdef _WIN32
static DWORD WINAPI job_tramp(LPVOID a) { job_run((job_t *)a); return 0; }
static void job_spawn(job_t *j)
{
    j->thr = CreateThread(NULL, 0, job_tramp, j, 0, NULL);
    if (!j->thr) { fprintf(stderr, "CreateThread failed\n"); exit(2); }
}
static void job_join(job_t *j) { WaitForSingleObject(j->thr, INFINITE); CloseHandle(j->thr); }
#else
static void *job_tramp(void *a) { job_run((job_t *)a); return NULL; }
static void job_spawn(job_t *j)
{
    if (pthread_create(&j->thr, NULL, job_tramp, j) != 0) { fprintf(stderr, "pthread_create failed\n"); exit(2); }
}
static void job_join(job_t *j) { pthread_join(j->thr, NULL); }
#endif

static v0_sock_t t_connect(uint16_t port)
{
    v0_sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    if (s == V0_SOCK_NONE || connect(s, (struct sockaddr *)&a, sizeof a) != 0) {
        fprintf(stderr, "connect failed\n");
        exit(2);
    }
    return s;
}

/* Listen on an ephemeral loopback port, connect, accept, start the server. */
static void job_begin(job_t *j, int idle_ms)
{
    memset(j, 0, sizeof *j);
    stub_init(&j->stub);
    j->io.stop = &j->stop;
    j->io.sig_fd = V0_SOCK_NONE;
    j->io.idle_ms = idle_ms;
    j->io.poll_cap_ms = 50;
    j->sink.user = &j->stub;
    j->sink.acquire = stub_acquire;
    j->sink.release = stub_release;
    j->sink.submit = stub_submit;
    j->sink.take_decode_error = stub_take_decode_error;
    j->sink.log = stub_log;

    j->lfd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    t_socklen_t alen = (t_socklen_t)sizeof a;
    if (j->lfd == V0_SOCK_NONE || bind(j->lfd, (struct sockaddr *)&a, sizeof a) != 0 || listen(j->lfd, 4) != 0 ||
        getsockname(j->lfd, (struct sockaddr *)&a, &alen) != 0) {
        fprintf(stderr, "listen failed\n");
        exit(2);
    }
    j->port = ntohs(a.sin_port);
    j->cli = t_connect(j->port);
    j->srv = accept(j->lfd, NULL, NULL);
    if (j->srv == V0_SOCK_NONE) { fprintf(stderr, "accept failed\n"); exit(2); }
    job_spawn(j);
}

/* Read whatever the receiver sent on the back-channel within wait_ms. */
static void job_read_bc(job_t *j, int wait_ms)
{
    uint64_t deadline = v0_rx_now_us() + (uint64_t)wait_ms * 1000ULL;
    while (v0_rx_now_us() < deadline && j->bc_len < sizeof j->bc) {
        v0_pollfd_t p;
        v0_rx_pfd(&p, j->cli);
        if (v0_rx_poll(&p, 1, 20) <= 0) continue;
        long r = v0_rx_recv(j->cli, j->bc + j->bc_len, sizeof j->bc - j->bc_len);
        if (r <= 0) break;
        j->bc_len += (size_t)r;
    }
}

/* Back-channel holds message type/arg (arg < 0: any). */
static int job_bc_has(const job_t *j, uint8_t type, int arg)
{
    for (size_t i = 0; i + V0_BC_LEN <= j->bc_len; i++) {
        if (j->bc[i] == V0_BC_MAGIC0 && j->bc[i + 1] == V0_BC_MAGIC1 && j->bc[i + 2] == type &&
            (arg < 0 || j->bc[i + 3] == (uint8_t)arg)) {
            return 1;
        }
    }
    return 0;
}

/* Wait until the back-channel shows `type`/`arg`, up to wait_ms. */
static int job_wait_bc(job_t *j, uint8_t type, int arg, int wait_ms)
{
    uint64_t deadline = v0_rx_now_us() + (uint64_t)wait_ms * 1000ULL;
    while (!job_bc_has(j, type, arg) && v0_rx_now_us() < deadline) job_read_bc(j, 50);
    return job_bc_has(j, type, arg);
}

static int job_wait_submitted(job_t *j, unsigned n, int wait_ms)
{
    for (int t = 0; t < wait_ms && j->stub.submitted < n; t += 5) t_sleep_ms(5);
    return j->stub.submitted >= n;
}

/* Close the sender's write side (EOF at the receiver), wait for the server. */
static int job_end(job_t *j, int shut)
{
    if (shut) shutdown(j->cli, T_SHUT_WR);
    job_join(j);
    job_read_bc(j, 0);
    t_close(j->cli);
    t_close(j->srv);
    t_close(j->lfd);
    stub_free(&j->stub);
    return j->result;
}

/* ----------------------------------------------------------- sender helpers */

static void send_all(v0_sock_t s, const uint8_t *p, size_t n)
{
    while (n > 0) {
        int chunk = n > 0x100000 ? 0x100000 : (int)n;
        long r = (long)send(s, (const char *)p, chunk, T_SEND_FLAGS);
        if (r <= 0) { fprintf(stderr, "send failed\n"); exit(2); }
        p += r;
        n -= (size_t)r;
    }
}

static void send_hdr(v0_sock_t s, uint32_t len)
{
    uint8_t h[4] = { (uint8_t)len, (uint8_t)(len >> 8), (uint8_t)(len >> 16), (uint8_t)(len >> 24) };
    send_all(s, h, 4);
}

/* `sent` bytes of an AU of `len` bytes: 00 00 00 01 <nal> then 0xAB filler (no
 * start codes inside). sent < len leaves the AU truncated on the wire. */
static void send_au_part(v0_sock_t s, uint8_t nal, uint32_t len, uint32_t sent)
{
    static uint8_t chunk[64 * 1024];
    send_hdr(s, len);
    uint32_t off = 0;
    while (off < sent) {
        uint32_t n = sent - off < sizeof chunk ? sent - off : (uint32_t)sizeof chunk;
        memset(chunk, 0xAB, n);
        if (off == 0) {
            const uint8_t sc[5] = { 0, 0, 0, 1, nal };
            memcpy(chunk, sc, n < 5 ? n : 5);
        }
        send_all(s, chunk, n);
        off += n;
    }
}

#define NAL_IDR 0x65
#define NAL_P   0x41
static void send_au(v0_sock_t s, uint8_t nal, uint32_t len) { send_au_part(s, nal, len, len); }

/* ------------------------------------------------------------------- tests */

static void test_decode_and_heartbeat(void)
{
    job_t *j = calloc(1, sizeof *j);
    job_begin(j, 5000);
    CHECK(job_wait_bc(j, V0_BC_HELLO, V0_BC_VERSION, 2000));
    send_au(j->cli, NAL_P, 300);          /* before the first IDR: gated */
    send_au(j->cli, NAL_IDR, 1000);
    send_hdr(j->cli, 0);                  /* heartbeats keep the link up */
    send_hdr(j->cli, 0);
    send_hdr(j->cli, 0);
    send_au(j->cli, NAL_P, 200);
    send_au(j->cli, NAL_IDR, V0_MAX_AU_BYTES); /* exactly at the limit: decoded */
    CHECK(job_wait_submitted(j, 3, 3000));
    CHECK(job_end(j, 1) == V0_W_EOF);
    CHECK(j->stub.submitted == 3);
    CHECK(j->stub.lens[0] == 1000 && j->stub.kinds[0] == V0_AU_IDR);
    CHECK(j->stub.lens[1] == 200 && j->stub.kinds[1] == V0_AU_NONIDR);
    CHECK(j->stub.lens[2] == V0_MAX_AU_BYTES && j->stub.kinds[2] == V0_AU_IDR);
    CHECK(j->st.heartbeats == 3);
    CHECK(j->st.gated == 1);
    CHECK(j->st.oversize == 0);
    CHECK(j->stub.acquired == j->stub.released + 3);
    CHECK(j->stub.logs >= 2);             /* first-AU stats + "client closed" */
    free(j);
}

static void test_oversize_drained_link_stays_up(void)
{
    job_t *j = calloc(1, sizeof *j);
    job_begin(j, 5000);
    send_au(j->cli, NAL_IDR, 800);
    send_au(j->cli, NAL_IDR, V0_MAX_AU_BYTES + 1); /* too big: drained, not decoded */
    CHECK(job_wait_bc(j, V0_BC_IDR, V0_IDR_REASON_OVERSIZE, 3000));
    send_au(j->cli, NAL_P, 400);                   /* references the lost frame: gated */
    send_au(j->cli, NAL_IDR, 900);                 /* the requested IDR */
    send_au(j->cli, NAL_P, 500);
    CHECK(job_wait_submitted(j, 3, 3000));
    CHECK(job_end(j, 1) == V0_W_EOF);              /* the link was never closed */
    CHECK(j->st.oversize == 1);
    CHECK(j->st.gated == 1);
    CHECK(j->st.idr_req >= 1);
    CHECK(j->stub.submitted == 3);
    CHECK(j->stub.lens[0] == 800 && j->stub.lens[1] == 900 && j->stub.lens[2] == 500);
    CHECK(j->stub.kinds[1] == V0_AU_IDR && j->stub.kinds[2] == V0_AU_NONIDR);
    free(j);
}

static void test_oversize_at_hard_cap_is_drained(void)
{
    job_t *j = calloc(1, sizeof *j);
    job_begin(j, 5000);
    send_au(j->cli, NAL_IDR, 100);
    send_au(j->cli, NAL_IDR, V0_HARD_CAP_AU_BYTES); /* largest drainable length */
    send_au(j->cli, NAL_IDR, 120);
    CHECK(job_wait_submitted(j, 2, 5000));
    CHECK(job_end(j, 1) == V0_W_EOF);
    CHECK(j->st.oversize == 1);
    CHECK(j->stub.submitted == 2 && j->stub.lens[1] == 120);
    free(j);
}

static void test_above_hard_cap_closes(void)
{
    job_t *j = calloc(1, sizeof *j);
    job_begin(j, 5000);
    send_au(j->cli, NAL_IDR, 100);
    send_hdr(j->cli, V0_HARD_CAP_AU_BYTES + 1);    /* desynchronised stream */
    send_hdr(j->cli, 0xFFFFFFFFu);
    job_join(j);                                   /* returns without any EOF */
    CHECK(j->result == V0_W_BAD_LEN);
    CHECK(j->st.oversize == 0);
    CHECK(j->stub.submitted == 1);
    t_close(j->cli);
    t_close(j->srv);
    t_close(j->lfd);
    stub_free(&j->stub);
    free(j);
}

static void test_eof_mid_header(void)
{
    job_t *j = calloc(1, sizeof *j);
    job_begin(j, 5000);
    const uint8_t half[2] = { 0x10, 0x00 };
    send_all(j->cli, half, sizeof half);
    CHECK(job_end(j, 1) == V0_W_EOF);
    CHECK(j->stub.submitted == 0 && j->stub.acquired == 0);
    free(j);
}

static void test_eof_mid_au(void)
{
    job_t *j = calloc(1, sizeof *j);
    job_begin(j, 5000);
    send_au_part(j->cli, NAL_IDR, 100, 40);
    CHECK(job_end(j, 1) == V0_W_EOF);
    CHECK(j->stub.submitted == 0);
    CHECK(j->stub.acquired == 1 && j->stub.released == 1); /* the buffer came back */
    free(j);
}

static void test_eof_mid_oversize_drain(void)
{
    job_t *j = calloc(1, sizeof *j);
    job_begin(j, 5000);
    send_au_part(j->cli, NAL_IDR, V0_MAX_AU_BYTES + 10, 70000);
    CHECK(job_end(j, 1) == V0_W_EOF);
    CHECK(j->st.oversize == 0 && j->stub.acquired == 0);
    free(j);
}

static void test_idle_timeout(void)
{
    job_t *j = calloc(1, sizeof *j);
    uint64_t t0 = v0_rx_now_us();
    job_begin(j, 200);
    send_au_part(j->cli, NAL_IDR, 500, 100);       /* then silence, mid-AU */
    job_join(j);
    uint64_t ms = (v0_rx_now_us() - t0) / 1000ULL;
    CHECK(j->result == V0_W_IDLE);
    CHECK(ms >= 150 && ms < 5000);
    CHECK(j->stub.acquired == 1 && j->stub.released == 1);
    t_close(j->cli);
    t_close(j->srv);
    t_close(j->lfd);
    stub_free(&j->stub);
    free(j);

    /* Silent from the start. */
    j = calloc(1, sizeof *j);
    t0 = v0_rx_now_us();
    job_begin(j, 200);
    job_join(j);
    ms = (v0_rx_now_us() - t0) / 1000ULL;
    CHECK(j->result == V0_W_IDLE);
    CHECK(ms >= 150 && ms < 5000);
    t_close(j->cli);
    t_close(j->srv);
    t_close(j->lfd);
    stub_free(&j->stub);
    free(j);
}

static void test_handover(void)
{
    job_t *j = calloc(1, sizeof *j);
    job_begin(j, 5000);
    send_au(j->cli, NAL_IDR, 600);
    CHECK(job_wait_submitted(j, 1, 3000));
    v0_sock_t second = t_connect(j->port);         /* a reconnecting sender */
    job_join(j);
    CHECK(j->result == V0_W_HANDOVER);
    v0_sock_t s2 = accept(j->lfd, NULL, NULL);     /* still pending for serve_tcp */
    CHECK(s2 != V0_SOCK_NONE);
    if (s2 != V0_SOCK_NONE) t_close(s2);
    t_close(second);
    t_close(j->cli);
    t_close(j->srv);
    t_close(j->lfd);
    stub_free(&j->stub);
    free(j);
}

static void test_stop_flag(void)
{
    job_t *j = calloc(1, sizeof *j);
    job_begin(j, 10000);
    t_sleep_ms(100);
    uint64_t t0 = v0_rx_now_us();
    j->stop = 1;
    CHECK(job_end(j, 0) == V0_W_STOP);
    CHECK((v0_rx_now_us() - t0) / 1000ULL < 2000);
    free(j);
}

static void test_decoder_stall_and_refusal(void)
{
    job_t *j = calloc(1, sizeof *j);
    job_begin(j, 5000);
    send_au(j->cli, NAL_IDR, 700);
    CHECK(job_wait_submitted(j, 1, 3000));
    j->stub.stall = 1;                             /* every buffer held by the decoder */
    send_au(j->cli, NAL_P, 300);
    CHECK(job_wait_bc(j, V0_BC_IDR, V0_IDR_REASON_DROP, 3000));
    j->stub.stall = 0;
    send_au(j->cli, NAL_IDR, 650);
    CHECK(job_wait_submitted(j, 2, 3000));
    CHECK(job_end(j, 1) == V0_W_EOF);
    CHECK(j->st.dropped == 1);
    CHECK(j->stub.lens[1] == 650);
    free(j);

    j = calloc(1, sizeof *j);
    job_begin(j, 5000);
    j->stub.fail_submit = 1;
    send_au(j->cli, NAL_IDR, 700);                 /* decoder refuses it */
    CHECK(job_wait_bc(j, V0_BC_IDR, V0_IDR_REASON_SUBMIT, 3000));
    CHECK(job_end(j, 1) == V0_W_EOF);
    CHECK(j->st.submit_errors == 1);
    CHECK(j->stub.acquired == 1 && j->stub.released == 1);
    free(j);
}

int main(void)
{
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        fprintf(stderr, "WSAStartup failed\n");
        return 2;
    }
#else
    signal(SIGPIPE, SIG_IGN);
#endif
    test_decode_and_heartbeat();
    test_oversize_drained_link_stays_up();
    test_oversize_at_hard_cap_is_drained();
    test_above_hard_cap_closes();
    test_eof_mid_header();
    test_eof_mid_au();
    test_eof_mid_oversize_drain();
    test_idle_timeout();
    test_handover();
    test_stop_flag();
    test_decoder_stall_and_refusal();
#ifdef _WIN32
    WSACleanup();
#endif
    if (g_fail) {
        fprintf(stderr, "test_video0_rx_framing: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("test_video0_rx_framing: all checks passed\n");
    return 0;
}
