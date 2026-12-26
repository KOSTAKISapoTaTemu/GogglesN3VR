/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n3_lk_load - stage the volatile Analog RX image into Sparrow2 over LK fastboot (Goggles N3 only).
 *
 *   n3_lk_load --check [options]          check device, files and hashes; touches no hardware
 *   n3_lk_load --node /dev/bus/usb/B/D    stage and boot (the radio must be in LK fastboot)
 *
 *   --home DIR       analog bundle               (/data/dji/analog)
 *   --fw-base DIR    Sparrow2 firmware           (/vendor/modem_firmware/sparrow2)
 *   --cali DIR       calibration images          (/cali/sdr/nvram)
 *
 * Called by s2_rf_switch.sh for starts from the PC; any non-zero exit makes it reset the
 * radio and use its shell path (opt-out: /data/local/tmp/odji/no_native_loader). The reset,
 * the BootROM stage and everything after LK stay in the script. Opens its inputs
 * read-only and writes no file. Sequence and exit codes: n3_lk_load.h. */
#include "n3_lk_load.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

struct hw { int uart, usb; unsigned iface; unsigned char ep_out, ep_in; };

static uint64_t hw_now_ms(void *ctx)
{
    struct timespec t;
    (void)ctx;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static void hw_log(void *ctx, const char *line)
{
    (void)ctx;
    printf("%s\n", line);
    fflush(stdout);
}

static int hw_uart_write(void *ctx, const void *buf, int len)
{
    struct hw *h = ctx;
    int done = 0;
    while (done < len) {
        ssize_t n = write(h->uart, (const char *)buf + done, (size_t)(len - done));
        if (n > 0) { done += (int)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        struct pollfd p = { .fd = h->uart, .events = POLLOUT };
        if (n < 0 && errno == EAGAIN && poll(&p, 1, 200) > 0) continue;
        return -1;
    }
    return done;
}

static int hw_uart_read(void *ctx, void *buf, int cap, int timeout_ms)
{
    struct hw *h = ctx;
    struct pollfd p = { .fd = h->uart, .events = POLLIN };
    int r = poll(&p, 1, timeout_ms);
    if (r <= 0) return (r < 0 && errno != EINTR) ? -1 : 0;
    if (!(p.revents & POLLIN)) return -1;
    ssize_t n = read(h->uart, buf, (size_t)cap);
    if (n < 0) return (errno == EAGAIN || errno == EINTR) ? 0 : -1;
    return (int)n;
}

static int hw_bulk(struct hw *h, unsigned ep, void *buf, int len, int timeout_ms)
{
    struct usbdevfs_bulktransfer b = { .ep = ep, .len = (unsigned)len, .timeout = (unsigned)timeout_ms, .data = buf };
    return ioctl(h->usb, USBDEVFS_BULK, &b);
}
static int hw_bulk_out(void *ctx, const void *buf, int len, int timeout_ms)
{
    return hw_bulk(ctx, ((struct hw *)ctx)->ep_out, (void *)(uintptr_t)buf, len, timeout_ms);
}
static int hw_bulk_in(void *ctx, void *buf, int cap, int timeout_ms)
{
    return hw_bulk(ctx, ((struct hw *)ctx)->ep_in, buf, cap, timeout_ms);
}

static int fail(int rc, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int fail(int rc, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("ERROR %d: ", rc);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    return rc;
}

/* Whole file into memory. Refuses anything but a regular file of 1..max bytes. */
static int slurp(const char *path, uint32_t max, struct lk_blob *out, char **text)
{
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC), rc = -1;
    if (fd < 0) return -1;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= (off_t)max) {
        uint8_t *p = malloc((size_t)st.st_size + 1);
        size_t got = 0;
        while (p && got < (size_t)st.st_size) {
            ssize_t n = read(fd, p + got, (size_t)st.st_size - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
        if (p && got == (size_t)st.st_size) {
            p[got] = 0;
            if (out) { out->data = p; out->len = (uint32_t)got; }
            if (text) *text = (char *)p;
            rc = 0;
        } else {
            free(p);
        }
    }
    close(fd);
    return rc;
}

/* First DD.DD.DD[.]DD in the version properties, as DD.DD.DDDD: the form s2_rf_switch.sh compares. */
static int firmware_version(char out[11])
{
    static const char *const prop[] = { "dji.prop.external_version", "ro.dji.version", "ro.build.display.id" };
    for (unsigned i = 0; i < sizeof(prop) / sizeof(prop[0]); i++) {
        char v[PROP_VALUE_MAX] = "";
        __system_property_get(prop[i], v);
        if (lk_fw_version(v, out)) return 1;
    }
    return 0;
}

static int check_profile(void)
{
    char dev[PROP_VALUE_MAX] = "", fw[11] = "";
    __system_property_get("ro.product.device", dev);
    if (strcmp(dev, "e3t_zv300")) return fail(LK_E_PROFILE, "device '%s' is not e3t_zv300", dev);
    if (!firmware_version(fw) || strcmp(fw, "01.00.0900"))
        return fail(LK_E_PROFILE, "firmware '%s' is not 01.00.0900", fw);
    return LK_OK;
}

static int ui_bound(void)
{
    char line[512];
    int hit = 0;
    FILE *f = fopen("/proc/net/unix", "re");
    if (!f) return 1; /* cannot tell: treat as bound */
    while (fgets(line, sizeof(line), f)) hit |= strstr(line, "0x1c00") != NULL;
    fclose(f);
    return hit;
}

static int load_job(struct lk *l, struct lk_job *j, const char *home, const char *fw, const char *cali)
{
    char path[512], lite[512];
    char *sums = NULL, *conf = NULL;
    memset(j, 0, sizeof(*j));
    /* As in the script: za530_lite when it is complete enough, whatever aircraft is linked. */
    snprintf(lite, sizeof(lite), "%s/za530_lite", fw);
    snprintf(path, sizeof(path), "%s/ap.img", lite);
    int has_lite = access(path, R_OK) == 0;
    snprintf(path, sizeof(path), "%s/l1c.img", lite);
    has_lite = has_lite && access(path, R_OK) == 0;
    const char *dir[3] = { fw, has_lite ? lite : fw, cali };
    for (int i = 0; i < LK_STAGES; i++) {
        snprintf(path, sizeof(path), "%s/%s", dir[LK_IMAGE[i].where], LK_IMAGE[i].file);
        if (slurp(path, LK_IMAGE_MAX, &j->image[i], NULL)) return fail(LK_E_FILE, "cannot use %s", path);
    }
    snprintf(path, sizeof(path), "%s/SHA256SUMS.txt", home);
    if (slurp(path, 65536, NULL, &sums)) return fail(LK_E_FILE, "cannot use %s", path);
    snprintf(path, sizeof(path), "%s/s2_ap_hook.bin", home);
    if (slurp(path, LK_AP_HOOK_MAX, &j->ap_hook, NULL)) return fail(LK_E_FILE, "cannot use %s", path);
    if (lk_check_sum(l, sums, "s2_ap_hook.bin", &j->ap_hook)) return fail(LK_E_FILE, "%s", l->err);

    /* Without a CP hook and its .conf the AP demodulates, as in the script. */
    snprintf(path, sizeof(path), "%s/n3_cp_offsets.conf", home);
    if (slurp(path, 65536, NULL, &conf) == 0) {
        if (!lk_parse_cp_conf(conf, &j->cp)) return fail(LK_E_FILE, "%s is incomplete", path);
        snprintf(path, sizeof(path), "%s/s2_cp_hook_n3.bin", home);
        if (access(path, F_OK) == 0) {
            if (slurp(path, LK_CP_HOOK_MAX, &j->cp_hook, NULL)) return fail(LK_E_FILE, "cannot use %s", path);
            if (lk_check_sum(l, sums, "s2_cp_hook_n3.bin", &j->cp_hook)) return fail(LK_E_FILE, "%s", l->err);
        }
    }
    snprintf(path, sizeof(path), "%s/n3_seize_patch.conf", home);
    if (slurp(path, 65536, NULL, &conf) == 0)
        j->seize.have = lk_conf_get(conf, "SEIZE_ADDR", &j->seize.addr) && lk_conf_get(conf, "SEIZE_ORIG", &j->seize.orig) &&
                        lk_conf_get(conf, "SEIZE_PATCH", &j->seize.patch);
    j->no_quad4r = (access("/data/local/tmp/odji/no_quad4r", F_OK) == 0);
    if (lk_check_job(l, j)) return fail(LK_E_FILE, "%s", l->err);
    return LK_OK;
}

static int open_fastboot(struct hw *h, const char *node)
{
    uint8_t d[1024];
    h->usb = open(node, O_RDWR | O_CLOEXEC);
    if (h->usb < 0) return fail(LK_E_USB, "%s: %s", node, strerror(errno));
    ssize_t n = read(h->usb, d, sizeof(d)); /* device + configuration descriptors */
    if (n < 18 || d[8] != 0xd1 || d[9] != 0x18 || d[10] != 0x0d || d[11] != 0xd0)
        return fail(LK_E_USB, "%s is not 18d1:d00d", node);
    if (!lk_find_bulk(d, (int)n, &h->iface, &h->ep_out, &h->ep_in)) return fail(LK_E_USB, "%s: no bulk pair", node);
    if (ioctl(h->usb, USBDEVFS_CLAIMINTERFACE, &h->iface) < 0)
        return fail(LK_E_USB, "%s: claim interface %u: %s", node, h->iface, strerror(errno));
    return LK_OK;
}

static int open_uart(struct hw *h)
{
    struct termios t;
    h->uart = open("/dev/ttyS1", O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (h->uart < 0 || tcgetattr(h->uart, &t) < 0) return fail(LK_E_UART, "/dev/ttyS1: %s", strerror(errno));
    cfmakeraw(&t);
    t.c_cflag |= CLOCAL | CREAD;
    cfsetispeed(&t, B921600);
    cfsetospeed(&t, B921600);
    if (tcsetattr(h->uart, TCSANOW, &t) < 0) return fail(LK_E_UART, "/dev/ttyS1: %s", strerror(errno));
    tcflush(h->uart, TCIOFLUSH);
    return LK_OK;
}

int main(int argc, char **argv)
{
    const char *node = NULL, *home = "/data/dji/analog", *cali = "/cali/sdr/nvram",
               *fw = "/vendor/modem_firmware/sparrow2";
    int check = 0, rc;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--check")) { check = 1; continue; }
        if (v && !strcmp(a, "--node")) node = v;
        else if (v && !strcmp(a, "--home")) home = v;
        else if (v && !strcmp(a, "--fw-base")) fw = v;
        else if (v && !strcmp(a, "--cali")) cali = v;
        else return fail(LK_E_USAGE, "usage: n3_lk_load --check | --node /dev/bus/usb/B/D [--home D] [--fw-base D] [--cali D]");
        i++;
    }
    if (check == (node != NULL)) return fail(LK_E_USAGE, "give either --check or --node");

    struct hw h = { .uart = -1, .usb = -1 };
    const struct lk_ops op = { &h, hw_uart_write, hw_uart_read, hw_bulk_out, hw_bulk_in, hw_now_ms, hw_log };
    struct lk l = { .op = &op, .t_cmd = 500 };
    static struct lk_job job;
    if ((rc = check_profile()) || (rc = load_job(&l, &job, home, fw, cali))) return rc;
    if (check) {
        printf("CHECK OK: e3t_zv300 01.00.0900, 12 images, AP hook %uB, CP hook %uB\n", job.ap_hook.len, job.cp_hook.len);
        return LK_OK;
    }
    if (ui_bound()) return fail(LK_E_PROFILE, "dji_glasses is bound (0x1c00)");
    if ((rc = open_uart(&h)) || (rc = open_fastboot(&h, node))) return rc;
    rc = lk_run(&l, &job);
    if (rc) return fail(rc, "%s", l.err);
    printf("LK_LOAD OK\n");
    return LK_OK;
}
