/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host-test shim for <sys/file.h>, used only by test_n3_dvr.c (-I test_shim).
 * MinGW has no flock(); the test sends flock() to an in-memory fake, so only the
 * LOCK_* constants are needed there. Every other host uses the system header. */
#ifndef N3_TEST_SHIM_SYS_FILE_H
#define N3_TEST_SHIM_SYS_FILE_H
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#ifndef LOCK_SH
#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8
#endif
#else
#include_next <sys/file.h>
#endif
#endif
