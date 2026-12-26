/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host tests for n3_lk_load.h against a model of Sparrow2 in LK: a console that echoes,
 * executes dw/mw/mb/mc on a sparse memory and prompts with "] " (the format recorded in
 * rf-switch.log on 2026-12-14), and the fastboot download/flash exchange. Faults are injected
 * one at a time; each must end in its own exit code with nothing booted. */
#include "n3_lk_load.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

#define SLOTS 65536u
struct die {
    uint32_t addr[SLOTS], val[SLOTS];
    uint8_t used[SLOTS];
    char out[8192]; int out_r, out_w;          /* console output not read yet */
    char in[256]; int in_n;
    uint8_t dl[LK_IMAGE_MAX]; uint32_t dl_want, dl_got;
    char rsp[8][80]; int rsp_r, rsp_w;         /* fastboot replies */
    char staged[32][32]; int n_staged;
    uint64_t now;
    int cmds, booted, unlocked;
    char log[16384];
    /* faults */
    int mute_every;       /* swallow the prompt of every n-th command */
    int garble_dw;        /* corrupt a digit in this many dw replies */
    uint32_t stuck;       /* writes to this address are lost */
    uint32_t flip;        /* writes to this address land with a wrong bit */
    int dead_console;
    int noise;            /* print LK log lines with ']' before each reply */
    int fail_download, fail_flash, short_data, wrong_data, usb_gone_at_boot, info_lines;
    int fb_ops;
};
static struct die D;

static uint32_t *cell(uint32_t a)
{
    uint32_t h = (a >> 2) * 2654435761u % SLOTS;
    while (D.used[h] && D.addr[h] != a) h = (h + 1) % SLOTS;
    if (!D.used[h]) { D.used[h] = 1; D.addr[h] = a; D.val[h] = 0; }
    return &D.val[h];
}
static uint32_t rd(uint32_t a) { return *cell(a & ~3u); }
static void wr(uint32_t a, uint32_t v)
{
    if (a == D.stuck) return;
    if (a == D.flip) v ^= 0x100u;
    *cell(a & ~3u) = v;
}
static void wb(uint32_t a, uint8_t b)
{
    uint32_t sh = 8u * (a & 3u);
    if (a == D.stuck) return;
    *cell(a & ~3u) = (rd(a) & ~(0xffu << sh)) | (uint32_t)b << sh;
}

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    D.out_w += vsnprintf(D.out + D.out_w, sizeof(D.out) - (size_t)D.out_w, fmt, ap);
    va_end(ap);
}

static void console_line(char *s)
{
    unsigned a = 0, b = 0, c = 0;
    if (D.out_r == D.out_w) D.out_r = D.out_w = 0;
    if (D.dead_console) return;
    if (D.noise) say("\r\n[%05d] usb: ep event\r\n", D.cmds);
    say("%s\r\n", s);
    D.cmds++;
    if (sscanf(s, "dw %x %u", &a, &b) == 2) {
        for (unsigned i = 0; i * 4u < b; i++) {
            if (i % 4u == 0u) say("%s0x%08x: ", i ? "\r\n" : "", a + 4u * i);
            say("%08x ", rd(a + 4u * i));
        }
        if (D.garble_dw > 0) { D.garble_dw--; D.out[D.out_w - 4] = '?'; }
        say("\r\n");
    } else if (sscanf(s, "mw %x %x", &a, &b) == 2) {
        wr(a, b);
    } else if (sscanf(s, "mb %x %x", &a, &b) == 2) {
        wb(a, (uint8_t)b);
        if (a == 0x6110bcc9u && b == 0x57u) D.unlocked = 1;
    } else if (sscanf(s, "mc %x %x %x", &a, &b, &c) == 3) {
        for (uint32_t i = 0; i < c; i += 4) {
            uint32_t v = 0;
            for (uint32_t k = 0; k < 4; k++) v |= (uint32_t)D.dl[(a - LK_DL_BUF + i + k) % LK_IMAGE_MAX] << (8 * k);
            wr(b + i, v);
        }
    } else if (s[0]) {
        say("command not found\r\n");
    }
    if (D.mute_every && D.cmds % D.mute_every == 0) return;
    say("] ");
}

