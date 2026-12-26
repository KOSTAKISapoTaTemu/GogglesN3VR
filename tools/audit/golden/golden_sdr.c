/* SPDX-License-Identifier: GPL-3.0-or-later */
/* golden_sdr.c - output-identity corpus for the receiver side of the analog stack (audit 2026-12-20).
 *
 * Prints one line per stage and case: "<stage> <case> <fnv64> <extra>". tests/test_audit_golden.py compares the
 * lines with tools/audit/golden/expected_sdr.txt, made from main's sources (0c7eb48). An optimisation must leave
 * every line unchanged; a bug fix that moves one names it in docs/audit/2026-12-20-analog-audit.md.
 *
 * Stages: the composite decoder (field rows, native rows, 640x360 canvas, decoder counters) over standard x scene x
 * CNR x settings, plus gaps, holes, level drift, detune and the CP front-end model; the DC tracker (s2_dcf.h), ring
 * rate classes (s2_rate.h), ring snap (s2_ring_snap.h), scan slot (n3_scan_slot.h), gain map and template sweep
 * (n3_gain_map.h), gain parsing (sdr_gain.h), AGC step sequences (n3_agc_step.h) and MJPEG / AVI bytes
 * (dvr_mjpeg.h). Host x86 scalar paths only: the AArch64 NEON / fp16 paths need an Arm machine (the lane models of
 * test_neon_shim.h are checked against the scalar code in test_cvbs.c).
 *
 *   gcc -O3 -I device/pc-display/include -I device/analog-sdr -I device/analog-sdr/sdr \
 *       tools/audit/golden/golden_sdr.c device/analog-sdr/sdr/cvbs/{cvbs,cvbs_sync,cvbs_line,cvbs_field,cvbs_yuv}.c \
 *       -lm -o golden_sdr
 *   ./golden_sdr [quick|dec]  quick: the decoder at 2 CNRs and 8 settings (what the pytest runs); dec: decoder only */
#include "cvbs/cvbs_math.h"
#include <math.h>
static double q_sin(double x) { double s, c; m_sincos(x, &s, &c); return s; }
static double q_cos(double x) { double s, c; m_sincos(x, &s, &c); return c; }
static double q_log(double x) { return m_ln(x); }
static double q_pow(double b, double e) { return m_exp(e * m_ln(b)); }
#define sin   q_sin
#define cos   q_cos
#define log   q_log
#define pow   q_pow
#define atan2 m_atan2
#define main test_cvbs_main
#include "cvbs/test_cvbs.c"
#undef main
#undef sin
#undef cos
#undef log
#undef pow
#undef atan2

#include "s2_dcf.h"
#include "s2_rate.h"
#include "s2_ring_snap.h"
#include "n3_scan_slot.h"
#include "n3_gain_map.h"
#include "n3_agc_step.h"
#include "sdr_gain.h"
#include "dvr_mjpeg.h"

#define FNV0 1469598103934665603ull
static void out(const char *stage, const char *key, uint64_t h, long extra)
{
    printf("%s %s %016llx %ld\n", stage, key, (unsigned long long)h, extra);
}
static uint32_t g_x = 2463534242u;
static uint32_t xr(void) { g_x ^= g_x << 13; g_x ^= g_x >> 17; g_x ^= g_x << 5; return g_x; }

/* ---------------------------------------------------------------- decoder */
typedef struct { const char *name; int preset, deint, mode, despike, mono, weak, chroma, filter, autolvl, notnr, sat,
                 contrast, bright, gamma, sharp, strips, ext; } dcfg_t;
