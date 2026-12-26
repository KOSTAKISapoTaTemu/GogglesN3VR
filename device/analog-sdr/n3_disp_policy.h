/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n3_disp_policy.h - experimental bounded VIDEO0 queue for the analog renderer (exp_disp_latest).
 *
 * Off unless /data/local/tmp/odji/exp_disp_latest exists. Our own code, no receiver includes.
 *
 * What the queue does today (n3_analog_disp.c, NBUFS 4): every committed field is pushed at once, so up to
 * 3 surfaces can be inside VOP (duss_hal_display_push_frame -> ioctl 0xc4204462 DISP_VOP_PUSH_FRAME,
 * iq_mode 3). VOP keeps the frame it scans out until the next one replaces it, so "depth" (frames VOP
 * holds, pushed_seq - recycled) is >= 1 before a push and >= 2 after it. The W0 bench read inflight=2.00-2.38
 * after each push and recyc_us=21026-33094 (docs/ANALOG_RESEARCH.md section 36.3): up to 38 % of the pushes
 * found a frame already queued behind the one scanning out, and wait one more 60 Hz refresh (+16.7 ms).
 *
 * With a FIFO queue, waiting for the recycle and then pushing reaches the panel at the same refresh as
 * pushing at once, so waiting alone gains nothing. What helps is dropping that frame: the queued one shows
 * next, and every later field lands one refresh earlier until a render-time jump stacks the queue again.
 * The cost is one field shown twice. The rule, per frame ready to push:
 *
 *   depth <  cap                               -> PUSH
 *   the previous N3_DP_MAX_CONSEC_DROPS frames were dropped -> PUSH   (never below 30 fps)
 *   a newer field is already committed         -> DROP (draw that one instead: latest only)
 *   waited <  wait_us (a late recycle callback) -> WAIT, then decide again
 *   otherwise                                  -> DROP
 *
 * cap counts frames in VOP after the push: 2 = one scanning + one queued (the default, "latest only"),
 * 3 = today's limit. cap 1 cannot work: the frame being scanned out is held until it is replaced, so a push
 * would never be allowed; values below 2 are raised to 2 and above 3 lowered to 3. */
#ifndef N3_DISP_POLICY_H
#define N3_DISP_POLICY_H

#include <stddef.h>
#include <stdint.h>

#define N3_DP_FLAG_PATH        "/data/local/tmp/odji/exp_disp_latest"
#define N3_DP_CAP_MIN          2u
#define N3_DP_CAP_MAX          3u      /* NBUFS 4 minus the surface being drawn */
#define N3_DP_CAP_DEFAULT      2u
#define N3_DP_WAIT_DEFAULT_US  2000u   /* a recycle callback that is merely late arrives well within this */
#define N3_DP_WAIT_MAX_US      20000u  /* > one 60 Hz refresh (16.667 ms): never stall the renderer longer */
#define N3_DP_MAX_CONSEC_DROPS 1u

typedef enum { N3_DP_PUSH = 0, N3_DP_WAIT = 1, N3_DP_DROP = 2 } n3_dp_action;

typedef struct {
    uint32_t cap;      /* 0: off (today's behaviour), else N3_DP_CAP_MIN..N3_DP_CAP_MAX */
    uint32_t wait_us;  /* 0..N3_DP_WAIT_MAX_US */
} n3_dp_cfg;

/* Next unsigned decimal in txt[*i..n); 0 found -> returns 0 and leaves *v. */
static inline int n3_dp_next_uint(const char *txt, size_t n, size_t *i, uint32_t *v)
{
    while (*i < n && (txt[*i] < '0' || txt[*i] > '9')) {
        if (txt[*i] == '#') return 0;   /* comment: rest of the file ignored */
        (*i)++;
    }
    if (*i >= n) return 0;
    uint64_t x = 0;
    while (*i < n && txt[*i] >= '0' && txt[*i] <= '9') {
        if (x < 100000000u) x = x * 10u + (uint64_t)(txt[*i] - '0');
        (*i)++;
    }
    *v = (uint32_t)x;
    return 1;
}

/* Flag file contents "[cap [wait_us]]" (empty file: defaults). present = 0: off. */
static inline n3_dp_cfg n3_dp_parse(int present, const char *txt, size_t n)
{
    n3_dp_cfg c = { 0u, 0u };
    if (!present) return c;
    c.cap = N3_DP_CAP_DEFAULT;
    c.wait_us = N3_DP_WAIT_DEFAULT_US;
    size_t i = 0;
    uint32_t v;
    if (txt && n3_dp_next_uint(txt, n, &i, &v)) {
        c.cap = v < N3_DP_CAP_MIN ? N3_DP_CAP_MIN : v > N3_DP_CAP_MAX ? N3_DP_CAP_MAX : v;
        if (n3_dp_next_uint(txt, n, &i, &v)) c.wait_us = v > N3_DP_WAIT_MAX_US ? N3_DP_WAIT_MAX_US : v;
    }
    return c;
}

/* depth: frames VOP holds before this push (pushed_seq - recycled; negative reads as 0). */
static inline n3_dp_action n3_dp_decide(n3_dp_cfg c, int32_t depth, int newer_commit, uint64_t waited_us,
                                        uint32_t consec_drops)
{
    if (c.cap == 0u) return N3_DP_PUSH;
    if (depth < 0) depth = 0;
    if ((uint32_t)depth < c.cap) return N3_DP_PUSH;
    if (consec_drops >= N3_DP_MAX_CONSEC_DROPS) return N3_DP_PUSH;
    if (newer_commit) return N3_DP_DROP;
    if (waited_us < (uint64_t)c.wait_us) return N3_DP_WAIT;
    return N3_DP_DROP;
}

#endif /* N3_DISP_POLICY_H */