static int f_uart_write(void *c, const void *buf, int len)
{
    (void)c;
    for (int i = 0; i < len; i++) {
        char ch = ((const char *)buf)[i];
        if (ch == '\r') { D.in[D.in_n] = 0; D.in_n = 0; console_line(D.in); }
        else if (D.in_n < 255) D.in[D.in_n++] = ch;
    }
    D.now += 1;
    return len;
}
/* Delivers a few bytes at a time, as a 921600-baud FIFO does. */
static int f_uart_read(void *c, void *buf, int cap, int t)
{
    (void)c;
    int n = D.out_w - D.out_r;
    if (n <= 0) { D.now += (uint64_t)t; return 0; }
    if (n > 7) n = 7;
    if (n > cap) n = cap;
    memcpy(buf, D.out + D.out_r, (size_t)n);
    D.out_r += n;
    return n;
}

static void reply(const char *s) { snprintf(D.rsp[D.rsp_w++ % 8], 80, "%s", s); }
static int f_bulk_out(void *c, const void *buf, int len, int t)
{
    char cmd[80];
    (void)c; (void)t;
    D.now += 1;
    if (D.booted) return -1;
    if (D.dl_want) {
        memcpy(D.dl + D.dl_got, buf, (size_t)len);
        D.dl_got += (uint32_t)len;
        if (D.short_data && D.dl_got >= D.dl_want / 2u) { D.dl_want = 0; return len / 2; }
        if (D.dl_got >= D.dl_want) { D.dl_want = 0; reply("OKAY"); }
        return len;
    }
    snprintf(cmd, sizeof(cmd), "%.*s", len, (const char *)buf);
    D.fb_ops++;
    if (!strncmp(cmd, "download:", 9)) {
        char r[32];
        uint32_t n = (uint32_t)strtoul(cmd + 9, NULL, 16);
        if (D.fail_download && D.fb_ops >= D.fail_download) { reply("FAILdata too large"); return len; }
        if (D.info_lines) reply("INFOpreparing");
        D.dl_want = n;
        D.dl_got = 0;
        snprintf(r, sizeof(r), "DATA%08x", D.wrong_data ? n - 16u : n);
        reply(r);
    } else if (!strncmp(cmd, "flash:", 6)) {
        if (!D.unlocked) { reply("FAILpartition table not found"); return len; }
        if (D.fail_flash && D.n_staged + 1 == D.fail_flash) { reply("FAILimage check"); return len; }
        snprintf(D.staged[D.n_staged++], 32, "%.31s", cmd + 6);
        if ((rd(0x6110bcccu) & 0xffu) == 0x06u && !strcmp(cmd + 6, "modem-sparrow-dsp")) {
            D.booted = 1;
            if (D.usb_gone_at_boot) return len;
        }
        reply("OKAY");
    } else {
        reply("FAILunknown command");
    }
    return len;
}
static int f_bulk_in(void *c, void *buf, int cap, int t)
{
    (void)c;
    if (D.rsp_r == D.rsp_w) { D.now += (uint64_t)t; return -1; }
    int n = (int)strlen(D.rsp[D.rsp_r % 8]);
    if (n > cap) n = cap;
    memcpy(buf, D.rsp[D.rsp_r++ % 8], (size_t)n);
    return n;
}
static uint64_t f_now(void *c) { (void)c; return D.now; }
static void f_log(void *c, const char *s) { (void)c; strncat(D.log, s, sizeof(D.log) - strlen(D.log) - 2); strcat(D.log, "\n"); }

static const struct lk_ops OP = { 0, f_uart_write, f_uart_read, f_bulk_out, f_bulk_in, f_now, f_log };
static uint8_t img[LK_STAGES][40000], ap_hook[20915], cp_hook[6827];
static struct lk_job J;
static struct lk L;

