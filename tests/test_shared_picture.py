# SPDX-License-Identifier: GPL-3.0-or-later
"""The decoded picture is shared through memory, and Start Analog answers the press."""

from __future__ import annotations

import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"


def _source(name: str) -> str:
    return (ROOT / name).read_text(encoding="utf-8")


def _function(src: str, name: str) -> str:
    start = re.search(rf"^(?:static )?[\w ]+\**{name}\([^;{{]*\)\s*\{{", src, re.M)
    assert start, name
    return src[start.start():src.index("\n}", start.start()) + 2]


# ---------------------------------------------------------------- the picture's memory

def test_the_picture_is_kept_in_memory_not_in_a_file() -> None:
    """Every freeze of the 2026-12-16 session was one 74-104 ms write to the file on /data."""
    daemon = _source("s2_sdr_daemon_n3.c")
    share = _function(daemon, "shm_share_start")
    assert '"/dev/ashmem"' in share and "ASHMEM_SET_SIZE" in share
    # readers get a view they cannot write to, and programs the daemon starts inherit neither end
    assert share.index("sys_mmap(") < share.index("ASHMEM_SET_PROT_MASK") < share.index("SYS_bind")
    assert share.count("O_CLOEXEC") >= 2
    ensure = _function(daemon, "shm_ensure_mapped")
    assert "g_shm_mem ? g_shm_mem : shm_map_file()" in ensure
    # the file only says that the memory is ready, so it comes last
    assert ensure.index("&g_shm->magic, SDR_SHM3_MAGIC") < ensure.index("PATH_SHM_BIN")
    main = daemon[daemon.index("    lock_hot_memory();\n"):]
    assert "shm_share_start();" in daemon[:daemon.index(main)][-400:]


def test_without_shared_memory_the_file_is_used_as_before() -> None:
    daemon = _source("s2_sdr_daemon_n3.c")
    assert "sys_ftruncate(" in _function(daemon, "shm_map_file")
    assert "MAP_SHARED" in _function(daemon, "shm_map_file")
    close = _function(daemon, "shm_close_digital")
    assert "if (g_shm != g_shm_mem) sys_munmap(" in close   # the memory lives as long as the daemon
    attach = _function(_source("n3_shm.h"), "shm_attach")
    assert "st.st_size >= (off_t)sizeof(sdr_shm3_t)" in attach


def test_both_sides_use_the_same_name() -> None:
    names = [re.search(r'#define SHM_SOCKET_NAME\s+"([^"]+)"', _source(f)) for f in ("s2_sdr_daemon_n3.c", "n3_shm.h")]
    assert all(names) and names[0].group(1) == names[1].group(1)  # type: ignore[union-attr]


def test_a_restarted_receiver_is_always_noticed() -> None:
    """The small file's inode number is free again once nobody holds the file: the link keeps it open."""
    attach = _function(_source("n3_shm.h"), "shm_attach")
    assert "st.st_ino == l->st.st_ino" in attach
    assert attach.rstrip().endswith("}") and "l->fd = fd;" in attach
    for user in ("n3_analog_disp.c", "n3_avc.h"):
        src = _source(user)
        assert "shm_attach(" in src, user
        assert "PROT_READ, MAP_SHARED" not in src, user


# ---------------------------------------------------------------- Start Analog

MENU_HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
static int writes, captions, notes; static char last[96], caption[96];
static char button[8], other[8];
static const void *g_vmt_item = "vmt";
static void *cast(void *o, const void *v) { return v == g_vmt_item && o == (void *)button ? o : NULL; }
static void set_caption(void *o, void *s) { if (o == (void *)button) captions++; snprintf(caption, sizeof caption, "%s", (char *)s); }
static void *str(const char *s) { return (void *)s; }
static void *(*g_ew_str)(const char *) = str;
static void *(*g_ew_cast)(void *, const void *) = cast;
static void (*g_set_caption)(void *, void *) = set_caption;
static const char k_bands[5] = { 'R', 'F', 'E', 'B', 'A' };
static const uint16_t k_freqs[5][8] = { [4] = { 5865 } };
static int g_sel_band = 4, g_sel_ch = 0;
static long now_s = 1000;
static int fake_clock(int id, struct timespec *t) { (void)id; t->tv_sec = now_s; t->tv_nsec = 0; return 0; }
#define clock_gettime fake_clock
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#endif
static void mlog(const char *m) { (void)m; notes++; }
static void write_trigger(const char *c) { writes++; snprintf(last, sizeof last, "%s", c); }
@CODE@
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main(void)
{
@MAIN@
    return 0;
}
"""

START_PRESSES = r"""
    start_analog(NULL, button);
    CHECK(writes == 1 && !strcmp(last, "start A 1 5865\n"));
    CHECK(captions == 1 && !strcmp(caption, "Starting Analog..."));
    now_s += 3;                       /* pressed again, because nothing seemed to happen */
    start_analog(NULL, button);
    start_test(NULL, button);
    CHECK(writes == 1);
    now_s += 30;                      /* the start did not work out: the button works again */
    start_analog(NULL, other);        /* not a button: nothing to write on */
    CHECK(writes == 2 && captions == 1);
    now_s += 30;
    g_set_caption = NULL;
    start_analog(NULL, button);
    CHECK(writes == 3);
    now_s += 30;
    start_analog(NULL, NULL);
    CHECK(writes == 4);
"""


def run_menu_buttons(tmp_path: Path, main: str) -> None:
    """Compile the two buttons of mod_n3_menu.c against stand-ins and run the statements in main."""
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    src = _source("mod_n3_menu.c")
    code = "\n".join([*re.findall(r"^#define \w+_AGAIN_SEC .*$", src, re.M),
                      *(_function(src, f) for f in ("press_taken", "start_analog", "start_test"))])
    (tmp_path / "t.c").write_text(MENU_HARNESS.replace("@CODE@", code).replace("@MAIN@", main), encoding="utf-8")
    subprocess.run([compiler, "-O1", "-Wall", "-Wextra", "-Werror", tmp_path / "t.c", "-o", tmp_path / "t.exe"],
                   check=True, timeout=90)
    out = subprocess.run([tmp_path / "t.exe"], capture_output=True, text=True, timeout=30)
    assert out.returncode == 0, out.stdout


def test_start_answers_the_press_and_counts_once(tmp_path: Path) -> None:
    run_menu_buttons(tmp_path, START_PRESSES)


def test_the_label_is_optional() -> None:
    src = _source("mod_n3_menu.c")
    for sym in ("EwCastObject", "MxBindableMenuItem__OnSetCaption", "__vmt_MxBindableMenuItem"):
        assert f'dlsym(RTLD_DEFAULT, "{sym}")' in src, sym
    needed = src[src.index("if (!g_ew_new_obj"):src.index("Missing Embedded Wizard")]
    assert "g_ew_cast" not in needed and "g_set_caption" not in needed
