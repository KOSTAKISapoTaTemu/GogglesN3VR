/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n3_lk_load.h - Sparrow2 LK stage of s2_rf_switch.sh as one process (Goggles N3, 01.00.0900).
 *
 * Same images, same order, same addresses and same checks as lk_stage_shell() in
 * s2_rf_switch.sh, which is the reference and stays the default. The shell starts a few
 * processes and polls a log file every 15 ms for each of ~55 console commands; here each
 * command returns as soon as LK prints its prompt.
 *
 * Everything lands in volatile Sparrow2 RAM; a reset or a reboot clears it. "flash:" is
 * the name LK gives to handing over a downloaded image: the loader points LK's partition
 * table at RAM first (0x6110bcc9), exactly as the shell does.
 *
 * Beyond the shell: the hook files must match the bundle's SHA256SUMS.txt, dw replies are
 * parsed strictly (right address, whole words) instead of searched for a substring, and
 * what was written is read back before LK is allowed to boot it. Any of those failing
 * ends with a distinct exit code and nothing booted; s2_rf_switch.sh then resets the
 * radio and stages it through the shell path.
 *
 * The transport is behind struct lk_ops, so test_n3_lk_load.c can drive all of this
 * against a model of the radio. */
#ifndef N3_LK_LOAD_H
#define N3_LK_LOAD_H

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum lk_rc {
    LK_OK = 0,
    LK_E_USAGE = 2,
    LK_E_PROFILE = 3,   /* other device or firmware, or the DJI UI is bound */
    LK_E_FILE = 4,      /* image missing, size out of bounds, SHA-256 or .conf wrong */
    LK_E_USB = 5,       /* fastboot device not usable */
    LK_E_FASTBOOT = 6,  /* LK refused or cut short a transfer */
    LK_E_UART = 7,      /* no prompt, or no usable dw reply */
    LK_E_PRECHECK = 8,  /* the AP image in RAM is not the expected one */
    LK_E_READBACK = 9   /* RAM does not hold what was written */
};

struct lk_ops {
    void *ctx;
    int (*uart_write)(void *ctx, const void *buf, int len);               /* bytes or < 0 */
    int (*uart_read)(void *ctx, void *buf, int cap, int timeout_ms);      /* 0 = timeout */
    int (*bulk_out)(void *ctx, const void *buf, int len, int timeout_ms); /* bytes or < 0 */
    int (*bulk_in)(void *ctx, void *buf, int cap, int timeout_ms);
    uint64_t (*now_ms)(void *ctx);
    void (*log)(void *ctx, const char *line);
};

struct lk_blob { const uint8_t *data; uint32_t len; };

#define LK_STAGES 12
static const struct { const char *part, *file; int where; } LK_IMAGE[LK_STAGES] = {
    /* where: 0 = firmware base, 1 = za530_lite, 2 = calibration */
    { "modem-pub_key",         "bootarea.img",   0 },
    { "modem-sparrow-scp",     "scp.img",        1 },
    { "modem-sparrow-info",    "share_info.bin", 2 },
    { "modem-sparrow-amt",     "amt.bin",        2 },
    { "modem-sparrow-pwr",     "pwr.bin",        1 },
    { "modem-sparrow-cpnvram", "cp_nvram.bin",   2 },
    { "modem-sparrow-rfnvram", "rf_nvram.bin",   2 },
    { "modem-sparrow-ipc",     "ipc.bin",        1 },
    { "modem-sparrow-dsp",     "dsp.img",        1 },
    { "modem-sparrow-l1c",     "l1c.img",        1 },
    { "modem-sparrow-cp",      "cp.img",         1 },
    { "modem-sparrow-ap",      "ap.img",         1 },
};
#define LK_IMAGE_DSP 8
#define LK_IMAGE_MAX (2u << 20)

struct lk_cp_conf { uint32_t load, addr1, orig1, patch1, addr2, orig2, patch2; int have1, have2; };
struct lk_word_patch { uint32_t addr, orig, patch; int have; };

struct lk_job {
    struct lk_blob image[LK_STAGES];
    struct lk_blob ap_hook;
    struct lk_blob cp_hook;       /* len 0: AP demodulates, as in the shell */
    struct lk_cp_conf cp;
    struct lk_word_patch seize;   /* optional n3_seize_patch.conf */
    int no_quad4r;                /* 1 = skip 4R 5.8 GHz wakeup stub (/data/local/tmp/odji/no_quad4r) */
};