static const char CONF[] =
    "\xef\xbb\xbf# comment\r\n# CP idle loop: 0x70003bc6\r\nCP_HOOK_LOAD=0x7006e500\r\nCP_PATCH_ADDR1=0x70003bc4\r\n"
    "CP_ORIG_WORD1=bf30ff2b\r\nCP_PATCH_WORD1=0xf06aff2b\r\nCP_PATCH_ADDR2=0x70003bc8\r\nCP_ORIG_WORD2=0000e7fd\r\n"
    "CP_PATCH_WORD2=0x0000bc9b";

static void reset(void)
{
    memset(&D, 0, sizeof(D));
    D.stuck = D.flip = 0xffffffffu;
    *cell(0x88c) = 0x00012345u; *cell(0x890) = LK_OMC_STOCK;
    *cell(LK_BAND_CHECK) = LK_BAND_STOCK;
    *cell(0x73029d94u) = 0x09122217u; *cell(0x73029db0u) = 0x7320d040u;
    *cell(LK_SEIZE) = LK_SEIZE_STOCK; *cell(LK_SEIZE + 4u) = 0x0fc5f0b5u;
    *cell(LK_QUAD_TRAMP) = LK_QUAD_STOCK; *cell(LK_QUAD_TRAMP + 4u) = 0xf2c04cfdu; *cell(LK_QUAD_TRAMP + 8u) = 0x47600c02u;
    *cell(0x70003bc4u) = 0xbf30ff2bu; *cell(0x70003bc8u) = 0x0000e7fdu;
    *cell(0x6110bcc8u) = 0x01010101u; *cell(0x6110bcccu) = 0x44010101u; *cell(0x6110bcd0u) = 0x55550101u;
    memset(&J, 0, sizeof(J));
    for (int i = 0; i < LK_STAGES; i++) {
        for (unsigned k = 0; k < sizeof(img[0]); k++) img[i][k] = (uint8_t)(k * 7u + (unsigned)i);
        J.image[i].data = img[i];
        J.image[i].len = 1000u + 3000u * (unsigned)i; /* not multiples of the chunk or packet size */
    }
    for (unsigned k = 0; k < sizeof(ap_hook); k++) ap_hook[k] = (uint8_t)(k * 13u + 5u);
    for (unsigned k = 0; k < sizeof(cp_hook); k++) cp_hook[k] = (uint8_t)(k * 11u + 3u);
    J.ap_hook.data = ap_hook; J.ap_hook.len = sizeof(ap_hook);
    J.cp_hook.data = cp_hook; J.cp_hook.len = sizeof(cp_hook);
    CHECK(lk_parse_cp_conf(CONF, &J.cp) && J.cp.have2);
    memset(&L, 0, sizeof(L));
    L.op = &OP;
    L.t_cmd = 500;
}
static int run(void) { return lk_run(&L, &J); }