static const dcfg_t DCFG[] = {
    /* name     preset               deint                mode              ds mc wa cs fl al nt sat  co br ga sh st ext */
    { "ship",   CVBS_PRESET_HYBRID,  CVBS_DEINT_ADAPTIVE, CVBS_MODE_COLOR,  1, 1, 1, 0, 0, 0, 0, 60,  0, 0, 0, 0, 0, 1 },
    { "wa0",    CVBS_PRESET_HYBRID,  CVBS_DEINT_ADAPTIVE, CVBS_MODE_COLOR,  1, 1, 0, 0, 0, 0, 0, 60,  0, 0, 0, 0, 0, 1 },
    { "cs1",    CVBS_PRESET_HYBRID,  CVBS_DEINT_ADAPTIVE, CVBS_MODE_COLOR,  1, 1, 1, 1, 0, 0, 0, 60,  0, 0, 0, 0, 0, 1 },
    { "ds0mc0", CVBS_PRESET_HYBRID,  CVBS_DEINT_ADAPTIVE, CVBS_MODE_COLOR,  0, 0, 1, 0, 0, 0, 0, 60,  0, 0, 0, 0, 0, 1 },
    { "weave",  CVBS_PRESET_HYBRID,  CVBS_DEINT_WEAVE,    CVBS_MODE_COLOR,  1, 1, 1, 0, 0, 0, 0, 60,  0, 0, 0, 0, 0, 1 },
    { "ela",    CVBS_PRESET_HYBRID,  CVBS_DEINT_ELA,      CVBS_MODE_COLOR,  1, 1, 1, 0, 0, 0, 0, 60,  0, 0, 0, 0, 0, 1 },
    { "bob",    CVBS_PRESET_HYBRID,  CVBS_DEINT_BOB,      CVBS_MODE_COLOR,  1, 1, 1, 0, 0, 0, 0, 60,  0, 0, 0, 0, 0, 1 },
    { "filter", CVBS_PRESET_HYBRID,  CVBS_DEINT_ADAPTIVE, CVBS_MODE_COLOR,  1, 1, 1, 0, 1, 0, 0, 60,  0, 0, 0, 0, 0, 1 },
    { "tune",   CVBS_PRESET_HYBRID,  CVBS_DEINT_ADAPTIVE, CVBS_MODE_COLOR,  1, 1, 1, 0, 0, 0, 0, 100, 5, 3,10, 2, 0, 1 },
    { "mono",   CVBS_PRESET_HYBRID,  CVBS_DEINT_ADAPTIVE, CVBS_MODE_MONO,   1, 1, 1, 0, 0, 0, 0, 60,  0, 0, 0, 0, 0, 1 },
    { "lvl",    CVBS_PRESET_HYBRID,  CVBS_DEINT_ADAPTIVE, CVBS_MODE_COLOR,  1, 1, 1, 0, 0, 1, 1, 60,  0, 0, 0, 0, 0, 1 },
    { "strip8", CVBS_PRESET_HYBRID,  CVBS_DEINT_ADAPTIVE, CVBS_MODE_COLOR,  1, 1, 1, 0, 0, 0, 0, 60,  0, 0, 0, 0, 8, 1 },
    { "qual",   CVBS_PRESET_QUALITY, CVBS_DEINT_ADAPTIVE, CVBS_MODE_COLOR,  1, 1, 1, 0, 0, 0, 0, 60,  0, 0, 0, 0, 0, 1 },
    { "noext",  CVBS_PRESET_HYBRID,  CVBS_DEINT_WEAVE,    CVBS_MODE_COLOR,  0, 0, 0, 0, 0, 0, 0, 60,  0, 0, 0, 0, 0, 0 },
};
#define NDCFG (int)(sizeof DCFG / sizeof *DCFG)
static const dcfg_t *g_dc;
static void d_cfg(cvbs_cfg_t *c)
{
    c->preset = g_dc->preset;
    c->deint = g_dc->deint;
    c->mode = g_dc->mode;
    c->sat_pct = g_dc->sat;
    c->channel_filter = g_dc->filter;
    c->auto_level = g_dc->autolvl;
    c->no_tnr = g_dc->notnr;
    c->ext_magic = g_dc->ext ? CVBS_CFG_EXT_MAGIC : 0u;
    c->despike = (uint8_t)g_dc->despike;
    c->mono_comb = (uint8_t)g_dc->mono;
    c->contrast = (int8_t)g_dc->contrast;
    c->brightness = (int8_t)g_dc->bright;
    c->gamma = (uint8_t)g_dc->gamma;
    c->sharpness = (uint8_t)g_dc->sharp;
    c->n_strips = (uint8_t)g_dc->strips;
    c->weak_adapt = (uint8_t)g_dc->weak;
    c->chroma_smooth = (uint8_t)g_dc->chroma;
}