/* Download buffer, hook load address and the stock words that identify this firmware. */
#define LK_DL_BUF        0x61128000u
#define LK_AP_HOOK       0x00051000u
#define LK_OMC_CHECK     0x0000088cu
#define LK_OMC_SLOT      0x00000890u
#define LK_OMC_STOCK     0x00028781u
#define LK_AP_HOOK_MIN   256u
#define LK_AP_HOOK_MAX   24576u
#define LK_CP_HOOK_MIN   128u
#define LK_CP_HOOK_MAX   6912u
#define LK_BAND_CHECK    0x71047e3cu
#define LK_BAND_STOCK    0x0a8009ebu
#define LK_STUB          0x73068000u
#define LK_SEIZE         0x73052e1cu
#define LK_SEIZE_STOCK   0xf0084620u
#define LK_QUAD_STUB     0x73068040u
#define LK_QUAD_TRAMP    0x7305b41cu
#define LK_QUAD_STOCK    0xf2464760u
#define LK_QUAD_FLAG     0x7124fff4u   /* L1C DTCM 0x2004fff4: the AP hook's 4R request, read by the stub */
#define LK_QUAD_WORDS    15u

struct lk_mw { uint32_t addr, val; };
static const struct lk_mw LK_BAND[] = {
    { 0x71047e30u, 0x00000000u }, { 0x71047e3cu, 0x0adf08ecu }, { 0x71047e40u, 0x00537924u },
    { 0x71047e48u, 0x00000000u }, { 0x7104b054u, 0x00000888u }, { 0x7104b058u, 0x000008ecu },
    { 0x7104b064u, 0x00000064u }, { 0x7104b068u, 0x000001f4u },
};
static const struct { uint32_t addr, stock, lock; } LK_MUTE[2] = {
    { 0x73029d94u, 0x09122217u, 0x22022217u }, { 0x73029db0u, 0x7320d040u, 0x7320e040u },
};
static const uint32_t LK_STUB_BODY[12] = {
    0xc024f8dfu, 0x1000f8dcu, 0x8982b159u, 0x434bf24cu, 0xd106429au, 0x75c22200u,
    0x61c24a04u, 0x62426202u, 0xf7f36282u, 0xbf00bde9u, 0x2004fff0u, 0x73200000u,
};
static const struct lk_mw LK_STUB_BRANCH[2] = { { 0x73052e1cu, 0xf0154620u }, { 0x73052e20u, 0xb015f8efu } };
/* 60B N3 4R 5.8 GHz wakeup stub (0x73068040..0x7306807b) hooked via L1C2 trampoline 0x7305b41e -> 0x73068041.
 * When mode==2 (RX), nf>=0x0800 (5.8 GHz) AND the AP hook's request word at L1C DTCM 0x2004fff4 (AP 0x7124fff4,
 * written by CMD_TUNE_5G) is not 0, sets num_rx_ant=4 and phy_ant={0,1,2,3} before tail-jumping to stock
 * map_rx_ant_to_rxdfe (0x710264fd), waking all 4 RX chains (RXDFE0-3 + RFIC CH0 & CH1). With the word at 0
 * (boot, DUAL, AUTO, one antenna, 20 MHz) L1C stays stock 2R, so its RXDFE buffers stay at 0x73200000..0x7323bfff
 * (10 MHz) / ..0x73277fff (20 MHz). Takes effect at the next tune. The last word is the literal 0x2004fff4. */
static const uint32_t LK_QUAD_BODY[LK_QUAD_WORDS] = {
    0xd1132b02u, 0x6f00f5b2u, 0xb430d310u, 0x68244c0au, 0x9c02b15cu, 0xf8042004u, 0x25000c02u, 0x25017025u,
    0x25027065u, 0x250370a5u, 0xbc3070e5u, 0x4cfdf246u, 0x0c02f2c0u, 0xbf004760u, 0x2004fff4u,
};
static const struct lk_mw LK_QUAD_BRANCH[3] = {
    { 0x7305b41cu, 0xf2484760u }, { 0x7305b420u, 0xf2c70c41u }, { 0x7305b424u, 0x47603c06u },
};
static const uint32_t LK_BOOT_BYTES[7] = {
    0x6110bccau, 0x6110bccbu, 0x6110bcccu, 0x6110bccdu, 0x6110bcceu, 0x6110bcd0u, 0x6110bcd1u,
};

struct lk {
    const struct lk_ops *op;
    int t_cmd;          /* ms to wait for a prompt */
    unsigned uart_retries;
    char err[200];
};

