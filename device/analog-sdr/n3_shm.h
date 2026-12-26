/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * n3_shm.h - finds the receiver's shared picture.
 *
 * The receiver keeps the picture in memory (ashmem) and hands it to each program that connects to
 * its socket. sdr-shm.bin is then a few bytes that say the memory is ready. Without ashmem the
 * receiver puts the picture itself in that file, as it always did; on /data a write to it can wait
 * up to 0.1 s for the disk (docs/ANALOG_RESEARCH.md 31.1).
 *
 * Include after sdr_shm3_t.
 */
#ifndef N3_SHM_H
#define N3_SHM_H

#include <fcntl.h>
#include <stddef.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#define SHM_SOCKET_NAME "n3-sdr-shm" /* abstract: /data/local/tmp does not allow sockets. Also in s2_sdr_daemon_n3.c */

/* fd stays open with the mapping: a file nobody holds gives its inode number back, and the file of a
 * restarted receiver could then look like the old one. */
typedef struct {
    sdr_shm3_t *shm;
    int fd;
    struct stat st;
} shm_link;

/* The picture memory from the receiver's socket, or -1. */
static int shm_receive_fd(void) {
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0)
        return -1;
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    memcpy(a.sun_path + 1, SHM_SOCKET_NAME, sizeof SHM_SOCKET_NAME - 1);
    const struct timeval limit = {1, 0};
    (void)setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    int fd = -1;
    char byte;
    struct iovec io = {&byte, 1};
    union {
        struct cmsghdr h;
        char room[CMSG_SPACE(sizeof(int))];
    } c;
    struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof c};
    if (!connect(s, (struct sockaddr *)&a, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + sizeof SHM_SOCKET_NAME)) &&
        recvmsg(s, &m, MSG_CMSG_CLOEXEC) == 1) {
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        if (h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS && h->cmsg_len == CMSG_LEN(sizeof(int)))
            memcpy(&fd, CMSG_DATA(h), sizeof fd);
    }
    close(s);
    return fd;
}

/* Follows the receiver. 1: l->shm is a new mapping. 0: still the same one. -1: nothing to map (yet);
 * an old mapping stays as it is. */
static int shm_attach(const char *path, shm_link *l) {
    struct stat st;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return -1;
    if (fstat(fd, &st) || st.st_size == 0) {
        close(fd);
        return -1;
    }
    if (l->shm && st.st_ino == l->st.st_ino && st.st_dev == l->st.st_dev) {
        close(fd);
        return 0;
    }
    const int in_file = st.st_size >= (off_t)sizeof(sdr_shm3_t);
    int mem = in_file ? fd : shm_receive_fd();
    void *m = mem >= 0 ? mmap(NULL, sizeof(sdr_shm3_t), PROT_READ, MAP_SHARED, mem, 0) : MAP_FAILED;
    if (!in_file && mem >= 0)
        close(mem);
    if (m == MAP_FAILED) {
        close(fd);
        return -1;
    }
    if (l->shm) {
        munmap(l->shm, sizeof(sdr_shm3_t));
        close(l->fd);
    }
    l->shm = m;
    l->fd = fd;
    l->st = st;
    return 1;
}

#endif