static void check_patched(void)
{
    CHECK(rd(0x890) == 0x00051001u);
    for (uint32_t i = 0; i + 4u <= sizeof(ap_hook); i += 4u)
        if (rd(0x51000u + i) != lk_le32(ap_hook, sizeof(ap_hook), i)) { CHECK(!"AP hook copy"); break; }
    for (uint32_t i = 0; i + 4u <= sizeof(cp_hook); i += 4u)
        if (rd(0x7006e500u + i) != lk_le32(cp_hook, sizeof(cp_hook), i)) { CHECK(!"CP hook copy"); break; }
    CHECK(rd(0x71047e3cu) == 0x0adf08ecu && rd(0x7104b068u) == 0x1f4u);
    CHECK(rd(0x73029d94u) == 0x22022217u && rd(0x73029db0u) == 0x7320e040u);
    CHECK(rd(0x73068000u) == 0xc024f8dfu && rd(0x7306802cu) == 0x73200000u);
    CHECK(rd(0x73052e1cu) == 0xf0154620u && rd(0x73052e20u) == 0xb015f8efu);
    CHECK(rd(0x73068040u) == 0xd1132b02u && rd(0x73068074u) == 0xbf004760u && rd(0x73068078u) == 0x2004fff4u);
    for (uint32_t i = 0; i < LK_QUAD_WORDS; i++) CHECK(rd(LK_QUAD_STUB + 4u * i) == LK_QUAD_BODY[i]);
    CHECK(rd(LK_QUAD_FLAG) == 0u);   /* 4R stays off until the AP hook asks for it */
    CHECK(rd(0x7305b41cu) == 0xf2484760u && rd(0x7305b420u) == 0xf2c70c41u && rd(0x7305b424u) == 0x47603c06u);
    CHECK(rd(0x70003bc4u) == 0xf06aff2bu && rd(0x70003bc8u) == 0x0000bc9bu);
    /* Only the seven table bytes changed; their neighbours kept their value. */
    CHECK(rd(0x6110bcc8u) == 0x06065701u && rd(0x6110bcccu) == 0x44060606u && rd(0x6110bcd0u) == 0x55550606u);
}

static void test_clean_run(void)
{
    reset();
    CHECK(run() == LK_OK && D.booted);
    check_patched();
    CHECK(D.n_staged == 13);
    for (int i = 0; i < LK_STAGES; i++) CHECK(!strcmp(D.staged[i], LK_IMAGE[i].part));
    CHECK(!strcmp(D.staged[12], "modem-sparrow-dsp"));
    CHECK(L.uart_retries == 0 && D.cmds < 115);
    CHECK(strstr(D.log, "Mute-Lock applied and read back") && strstr(D.log, "zero-seize") &&
          strstr(D.log, "4R 5.8 GHz wakeup stub") && strstr(D.log, "DSP hook staged"));
    printf("clean run: %d console commands, model time %llu ms\n", D.cmds, (unsigned long long)D.now);

    /* The AP drops fastboot before answering the last flash: still a success. */
    reset(); D.usb_gone_at_boot = 1;
    CHECK(run() == LK_OK && D.booted);
    reset(); D.info_lines = 1;
    CHECK(run() == LK_OK && D.booted);
}

static void test_console_faults(void)
{
    /* A lost prompt, a garbled reply and LK's own log lines are survived by retrying. */
    reset(); D.mute_every = 9;
    CHECK(run() == LK_OK && D.booted && L.uart_retries > 0);
    check_patched();
    reset(); D.garble_dw = 3;
    CHECK(run() == LK_OK && D.booted && L.uart_retries > 0);
    check_patched();
    reset(); D.noise = 1; /* a ']' before every reply: dw must not be answered by it */
    int rc = run();
    CHECK((rc == LK_OK && D.booted) || (rc != LK_OK && !D.booted));
    if (rc == LK_OK) check_patched();
    reset(); D.garble_dw = 1000;
    CHECK(run() == LK_E_UART && !D.booted);
    reset(); D.dead_console = 1;
    CHECK(run() == LK_E_UART && !D.booted && D.n_staged == 0 && D.now < 5000);
}

static void test_fastboot_faults(void)
{
    reset(); D.fail_download = 1;
    CHECK(run() == LK_E_FASTBOOT && !D.booted && strstr(L.err, "data too large"));
    reset(); D.wrong_data = 1;
    CHECK(run() == LK_E_FASTBOOT && D.n_staged == 0);
    reset(); D.short_data = 1;
    CHECK(run() == LK_E_FASTBOOT && D.n_staged == 0 && strstr(L.err, "transfer stopped"));
    for (int k = 1; k <= 13; k++) {
        reset(); D.fail_flash = k;
        CHECK(run() == LK_E_FASTBOOT && !D.booted && D.n_staged == k - 1);
    }
}

