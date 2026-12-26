/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Read or change one key of a small key=value file; every other line is kept. */
#ifndef N3_CONF_H
#define N3_CONF_H
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CONF_MAX 4096

/* Bytes read, 0 when the file is missing or empty, -1 when it can't be read whole. */
static int conf_read(const char *path, char buf[CONF_MAX + 1])
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return access(path, F_OK) == 0 ? -1 : 0;
    int n = 0;
    for (;;) {
        int got = (int)read(fd, buf + n, (unsigned)(CONF_MAX + 1 - n));
        if (got < 0) n = -1;
        if (got <= 0) break;
        n += got;
        if (n > CONF_MAX) { n = -1; break; }
    }
    close(fd);
    if (n >= 0) buf[n] = '\0';
    return n;
}

/* Start of the line "key=...", or NULL. */
static char *conf_line(char *text, const char *key)
{
    size_t klen = strlen(key);
    for (char *p = text; p && *p; p = strchr(p, '\n'), p = p ? p + 1 : NULL)
        if (!strncmp(p, key, klen) && p[klen] == '=') return p;
    return NULL;
}

static int conf_get_int(const char *path, const char *key, int fallback)
{
    char buf[CONF_MAX + 1];
    if (conf_read(path, buf) <= 0) return fallback;
    char *p = conf_line(buf, key), *end = NULL;
    if (!p) return fallback;
    p += strlen(key) + 1;
    long v = strtol(p, &end, 10);
    return end == p ? fallback : (int)v;
}

static int conf_set_int(const char *path, const char *key, int value)
{
    char buf[CONF_MAX + 1], line[64], tmp[160];
    int n = conf_read(path, buf);
    if (n < 0) return 0;
    int len = snprintf(line, sizeof line, "%s=%d\n", key, value);
    int tlen = snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (len >= (int)sizeof line || tlen >= (int)sizeof tmp) return 0;

    char *at = conf_line(buf, key);
    size_t head = at ? (size_t)(at - buf) : (size_t)n;
    const char *rest = at ? strchr(at, '\n') : NULL;
    rest = rest ? rest + 1 : "";
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return 0;
    int ok = write(fd, buf, (unsigned)head) == (int)head;
    if (ok && head && buf[head - 1] != '\n') ok = write(fd, "\n", 1) == 1;
    ok = ok && write(fd, line, (unsigned)len) == len;
    ok = ok && write(fd, rest, (unsigned)strlen(rest)) == (int)strlen(rest);
    if (close(fd)) ok = 0;
    if (ok && rename(tmp, path) == 0) return 1;
    unlink(tmp);
    return 0;
}
#endif
