/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_sdr_command_reader.c - the analog.cmd journal reader (sdr_command_reader.h) on an in-memory file:
 * complete lines only, partial appends kept for the next poll, oversized records dropped through their
 * newline and never run as fragments, a truncated journal read from the start, and a random property run
 * (whatever the append split, the reader returns exactly the lines that fit, in order).
 *   cc -O2 test_sdr_command_reader.c -o t && ./t */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int64_t s64;
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_END 2
#endif

/* the daemon's syscall wrappers, over one growing in-memory file */
static char g_file[1 << 20];
static s64 g_len, g_pos;
static int g_fail_seek;
static s64 sys_lseek(int fd, s64 off, int whence)
{
    (void)fd;
    if (g_fail_seek) return -1;
    g_pos = whence == SEEK_END ? g_len + off : off;
    return g_pos;
}
static s64 sys_read(int fd, void *buf, size_t n)
{
    (void)fd;
    s64 k = g_len - g_pos;
    if (k <= 0) return 0;
    if ((s64)n < k) k = (s64)n;
    memcpy(buf, g_file + g_pos, (size_t)k);
    g_pos += k;
    return k;
}
#include "sdr_command_reader.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void put(const char *s, size_t n) { memcpy(g_file + g_len, s, n); g_len += (s64)n; }
static void puts_(const char *s) { put(s, strlen(s)); }

static void test_basic(void)
{
    char b[32];
    sdr_cmd_cursor c = { 0, 0 };
    g_len = 0;
    CHECK(sdr_cmd_read(0, &c, b, 1) == -1, "cap 1 must be refused");
    CHECK(sdr_cmd_read(0, &c, b, sizeof b) == 0 && b[0] == 0, "empty journal");
    puts_("set-gain 3\nset-ant");
    CHECK(sdr_cmd_read(0, &c, b, sizeof b) == 11 && !strcmp(b, "set-gain 3\n"), "first line: '%s'", b);
    CHECK(sdr_cmd_read(0, &c, b, sizeof b) == 0 && b[0] == 0, "partial line returned: '%s'", b);
    puts_("enna 2\r\n");
    CHECK(sdr_cmd_read(0, &c, b, sizeof b) == 15 && !strcmp(b, "set-antenna 2\r\n"), "completed line: '%s'", b);
    CHECK(c.offset == g_len, "offset %lld of %lld", (long long)c.offset, (long long)g_len);

    /* exactly cap - 1 bytes with the newline: returned; one more: dropped whole */
    char line[64];
    memset(line, 'x', sizeof line);
    line[30] = '\n';
    put(line, 31);
    CHECK(sdr_cmd_read(0, &c, b, sizeof b) == 31, "a line of cap - 1 bytes must fit");
    line[30] = 'x';
    line[31] = '\n';
    put(line, 32);
    puts_("ok\n");
    CHECK(sdr_cmd_read(0, &c, b, sizeof b) == 0 && b[0] == 0 && c.discard_line, "oversized line not dropped");
    CHECK(sdr_cmd_read(0, &c, b, sizeof b) == 3 && !strcmp(b, "ok\n"), "line after the dropped one: '%s'", b);

    /* oversized across several polls, the writer still appending */
    for (int i = 0; i < 3; i++) put(line, 31);
    CHECK(sdr_cmd_read(0, &c, b, sizeof b) == 0 && c.discard_line, "long record, first poll");
    CHECK(sdr_cmd_read(0, &c, b, sizeof b) == 0 && c.discard_line, "long record, second poll");
    puts_("tail\nnext\n");
    s64 got = 0;
    for (int i = 0; i < 4 && got == 0; i++) got = sdr_cmd_read(0, &c, b, sizeof b);
    CHECK(got == 5 && !strcmp(b, "next\n"), "the record's tail ran as a command: '%s'", b);

    /* truncated journal: a new command stream from the start */
    g_len = 0;
    puts_("set-mode digital\n");
    CHECK(sdr_cmd_read(0, &c, b, sizeof b) == 17 && sdr_cmd_has_digital(b), "after truncation: '%s'", b);

    /* errors from the file: no line, cursor unchanged */
    const s64 off = c.offset;
    g_fail_seek = 1;
    CHECK(sdr_cmd_read(0, &c, b, sizeof b) == -1 && c.offset == off, "seek failure");
    g_fail_seek = 0;

    sdr_cmd_tail(0, &c);
    CHECK(c.offset == g_len && !c.discard_line, "tail");
}

static void test_has_digital(void)
{
    CHECK(sdr_cmd_has_digital("set-mode digital"), "bare");
    CHECK(sdr_cmd_has_digital("set-gain 2\nset-mode digital\r\n"), "second line, CRLF");
    CHECK(!sdr_cmd_has_digital("set-mode digitalx\n"), "longer word");
    CHECK(!sdr_cmd_has_digital(" set-mode digital\n"), "leading space");
    CHECK(!sdr_cmd_has_digital("set-mode digita\n"), "shorter word");
    CHECK(!sdr_cmd_has_digital(""), "empty");
}

/* Random appends in random pieces, polled in between: the reader returns exactly the lines of at most
 * cap - 1 bytes (newline included), in order, whole, and never a byte of a longer one. */
static uint32_t rs = 12345u;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static void test_property(void)
{
    static char want[1 << 20], got[1 << 20], pend[1 << 20], b[256];
    for (int round = 0; round < 200; round++) {
        const size_t cap = 2 + rnd() % 200;
        size_t nw = 0, ng = 0, np = 0;
        sdr_cmd_cursor c = { 0, 0 };
        g_len = 0;
        for (int l = 0; l < 60; l++) {
            const size_t len = 1 + (rnd() % 4 == 0 ? rnd() % (3 * cap) : rnd() % cap);   /* with the newline */
            for (size_t i = 0; i + 1 < len; i++) {
                const uint32_t r = rnd() % 64;
                pend[np + i] = r == 0 ? '\0' : r == 1 ? '\r' : (char)('a' + r % 26);
            }
            pend[np + len - 1] = '\n';
            if (len <= cap - 1) { memcpy(want + nw, pend + np, len); nw += len; }
            np += len;
            while (np > 0 && rnd() % 3) {                    /* the writer appends a random piece */
                const size_t k = 1 + rnd() % np;
                put(pend, k);
                memmove(pend, pend + k, np - k);
                np -= k;
                const s64 n = sdr_cmd_read(0, &c, b, cap < sizeof b ? cap : sizeof b);
                if (n > 0) { memcpy(got + ng, b, (size_t)n); ng += (size_t)n; }
            }
        }
        put(pend, np);
        for (int k = 0; k < 2000; k++) {
            const s64 n = sdr_cmd_read(0, &c, b, cap < sizeof b ? cap : sizeof b);
            if (n > 0) { memcpy(got + ng, b, (size_t)n); ng += (size_t)n; }
            if (c.offset == g_len) break;
        }
        CHECK(ng == nw && !memcmp(got, want, nw), "round %d cap %zu: %zu bytes returned, %zu expected", round, cap, ng, nw);
        CHECK(c.offset == g_len, "round %d: offset %lld of %lld", round, (long long)c.offset, (long long)g_len);
        if (fails) return;
    }
}

int main(void)
{
    test_basic();
    test_has_digital();
    test_property();
    printf("%s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