/* every output stage of each field, kept apart: field rows, native (deinterlaced) rows, canvas, counters */
typedef struct { uint64_t f, n, c; int fields; } shash_t;
static void stage_fields(const cvbs_t *d, int idx, void *ctx)
{
    shash_t *hs = (shash_t *)ctx;
    int rows, par, nrows, frame_h, full;
    const size_t rb = cvbs_is_yuv(d) ? YR : CVBS_W * 4;
    const uint8_t *f = (const uint8_t *)cvbs_field(d, &rows, &par);
    (void)idx;
    hs->f = fnv(hs->f, f, (size_t)rows * rb);
    hs->f = fnv(hs->f, &par, sizeof par);
    cvbs_native_geometry(d, &nrows, &frame_h, &full);
    hs->n = fnv(hs->n, &nrows, sizeof nrows);
    hs->n = fnv(hs->n, &frame_h, sizeof frame_h);
    hs->n = fnv(hs->n, &full, sizeof full);
    cvbs_render_native_rows(d, g_nat, CVBS_W, 0, nrows);
    hs->n = fnv(hs->n, g_nat, (size_t)nrows * rb);
    cvbs_blit_640x360(d, g_canvas, idx & 1);           /* both aspects over the run */
    hs->c = fnv(hs->c, g_canvas, sizeof g_canvas);
    hs->fields++;
}

static void dec_case(const char *key, const gen_t *g, double secs)
{
    shash_t hs = { FNV0, FNV0, FNV0, 0 };
    g_cfg_fix = d_cfg;
    run_t r = run(g, (long)(secs * g->fs), stage_fields, &hs);
    g_cfg_fix = 0;
    char k[160];
    snprintf(k, sizeof k, "%s", key);
    out("dec.field", k, hs.f, hs.fields);
    out("dec.native", k, hs.n, hs.fields);
    out("dec.canvas", k, hs.c, hs.fields);
    /* Preserve the recorded layout without hashing struct padding or test-only counters. */
    const int32_t stats[] = {r.fields, r.il, r.par_ok, r.par_seen, r.corrections, 0};
    const int32_t coverage[] = {g_cov.field, g_cov.next, g_cov.fbad, g_cov.steps,
                               g_cov.bad, g_cov.smin, g_cov.smax, g_cov.max_rows};
    const uint64_t st = fnv(fnv(FNV0, stats, sizeof stats), coverage, sizeof coverage);
    out("dec.stats", k, st, (long)(r.conc * 1e6));
}

static const cvbs_std_t *dstd(int pal) { return pal ? &CVBS_STD_PAL_BG : &CVBS_STD_NTSC_M; }