static void test_prechecks(void)
{
    reset(); *cell(0x890) = 0x0000a625u; /* Goggles 3 word */
    CHECK(run() == LK_E_PRECHECK && !D.booted && rd(0x51000u) == 0u);
    /* A word that only shares digits with the expected one is not a match. */
    reset(); *cell(0x890) = 0x10002878u; *cell(0x894) = LK_OMC_STOCK;
    CHECK(run() == LK_E_PRECHECK && !D.booted);

    /* Same as the script: unknown L1C, Mute-Lock, stub or CP words leave that part stock and go on. */
    reset(); *cell(LK_BAND_CHECK) = 1u;
    CHECK(run() == LK_OK && rd(LK_BAND_CHECK) == 1u && rd(0x73029d94u) == 0x09122217u && rd(LK_SEIZE) == LK_SEIZE_STOCK);
    reset(); *cell(0x73029db0u) = 7u;
    CHECK(run() == LK_OK && rd(0x73029d94u) == 0x09122217u && rd(0x73029db0u) == 7u);
    reset(); *cell(0x73068000u) = 5u;
    CHECK(run() == LK_OK && rd(LK_SEIZE) == LK_SEIZE_STOCK && rd(0x73068000u) == 5u);
    reset(); *cell(0x73068040u) = 5u;
    CHECK(run() == LK_OK && rd(LK_QUAD_TRAMP) == LK_QUAD_STOCK && rd(0x73068040u) == 5u);
    /* The three words past the old 48 B stub must be free as well; the request word is cleared before the
     * stub goes in, even if something left it set. */
    for (uint32_t a = 0x73068070u; a <= 0x73068078u; a += 4u) {
        reset(); *cell(a) = 5u;
        CHECK(run() == LK_OK && rd(LK_QUAD_TRAMP) == LK_QUAD_STOCK && rd(0x73068040u) == 0u && rd(a) == 5u);
        CHECK(strstr(D.log, "4R wakeup stub not applied") != NULL);
    }
    reset(); *cell(LK_QUAD_FLAG) = 1u;
    CHECK(run() == LK_OK && rd(LK_QUAD_FLAG) == 0u && rd(LK_QUAD_TRAMP) == 0xf2484760u);
    /* A request word that will not clear could leave 4R on: no stub then, L1C stays stock 2R. */
    reset(); D.flip = LK_QUAD_FLAG;
    CHECK(run() == LK_OK && D.booted && rd(LK_QUAD_TRAMP) == LK_QUAD_STOCK && rd(0x73068040u) == 0u);
    CHECK(strstr(D.log, "4R request word") != NULL);
    reset(); J.no_quad4r = 1;
    CHECK(run() == LK_OK && rd(LK_QUAD_TRAMP) == LK_QUAD_STOCK && rd(0x73068040u) == 0u);
    reset(); *cell(0x70003bc8u) = 5u;
    CHECK(run() == LK_OK && rd(0x70003bc4u) == 0xbf30ff2bu && rd(0x7006e500u) == 0u && strstr(D.log, "AP fallback"));
    reset(); J.cp_hook.len = 0;
    CHECK(run() == LK_OK && rd(0x70003bc4u) == 0xbf30ff2bu);

    reset(); J.seize.have = 1; J.seize.addr = 0x710419e0u; J.seize.orig = 0xd00107c0u; J.seize.patch = 0xe00107c0u;
    *cell(0x710419e0u) = 0xd00107c0u;
    CHECK(run() == LK_OK && rd(0x710419e0u) == 0xe00107c0u);
    reset(); J.seize.have = 1; J.seize.addr = 0x710419e0u; J.seize.orig = 0xd00107c0u; J.seize.patch = 0xe00107c0u;
    CHECK(run() == LK_OK && rd(0x710419e0u) == 0u);
}

