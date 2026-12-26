/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_n3_freeze.c - which pauses of the picture count as a freeze, and what they are blamed on.
 *   cc -O2 test_n3_freeze.c -o t && ./t */
#include <stdio.h>
#include "n3_freeze.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("  FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
#define MS 1000ull
#define FIELD 16683ull

static unsigned long long now;
static n3_freeze f;

/* One normal field: short waits, decode and picture write. */
static int field(void)
{
    now += FIELD;
    n3_freeze_max(&f.wait, 4 * MS);
    n3_freeze_max(&f.dec, 3 * MS);
    n3_freeze_max(&f.file, 2 * MS);
    return n3_freeze_shown(&f, now, 1);
}

static void start(void)
{
    f = (n3_freeze){ 0 };
    now = 5000 * MS;
    for (int i = 0; i < 100; i++) CHECK(field() == N3_FREEZE_NONE, "a normal field counted");
}

/* A pause of ms, with one blocked call of the given kind. */
static int blocked(unsigned long long *kind, unsigned ms)
{
    now += ms * MS;
    n3_freeze_max(kind, ms * MS);
    return field();
}

int main(void)
{
    start();
    CHECK(f.count == 0 && f.restarts == 0, "counts after normal fields");

    CHECK(blocked(&f.file, 400) == N3_FREEZE_FILE, "a slow picture file was not blamed");
    CHECK(f.count == 1 && f.last_ms == 416 && f.longest_ms == 416, "count %u, %u ms, longest %u", f.count, f.last_ms, f.longest_ms);
    CHECK(field() == N3_FREEZE_NONE && f.count == 1, "the field after a freeze counted too");
    CHECK(blocked(&f.wait, 250) == N3_FREEZE_STREAM && f.count == 2, "a stream stall");
    CHECK(blocked(&f.dec, 120) == N3_FREEZE_DECODE && f.count == 3, "a slow decode");
    CHECK(f.last_ms == 136 && f.longest_ms == 416, "longest must stay the longest");

    /* Late, but under six fields: not visible as a freeze. */
    CHECK(blocked(&f.file, 60) == N3_FREEZE_NONE && f.count == 3, "60 ms counted");

    /* Nothing we time was slow, and the lock held: the thread did not run. */
    start();
    now += 300 * MS;
    CHECK(field() == N3_FREEZE_OTHER && f.count == 1, "an unexplained pause");

    /* The signal dropped out: not our freeze. */
    start();
    now += 110 * MS;
    f.lost = 1;
    CHECK(field() == N3_FREEZE_NONE && f.count == 0, "a lost signal counted");
    CHECK(field() == N3_FREEZE_NONE && !f.lost, "the lost flag stayed");

    /* Static on the screen, then a picture: the time in between does not count. */
    start();
    now += 130 * MS;
    f.lost = 1;
    CHECK(n3_freeze_shown(&f, now, 0) == N3_FREEZE_NONE, "static counted");
    now += 60000 * MS;
    CHECK(field() == N3_FREEZE_NONE && f.count == 0, "a minute of static counted");

    /* The stream stalls and the lock is gone afterwards: still a freeze. */
    start();
    now += 500 * MS;
    n3_freeze_max(&f.wait, 250 * MS);
    f.lost = 1;
    CHECK(n3_freeze_shown(&f, now, 0) == N3_FREEZE_STREAM && f.count == 1, "a stall that cost the lock");

    /* Retune, antenna check, radio recovery: counted apart, and only while a picture was up. */
    start();
    n3_freeze_restart(&f);
    now += 900 * MS;
    CHECK(field() == N3_FREEZE_NONE && f.count == 0 && f.restarts == 1, "a restart (%u, %u)", f.count, f.restarts);
    n3_freeze_shown(&f, now += FIELD, 0);
    n3_freeze_restart(&f);
    n3_freeze_restart(&f);
    CHECK(f.restarts == 1, "restarts without a picture counted (%u)", f.restarts);

    /* A slow call before the restart must not be blamed for a later pause. */
    start();
    n3_freeze_max(&f.file, 400 * MS);
    n3_freeze_restart(&f);
    field();
    now += 200 * MS;
    CHECK(field() == N3_FREEZE_OTHER, "an old slow call was blamed");

    printf(fails ? "freeze: %d FAILED\n" : "freeze: ALL PASS\n", fails);
    return fails != 0;
}