static void decoder(int quick)
{
    static const int SCN[] = { 0, 11, 12, 13 };
    static const int CNR_FULL[] = { 0, 20, 14, 10, 8, 6, 4 }, CNR_QUICK[] = { 0, 8 };
    const int *cnr = quick ? CNR_QUICK : CNR_FULL;
    const int ncnr = quick ? 2 : 7;
    char key[160];
    bars = BARS_LOW;
    for (int pal = 0; pal < 2; pal++)
        for (int s = 0; s < 4; s++)
            for (int c = 0; c < ncnr; c++)
                for (int k = 0; k < NDCFG; k++) {
                    if (quick && k > 5 && k != 7 && k != 13) continue;
                    gen_t g = { dstd(pal), 15.36e6, cnr[c], SCN[s] == 13 ? 0.0 : 0.6, 0, SCN[s] };
                    g_dc = &DCFG[k];
                    g_seed = 4242u + (unsigned)SCN[s] * 7u + (unsigned)cnr[c];
                    snprintf(key, sizeof key, "%s/s%d/cnr%d/%s", pal ? "pal" : "ntsc", SCN[s], cnr[c], DCFG[k].name);
                    dec_case(key, &g, 0.3);
                }
    /* stream faults on the shipped settings: unmarked gap, marked holes, level drift, detune, CP front end */
    g_dc = &DCFG[0];
    for (int pal = 0; pal < 2; pal++) {
        const char *sn = pal ? "pal" : "ntsc";
        gen_t g = { dstd(pal), 15.36e6, 10, 0.6, 0, 11 };
        g_seed = 99u;
        g_gap = 37.5;  snprintf(key, sizeof key, "%s/gap37", sn);  dec_case(key, &g, 0.4);
        g_gap = 263.0; snprintf(key, sizeof key, "%s/gap263", sn); dec_case(key, &g, 0.5);
        g_gap = 0;
        gen_t gh = { dstd(pal), 15.36e6, 10, 0.6, 37.0, 0 };
        snprintf(key, sizeof key, "%s/holes37", sn); dec_case(key, &gh, 0.4);
        g_tilt = 6.0;  snprintf(key, sizeof key, "%s/tilt6", sn);  dec_case(key, &g, 0.3);
        g_tilt = 0;
        g_detune = 2.0; snprintf(key, sizeof key, "%s/detune2", sn); dec_case(key, &g, 0.3);
        g_detune = 0;
        g_cpm.on = 1; g_cpm.if_lpf = 1; g_cpm.click_shift = 3;
        gen_t gc = { dstd(pal), 15.36e6, 8, 0.6, 0, 12 };
        snprintf(key, sizeof key, "%s/cpm8", sn); dec_case(key, &gc, 0.3);
        g_cpm.on = g_cpm.if_lpf = g_cpm.click_shift = 0;
        /* the other sample rates the decoder takes */
        gen_t g10 = { dstd(pal), 10.24e6, 14, 0.6, 0, 0 }, g7 = { dstd(pal), 7.68e6, 14, 0.6, 0, 0 };
        snprintf(key, sizeof key, "%s/fs10240", sn); dec_case(key, &g10, 0.3);
        snprintf(key, sizeof key, "%s/fs7680", sn); dec_case(key, &g7, 0.3);
    }
}

/* ---------------------------------------------------------------- DC tracker (s2_dcf.h) */
#define DN (15360 * 4)
static uint32_t dsrc[DN * 4];
static void dcf_make(uint32_t ws, int kind, double noise, unsigned seed)
{
    double ph = 0.3, hx = 20, hy = -15;
    unsigned s = seed;
    for (int k = 0; k < DN; k++) {
        const int x = k % 976, ms = k % 15360;
        if (ms == 32 || ms == 4685) { s = s * 1103515245u + 12345u; hx = 20 + (int)(s >> 24) - 128; hy = -15 + (int)((s >> 16) & 255) - 128; }
        double f = kind == 1 ? ((x % 488) < 416 ? -86.0 : -32.0) : (x < 72 ? -86.0 : x < 160 ? -32.0 : (double)((x * 37) % 65) - 25.0);
        const double amp = kind == 2 ? 0.0 : (f < -70.0 ? 172.0 : 860.0);
        ph += f / 128.0 * 3.141592653589793;
        double sn, cs;
        m_sincos(ph, &sn, &cs);
        s = s * 1103515245u + 12345u; const double n1 = noise * ((int)(s >> 20) - 2048) / 2048.0;
        s = s * 1103515245u + 12345u; const double n2 = noise * ((int)(s >> 20) - 2048) / 2048.0;
        const long i = lround(hx + amp * cs + n1), q = lround(hy + amp * sn + n2);
        for (uint32_t w = 0; w < ws; w++) dsrc[(uint32_t)k * ws + w] = 0x7fff8000u;
        dsrc[(uint32_t)k * ws] = (uint32_t)(uint16_t)(int16_t)i | ((uint32_t)(uint16_t)(int16_t)q << 16);
        if (ws == 2) dsrc[(uint32_t)k * ws + 1] = (uint32_t)(uint16_t)(int16_t)(q / 2) | ((uint32_t)(uint16_t)(int16_t)(-i / 3) << 16);
    }
}
static void dcf_stage(void)
{
    char key[64];
    for (int kind = 0; kind < 3; kind++)
        for (int ni = 0; ni < 3; ni++)
            for (uint32_t ws = 1; ws <= 2; ws++)
                for (int lean = 0; lean < 2; lean++) {
                    dcf_make(ws, kind, ni * 120.0, 77u + (unsigned)kind);
                    const uint32_t lng = lean ? DCF_LEAN : DCF_LONG;
                    int32_t i10 = 20 << 10, q10 = -(15 << 10), dq[4] = { 20 << 10, -(15 << 10), 0, 0 };
                    uint32_t ma = 0, idle = 0, ma2[2] = { 0, 0 }, idle2[2] = { 0, 0 }, o2[2];
                    uint64_t h = FNV0, h2 = FNV0;
                    for (uint32_t k = 0; k + 512u <= DN; k += 512u) {
                        const uint32_t d = dcf_update(dsrc + k * ws, ws, 512u, lng, &i10, &q10, &ma, &idle);
                        h = fnv(h, &d, 4); h = fnv(h, &i10, 4); h = fnv(h, &q10, 4); h = fnv(h, &ma, 4); h = fnv(h, &idle, 4);
                        if (ws == 2) {
                            dcf_update2(dsrc + k * ws, ws, 1u, 512u, lng, dq, ma2, idle2, o2);
                            h2 = fnv(fnv(fnv(fnv(h2, o2, 8), dq, 16), ma2, 8), idle2, 8);
                        }
                    }
                    snprintf(key, sizeof key, "k%d/n%d/ws%u/%s", kind, ni, ws, lean ? "lean" : "long");
                    out("dcf.update", key, h, (long)i10);
                    if (ws == 2) out("dcf.update2", key, h2, (long)dq[0]);
                }
}