static void test_readbacks(void)
{
    static const uint32_t bad[] = {
        0x890u, 0x51000u, 0x51000u + 4u * ((20915u / 4u / 2u) & ~3u), 0x71047e40u, 0x7104b068u, 0x73068014u,
        0x73052e1cu, 0x73052e20u, 0x73068054u, 0x73068078u, 0x7305b41cu, 0x7305b424u, 0x7006e500u, 0x70003bc4u, 0x70003bc8u,
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        for (int flip = 0; flip < 2; flip++) {
            reset();
            if (flip) D.flip = bad[i]; else D.stuck = bad[i];
            int rc = run();
            if (rc != LK_E_READBACK || D.booted) { printf("addr %08x flip %d: rc %d booted %d\n", bad[i], flip, rc, D.booted); fails++; }
        }
    }
    reset(); D.stuck = 0x6110bcccu;
    CHECK(run() == LK_E_READBACK && !D.booted);
    /* The stub body is wrong: the branch into it must not exist. */
    reset(); D.flip = 0x73068020u;
    CHECK(run() == LK_E_READBACK && rd(LK_SEIZE) == LK_SEIZE_STOCK);
    /* Mute-Lock: one word refuses the write, so the other goes back to stock and the run goes on. */
    reset(); D.stuck = 0x73029db0u;
    CHECK(run() == LK_OK && rd(0x73029d94u) == 0x09122217u && rd(0x73029db0u) == 0x7320d040u);
    reset(); D.flip = 0x73029d94u; /* cannot be restored either: do not boot it */
    CHECK(run() == LK_E_READBACK && !D.booted);
}

