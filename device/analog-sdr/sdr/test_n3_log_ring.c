/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_n3_log_ring.c - log lines handed from a real-time thread to the background thread.
 *   cc -O2 test_n3_log_ring.c -lpthread -o t && ./t */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "n3_log_ring.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("  FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static n3_log_ring r;

static unsigned drain(char *out)
{
    const char *p;
    unsigned n, got = 0;
    while ((n = n3_log_peek(&r, &p)) != 0) {
        memcpy(out + got, p, n);
        got += n;
        n3_log_take(&r, n);
    }
    return got;
}

#define LINES 200000
static volatile int done;
static void *producer(void *arg)
{
    char b[96];
    (void)arg;
    for (int i = 0; i < LINES; i++) {
        int n = snprintf(b, sizeof b, "%d %.*s\n", i, i % 61, "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijkl");
        n3_log_put(&r, b, (unsigned)n);
    }
    __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
    return NULL;
}

int main(void)
{
    static char out[2 * N3_LOG_RING_SZ], big[N3_LOG_RING_SZ + 1];
    const char *p;

    CHECK(n3_log_peek(&r, &p) == 0, "a new ring is not empty");
    CHECK(n3_log_put(&r, "one\n", 4) && n3_log_put(&r, "two\n", 4), "put refused");
    CHECK(drain(out) == 8 && !memcmp(out, "one\ntwo\n", 8), "lines changed");

    /* Full: a line goes in whole or not at all, and the writer never waits. */
    memset(big, 'x', sizeof big);
    CHECK(!n3_log_put(&r, big, sizeof big) && r.drops == 1, "a line longer than the ring went in");
    CHECK(n3_log_put(&r, big, N3_LOG_RING_SZ - 3), "a line that fits was refused");
    CHECK(!n3_log_put(&r, "four", 4) && r.drops == 2, "a line without room went in");
    CHECK(n3_log_put(&r, "abc", 3), "the last free bytes were refused");
    CHECK(drain(out) == N3_LOG_RING_SZ && !memcmp(out + N3_LOG_RING_SZ - 3, "abc", 3), "wrong bytes after a full ring");

    /* The counters wrap at 2^32. */
    r.wr = r.rd = 0xfffffff0u;
    CHECK(n3_log_put(&r, "0123456789abcdefghijABCDEFGHIJ", 30), "put at the counter wrap");
    CHECK(drain(out) == 30 && !memcmp(out, "0123456789abcdefghijABCDEFGHIJ", 30), "bytes changed at the counter wrap");

    /* Two threads: every line that arrives is whole and in order, and the rest is counted. */
    r.drops = 0;
    pthread_t t;
    pthread_create(&t, NULL, producer, NULL);
    char line[128];
    unsigned ln = 0, seen = 0;
    int last = -1, bad = 0;
    for (;;) {
        int fin = __atomic_load_n(&done, __ATOMIC_ACQUIRE);
        unsigned n = n3_log_peek(&r, &p);
        if (!n && fin) break;
        for (unsigned i = 0; i < n; i++) {
            if (ln < sizeof line - 1) line[ln++] = p[i];
            if (p[i] != '\n') continue;
            line[ln] = 0;
            char *text;
            int id = (int)strtol(line, &text, 10);
            if (text == line || *text != ' ' || id <= last || (int)(line + ln - text) - 2 != id % 61) bad++;
            last = id;
            ln = 0;
            seen++;
        }
        n3_log_take(&r, n);
    }
    pthread_join(t, NULL);
    CHECK(!bad, "%d damaged or misplaced lines", bad);
    CHECK(seen + r.drops == LINES, "%u seen + %u dropped of %d", seen, r.drops, LINES);
    printf("two threads: %u lines, %u dropped\n", seen, r.drops);

    printf(fails ? "log ring: %d FAILED\n" : "log ring: ALL PASS\n", fails);
    return fails != 0;
}