/* ---------------------------------------------------------------- small integer rules */
static void int_rules(void)
{
    uint64_t h = FNV0;
    g_x = 2463534242u;
    for (int i = 0; i < 200000; i++) {             /* s2_rate.h */
        const uint32_t b = xr() >> (xr() & 15), c = xr() >> (xr() & 15), m = xr() >> 12;
        const uint32_t meas = rate_meas_q20(b, c, m), nom = xr() >> (xr() & 15);
        const uint32_t v[5] = { meas, (uint32_t)rate_in_band(meas, nom), rate_class(meas), rate_ema(xr() >> 8, meas, nom),
                                rate_bytes(c, meas) };
        const int lap = rate_ring_lapped(xr() >> (xr() & 31), xr() >> (xr() & 31), xr() >> 8);
        h = fnv(fnv(h, v, sizeof v), &lap, sizeof lap);
    }
    out("rate", "sweep", h, 0);
    h = FNV0;
    static const uint32_t RL[] = { 835584u, 565248u, 0x8a000u, 0x0cc000u, 245760u + 4096u, 1u << 20, 300000u };
    for (unsigned r = 0; r < sizeof RL / sizeof *RL; r++)
        for (uint32_t sh = 2; sh <= 4; sh++) {
            const uint32_t v[2] = { ring_snap_threshold(RL[r], sh), ring_snap_short(RL[r]) };
            h = fnv(h, v, sizeof v);
        }
    for (int i = 0; i < 100000; i++) {
        const uint32_t a = xr() >> (xr() & 31), k = xr() >> (xr() & 31);
        const uint32_t sk = ring_snap_skip(a, k);
        const uint32_t v[2] = { sk, ring_snap_fill(sk, xr() >> (xr() & 31), xr() & 1) };
        h = fnv(h, v, sizeof v);
    }
    out("ring_snap", "sweep", h, 0);
    h = FNV0;
    for (int i = 0; i < 100000; i++) {             /* n3_scan_slot.h */
        const uint32_t bw = (i & 1) ? 0x00050402u : xr(), nf = xr() & 0xfff, cur = (i & 3) ? nf : (xr() & 0xfff);
        const uint32_t v[5] = { n3_slot_bw(bw, 0), n3_slot_bw(bw, 1), (uint32_t)n3_slots_differ(bw),
                                n3_slot0_nf(bw, nf, cur), n3_tune_wait_ms(i & 1) };
        h = fnv(h, v, sizeof v);
    }
    out("scan_slot", "sweep", h, 0);
    h = FNV0;
    for (int idx = -3; idx < 20; idx++) {          /* n3_gain_map.h */
        /* audit fix b: the displayed attenuation follows the measured steps; old hooks use their own codes */
        const uint32_t v[5] = { n3_gain_code(idx), (uint32_t)n3_gain_atten_db(idx, 1) ^ ((uint32_t)n3_gain_atten_db(idx, 0) << 16), n3_gain_pack(idx),
                                n3_gain_unpack(n3_gain_pack(idx)), n3_gain_usb_arg(idx) };
        h = fnv(h, v, sizeof v);
    }
    for (int i = 0; i < 4096; i++) { const uint32_t a = xr(), u = n3_gain_unpack(a); h = fnv(h, &u, 4); }
    out("gain_map", "codes", h, 0);
    /* template sweep over a fake RFIC SPI table: DJI's words, then sweep, mark, restore */
    static uint32_t mem[16384];
    h = FNV0;
    for (int rep = 0; rep < 4; rep++) {
        for (unsigned i = 0; i < 16384; i++) mem[i] = xr();
        for (unsigned t = 0; t < 40; t++) {
            const unsigned at = (xr() % (16384 - 8)) & ~7u;
            const uint32_t w[8] = { 0x07807c00u, 0x25000000u | (xr() & 0x1fu) << 16, 0x2d000000u | (xr() & 0x1fu) << 16,
                                    0x07807c00u, 0x2001217du, 0, 0, 0 };
            memcpy(&mem[at], w, sizeof w);
        }
        n3_gain_tpl_t t;
        memset(&t, 0, sizeof t);
        for (uint32_t code = 0; code < 4; code++) {
            n3_gain_tpl_sweep(&t, mem, 16384, n3_gain_code((int)code * 3));
            h = fnv(fnv(h, mem, sizeof mem), &t, sizeof t);
            n3_gain_tpl_sweep_n(&t, mem, 16384, n3_gain_code((int)code * 3 + 1), 64u);
            h = fnv(fnv(h, mem, sizeof mem), &t, sizeof t);
            n3_gain_tpl_known(&t, mem, n3_gain_code((int)code));
            h = fnv(fnv(h, mem, sizeof mem), &t, sizeof t);
        }
        n3_gain_tpl_restore(&t, mem);
        h = fnv(fnv(h, mem, sizeof mem), &t, sizeof t);
    }
    out("gain_map", "tpl", h, 0);
    /* sdr_gain.h: the analog.cmd gain argument */
    static const char *GS[] = { "auto", "AUTO", "0", "13", "14", "-1", "7 ", " 7", "07", "99999999999", "x", "", "low",
                                "high", "mid", "5x", "max", "min", "+3", "4294967303", "12\n", "auto2", "manual 3" };
    h = FNV0;
    for (unsigned i = 0; i < sizeof GS / sizeof *GS; i++) {
        int idx = -77;
        const int r = sdr_gain_parse(GS[i], &idx);
        h = fnv(fnv(h, &r, 4), &idx, 4);
    }
    out("sdr_gain", "parse", h, 0);
    /* n3_agc_step.h: seeded pk / lock sequences through the step rule */
    for (int seq = 0; seq < 6; seq++) {
        struct n3_agc a;
        memset(&a, 0, sizeof a);
        int idx = seq * 2;
        unsigned long long now = 1000000ull, good = 0;
        h = FNV0;
        g_x = 1234567u + (uint32_t)seq;
        for (int e = 0; e < 4000; e++) {
            now += 68000ull + (xr() & 4095);
            const unsigned pk = (e / 300) & 1 ? 1300u + (xr() & 511) : (seq & 1 ? 40u : 400u) + (xr() & 255);
            if ((xr() & 7) != 0) good = now;
            if (e % 997 == 0) n3_agc_retune(&a);
            if (e % 501 == 0) n3_agc_inband(&a);
            const int locked = n3_agc_locked(good, now);
            const int st = n3_agc_step(&a, now, pk, idx, locked);
            if (st) idx += st;
            if (idx < 0) idx = 0;
            if (idx > N3_AGC_IDX_MAX) idx = N3_AGC_IDX_MAX;
            h = fnv(fnv(fnv(h, &st, 4), &idx, 4), &a, sizeof a);
        }
        char key[16];
        snprintf(key, sizeof key, "seq%d", seq);
        out("agc", key, h, idx);
    }
}