static void lk_log(struct lk *l, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void lk_log(struct lk *l, const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    l->op->log(l->op->ctx, line);
}
static int lk_fail(struct lk *l, int rc, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static int lk_fail(struct lk *l, int rc, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(l->err, sizeof(l->err), fmt, ap);
    va_end(ap);
    return rc;
}

/* ---- SHA-256 (FIPS 180-4) ---------------------------------------------------------- */
static uint32_t lk_ror(uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }

static void lk_sha256_block(uint32_t h[8], const uint8_t *p)
{
    static const uint32_t K[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u };
    uint32_t w[64], s[8];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4*i] << 24 | (uint32_t)p[4*i+1] << 16 | (uint32_t)p[4*i+2] << 8 | p[4*i+3];
    for (int i = 16; i < 64; i++)
        w[i] = w[i-16] + w[i-7] + (lk_ror(w[i-15], 7) ^ lk_ror(w[i-15], 18) ^ (w[i-15] >> 3)) +
               (lk_ror(w[i-2], 17) ^ lk_ror(w[i-2], 19) ^ (w[i-2] >> 10));
    memcpy(s, h, sizeof(s));
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = s[7] + (lk_ror(s[4], 6) ^ lk_ror(s[4], 11) ^ lk_ror(s[4], 25)) +
                      ((s[4] & s[5]) ^ (~s[4] & s[6])) + K[i] + w[i];
        uint32_t t2 = (lk_ror(s[0], 2) ^ lk_ror(s[0], 13) ^ lk_ror(s[0], 22)) +
                      ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        memmove(s + 1, s, 7 * sizeof(s[0]));
        s[4] += t1;
        s[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) h[i] += s[i];
}

static void lk_sha256_hex(const uint8_t *data, uint32_t len, char out[65])
{
    uint32_t h[8] = { 0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u };
    uint8_t tail[128] = {0};
    uint32_t n = len;
    while (n >= 64) { lk_sha256_block(h, data); data += 64; n -= 64; }
    memcpy(tail, data, n);
    tail[n] = 0x80;
    uint32_t blocks = n < 56 ? 1 : 2;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) tail[blocks * 64 - 1 - i] = (uint8_t)(bits >> (8 * i));
    for (uint32_t i = 0; i < blocks; i++) lk_sha256_block(h, tail + 64 * i);
    for (int i = 0; i < 8; i++) snprintf(out + 8 * i, 9, "%08x", h[i]);
}

