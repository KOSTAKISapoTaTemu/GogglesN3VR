/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host execution test of the recorder and guard state machines in n3_dvr.h
 * (issue #29 item 2). The real header is compiled, not a copy of it.
 *
 * Every OS call n3_dvr.h makes for these paths goes through a function-like
 * macro to a deterministic test double, so the same code runs with MinGW gcc on
 * Windows and with gcc/clang + ASan/UBSan on Linux, with nothing skipped:
 *   - files under DVR_DIR (avc.status, avc.request, dvr.request, analog-on,
 *     analog-ack, guard_handoff) live in an in-memory file system with inodes,
 *     mtimes and shared flock counts;
 *   - now_us() and time() read one fake clock that only the test advances;
 *   - posix_spawn / waitpid / kill drive a fake MP4 worker that can exit, crash,
 *     hang, ignore SIGTERM or honour it;
 *   - pthread_create is refused, so the DVR service runs its existing no-thread
 *     fallback (svc_post runs the work inline, dvr_poll collects it next poll).
 * Nothing from AnalG3N is included (n3_dvr.h -> n3_avc.h, n3_play.h, n3_mp4.h,
 * n3_mjdec.h). Built and run by tests/test_wave3_dvr.py and test_analog_native.py
 * with -I test_shim (a <sys/file.h> for MinGW) and -I ../pc-display/include. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#else
#include <spawn.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#endif

/* ---- What MinGW lacks. Only names; every call goes to a double below. ---- */
#ifdef _WIN32
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif
#ifndef AT_FDCWD
#define AT_FDCWD (-100)
#endif
#ifndef AT_SYMLINK_NOFOLLOW
#define AT_SYMLINK_NOFOLLOW 0x100
#endif
#ifndef SIGKILL
#define SIGKILL 9
#endif
#ifndef WNOHANG
#define WNOHANG 1
#endif
#ifndef WIFEXITED
#define WIFEXITED(s) (((s) & 0x7f) == 0)
#endif
#ifndef WEXITSTATUS
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#endif
#ifndef PRIO_PROCESS
#define PRIO_PROCESS 0
#endif
#ifndef SYS_gettid
#define SYS_gettid 0
#endif
#define id_t unsigned
#ifndef CPU_ZERO
typedef struct {
    unsigned long bits;
} cpu_set_t;
#define CPU_ZERO(s) ((s)->bits = 0)
#define CPU_SET(i, s) ((s)->bits |= 1ul << (i))
#endif
#endif
#ifndef SCHED_OTHER
#define SCHED_OTHER 0
#endif
#ifndef SCHED_FIFO
#define SCHED_FIFO 1
#endif

#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

/* ---- Clock: monotonic microseconds and wall seconds move together, unless the
 * test steps the wall clock (wall_offset: NTP, the RTC set late in boot) ---- */
#define WALL_BASE 1800000000LL
static uint64_t mono_us;
static long long wall_offset;
static uint64_t now_us(void) {
    return mono_us;
}
static time_t fake_time(time_t *t) {
    time_t v = (time_t)(WALL_BASE + wall_offset + (long long)(mono_us / 1000000u));
    if (t)
        *t = v;
    return v;
}
static void advance_ms(unsigned ms) {
    mono_us += (uint64_t)ms * 1000u;
}

/* ---- In-memory file system for DVR_DIR ---- */
#define TEST_DVR_DIR "/data/local/tmp/odji/"
enum { NODES = 256, NAMES = 16, FDS = 16, FD_BASE = 1000 };
static struct {
    int used, locks;
    unsigned ino;
    time_t mtime;
    size_t len;
    char data[512];
} node[NODES];
static struct {
    char path[96];
    int node; /* -1: no such name */
} name[NAMES];
static struct {
    int node, locked;
    size_t pos;
} fdt[FDS];
static unsigned next_ino;
static int flock_refused; /* another process holds LOCK_EX */

static void fs_reset(void) {
    memset(node, 0, sizeof node);
    memset(name, 0, sizeof name);
    memset(fdt, 0, sizeof fdt);
    for (int i = 0; i < NAMES; i++)
        name[i].node = -1;
    for (int i = 0; i < FDS; i++)
        fdt[i].node = -1;
    next_ino = 100;
    flock_refused = 0;
}
static int fs_ours(const char *path) {
    return path && !strncmp(path, TEST_DVR_DIR, sizeof TEST_DVR_DIR - 1);
}
static int fs_find(const char *path) {
    for (int i = 0; i < NAMES; i++)
        if (name[i].node >= 0 && !strcmp(name[i].path, path))
            return i;
    return -1;
}
static int fs_node(const char *path) {
    int i = fs_find(path);
    return i < 0 ? -1 : name[i].node;
}
static int fs_create(const char *path) {
    int n = -1;
    for (int i = 0; i < NODES && n < 0; i++)
        if (!node[i].used)
            n = i;
    CHECK(n >= 0);
    memset(&node[n], 0, sizeof node[n]);
    node[n].used = 1;
    node[n].ino = ++next_ino;
    node[n].mtime = fake_time(NULL);
    for (int i = 0; i < NAMES; i++)
        if (name[i].node < 0) {
            snprintf(name[i].path, sizeof name[i].path, "%s", path);
            name[i].node = n;
            return n;
        }
    CHECK(0);
    return -1;
}
static int fd_slot(int fd) {
    int i = fd - FD_BASE;
    return i >= 0 && i < FDS && fdt[i].node >= 0 ? i : -1;
}
static void fs_fill(int n, struct stat *st) {
    memset(st, 0, sizeof *st);
    st->st_mode = S_IFREG | 0600;
    st->st_ino = node[n].ino;
    st->st_dev = 1;
    st->st_size = node[n].len;
    st->st_mtime = node[n].mtime;
}

static int fake_open(const char *path, int flags, ...) {
    if (!fs_ours(path)) {
        errno = ENOENT;
        return -1;
    }
    int n = fs_node(path);
    if (n < 0) {
        if (!(flags & O_CREAT)) {
            errno = ENOENT;
            return -1;
        }
        n = fs_create(path);
    } else if (flags & O_TRUNC) {
        memset(node[n].data, 0, sizeof node[n].data);
        node[n].len = 0;
        node[n].mtime = fake_time(NULL);
    }
    for (int i = 0; i < FDS; i++)
        if (fdt[i].node < 0) {
            fdt[i].node = n;
            fdt[i].locked = 0;
            fdt[i].pos = 0;
            return FD_BASE + i;
        }
    errno = EMFILE;
    return -1;
}
static ssize_t fake_read(int fd, void *buf, size_t cap) {
    int i = fd_slot(fd);
    if (i < 0) {
        errno = EBADF;
        return -1;
    }
    size_t len = node[fdt[i].node].len, at = fdt[i].pos < len ? fdt[i].pos : len;
    size_t n = len - at < cap ? len - at : cap;
    memcpy(buf, node[fdt[i].node].data + at, n);
    fdt[i].pos = at + n;
    return (ssize_t)n;
}
static int fake_close(int fd) {
    int i = fd_slot(fd);
    if (i < 0) {
        errno = EBADF;
        return -1;
    }
    if (fdt[i].locked)
        node[fdt[i].node].locks--;
    fdt[i].node = -1;
    fdt[i].locked = 0;
    return 0;
}
static int fake_fstat(int fd, struct stat *st) {
    int i = fd_slot(fd);
    if (i < 0) {
        errno = EBADF;
        return -1;
    }
    fs_fill(fdt[i].node, st);
    return 0;
}
static int fake_stat(const char *path, struct stat *st) {
    int n = fs_ours(path) ? fs_node(path) : -1;
    if (n < 0) {
        errno = ENOENT;
        return -1;
    }
    fs_fill(n, st);
    return 0;
}
static int fake_unlink(const char *path) {
    int i = fs_ours(path) ? fs_find(path) : -1;
    if (i < 0) {
        errno = ENOENT;
        return -1;
    }
    name[i].node = -1; /* the inode lives on while an fd holds it */
    name[i].path[0] = 0;
    return 0;
}
static int fake_access(const char *path, int mode) {
    (void)mode;
    if (fs_ours(path) && fs_node(path) >= 0)
        return 0;
    errno = ENOENT;
    return -1;
}
static int fake_utimensat(int dir, const char *path, const void *times, int flags) {
    (void)dir;
    (void)flags;
    CHECK(times == NULL); /* "now" */
    int n = fs_ours(path) ? fs_node(path) : -1;
    if (n < 0) {
        errno = ENOENT;
        return -1;
    }
    node[n].mtime = fake_time(NULL);
    return 0;
}
static int fake_flock(int fd, int op) {
    int i = fd_slot(fd);
    if (i < 0) {
        errno = EBADF;
        return -1;
    }
    if (op & LOCK_UN) {
        if (fdt[i].locked)
            node[fdt[i].node].locks--;
        fdt[i].locked = 0;
        return 0;
    }
    CHECK((op & LOCK_SH) && (op & LOCK_NB)); /* never blocks the display thread */
    if (flock_refused) {
        errno = EAGAIN;
        return -1;
    }
    if (!fdt[i].locked)
        node[fdt[i].node].locks++;
    fdt[i].locked = 1;
    return 0;
}
/* browse() and clip_marked() only: the clip list on the SD is not under test. */
static int fake_openat(int dir, const char *path) {
    (void)dir;
    (void)path;
    errno = ENOENT;
    return -1;
}
static int fake_fstatat(int dir, const char *path, struct stat *st, int flags) {
    (void)dir;
    (void)path;
    (void)st;
    (void)flags;
    errno = ENOENT;
    return -1;
}
static int fake_dirfd(DIR *d) {
    (void)d;
    return -1;
}

/* Test-side views of the file system (leaf names under DVR_DIR). */
static char leaf_path[128];
static const char *P(const char *leaf) {
    snprintf(leaf_path, sizeof leaf_path, TEST_DVR_DIR "%s", leaf);
    return leaf_path;
}
static void fs_write(const char *leaf, const char *text) {
    const char *p = P(leaf);
    int n = fs_node(p);
    if (n < 0)
        n = fs_create(p);
    size_t len = strlen(text);
    CHECK(len < sizeof node[n].data);
    memset(node[n].data, 0, sizeof node[n].data);
    memcpy(node[n].data, text, len);
    node[n].len = len;
    node[n].mtime = fake_time(NULL);
}
static void fs_replace(const char *leaf, const char *text) { /* a new file: new inode */
    (void)fake_unlink(P(leaf));
    fs_write(leaf, text);
}
static int fs_exists(const char *leaf) {
    return fs_node(P(leaf)) >= 0;
}
static time_t fs_mtime(const char *leaf) {
    int n = fs_node(P(leaf));
    CHECK(n >= 0);
    return node[n].mtime;
}
static void fs_touch(const char *leaf) {
    int n = fs_node(P(leaf));
    CHECK(n >= 0);
    node[n].mtime = fake_time(NULL);
}
static int fs_locks(const char *leaf) {
    int n = fs_node(P(leaf));
    return n < 0 ? 0 : node[n].locks;
}
static int fs_total_locks(void) {
    int sum = 0;
    for (int i = 0; i < NODES; i++)
        sum += node[i].locks;
    return sum;
}
static int fs_open_fds(void) {
    int open_fds = 0;
    for (int i = 0; i < FDS; i++)
        open_fds += fdt[i].node >= 0;
    return open_fds;
}

/* ---- The MP4 worker process ---- */
static struct {
    int spawn_error; /* posix_spawn result to give; 0 starts the worker */
    int spawns, refused_threads;
    pid_t pid;
    int alive, reaped, status;
    int honours_term; /* exits on SIGTERM; otherwise only SIGKILL ends it (hung in SD I/O) */
    int terms, kills, stray_signals;
    char path[32], argv[5][24];
} proc;
static pid_t next_pid = 4242;
static void worker_exits(int code) {
    proc.alive = 0;
    proc.status = (code & 0xff) << 8; /* the wait status layout of Linux and bionic */
}
static void worker_dies(int sig) {
    proc.alive = 0;
    proc.status = sig & 0x7f;
}
/* What avc_status() in n3_avc.h writes (avc.status, renamed into place). */
static void worker_status(int active, const char *file, unsigned segment, const char *state) {
    char text[512];
    snprintf(text, sizeof text, "recording=%d\ndvr_frames=%u\ndvr_file=%s\nsegment=%u\nstate=%s\n", active,
             segment * 1000u, file, segment, state);
    fs_write("avc.status", text);
}
static int fake_posix_spawn(pid_t *pid, const char *path, const void *actions, const void *attr,
                            char *const argv[], char *const envp[]) {
    (void)actions;
    (void)attr;
    (void)envp;
    proc.spawns++;
    snprintf(proc.path, sizeof proc.path, "%s", path);
    memset(proc.argv, 0, sizeof proc.argv);
    for (int i = 0; i < 5 && argv[i]; i++)
        snprintf(proc.argv[i], sizeof proc.argv[i], "%s", argv[i]);
    if (proc.spawn_error)
        return proc.spawn_error;
    *pid = proc.pid = next_pid++;
    proc.alive = 1;
    proc.reaped = 0;
    proc.status = 0;
    return 0;
}
static pid_t fake_waitpid(pid_t pid, int *status, int options) {
    CHECK(options == WNOHANG); /* the display thread never blocks on the worker */
    if (pid != proc.pid || proc.reaped) {
        errno = ECHILD;
        return -1;
    }
    if (proc.alive)
        return 0;
    *status = proc.status;
    proc.reaped = 1;
    return pid;
}
static int fake_kill(pid_t pid, int sig) {
    if (pid != proc.pid || proc.reaped) {
        proc.stray_signals++;
        errno = ESRCH;
        return -1;
    }
    if (sig == SIGTERM) {
        proc.terms++;
        if (proc.honours_term && proc.alive)
            worker_dies(SIGTERM);
    } else if (sig == SIGKILL) {
        proc.kills++;
        if (proc.alive)
            worker_dies(SIGKILL);
    } else
        proc.stray_signals++;
    return 0;
}

/* ---- Threads and scheduling ---- */
static int fake_pthread_create(void *thread, const void *attr, void *(*fn)(void *), void *arg) {
    (void)thread;
    (void)attr;
    (void)fn;
    (void)arg;
    proc.refused_threads++;
    return EAGAIN;
}
static int sched_policy = -1;
static int fake_sched_setscheduler(int policy) {
    sched_policy = policy;
    return 0;
}

/* ---- What n3_analog_disp.c provides to n3_dvr.h ---- */
#define CMD_PATH TEST_DVR_DIR "analog.cmd"
static int g_stop;
static int sd_present = 1;
static int sd_card_present(void) {
    return sd_present;
}
enum { MP_CLOSED = 0, MP_MAIN = 1 };
typedef struct {
    int page;
} test_menu;
typedef struct {
    const char *cmd_path;
    int aspect_16_9;
    test_menu menu;
} input_ctl_t;
static char daemon_log[1024]; /* lines sent to the SDR daemon (AVI recorder) */
static void send_analog_cmd(const char *cmd_path, const char *line) {
    CHECK(!strcmp(cmd_path, CMD_PATH));
    size_t n = strlen(daemon_log);
    snprintf(daemon_log + n, sizeof daemon_log - n, "%s", line);
}
static int replay_closes;
static void test_replay_close(void *r) {
    (void)r;
    replay_closes++;
}
char **test_environ;

/* ---- Route n3_dvr.h's OS calls to the doubles ---- */
#undef open
#undef read
#undef close
#undef unlink
#undef access
#undef utimensat
#undef flock
#undef openat
#undef fstatat
#undef dirfd
#undef time
#undef waitpid
#undef kill
#undef posix_spawn
#undef environ
#define open(...) fake_open(__VA_ARGS__)
#define read(fd, buf, n) fake_read(fd, buf, n)
#define close(fd) fake_close(fd)
#define stat(path, st) fake_stat(path, st)
#define fstat(fd, st) fake_fstat(fd, st)
#define unlink(path) fake_unlink(path)
#define access(path, mode) fake_access(path, mode)
#define utimensat(dir, path, times, flags) fake_utimensat(dir, path, times, flags)
#define flock(fd, op) fake_flock(fd, op)
#define openat(dir, path, ...) fake_openat(dir, path)
#define fstatat(dir, path, st, flags) fake_fstatat(dir, path, st, flags)
#define dirfd(d) fake_dirfd(d)
#define time(t) fake_time(t)
#define waitpid(pid, status, options) fake_waitpid(pid, status, options)
#define kill(pid, sig) fake_kill(pid, sig)
#define posix_spawn(...) fake_posix_spawn(__VA_ARGS__)
#define environ test_environ
#define pthread_create(t, a, f, x) fake_pthread_create((void *)(t), (a), (f), (x))
#define pthread_detach(t) ((void)(t), 0)
#define pthread_mutex_lock(m) ((void)(m), 0)
#define pthread_mutex_unlock(m) ((void)(m), 0)
#define pthread_cond_wait(c, m) ((void)(c), (void)(m), 0)
#define pthread_cond_signal(c) ((void)(c), 0)
#define sched_setscheduler(p, policy, sp) ((void)(p), (void)(sp), fake_sched_setscheduler(policy))
#define sched_setaffinity(p, n, set) ((void)(p), (void)(n), (void)(set), 0)
#define setpriority(which, who, prio) ((void)(which), (void)(who), (void)(prio), 0)
#define syscall(n) ((void)(n), 0L)
#define replay_close(r) test_replay_close(r)

#define N3_AVC_TEST
#define N3_REPLAY_TEST
#include "n3_dvr.h"

/* ---- Scenarios ---- */
#define CLIP1 "/mnt/media_rw/sdcard0/DCIM/100MEDIA/N3_0001.mp4"
#define CLIP2 "/mnt/media_rw/sdcard0/DCIM/100MEDIA/N3_0002.mp4"
static input_ctl_t ic;

static void reset(void) {
    fs_reset();
    memset(&proc, 0, sizeof proc);
    mono_us = 5000000000ULL; /* whole seconds, so wall-clock ages are exact */
    wall_offset = 0;
    memset(&status_watch, 0, sizeof status_watch);
    memset(&ack_watch, 0, sizeof ack_watch);
    daemon_log[0] = 0;
    sd_present = 1;
    g_stop = 0;
    replay_closes = 0;
    sched_policy = -1;
    /* n3_dvr.h state, as at renderer start */
    worker = 0;
    fallback = playing = avi_active = avi_error = avi_was = user_stop = term_sent = 0;
    started = guard_check = next_frame = watchdog_at = term_at = 0;
    seen_segment = 0;
    clip_count = selected = 0;
    memset(&player, 0, sizeof player);
    dvr_notice[0] = 0;
    dvr_notice_bad = 0;
    dvr_notice_until = 0;
    atomic_store(&svc.busy, 0);
    atomic_store(&svc.done, 0);
    svc.running = svc.request = svc.kind = svc.open_ok = 0;
    svc.spawn_pid = 0;
    guard_on = 0;
    lease_lock_fd = -1;
    memset(&ic, 0, sizeof ic);
    ic.cmd_path = CMD_PATH;
    ic.aspect_16_9 = 1;
    ic.menu.page = MP_MAIN;
}
static void command(const char *text) { /* what n3_menu / the PC writes to dvr.request */
    fs_write("dvr.request", text);
}
static void poll_after(unsigned ms) {
    advance_ms(ms);
    dvr_poll(&ic);
}
static const char *notice(void) {
    const char *t = dvr_notice_text();
    return t ? t : "";
}
static int count_sent(const char *line) {
    int n = 0;
    for (const char *p = daemon_log; (p = strstr(p, line)); p += strlen(line))
        n++;
    return n;
}
/* Ask for an MP4 recording through dvr.request and collect the worker. */
static void start_mp4(const char *how, const char *aspect, const char *osd) {
    command(how);
    dvr_poll(&ic);
    CHECK(!fs_exists("dvr.request") && fs_exists("avc.request"));
    CHECK(proc.spawns == 1 && worker == 0 && svc_busy() && svc.kind == SVC_SPAWN && fallback == 1);
    CHECK(proc.refused_threads >= 1 && svc.running < 0); /* inline service fallback */
    CHECK(!strcmp(clip_text(), "Stop recording first"));
    CHECK(!strcmp(proc.path, "/proc/self/exe") && !strcmp(proc.argv[0], "n3_avc") &&
          !strcmp(proc.argv[1], "--avc") && !strcmp(proc.argv[2], aspect) && !strcmp(proc.argv[3], osd) &&
          !proc.argv[4][0]);
    CHECK(daemon_log[0] == 0); /* no AVI */
    poll_after(10);
    CHECK(worker == proc.pid && !svc_busy() && watchdog_at == started + 1000000ULL);
}

static void test_watchdog_rule_and_status_parser(void) {
    CHECK(!avc_watchdog_due(1, AVC_STATUS_STALE_S * 1000000ULL, 0) &&
          avc_watchdog_due(1, AVC_STATUS_STALE_S * 1000000ULL + 1, 0));
    CHECK(!avc_watchdog_due(0, 0, AVC_FIRST_STATUS_US) && avc_watchdog_due(0, 0, AVC_FIRST_STATUS_US + 1));
    CHECK(!avc_watchdog_due(1, 0, 3600000000ULL)); /* a fresh heartbeat counts, not the run time */
    char state[48] = "", file[40] = "";
    unsigned segment = 7;
    CHECK(!avc_status_read(state, sizeof state, &segment, file, sizeof file) && segment == 7);
    worker_status(1, "/mnt/media_rw/sdcard0/DCIM/100MEDIA/N3_0042.mp4", 3, "error:storage full");
    CHECK(avc_status_read(state, sizeof state, &segment, file, sizeof file));
    CHECK(!strcmp(state, "error:storage full") && segment == 3 && !strcmp(file, "N3_0042.mp4"));
    CHECK(fs_open_fds() == 0);
}

static void test_mp4_start_record_rollover_stop(void) {
    start_mp4("start mp4\n", "1", "0");
    worker_status(1, CLIP1, 0, "recording");
    for (int s = 0; s < 20; s++) { /* heartbeat every second */
        advance_ms(1000);
        worker_status(1, CLIP1, 0, "recording");
        dvr_poll(&ic);
    }
    CHECK(worker == proc.pid && !term_sent && proc.terms == 0 && proc.kills == 0 && !notice()[0]);
    /* Rollover to the next file is shown once. */
    advance_ms(1000);
    worker_status(1, CLIP2, 1, "rollover");
    dvr_poll(&ic);
    CHECK(!strcmp(notice(), "New file N3_0002.mp4") && !dvr_notice_bad && seen_segment == 1);
    for (int s = 0; s < 5; s++) {
        advance_ms(1000);
        worker_status(1, CLIP2, 1, "recording");
        dvr_poll(&ic);
    }
    CHECK(!notice()[0]); /* shown for 4 s, not repeated */
    /* The pilot stops: the request goes, the worker finishes the file and exits 0. */
    command("stop\n");
    poll_after(100);
    CHECK(user_stop && !fallback && !fs_exists("avc.request") && !fs_exists("dvr.request"));
    CHECK(worker == proc.pid && !strcmp(daemon_log, "record-stop\n"));
    worker_status(0, CLIP2, 1, "saved");
    worker_exits(0);
    poll_after(100);
    CHECK(worker == 0 && proc.reaped);
    CHECK(!strcmp(notice(), "Saved N3_0002.mp4") && !dvr_notice_bad);
    CHECK(!count_sent("record-start\n") && proc.terms == 0 && proc.kills == 0 && proc.spawns == 1);
    CHECK(clip_text() == NULL); /* nothing to explain: the page lists the clips or says none yet */
    poll_after(3000);
    CHECK(proc.stray_signals == 0 && proc.spawns == 1 && fs_open_fds() == 0);
}

static void test_worker_crash_falls_back_to_avi(void) {
    start_mp4("start mp4\n", "1", "0");
    for (int s = 0; s < 3; s++) {
        advance_ms(1000);
        worker_status(1, CLIP1, 0, "recording");
        dvr_poll(&ic);
    }
    worker_dies(SIGSEGV); /* avc.status still says state=recording */
    poll_after(500);
    CHECK(worker == 0 && proc.reaped && !fs_exists("avc.status") && !fs_exists("avc.request"));
    CHECK(!strcmp(notice(), "Recording stopped, now AVI") && dvr_notice_bad);
    CHECK(!strcmp(daemon_log, "record-start\n") && proc.terms == 0 && proc.kills == 0);
    /* The daemon records AVI (the display thread mirrors it from shared memory). */
    avi_active = 1;
    poll_after(100);
    CHECK(avi_was == 1 && !strcmp(clip_text(), "Stop recording first"));
    command("start mp4\n"); /* nothing else starts while AVI runs */
    poll_after(100);
    CHECK(proc.spawns == 1 && count_sent("record-start\n") == 1 && !fs_exists("dvr.request"));
    /* The AVI recorder fails on its own: the pilot sees it. */
    avi_active = 0;
    avi_error = 1;
    poll_after(100);
    CHECK(!strcmp(notice(), "Recording failed") && dvr_notice_bad && avi_was == 0);
}

static void test_worker_failure_causes(void) {
    static const struct {
        int code, sig;
        const char *state, *shown;
        int avi;
    } cases[] = {
        {1, 0, "error:storage", "Recording failed: storage, now AVI", 1},
        {1, 0, "error:encoder", "Recording failed: encoder, now AVI", 1},
        {1, 0, "error:no access", "Restart the goggles to record", 0}, /* AVI would be refused too */
        {0, 0, "error:storage full", "Recording stopped: storage full", 0},
        {0, SIGSEGV, "recording", "Recording stopped, now AVI", 1},
        {0, SIGKILL, "recording", "Recording stopped, now AVI", 1}, /* kill -9 by someone else */
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        reset();
        start_mp4("start mp4\n", "1", "0");
        advance_ms(1000);
        worker_status(1, CLIP1, 0, "recording");
        dvr_poll(&ic);
        worker_status(0, CLIP1, 0, cases[i].state);
        if (cases[i].sig)
            worker_dies(cases[i].sig);
        else
            worker_exits(cases[i].code);
        poll_after(300);
        if (strcmp(notice(), cases[i].shown)) {
            fprintf(stderr, "case %u: notice '%s', expected '%s'\n", i, notice(), cases[i].shown);
            CHECK(0);
        }
        CHECK(worker == 0 && dvr_notice_bad && count_sent("record-start\n") == cases[i].avi);
        CHECK(!fs_exists("avc.request") && fs_exists("avc.status") == (!cases[i].sig && !cases[i].code));
        CHECK(proc.terms == 0 && proc.kills == 0);
    }
}

static void test_spawn_failure_records_avi(void) {
    proc.spawn_error = EAGAIN;
    command("start mp4\n");
    dvr_poll(&ic);
    CHECK(proc.spawns == 1 && svc_busy() && worker == 0 && daemon_log[0] == 0);
    poll_after(10);
    CHECK(worker == 0 && !svc_busy() && !fs_exists("avc.request"));
    CHECK(!strcmp(notice(), "MP4 failed, recording AVI") && !strcmp(daemon_log, "record-start\n"));
}

static void test_stop_while_the_worker_spawns(void) {
    command("start mp4\n");
    dvr_poll(&ic);
    CHECK(proc.spawns == 1 && svc_busy() && worker == 0);
    record_control(&ic, 0, 0); /* stopped before the spawn result is collected */
    CHECK(user_stop && !fs_exists("avc.request") && !strcmp(daemon_log, "record-stop\n"));
    poll_after(10);
    CHECK(worker == proc.pid && !svc_busy()); /* adopted only so it can be reaped */
    worker_status(0, CLIP1, 0, "stopped");
    worker_exits(0);
    poll_after(200);
    CHECK(worker == 0 && proc.reaped && !count_sent("record-start\n") && proc.terms == 0);
}

static void test_user_stop_then_crash_is_not_restarted(void) {
    start_mp4("start mp4\n", "1", "0");
    command("stop\n");
    poll_after(200);
    worker_dies(SIGSEGV);
    poll_after(200);
    CHECK(worker == 0 && !strcmp(notice(), "Recording stopped") && !count_sent("record-start\n"));
}

static void test_frozen_worker_is_killed_and_falls_back_to_avi(void) {
    ic.aspect_16_9 = 0;
    start_mp4("start mp4-osd\n", "0", "1");
    worker_status(1, CLIP1, 0, "recording"); /* one heartbeat, then it hangs in SD I/O */
    int term_k = 0, kill_k = 0, k;
    for (k = 1; k <= 30 && worker; k++) {
        advance_ms(1000);
        dvr_poll(&ic);
        if (proc.terms && !term_k) {
            term_k = k;
            CHECK(term_sent && !strcmp(notice(), "Recording stalled, restarting") && dvr_notice_bad);
            CHECK(!count_sent("record-start\n"));
        }
        if (proc.kills && !kill_k)
            kill_k = k;
    }
    /* The heartbeat is first seen at the first 1 s check; 7 s later it has kept its mtime
     * for more than 6 s of monotonic time. */
    CHECK(term_k == AVC_STATUS_STALE_S + 2);
    CHECK(kill_k == term_k + 4);             /* SIGTERM ignored: SIGKILL once more than 3 s passed */
    CHECK(proc.terms == 1 && proc.kills == 1 && proc.stray_signals == 0);
    CHECK(worker == 0 && proc.reaped && k - 1 == kill_k + 1);
    CHECK(!strcmp(notice(), "Recording stalled, now AVI") && dvr_notice_bad);
    CHECK(count_sent("record-start\n") == 1 && !fs_exists("avc.status") && !fs_exists("avc.request"));
}

static void test_silent_worker_is_stopped_after_the_first_status_wait(void) {
    proc.honours_term = 1;
    start_mp4("start mp4\n", "1", "0");
    int term_k = 0, k;
    for (k = 1; k <= 30 && worker; k++) { /* never writes avc.status (encoder start hangs) */
        advance_ms(1000);
        dvr_poll(&ic);
        if (proc.terms && !term_k)
            term_k = k;
    }
    CHECK(term_k == (int)(AVC_FIRST_STATUS_US / 1000000ULL) + 1); /* more than 8 s without a first status */
    CHECK(proc.kills == 0 && worker == 0 && k - 1 == term_k + 1);
    CHECK(!strcmp(notice(), "Recording stalled, now AVI") && count_sent("record-start\n") == 1);
}

static void test_capture_gap_up_to_the_limit_is_tolerated(void) {
    start_mp4("start mp4\n", "1", "0");
    worker_status(1, CLIP1, 0, "recording");
    for (int k = 1; k <= AVC_STATUS_STALE_S; k++) { /* 6 s without a fresh heartbeat */
        advance_ms(1000);
        dvr_poll(&ic);
    }
    CHECK(proc.terms == 0);
    for (int k = 0; k < 15; k++) { /* the heartbeat returns just in time */
        advance_ms(1000);
        worker_status(1, CLIP1, 0, "recording");
        dvr_poll(&ic);
    }
    CHECK(proc.terms == 0 && proc.kills == 0 && worker == proc.pid && !term_sent);
}

static void test_no_sd_card_and_avi_mode(void) {
    sd_present = 0;
    command("start mp4\n");
    dvr_poll(&ic);
    CHECK(!strcmp(notice(), "No SD card, not recording") && dvr_notice_bad);
    CHECK(proc.spawns == 0 && !fs_exists("avc.request") && !fs_exists("dvr.request") && !daemon_log[0]);
    sd_present = 1;
    command("start avi\n");
    poll_after(100);
    CHECK(proc.spawns == 0 && !strcmp(daemon_log, "record-start\n"));
    avi_active = 1;
    poll_after(100);
    command("toggle\n");
    poll_after(100);
    CHECK(user_stop && !strcmp(daemon_log, "record-start\nrecord-stop\n"));
    uint64_t until = dvr_notice_until;
    avi_active = 0; /* stopped as asked: no notice */
    poll_after(100);
    CHECK(avi_was == 0 && dvr_notice_until == until);
}

static void test_replay_open_failure_and_busy_service(void) {
    /* the clips page: up to 3 around the selected one, which stays in the middle when it can */
    static const struct { unsigned count, selected, n, start; } win[] = {
        { 0, 0, 0, 0 }, { 1, 0, 1, 0 }, { 2, 0, 2, 0 }, { 2, 1, 2, 0 }, { 5, 0, 3, 0 }, { 5, 2, 3, 1 },
        { 5, 4, 3, 2 }, { 5, 3, 3, 2 }, { 3, 2, 3, 0 }, { 128, 127, 3, 125 },
    };
    for (unsigned i = 0; i < sizeof win / sizeof win[0]; i++) {
        unsigned start = 99;
        CHECK(clip_window_of(win[i].count, win[i].selected, &start) == win[i].n && start == win[i].start);
    }
    unsigned start = 99;
    CHECK(clip_window_of(2, 7, &start) == 2 && start == 0); /* a stale selected never leaves the list */

    clip_count = 1;
    selected = 0;
    snprintf(clips[0].path, sizeof clips[0].path, "%s", "/mnt/media_rw/sdcard0/DCIM/100MEDIA/N3_0007.mp4");
    const char *names[3] = { NULL, NULL, NULL };
    int pick = 9;
    CHECK(clip_text() == NULL && clip_window(names, &pick) == 1 && !strcmp(names[0], "N3_0007.mp4") && pick == 0);
    start_replay(&ic);
    CHECK(svc_busy() && svc.kind == SVC_OPEN && !strcmp(clip_text(), "Opening..."));
    CHECK(clip_window(names, &pick) == 0); /* no names while the service works */
    {
        /* five clips, newest first: the window follows the selected one */
        const unsigned keep_count = clip_count, keep_sel = selected;
        const int keep_busy = atomic_load(&svc.busy);
        atomic_store(&svc.busy, 0);
        clip_count = 5;
        for (int i = 0; i < 5; i++) snprintf(clips[i].path, sizeof clips[i].path, "/sd/DJI_%04d.MP4", 9 - i);
        selected = 4;
        CHECK(clip_window(names, &pick) == 3 && !strcmp(names[0], "DJI_0007.MP4") && !strcmp(names[2], "DJI_0005.MP4") && pick == 2);
        selected = 0;
        CHECK(clip_window(names, &pick) == 3 && !strcmp(names[0], "DJI_0009.MP4") && pick == 0);
        clip_count = keep_count;
        selected = keep_sel;
        snprintf(clips[0].path, sizeof clips[0].path, "%s", "/mnt/media_rw/sdcard0/DCIM/100MEDIA/N3_0007.mp4");
        atomic_store(&svc.busy, keep_busy);
    }
    record_control(&ic, 1, 3); /* nothing starts while the service works */
    CHECK(proc.spawns == 0 && !fs_exists("avc.request") && !daemon_log[0]);
    dvr_poll(&ic);
    CHECK(!svc_busy() && !playing && replay_closes == 1 && sched_policy == SCHED_FIFO);
    CHECK(!strcmp(notice(), "Clip can't be opened") && dvr_notice_bad && ic.menu.page == MP_MAIN);
}

/* ---- UI guard lease (guard_alive) ---- */
static void guard_attach(const char *token) {
    fs_write("analog-on", token);
    fs_write("analog-ack", token);
    advance_ms(500);
    CHECK(guard_alive() == 1 && guard_on && lease_lock_fd >= 0 && fs_locks("analog-on") == 1);
}

static void test_guard_attach_refresh_and_loss(void) {
    CHECK(guard_alive() == 1 && !guard_on && lease_lock_fd < 0); /* legacy session: no lease */
    fs_write("analog-on", "lease-1\n");
    advance_ms(500);
    CHECK(guard_alive() == 1 && !guard_on); /* lease without an answer */
    fs_write("analog-ack", "lease-0\n");
    advance_ms(500);
    CHECK(guard_alive() == 1 && !guard_on); /* an answer to another lease */
    fs_write("analog-ack", "lease-1\n");
    advance_ms(100);
    CHECK(guard_alive() == 1 && !guard_on); /* checked every 0.5 s only */
    time_t leased = fs_mtime("analog-on");
    advance_ms(400);
    CHECK(guard_alive() == 1 && guard_on);
    CHECK(lease_lock_fd >= 0 && fs_locks("analog-on") == 1 && fs_open_fds() == 1);
    CHECK(fs_mtime("analog-on") > leased); /* the renderer keeps the lease fresh */
    for (int i = 0; i < 20; i++) {         /* the menu answers: guarded, lock taken once */
        advance_ms(500);
        fs_touch("analog-ack");
        CHECK(guard_alive() == 1);
    }
    CHECK(fs_locks("analog-on") == 1 && fs_total_locks() == 1 && fs_open_fds() == 1);
    CHECK(fs_mtime("analog-on") == fake_time(NULL));
    /* The menu stops answering: lost once the answer kept its mtime for more than 3 s
     * of monotonic time (the 0.5 s check period rounds that up to 3.5 s). */
    const uint64_t acked_us = ack_watch.changed_us;
    int alive;
    do {
        advance_ms(500);
        alive = guard_alive();
        CHECK(!alive || mono_us - acked_us <= GUARD_ACK_STALE_US);
    } while (alive);
    CHECK(ack_watch.changed_us == acked_us && mono_us - acked_us == GUARD_ACK_STALE_US + 500000);
    CHECK(guard_alive() == 1); /* inside the 0.5 s period the last verdict is not repeated... */
    advance_ms(500);
    CHECK(guard_alive() == 0); /* ...but the next check finds it still lost */
}

static void test_guard_lost_without_ack_or_lease(void) {
    guard_attach("lease-2\n");
    (void)fake_unlink(P("analog-ack")); /* the menu went away */
    advance_ms(500);
    CHECK(guard_alive() == 0);
    reset();
    guard_attach("lease-3\n");
    (void)fake_unlink(P("analog-on")); /* the lease can't be refreshed any more */
    advance_ms(500);
    fs_touch("analog-ack");
    CHECK(guard_alive() == 0);
    CHECK(lease_lock_fd < 0 && fs_total_locks() == 0 && fs_open_fds() == 0);
}

static void test_guard_handoff_for_sparrow2_reset(void) {
    guard_attach("lease-4\n");
    fs_write("guard_handoff", "");
    advance_ms(500);
    CHECK(guard_alive() == 1 && !guard_on && lease_lock_fd < 0);
    CHECK(fs_total_locks() == 0 && fs_open_fds() == 0); /* the menu guard may bring the UI back */
    for (int i = 0; i < 12; i++) {                      /* UI down for the reset: a stale ack is expected */
        advance_ms(500);
        CHECK(guard_alive() == 1 && !guard_on);
    }
    CHECK(fake_time(NULL) - fs_mtime("analog-ack") > 3 && fs_total_locks() == 0);
    /* The launcher brings the UI back with a new lease; the menu answers it. */
    (void)fake_unlink(P("guard_handoff"));
    fs_replace("analog-on", "lease-5\n");
    advance_ms(500);
    CHECK(guard_alive() == 1 && !guard_on); /* the old answer does not match */
    fs_write("analog-ack", "lease-5\n");
    advance_ms(500);
    CHECK(guard_alive() == 1 && guard_on && fs_locks("analog-on") == 1 && fs_total_locks() == 1);
}

static void test_guard_lock_is_best_effort_and_follows_a_new_lease(void) {
    flock_refused = 1; /* without the lock the menu guard goes by the lease mtime */
    fs_write("analog-on", "lease-6\n");
    fs_write("analog-ack", "lease-6\n");
    advance_ms(500);
    CHECK(guard_alive() == 1 && guard_on && lease_lock_fd < 0 && fs_open_fds() == 0);
    flock_refused = 0; /* retried at every check until taken */
    advance_ms(500);
    fs_touch("analog-ack");
    CHECK(guard_alive() == 1 && lease_lock_fd >= 0 && fs_locks("analog-on") == 1);
    fs_replace("analog-on", "lease-6\n"); /* the launcher rewrote the lease: lock the new file */
    advance_ms(500);
    fs_touch("analog-ack");
    CHECK(guard_alive() == 1 && lease_lock_fd >= 0);
    CHECK(fs_locks("analog-on") == 1 && fs_total_locks() == 1 && fs_open_fds() == 1);
}

/* ---- Issue #27: staleness on the monotonic clock, MP4 clip numbers ---- */
static void test_mtime_watch_is_monotonic(void) {
    mtime_watch w;
    mtime_watch_reset(&w, 1000);
    CHECK(mtime_watch_age(&w, 100, 0, 7, 2000) == 0); /* first sighting */
    CHECK(mtime_watch_age(&w, 100, 0, 7, 2000 + GUARD_ACK_STALE_US) == GUARD_ACK_STALE_US);
    CHECK(mtime_watch_age(&w, 100, 0, 7, 2000 + GUARD_ACK_STALE_US + 1) > GUARD_ACK_STALE_US);
    /* Touched after the wall clock jumped an hour ahead: a change, so fresh again. */
    CHECK(mtime_watch_age(&w, 3700, 0, 7, 5000000) == 0);
    /* ...and back by two hours: an earlier mtime is a change as well. */
    CHECK(mtime_watch_age(&w, 3700 - 7200, 0, 7, 6000000) == 0);
    CHECK(mtime_watch_age(&w, 3700 - 7200, 0, 7, 6000000 + AVC_STATUS_STALE_S * 1000000ULL) ==
          AVC_STATUS_STALE_S * 1000000ULL);
    CHECK(avc_watchdog_due(1, mtime_watch_age(&w, 3700 - 7200, 0, 7, 6000001 + AVC_STATUS_STALE_S * 1000000ULL), 0));
    /* Within the same second: nanoseconds or a new inode (renamed into place) count. */
    CHECK(mtime_watch_age(&w, 3700 - 7200, 1, 7, 20000000) == 0);
    CHECK(mtime_watch_age(&w, 3700 - 7200, 1, 8, 21000000) == 0);
    CHECK(mtime_watch_age(&w, 3700 - 7200, 1, 8, 22000000) == 1000000);
    /* A reset (new worker, guard attached) starts over at the next sighting. */
    mtime_watch_reset(&w, 30000000);
    CHECK(mtime_watch_age(&w, 3700 - 7200, 1, 8, 30000500) == 0);
}

static void test_watchdog_ignores_wall_clock_steps(void) {
    proc.honours_term = 1;
    start_mp4("start mp4\n", "1", "0");
    for (int k = 1; k <= 12; k++) { /* healthy worker: a heartbeat every second */
        advance_ms(1000);
        worker_status(1, CLIP1, 0, "recording");
        if (k == 4)
            wall_offset += 3600; /* stepped ahead between the heartbeat and the check */
        dvr_poll(&ic);
        CHECK(proc.terms == 0 && worker == proc.pid && !term_sent);
    }
    /* Stepped back two hours, one more heartbeat, then the worker hangs: by the wall
     * clock that heartbeat never ages past 6 s, yet the watchdog still fires on time. */
    wall_offset -= 7200;
    worker_status(1, CLIP1, 0, "recording");
    int term_k = 0;
    for (int k = 1; k <= 30 && !term_k; k++) {
        advance_ms(1000);
        dvr_poll(&ic);
        if (proc.terms)
            term_k = k;
    }
    CHECK(term_k == AVC_STATUS_STALE_S + 2 && term_sent);
    CHECK(!strcmp(notice(), "Recording stalled, restarting"));
}

static void test_guard_ignores_wall_clock_steps(void) {
    guard_attach("lease-7\n");
    for (int i = 0; i < 16; i++) { /* the menu answers every 0.5 s */
        advance_ms(500);
        fs_touch("analog-ack");
        if (i == 5)
            wall_offset += 3600; /* the ack is now an hour "old" by the wall clock */
        if (i == 11)
            wall_offset -= 7200;
        CHECK(guard_alive() == 1 && guard_on);
    }
    /* Stepped back after the last answer, then the menu stops answering. */
    wall_offset -= 3600;
    int checks = 0, alive;
    do {
        advance_ms(500);
        alive = guard_alive();
    } while (alive && ++checks < 40);
    CHECK(!alive && mono_us - ack_watch.changed_us == GUARD_ACK_STALE_US + 500000);
}

/* What avc_open() does after reading the folder: O_EXCL decides, taken[] stands in for it. */
static int slot_scan(int after_highest, const unsigned char *taken, int *tries) {
    const int first = avc_slot_first(after_highest);
    *tries = 0;
    for (int i = first; i; i = avc_slot_next(first, i)) {
        CHECK(i >= 1 && i <= AVC_SLOT_MAX);
        ++*tries;
        if (!taken[i])
            return i;
    }
    return 0;
}
static void test_clip_numbers_wrap_after_9999(void) {
    static unsigned char taken[AVC_SLOT_MAX + 1];
    int tries;
    CHECK(avc_slot_first(0) == 1 && avc_slot_first(1) == 1 && avc_slot_first(42) == 42);
    CHECK(avc_slot_first(AVC_SLOT_MAX) == AVC_SLOT_MAX && avc_slot_first(AVC_SLOT_MAX + 1) == 1);
    CHECK(avc_slot_next(1, AVC_SLOT_MAX) == 0 && avc_slot_next(5000, AVC_SLOT_MAX) == 1);
    CHECK(avc_slot_next(5000, 4999) == 0 && avc_slot_next(5000, 5000) == 5001);
    /* DJI_9999.MP4 present: the highest number + 1 is 10000, so the search starts at 0001. */
    memset(taken, 0, sizeof taken);
    taken[AVC_SLOT_MAX] = taken[1] = taken[2] = 1;
    CHECK(slot_scan(AVC_SLOT_MAX + 1, taken, &tries) == 3 && tries == 3);
    /* 9000..9999 and 0001..0010 taken: past 9999 the search wraps to the numbers below. */
    memset(taken, 0, sizeof taken);
    for (int i = 9000; i <= AVC_SLOT_MAX; i++)
        taken[i] = 1;
    for (int i = 1; i <= 10; i++)
        taken[i] = 1;
    CHECK(slot_scan(9000, taken, &tries) == 11 && tries == 1000 + 11);
    /* Only one number free, just below where the search starts. */
    memset(taken, 1, sizeof taken);
    taken[4999] = 0;
    CHECK(slot_scan(5000, taken, &tries) == 4999 && tries == AVC_SLOT_MAX);
    /* Every number taken: each one is tried once, then the search ends. */
    taken[4999] = 1;
    CHECK(slot_scan(5000, taken, &tries) == 0 && tries == AVC_SLOT_MAX);
    CHECK(slot_scan(1, taken, &tries) == 0 && tries == AVC_SLOT_MAX);
    /* Unchanged below 9999: the number after the highest one. */
    memset(taken, 0, sizeof taken);
    CHECK(slot_scan(43, taken, &tries) == 43 && tries == 1);
}

#define RUN(fn)                     \
    do {                            \
        reset();                    \
        fn();                       \
        printf("PASS %s\n", #fn);   \
        fflush(stdout);             \
        passed++;                   \
    } while (0)

int main(void) {
    int passed = 0;
    CHECK(!strcmp(DVR_DIR, TEST_DVR_DIR) && !strcmp(AVC_STATUS, TEST_DVR_DIR "avc.status"));
    RUN(test_watchdog_rule_and_status_parser);
    RUN(test_mp4_start_record_rollover_stop);
    RUN(test_worker_crash_falls_back_to_avi);
    RUN(test_worker_failure_causes);
    RUN(test_spawn_failure_records_avi);
    RUN(test_stop_while_the_worker_spawns);
    RUN(test_user_stop_then_crash_is_not_restarted);
    RUN(test_frozen_worker_is_killed_and_falls_back_to_avi);
    RUN(test_silent_worker_is_stopped_after_the_first_status_wait);
    RUN(test_capture_gap_up_to_the_limit_is_tolerated);
    RUN(test_no_sd_card_and_avi_mode);
    RUN(test_replay_open_failure_and_busy_service);
    RUN(test_guard_attach_refresh_and_loss);
    RUN(test_guard_lost_without_ack_or_lease);
    RUN(test_guard_handoff_for_sparrow2_reset);
    RUN(test_guard_lock_is_best_effort_and_follows_a_new_lease);
    RUN(test_mtime_watch_is_monotonic);
    RUN(test_watchdog_ignores_wall_clock_steps);
    RUN(test_guard_ignores_wall_clock_steps);
    RUN(test_clip_numbers_wrap_after_9999);
    printf("n3_dvr: %d scenarios passed\n", passed);
    return 0;
}