/* ---------------------------------------------------------------- MJPEG + AVI (dvr_mjpeg.h) */
static int mem_wr(void *ctx, const void *p, dvr_u32 n) { uint64_t *h = (uint64_t *)ctx; *h = fnv(*h, p, n); return 0; }
static void dvr_stage(void)
{
    static uint32_t argb[640 * 360];
    static uint8_t jpg[640 * 360 * 4];
    g_x = 99u;
    for (int pic = 0; pic < 4; pic++) {
        for (int y = 0; y < 360; y++)
            for (int x = 0; x < 640; x++) {
                uint32_t p;
                if (pic == 0) p = 0xff000000u | (uint32_t)(x * 255 / 639) << 16 | (uint32_t)(y * 255 / 359) << 8 | 128u;
                else if (pic == 1) p = 0xff000000u | (xr() & 0xffffffu);
                else if (pic == 2) p = ((x / 80) & 1) ? 0xffffffffu : 0xff101010u;
                else p = 0xff000000u;
                argb[y * 640 + x] = p;
            }
        const uint32_t w = pic == 3 ? 320 : 640, hgt = pic == 3 ? 180 : 360;
        const dvr_u32 n = dvr_encode_jpeg_argb(argb, w, hgt, jpg, sizeof jpg);
        char key[16];
        snprintf(key, sizeof key, "pic%d", pic);
        out("mjpeg", key, fnv(FNV0, jpg, n), (long)n);
    }
    static dvr_u8 hdr[DVR_AVI_HDR_SIZE];
    uint64_t h = FNV0;
    static const dvr_u32 A[][6] = { { 640, 360, 60, 0, 0, 0 }, { 640, 360, 50, 1234, 99999999u, 19744 },
                                    { 640, 360, 0, 1, 8, 16 }, { 640, 360, 60, 0xffffffffu, 0xfffffff0u, 0xfffffff0u } };
    for (unsigned i = 0; i < sizeof A / sizeof *A; i++) {
        dvr_build_avi_header(hdr, A[i][0], A[i][1], A[i][2], A[i][3], A[i][4], A[i][5]);
        h = fnv(h, hdr, sizeof hdr);
    }
    out("avi", "header", h, DVR_AVI_HDR_SIZE);
    /* the frame grid and chunk stream of a clip with a late frame, a duplicate and a long outage */
    dvr_grid_t g;
    memset(&g, 0, sizeof g);
    static dvr_idx_entry_t idx[4096];
    uint64_t hw = FNV0, hp = FNV0;
    dvr_u64 ts = 5000000ull;
    for (int f = 0; f < 2000; f++) {
        ts += f == 700 ? 4000000ull : f == 900 ? 0ull : 16683ull + (f % 7 == 0 ? 9000ull : 0ull);
        const int gap = dvr_grid_place(&g, dvr_grid_fps(f < 1000 ? 240 : 288, 1), ts);
        hp = fnv(hp, &gap, 4);
        if (gap < 0) continue;
        for (int k = 0; k < gap; k++) dvr_avi_put(&g, idx, 4096, 0, 0, mem_wr, &hw);
        const dvr_u32 jsz = 100u + (dvr_u32)(f * 13 % 211);
        dvr_avi_put(&g, idx, 4096, jpg, jsz, mem_wr, &hw);
    }
    hw = fnv(hw, idx, sizeof idx);
    for (dvr_u32 i = 0; i < g.nframes && i < 4096; i++) { const dvr_u32 fl = dvr_idx_flags(&idx[i]); hw = fnv(hw, &fl, 4); }
    out("avi", "grid", hp, (long)g.nframes);
    out("avi", "chunks", hw, (long)g.movi_bytes);
}

int main(int argc, char **argv)
{
    const int quick = argc > 1 && !strcmp(argv[1], "quick");
    const int only_dec = argc > 1 && !strcmp(argv[1], "dec");
    if (!only_dec) {
        int_rules();
        dcf_stage();
        dvr_stage();
    }
    decoder(quick);
    return 0;
}