/* Find "<64 hex>  <name>" in SHA256SUMS.txt text. Returns 1 and the hash when present once. */
static int lk_sums_find(const char *sums, const char *name, char out[65])
{
    int hits = 0;
    const size_t nl = strlen(name);
    for (const char *p = sums; p && *p; ) {
        size_t hex = strspn(p, "0123456789abcdef");
        const char *q = p + hex;
        if (hex == 64 && (*q == ' ' || *q == '\t')) {
            q += strspn(q, " \t*");
            size_t len = strcspn(q, "\r\n");
            if (len == nl && !memcmp(q, name, nl)) {
                memcpy(out, p, 64);
                out[64] = 0;
                hits++;
            }
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    return hits == 1;
}

static int lk_check_sum(struct lk *l, const char *sums, const char *name, const struct lk_blob *b)
{
    char want[65], got[65];
    if (!lk_sums_find(sums, name, want)) return lk_fail(l, LK_E_FILE, "%s: no single entry in SHA256SUMS.txt", name);
    lk_sha256_hex(b->data, b->len, got);
    if (strcmp(want, got))
        return lk_fail(l, LK_E_FILE, "%s: SHA-256 %.12s, bundle says %.12s", name, got, want);
    return LK_OK;
}

/* ---- key=hex .conf files ------------------------------------------------------------ */
static int lk_hex_value(const char *s, size_t n, uint32_t *out)
{
    uint32_t v = 0;
    while (n && (*s == ' ' || *s == '\t' || *s == '"' || *s == '\'')) { s++; n--; }
    while (n && strchr(" \t\r\"'", s[n - 1])) n--;
    if (n > 2 && s[0] == '0' && (s[1] | 0x20) == 'x') { s += 2; n -= 2; }
    if (!n || n > 8) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = (char)(s[i] | 0x20);
        uint32_t d;
        if (s[i] >= '0' && s[i] <= '9') d = (uint32_t)(s[i] - '0');
        else if (c >= 'a' && c <= 'f') d = (uint32_t)(c - 'a' + 10);
        else return 0;
        v = v << 4 | d;
    }
    *out = v;
    return 1;
}

static int lk_conf_get(const char *text, const char *key, uint32_t *out)
{
    const size_t kl = strlen(key);
    int found = 0;
    for (const char *p = text; p && *p; ) {
        size_t len = strcspn(p, "\n"), end = strcspn(p, "#\n");
        const char *s = p;
        size_t n = end;
        while (n && (*s == ' ' || *s == '\t')) { s++; n--; }
        if (n > kl && !memcmp(s, key, kl) && s[kl] == '=')
            found = lk_hex_value(s + kl + 1, n - kl - 1, out);
        p += len;
        if (*p) p++;
    }
    return found;
}

static int lk_parse_cp_conf(const char *text, struct lk_cp_conf *c)
{
    memset(c, 0, sizeof(*c));
    c->have1 = lk_conf_get(text, "CP_HOOK_LOAD", &c->load) && lk_conf_get(text, "CP_PATCH_ADDR1", &c->addr1) &&
               lk_conf_get(text, "CP_ORIG_WORD1", &c->orig1) && lk_conf_get(text, "CP_PATCH_WORD1", &c->patch1);
    int a = lk_conf_get(text, "CP_PATCH_ADDR2", &c->addr2), o = lk_conf_get(text, "CP_ORIG_WORD2", &c->orig2),
        p = lk_conf_get(text, "CP_PATCH_WORD2", &c->patch2);
    c->have2 = a && o && p;
    /* Half a second patch is a broken file, not a one-word patch. */
    if (!c->have2 && (a || o || p)) c->have1 = 0;
    return c->have1;
}

/* Both the idle loop and the hook sit in CP ITCM, 0x70000000..0x70070000. */
static int lk_cp_conf_sane(const struct lk_cp_conf *c)
{
    const uint32_t lo = 0x70000000u, hi = 0x70070000u;
    if (!c->have1 || (c->load & 31u) || (c->addr1 & 3u)) return 0;
    if (c->load < lo || c->load > hi - LK_CP_HOOK_MAX || c->addr1 < lo || c->addr1 > hi - 8u) return 0;
    if (c->addr1 + 8u > c->load && c->addr1 < c->load + LK_CP_HOOK_MAX) return 0;
    return !c->have2 || c->addr2 == c->addr1 + 4u;
}

static int lk_check_job(struct lk *l, const struct lk_job *j)
{
    for (int i = 0; i < LK_STAGES; i++)
        if (!j->image[i].data || !j->image[i].len || j->image[i].len > LK_IMAGE_MAX)
            return lk_fail(l, LK_E_FILE, "%s: %u bytes out of bounds", LK_IMAGE[i].file, j->image[i].len);
    if (!j->ap_hook.data || j->ap_hook.len < LK_AP_HOOK_MIN || j->ap_hook.len > LK_AP_HOOK_MAX)
        return lk_fail(l, LK_E_FILE, "AP hook: %u bytes out of bounds", j->ap_hook.len);
    if (j->cp_hook.len) {
        if (j->cp_hook.len < LK_CP_HOOK_MIN || j->cp_hook.len > LK_CP_HOOK_MAX)
            return lk_fail(l, LK_E_FILE, "CP hook: %u bytes out of bounds", j->cp_hook.len);
        if (!lk_cp_conf_sane(&j->cp)) return lk_fail(l, LK_E_FILE, "n3_cp_offsets.conf: addresses out of range");
    }
    return LK_OK;
}

/* ---- descriptors and version text --------------------------------------------------- */
/* First DD.DD.DD[.]DD in s, rewritten as DD.DD.DDDD. */
static int lk_fw_version(const char *s, char out[11])
{
#define LK_D2(p) ((p)[0] >= '0' && (p)[0] <= '9' && (p)[1] >= '0' && (p)[1] <= '9')
    for (; *s; s++) {
        if (!LK_D2(s) || s[2] != '.' || !LK_D2(s + 3) || s[5] != '.' || !LK_D2(s + 6)) continue;
        const char *t = s + 8 + (s[8] == '.');
        if (!LK_D2(t)) continue;
        memcpy(out, s, 8);
        memcpy(out + 8, t, 2);
        out[10] = 0;
        return 1;
    }
#undef LK_D2
    return 0;
}

/* Bulk pair of the fastboot interface (ff/42/03), or of the first interface that has one. */
static int lk_find_bulk(const uint8_t *d, int n, unsigned *iface, uint8_t *ep_out, uint8_t *ep_in)
{
    int best = 0, cls = 0;
    unsigned cur = 0;
    uint8_t o = 0, in = 0;
    for (int i = 0; i + 2 <= n && d[i] >= 2 && i + d[i] <= n; i += d[i]) {
        if (d[i + 1] == 4 && d[i] >= 9) {
            cur = d[i + 2];
            cls = (d[i + 5] == 0xff && d[i + 6] == 0x42 && d[i + 7] == 0x03) ? 2 : 1;
            o = in = 0;
        } else if (d[i + 1] == 5 && d[i] >= 7 && (d[i + 3] & 3) == 2) {
            if (d[i + 2] & 0x80) in = d[i + 2]; else o = d[i + 2];
            if (o && in && cls > best) { best = cls; *iface = cur; *ep_out = o; *ep_in = in; }
        }
    }
    return best > 0;
}

/* ---- console ------------------------------------------------------------------------ */
static void lk_drain(struct lk *l, int quiet_ms)
{
    char junk[256];
    for (int i = 0; i < 64; i++)
        if (l->op->uart_read(l->op->ctx, junk, sizeof(junk), quiet_ms) <= 0) return;
}

/* Send one line and collect the reply up to LK's "]" prompt. Returns its length, -1 without a prompt. */
static int lk_cmd(struct lk *l, const char *cmd, char *reply, int cap)
{
    char line[96];
    int n = snprintf(line, sizeof(line), "%s\r", cmd), got = 0;
    lk_drain(l, 0);
    if (l->op->uart_write(l->op->ctx, line, n) != n) return -1;
    const uint64_t end = l->op->now_ms(l->op->ctx) + (uint64_t)l->t_cmd;
    while (got < cap - 1) {
        uint64_t now = l->op->now_ms(l->op->ctx);
        if (now >= end) break;
        int r = l->op->uart_read(l->op->ctx, reply + got, cap - 1 - got, (int)(end - now));
        if (r < 0) break;
        for (int i = 0; i < r; i++)
            if (reply[got + i] == ']') {
                reply[got + i + 1] = 0;
                return got + i + 1;
            }
        got += r;
    }
    reply[got] = 0;
    return -1;
}

static int lk_sync(struct lk *l)
{
    char r[256];
    for (int i = 0; i < 6; i++)
        if (lk_cmd(l, "", r, sizeof(r)) > 0) {
            /* Prompts of earlier, unanswered lines must not be taken for the next reply. */
            lk_drain(l, 5);
            return LK_OK;
        }
    return lk_fail(l, LK_E_UART, "no LK prompt on the console");
}

static int lk_is_hex(char c) { return (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'f'); }

static int lk_hex8(const char *p, uint32_t *out)
{
    uint32_t v = 0;
    for (int i = 0; i < 8; i++) {
        if (!lk_is_hex(p[i])) return 0;
        v = v << 4 | (uint32_t)(p[i] <= '9' ? p[i] - '0' : (p[i] | 0x20) - 'a' + 10);
    }
    if (lk_is_hex(p[8])) return 0;
    *out = v;
    return 1;
}

/* "0x71005000: 3c03f2c7 f6464760": every wanted word must be there, under its own address. */
static int lk_parse_dw(const char *r, uint32_t addr, uint32_t *out, unsigned n)
{
    unsigned have = 0;
    for (const char *p = r; (p = strchr(p, ':')) != NULL; p++) {
        uint32_t a, v;
        if (p - r < 8 || !lk_hex8(p - 8, &a) || (a & 3u)) continue;
        const char *q = p + 1;
        for (;; a += 4u, q += 8) {
            while (*q == ' ') q++;
            if (!lk_hex8(q, &v)) break;
            if (a >= addr && a < addr + 4u * n && a - addr == 4u * have) out[have++] = v;
        }
    }
    return have == n;
}

static int lk_dw(struct lk *l, uint32_t addr, uint32_t *out, unsigned n)
{
    char cmd[64], r[1024];
    snprintf(cmd, sizeof(cmd), "dw 0x%08x %u", addr, 4u * n);
    for (int t = 0; t < 4; t++) {
        if (lk_cmd(l, cmd, r, sizeof(r)) > 0 && lk_parse_dw(r, addr, out, n)) return LK_OK;
        l->uart_retries++;
        (void)lk_sync(l);
    }
    return lk_fail(l, LK_E_UART, "dw 0x%08x: no usable reply", addr);
}

/* mw, mb and mc may be repeated safely, so a lost prompt is retried. */
static int lk_do(struct lk *l, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int lk_do(struct lk *l, const char *fmt, ...)
{
    char cmd[80], r[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    for (int t = 0; t < 3; t++) {
        if (lk_cmd(l, cmd, r, sizeof(r)) > 0 && !strstr(r, "not found") && !strstr(r, "not enough")) return LK_OK;
        l->uart_retries++;
        (void)lk_sync(l);
    }
    return lk_fail(l, LK_E_UART, "%s: no prompt", cmd);
}
static int lk_mw(struct lk *l, uint32_t addr, uint32_t val) { return lk_do(l, "mw 0x%08x 0x%08x", addr, val); }

#define LK_TRY(x) do { int rc_ = (x); if (rc_) return rc_; } while (0)

static int lk_expect(struct lk *l, uint32_t addr, uint32_t want, const char *what)
{
    uint32_t v;
    LK_TRY(lk_dw(l, addr, &v, 1));
    if (v != want) return lk_fail(l, LK_E_READBACK, "%s: 0x%08x holds %08x, wrote %08x", what, addr, v, want);
    return LK_OK;
}

static uint32_t lk_le32(const uint8_t *p, uint32_t len, uint32_t off)
{
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4 && off + i < len; i++) v |= (uint32_t)p[off + i] << (8 * i);
    return v;
}

/* Compare 4 words at the start, middle and end of a copied hook. The word that holds the
 * last bytes is padded by whatever the download buffer held, so only whole words count. */
static int lk_expect_copy(struct lk *l, uint32_t addr, const struct lk_blob *b, const char *what)
{
    const uint32_t words = b->len / 4u, at[3] = { 0u, (words / 2u) & ~3u, words - 4u };
    for (int i = 0; i < 3; i++) {
        uint32_t v[4];
        LK_TRY(lk_dw(l, addr + 4u * at[i], v, 4));
        for (uint32_t k = 0; k < 4; k++)
            if (v[k] != lk_le32(b->data, b->len, 4u * (at[i] + k)))
                return lk_fail(l, LK_E_READBACK, "%s: 0x%08x differs from the file", what, addr + 4u * (at[i] + k));
    }
    return LK_OK;
}

/* ---- fastboot ----------------------------------------------------------------------- */
#define LK_BULK 16384

/* One reply. INFO lines are passed over. Returns 0 OKAY, 1 DATA, -1 FAIL, -2 nothing usable. */
static int lk_fb_reply(struct lk *l, char *text, int cap, int timeout_ms)
{
    char b[513];
    for (int i = 0; i < 32; i++) {
        int n = l->op->bulk_in(l->op->ctx, b, 512, timeout_ms);
        if (n < 4) { snprintf(text, (size_t)cap, "%s", n < 0 ? "no reply" : "short reply"); return -2; }
        b[n] = 0;
        snprintf(text, (size_t)cap, "%.*s", cap - 1, b + 4);
        if (!memcmp(b, "OKAY", 4)) return 0;
        if (!memcmp(b, "DATA", 4)) return 1;
        if (!memcmp(b, "FAIL", 4)) return -1;
        if (memcmp(b, "INFO", 4)) return -2;
    }
    return -2;
}

static int lk_fb_send(struct lk *l, const char *cmd)
{
    int n = (int)strlen(cmd);
    if (l->op->bulk_out(l->op->ctx, cmd, n, 2000) != n) return lk_fail(l, LK_E_FASTBOOT, "%s: not sent", cmd);
    return LK_OK;
}

static int lk_fb_download(struct lk *l, const char *what, const struct lk_blob *b)
{
    char cmd[64], t[96];
    uint32_t want;
    snprintf(cmd, sizeof(cmd), "download:%08x", b->len);
    LK_TRY(lk_fb_send(l, cmd));
    if (lk_fb_reply(l, t, sizeof(t), 3000) != 1) return lk_fail(l, LK_E_FASTBOOT, "%s: download refused: %s", what, t);
    if (!lk_hex8(t, &want) || want != b->len)
        return lk_fail(l, LK_E_FASTBOOT, "%s: LK asked for %.8s of %08x bytes", what, t, b->len);
    for (uint32_t off = 0; off < b->len; ) {
        int n = (int)(b->len - off > LK_BULK ? LK_BULK : b->len - off);
        if (l->op->bulk_out(l->op->ctx, b->data + off, n, 5000) != n)
            return lk_fail(l, LK_E_FASTBOOT, "%s: transfer stopped at %u of %u", what, off, b->len);
        off += (uint32_t)n;
    }
    if (lk_fb_reply(l, t, sizeof(t), 5000) != 0) return lk_fail(l, LK_E_FASTBOOT, "%s: download failed: %s", what, t);
    return LK_OK;
}

static int lk_fb_stage(struct lk *l, int i, const struct lk_blob *b)
{
    char cmd[64], t[96];
    LK_TRY(lk_fb_download(l, LK_IMAGE[i].part, b));
    snprintf(cmd, sizeof(cmd), "flash:%s", LK_IMAGE[i].part);
    LK_TRY(lk_fb_send(l, cmd));
    if (lk_fb_reply(l, t, sizeof(t), 10000) != 0)
        return lk_fail(l, LK_E_FASTBOOT, "%s: not accepted: %s", LK_IMAGE[i].part, t);
    return LK_OK;
}

/* ---- the sequence ------------------------------------------------------------------- */
static int lk_mute_lock(struct lk *l)
{
    uint32_t a, b;
    LK_TRY(lk_dw(l, LK_MUTE[0].addr, &a, 1));
    LK_TRY(lk_dw(l, LK_MUTE[1].addr, &b, 1));
    if (a == LK_MUTE[0].lock && b == LK_MUTE[1].lock) {
        lk_log(l, "N3 L1C2 2-word Mute-Lock already present");
        return LK_OK;
    }
    if (a != LK_MUTE[0].stock || b != LK_MUTE[1].stock) {
        lk_log(l, "WARN: L1C2 Mute-Lock words not stock (%08x/%08x); leaving them unpatched", a, b);
        return LK_OK;
    }
    for (int i = 0; i < 2; i++) LK_TRY(lk_mw(l, LK_MUTE[i].addr, LK_MUTE[i].lock));
    LK_TRY(lk_dw(l, LK_MUTE[0].addr, &a, 1));
    LK_TRY(lk_dw(l, LK_MUTE[1].addr, &b, 1));
    if (a == LK_MUTE[0].lock && b == LK_MUTE[1].lock) {
        lk_log(l, "N3 L1C2 2-word Mute-Lock applied and read back (rx_state=2 100%%, 0%% mute)");
        return LK_OK;
    }
    /* Both or neither: one word alone was never measured. */
    for (int i = 1; i >= 0; i--) LK_TRY(lk_mw(l, LK_MUTE[i].addr, LK_MUTE[i].stock));
    for (int i = 0; i < 2; i++) LK_TRY(lk_expect(l, LK_MUTE[i].addr, LK_MUTE[i].stock, "Mute-Lock restore"));
    lk_log(l, "WARN: L1C2 Mute-Lock read-back mismatch; both words restored to stock");
    return LK_OK;
}

static int lk_zero_seize(struct lk *l)
{
    uint32_t stub, seize, v[12];
    LK_TRY(lk_dw(l, LK_STUB, &stub, 1));
    LK_TRY(lk_dw(l, LK_SEIZE, &seize, 1));
    if (stub != 0u || seize != LK_SEIZE_STOCK) {
        lk_log(l, "WARN: zero-seize stub not applied (0x73068000=%08x 0x73052e1c=%08x)", stub, seize);
        return LK_OK;
    }
    LK_TRY(lk_mw(l, 0x7124fff0u, 0u));
    for (uint32_t i = 0; i < 12; i++) LK_TRY(lk_mw(l, LK_STUB + 4u * i, LK_STUB_BODY[i]));
    /* The branch goes in only once the code it jumps to is known to be there. */
    LK_TRY(lk_dw(l, LK_STUB, v, 12));
    if (memcmp(v, LK_STUB_BODY, sizeof(v))) return lk_fail(l, LK_E_READBACK, "zero-seize stub differs after writing");
    for (int i = 0; i < 2; i++) LK_TRY(lk_mw(l, LK_STUB_BRANCH[i].addr, LK_STUB_BRANCH[i].val));
    for (int i = 0; i < 2; i++) LK_TRY(lk_expect(l, LK_STUB_BRANCH[i].addr, LK_STUB_BRANCH[i].val, "zero-seize branch"));
    lk_log(l, "N3 L1C2 zero-seize + ring-isolation stub applied (0x73052e1e->0x73068000, flag 0x7124fff0)");
    return LK_OK;
}

static int lk_quad_4r(struct lk *l)
{
    uint32_t stub[LK_QUAD_WORDS], tramp, v[LK_QUAD_WORDS];
    LK_TRY(lk_dw(l, LK_QUAD_STUB, stub, LK_QUAD_WORDS));
    LK_TRY(lk_dw(l, LK_QUAD_TRAMP, &tramp, 1));
    /* The first word, as before, and the three past the old 48 B stub must be free. */
    if (stub[0] != 0u || stub[12] != 0u || stub[13] != 0u || stub[14] != 0u || tramp != LK_QUAD_STOCK) {
        lk_log(l, "WARN: 4R wakeup stub not applied (0x73068040=%08x 0x73068070=%08x 0x73068074=%08x "
                  "0x73068078=%08x 0x7305b41c=%08x)", stub[0], stub[12], stub[13], stub[14], tramp);
        return LK_OK;
    }
    /* Request off before the stub can run: L1C stays 2R until the AP hook asks for 4R. */
    LK_TRY(lk_mw(l, LK_QUAD_FLAG, 0u));
    LK_TRY(lk_dw(l, LK_QUAD_FLAG, &tramp, 1));
    if (tramp != 0u) {
        lk_log(l, "WARN: 4R request word 0x%08x holds %08x after clearing; 4R wakeup stub not applied", LK_QUAD_FLAG, tramp);
        return LK_OK;
    }
    for (uint32_t i = 0; i < LK_QUAD_WORDS; i++) LK_TRY(lk_mw(l, LK_QUAD_STUB + 4u * i, LK_QUAD_BODY[i]));
    LK_TRY(lk_dw(l, LK_QUAD_STUB, v, LK_QUAD_WORDS));
    if (memcmp(v, LK_QUAD_BODY, sizeof(v))) return lk_fail(l, LK_E_READBACK, "4R wakeup stub differs after writing");
    for (int i = 0; i < 3; i++) LK_TRY(lk_mw(l, LK_QUAD_BRANCH[i].addr, LK_QUAD_BRANCH[i].val));
    for (int i = 0; i < 3; i++) LK_TRY(lk_expect(l, LK_QUAD_BRANCH[i].addr, LK_QUAD_BRANCH[i].val, "4R wakeup trampoline"));
    lk_log(l, "N3 L1C2 4R 5.8 GHz wakeup stub applied (0x7305b41e->0x73068040, gated by 0x7124fff4)");
    return LK_OK;
}

static int lk_cp_hook(struct lk *l, const struct lk_job *j)
{
    const struct lk_cp_conf *c = &j->cp;
    uint32_t v[2];
    if (!j->cp_hook.len) {
        lk_log(l, "no CP hook in the bundle, using AP fallback");
        return LK_OK;
    }
    LK_TRY(lk_dw(l, c->addr1, v, 2));
    if (v[0] != c->orig1 || (c->have2 && v[1] != c->orig2)) {
        lk_log(l, "warning: N3 CP idle check mismatch at 0x%08x (%08x %08x), using AP fallback", c->addr1, v[0], v[1]);
        return LK_OK;
    }
    LK_TRY(lk_fb_download(l, "CP hook", &j->cp_hook));
    LK_TRY(lk_sync(l));
    LK_TRY(lk_do(l, "mc 0x%08x 0x%08x 0x%x", LK_DL_BUF, c->load, (j->cp_hook.len + 31u) & ~31u));
    LK_TRY(lk_expect_copy(l, c->load, &j->cp_hook, "CP hook"));
    LK_TRY(lk_mw(l, 0x611ff000u, 0u));
    LK_TRY(lk_mw(l, 0x611ff050u, 0u));
    LK_TRY(lk_mw(l, 0x611ff054u, 0u));
    LK_TRY(lk_mw(l, c->addr1, c->patch1));
    if (c->have2) LK_TRY(lk_mw(l, c->addr2, c->patch2));
    LK_TRY(lk_dw(l, c->addr1, v, 2));
    if (v[0] != c->patch1 || (c->have2 && v[1] != c->patch2))
        return lk_fail(l, LK_E_READBACK, "CP idle patch: %08x %08x", v[0], v[1]);
    lk_log(l, "N3 CP 624MHz DSP hook staged (%uB -> 0x%08x)", j->cp_hook.len, c->load);
    return LK_OK;
}

static int lk_boot(struct lk *l, const struct lk_job *j)
{
    uint32_t v[3];
    char t[96];
    for (int i = 0; i < 7; i++) LK_TRY(lk_do(l, "mb 0x%08x 0x06", LK_BOOT_BYTES[i]));
    LK_TRY(lk_dw(l, 0x6110bcc8u, v, 3));
    if ((v[0] & 0xffffff00u) != 0x06065700u || (v[1] & 0x00ffffffu) != 0x00060606u || (v[2] & 0xffffu) != 0x0606u)
        return lk_fail(l, LK_E_READBACK, "boot table: %08x %08x %08x", v[0], v[1], v[2]);
    LK_TRY(lk_fb_download(l, "modem-sparrow-dsp (boot)", &j->image[LK_IMAGE_DSP]));
    LK_TRY(lk_fb_send(l, "flash:modem-sparrow-dsp"));
    /* The AP takes over here, so the reply may never come. The caller watches for 2ca3:1020. */
    if (lk_fb_reply(l, t, sizeof(t), 1000) == -1) return lk_fail(l, LK_E_FASTBOOT, "boot refused: %s", t);
    return LK_OK;
}

static int lk_run(struct lk *l, const struct lk_job *j)
{
    uint32_t v[2];
    const uint64_t t0 = l->op->now_ms(l->op->ctx);
#define LK_MS() ((unsigned)(l->op->now_ms(l->op->ctx) - t0))
    LK_TRY(lk_check_job(l, j));
    LK_TRY(lk_sync(l));
    LK_TRY(lk_do(l, "mb 0x6110bcc9 0x57"));
    for (int i = 0; i < LK_STAGES; i++) LK_TRY(lk_fb_stage(l, i, &j->image[i]));
    lk_log(l, "all 12 stock images staged (%u ms)", LK_MS());
    LK_TRY(lk_sync(l));

    LK_TRY(lk_dw(l, LK_OMC_CHECK, v, 2));
    if (v[0] != LK_OMC_STOCK && v[1] != LK_OMC_STOCK)
        return lk_fail(l, LK_E_PRECHECK, "OMC slot check failed: %08x %08x (expected %08x)", v[0], v[1], LK_OMC_STOCK);
    LK_TRY(lk_fb_download(l, "AP hook", &j->ap_hook));
    LK_TRY(lk_sync(l));
    LK_TRY(lk_do(l, "mc 0x%08x 0x%x 0x%x", LK_DL_BUF, LK_AP_HOOK, (j->ap_hook.len + 4095u) & ~4095u));
    LK_TRY(lk_expect_copy(l, LK_AP_HOOK, &j->ap_hook, "AP hook"));
    LK_TRY(lk_mw(l, LK_OMC_SLOT, LK_AP_HOOK | 1u));
    LK_TRY(lk_expect(l, LK_OMC_SLOT, LK_AP_HOOK | 1u, "OMC slot"));

    LK_TRY(lk_dw(l, LK_BAND_CHECK, v, 1));
    if (v[0] == LK_BAND_STOCK) {
        const unsigned n = sizeof(LK_BAND) / sizeof(LK_BAND[0]);
        for (unsigned i = 0; i < n; i++) LK_TRY(lk_mw(l, LK_BAND[i].addr, LK_BAND[i].val));
        for (unsigned i = 0; i < n; i++) LK_TRY(lk_expect(l, LK_BAND[i].addr, LK_BAND[i].val, "L1C band table"));
        LK_TRY(lk_mute_lock(l));
        LK_TRY(lk_zero_seize(l));
        if (!j->no_quad4r) LK_TRY(lk_quad_4r(l));
        if (j->seize.have) {
            LK_TRY(lk_dw(l, j->seize.addr, v, 1));
            if (v[0] == j->seize.orig) {
                LK_TRY(lk_mw(l, j->seize.addr, j->seize.patch));
                LK_TRY(lk_expect(l, j->seize.addr, j->seize.patch, "seize gate"));
                lk_log(l, "N3 l1c_bllk 6ms seize-gate patch applied (0x%08x)", j->seize.addr);
            }
        }
        LK_TRY(lk_cp_hook(l, j));
        lk_log(l, "L1C Band 4 expanded to 5470.5-5969.5 MHz");
    } else {
        lk_log(l, "warning: L1C check mismatch at 0x%08x (%08x), continuing", LK_BAND_CHECK, v[0]);
    }
    LK_TRY(lk_boot(l, j));
    lk_log(l, "boot handed to the hooked AP after %u ms (%u console retries)", LK_MS(), l->uart_retries);
    return LK_OK;
#undef LK_MS
}

#endif