static void test_bounds_and_files(void)
{
    char hex[65];
    lk_sha256_hex((const uint8_t *)"abc", 3, hex);
    CHECK(!strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    lk_sha256_hex((const uint8_t *)"", 0, hex);
    CHECK(!strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    lk_sha256_hex((const uint8_t *)"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, hex);
    CHECK(!strcmp(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));

    char sums[400], want[65];
    struct lk_blob b = { (const uint8_t *)"abc", 3 };
    snprintf(sums, sizeof(sums), "%s  other\r\n%s  s2_ap_hook.bin\r\n",
             "0000000000000000000000000000000000000000000000000000000000000000",
             "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    reset();
    CHECK(lk_sums_find(sums, "s2_ap_hook.bin", want) && lk_check_sum(&L, sums, "s2_ap_hook.bin", &b) == LK_OK);
    CHECK(lk_check_sum(&L, sums, "other", &b) == LK_E_FILE);
    CHECK(lk_check_sum(&L, sums, "s2_ap_hook", &b) == LK_E_FILE);
    CHECK(lk_check_sum(&L, "", "s2_ap_hook.bin", &b) == LK_E_FILE);

    /* Every bound is checked before the first byte goes out. */
    reset(); J.ap_hook.len = 255;   CHECK(run() == LK_E_FILE && D.cmds == 0 && D.fb_ops == 0);
    reset(); J.ap_hook.len = 24577; CHECK(run() == LK_E_FILE && D.cmds == 0);
    reset(); J.cp_hook.len = 6913;  CHECK(run() == LK_E_FILE && D.cmds == 0);
    reset(); J.cp_hook.len = 127;   CHECK(run() == LK_E_FILE && D.cmds == 0);
    reset(); J.image[3].len = 0;    CHECK(run() == LK_E_FILE && D.cmds == 0);
    reset(); J.image[3].len = LK_IMAGE_MAX + 1u; CHECK(run() == LK_E_FILE && D.cmds == 0);
    reset(); J.cp.load = 0x71047e30u; CHECK(run() == LK_E_FILE && D.cmds == 0);
    reset(); J.cp.load = 0x7006e520u; CHECK(run() == LK_E_FILE && D.cmds == 0); /* would run past ITCM */
    reset(); J.cp.addr2 += 4u;      CHECK(run() == LK_E_FILE && D.cmds == 0);

    struct lk_cp_conf c;
    uint32_t v;
    CHECK(lk_parse_cp_conf(CONF, &c) && c.load == 0x7006e500u && c.addr1 == 0x70003bc4u && c.orig1 == 0xbf30ff2bu &&
          c.patch1 == 0xf06aff2bu && c.addr2 == 0x70003bc8u && c.orig2 == 0xe7fdu && c.patch2 == 0xbc9bu);
    CHECK(!lk_parse_cp_conf("CP_HOOK_LOAD=0x7006e500\n", &c));
    CHECK(!lk_conf_get("A=12zz\n", "A", &v) && !lk_conf_get("A=\n", "A", &v) && !lk_conf_get("A=123456789\n", "A", &v));
    CHECK(!lk_conf_get("#A=1\n", "A", &v) && lk_conf_get(" A=\"0x1f\" # x\n", "A", &v) && v == 0x1fu);

    char fw[11];
    CHECK(lk_fw_version("01.00.09.00", fw) && !strcmp(fw, "01.00.0900"));
    CHECK(lk_fw_version("V01.00.0900-user", fw) && !strcmp(fw, "01.00.0900"));
    CHECK(lk_fw_version("01.00.10.00", fw) && strcmp(fw, "01.00.0900"));
    CHECK(!lk_fw_version("", fw) && !lk_fw_version("1.0.9", fw));
}

static void test_parsers(void)
{
    uint32_t v[12];
    /* As logged on the goggles. */
    CHECK(lk_parse_dw("dw 0x71005000 8\r\n0x71005000: 3c03f2c7 f6464760 \r\n] ", 0x71005000u, v, 2) &&
          v[0] == 0x3c03f2c7u && v[1] == 0xf6464760u);
    CHECK(!lk_parse_dw("0x71005000: 3c03f2c7 \r\n]", 0x71005000u, v, 2));
    CHECK(!lk_parse_dw("0x71005004: 3c03f2c7 f6464760 \r\n]", 0x71005000u, v, 2));
    CHECK(!lk_parse_dw("0x71005000: 3c03f2c f6464760 \r\n]", 0x71005000u, v, 2));
    CHECK(!lk_parse_dw("", 0x71005000u, v, 1) && !lk_parse_dw(":", 0u, v, 1) && !lk_parse_dw("00000000:", 0u, v, 1));
    CHECK(lk_parse_dw("0x10: 1\r\n0x00000010: 00000001 00000002 00000003 00000004 |....|\r\n0x00000020: 00000005 ]",
                      0x10u, v, 5) && v[4] == 5u);

    /* Device descriptor, configuration, an ADB interface first, then fastboot. */
    static const uint8_t desc[] = {
        18,1,0,2,0,0,0,64,0xd1,0x18,0x0d,0xd0,0,1,1,2,3,1,  9,2,55,0,2,1,0,0x80,250,
        9,4,0,0,2,0xff,0x42,0x01,0, 7,5,0x81,2,0,2,0, 7,5,0x01,2,0,2,0,
        9,4,1,0,2,0xff,0x42,0x03,0, 7,5,0x82,2,0,2,0, 7,5,0x02,2,0,2,0 };
    unsigned ifc = 9; uint8_t o = 0, in = 0;
    CHECK(lk_find_bulk(desc, sizeof(desc), &ifc, &o, &in) && ifc == 1 && o == 0x02 && in == 0x82);
    CHECK(lk_find_bulk(desc, 18 + 9 + 23, &ifc, &o, &in) && ifc == 0 && o == 0x01 && in == 0x81);
    CHECK(!lk_find_bulk(desc, 18 + 9 + 9, &ifc, &o, &in));
    static const uint8_t zero[8] = {0};
    CHECK(!lk_find_bulk(zero, 8, &ifc, &o, &in)); /* bLength 0 must not loop */
}

int main(void)
{
    test_clean_run();
    test_console_faults();
    test_fastboot_faults();
    test_prechecks();
    test_readbacks();
    test_bounds_and_files();
    test_parsers();
    printf(fails ? "%d FAILED\n" : "all LK loader tests passed\n", fails);
    return fails != 0;
}
