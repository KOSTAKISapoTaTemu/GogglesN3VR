# Analog menu and HUD on the goggles: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the goggles' Analog menus and status line with the approved side panel, Corners HUD and Settings > Analog page.

**Architecture:** Menu logic, HUD logic and drawing are three headers without device calls, tested on the PC. `n3_analog_disp.c` feeds them keys and readings and carries out their actions. `mod_n3_menu.c` gets the new Settings page through the hooks it already has.

**Tech Stack:** C (NDK 26.1 `aarch64-linux-android28-clang`; host `gcc` for tests), Python 3 + pytest, PowerShell 5.1 for the font tool.

**Spec:** [2026-12-15-analog-goggles-ui-design.md](../specs/2026-12-15-analog-goggles-ui-design.md)

## Global Constraints

- CLAUDE.md rules apply in full. No new `/vendor` file, no change to hook points, guard, launcher or radio resets.
- No adb or USB command before Task 9, and Task 9 only after the user's go-ahead.
- New files are MIT (`/* SPDX-License-Identifier: MIT */` first line). `s2_sdr_daemon_n3.c` and `sdr/*` are not changed.
- Canvas 640x360, pixels solid (alpha 0xFF) or zero. Panel x 20, at most 290 wide, y 34..322. HUD row y 326..350. Warning row y 298..320.
- Menu bands are in the order R F E B A. The receiver's `tuned_band` order is A B E F R L D U O H X.
- Every old menu row sends exactly the command it sends today.
- No blocking file work on the display thread: no directory scan, log read or clip open.
- Default decoder (Hybrid): 59.9 fps or better and `work_us` at most 10500 with the menu open.
- Commits go to the local branch `feature/analog-goggles-ui` only. No push.

## Review Focus

1. The joystick device appears or disappears while a page is open: the panel changes to the right page and no key is taken as an action (Task 2).
2. OK pressed repeatedly while loading: no recording starts (Task 2).
3. A scan with the drone off: the old channel comes back (Task 6).
4. `analog.conf` missing, empty, or with unknown keys: Settings still writes one key and loses nothing (Task 1).
5. Battery log missing, unreadable or no longer growing: no voltage is drawn (Task 5).

## Files

| File | Change |
|---|---|
| `device/analog-sdr/mod_n3_menu.c` | Settings page (Task 1) |
| `device/analog-sdr/n3_conf.h` | new: change one key of a `key=value` file (Task 1) |
| `device/analog-sdr/n3_menu.h` | new: pages, keys, state (Task 2) |
| `device/analog-sdr/n3_hud.h` | new: bars, warnings, card, log and status parsing (Tasks 3, 5, 6) |
| `device/analog-sdr/make_ui_font.ps1`, `n3_ui_font.h` | new: font tool and its output (Task 4) |
| `device/analog-sdr/n3_ui_draw.h` | new: drawing (Task 4) |
| `device/analog-sdr/n3_overlay_yuv.h` | `OVERLAY_MAX_RECTS` 4u (Task 7) |
| `device/analog-sdr/n3_analog_disp.c`, `n3_dvr.h` | wiring (Tasks 5 to 7) |
| `tests/test_goggles_ui.py`, `device/analog-sdr/test_n3_ui.c` | new tests |
| `tests/test_wave2_hardening.py`, `tests/test_wave3_dvr.py` | checks that name the old menu |

Tasks 1 to 4 touch no file the other session is editing. Task 5 onwards needs its commit.

---

### Task 0: Workspace

- [ ] **Step 1:** Create a worktree on a new branch `feature/analog-goggles-ui` from `fa44fe9` (superpowers:using-git-worktrees). Copy the spec, its drawing and this plan into it.
- [ ] **Step 2:** Copy the adb block from `tests/conftest.py` of `feature/guided-app`, so no test can reach the goggles.
- [ ] **Step 3:** Run `.\.venv\Scripts\python.exe -m pytest -q tests` (the main checkout's interpreter). Record the number of passes as the baseline.
- [ ] **Step 4:** Commit the docs and conftest.

### Task 1: Settings > Analog

**Files:** Modify `mod_n3_menu.c`; create `n3_conf.h`, `test_n3_ui.c`, `tests/test_goggles_ui.py`.

**Interfaces:**
- Produces: `static int conf_set_int(const char *path, const char *key, int value)` (1 on success; writes `path.tmp`, then renames) and `static int conf_get_int(const char *path, const char *key, int fallback)`.

DJI's calls, read from its own `MenuItemDataByEnum` in `libew_gls.so`:

```c
/* row type numbers from DuThemedControlsMenuItemProvider_NewItem */
enum { ROW_LABEL = 0x00, ROW_SWITCH = 0x02, ROW_ACTION = 0x12 };
typedef void *(*fn_action4_t)(void *coll, void *title, int type, void *icon, void *obj, void *fn);       /* icon NULL */
typedef void *(*fn_switch4_t)(void *coll, void *title, int type, ew_ref_t *ref, void *obj, void *fn);    /* obj, fn NULL */
typedef void *(*fn_label4_t)(void *coll, void *title, int type, ew_ref_t *text, void *obj, void *fn);
/* the action is called as fn(obj, sender); obj must be a live EW object: use a make_ds() object, never NULL */
```

- [ ] **Step 1: Write the failing tests.** In `test_n3_ui.c` (one `main(argc, argv)` that runs the suite named in `argv[1]`), suite `conf`:
  - file `conf_v=2\nosd=1\nfuture=9\n`, `conf_set_int(p,"osd",0)` gives exactly `conf_v=2\nosd=0\nfuture=9\n`;
  - key absent: the line is added at the end; file absent or empty: the file holds only that line;
  - `conf_get_int` returns the fallback for a missing file, key or a non-number.

  In `tests/test_goggles_ui.py`: compile and run each suite with host `gcc` (same pattern as `tests/test_weak_lock_rt.py::test_native`), and on the source of `mod_n3_menu.c`:
  - titles in this order: `Start Analog`, `Band`, `Channel`, `Before you fly`, `Picture shape`, `Recording`, `Status line`, `Test picture`;
  - keys used with `conf_set_int`: `aspect169`, `dvr_mode`, `osd`;
  - `"Analog Mode"` occurs only in the fallback branch;
  - the required-symbol check does not contain `g_action4`, `g_switch4` or `g_label4`.
- [ ] **Step 2:** Run `pytest tests/test_goggles_ui.py -v`. Expected: FAIL.
- [ ] **Step 3: Implement `n3_conf.h`** (files up to 4 KiB, `O_NOFOLLOW`, mode 0600; on any error the old file stays).
- [ ] **Step 4: Implement the page.**
  - `start_analog()` and `start_test()` write the same trigger text as `set_mode(1)` and `set_mode(2)` do now.
  - Start Analog's title is built when the row is made: `Start Analog (A1, 5865 MHz)`. Task 9 checks that it follows a change of channel. If it does not, the title becomes plain `Start Analog`; a wrong channel is never shown.
  - Picture shape: `16:9`, `4:3`. Recording: `MP4`, `MP4 + HUD`, `AVI`, mapped to `dvr_mode` 0, 2, 1. Both use the proven list row.
  - Status line: switch on `osd`, default 1. "Before you fly": label with an empty text value.
  - Missing `Action4`: today's "Analog Mode" list replaces Start Analog and Test picture. Missing `Switch4`: Status line becomes a list `On`, `Off`. Missing `Label4`: no label. Each writes one line to the menu log.
  - Getters re-read `choice.conf` when its modification time changes.
- [ ] **Step 5:** Run `pytest tests/test_goggles_ui.py tests/test_analog_native.py -v`, and compile `mod_n3_menu.c` into `build/` with the command from `build_userspace.ps1` (`-Wall -Wextra`, no warnings). Do not run `build_userspace.ps1`: it rewrites the shared bundle files. Expected: PASS.
- [ ] **Step 6:** Commit.

### Task 2: Menu logic

**Files:** Create `n3_menu.h`; extend `test_n3_ui.c` with suite `menu`.

**Interfaces, produces:**

```c
typedef enum { MK_UP, MK_DOWN, MK_LEFT, MK_RIGHT, MK_OK, MK_BACK } menu_key_t;
typedef enum { MP_CLOSED, MP_LOADING, MP_NOSTICK, MP_MAIN, MP_CHANNEL, MP_PICTURE,
               MP_RECORDINGS, MP_ADVANCED, MP_ASK_SCAN, MP_ASK_LEAVE } menu_page_t;
typedef enum { SET_ASPECT, SET_SATURATION, SET_BW, SET_STANDARD, SET_STATUS_LINE,
               SET_FORMAT, SET_DECODER, SET_AUTOLEVEL, SET_ANTENNA, SET_VSIGN } menu_setting_t;
typedef enum { ACT_NONE, ACT_TUNE, ACT_SCAN, ACT_LEAVE, ACT_RECORD, ACT_SET,
               ACT_CLIPS_LIST, ACT_CLIP_STEP, ACT_CLIP_PLAY } menu_act_t;
typedef struct { menu_act_t act; menu_setting_t set; int delta, band, ch; } menu_action;
typedef struct {
    menu_page_t page; int row;        /* row: selected row on the page */
    int band, ch;                     /* channel page cursor, 0-based, R F E B A */
    int cur_band, cur_ch;             /* tuned channel; cur_band -1: not in the grid */
    int stick, quick;                 /* quick: channel page opened by a joystick push */
    uint64_t no_stick_since, ok_after, last_key;
} n3_menu;
#define MENU_NO_STICK_US 60000000ULL
#define MENU_OK_GUARD_US 500000ULL
#define MENU_QUICK_US 5000000ULL
static void menu_init(n3_menu *m, int band, int ch, uint64_t now);
static void menu_stick(n3_menu *m, int present, uint64_t now);  /* called every poll */
static void menu_tick(n3_menu *m, uint64_t now);                /* timeouts */
static void menu_tuned(n3_menu *m, int band, int ch);
static menu_action menu_key(n3_menu *m, menu_key_t key, uint64_t now);
static int menu_row_count(menu_page_t page);
```

Rows per page, top to bottom, are those of the spec's table. Settings return `ACT_SET` with `delta` -1 (left) or +1 (right, OK). Radio width returns `ACT_NONE`.

- [ ] **Step 1: Write the failing tests** (suite `menu`), one check each:
  - closed + OK with joystick: `MP_MAIN`, row 0; without: `MP_LOADING`; without for 60 s: `MP_NOSTICK`.
  - loading: ten OK presses give `ACT_NONE`; joystick arrives: `MP_MAIN`; OK 499 ms later gives `ACT_NONE`, 500 ms later `ACT_RECORD`; joystick arrives while closed: stays `MP_CLOSED`.
  - no-stick page: OK gives `ACT_RECORD`, Back closes, joystick arrives: `MP_MAIN`.
  - joystick lost on every page from `MP_MAIN` to `MP_ASK_LEAVE`: `MP_LOADING`; lost for 60 s: `MP_NOSTICK`.
  - Back on every page: never changes `row`, never returns an action; sub-pages and questions return to `MP_MAIN` on the row they came from; `MP_MAIN` closes.
  - up and down wrap on every page and visit every row.
  - closed + each direction: `MP_CHANNEL` with cursor on the current channel and `ACT_NONE`; OK right after gives `ACT_NONE` and closes; no key for 5 s closes it; a key restarts the 5 s; opened from the main page it does not time out.
  - channel page: all 40 cells reachable, edges wrap; OK on another cell gives `ACT_TUNE` with that band and channel and closes; OK on the current one only closes; with `cur_band` -1 the cursor starts at R1 and OK tunes.
  - Find my channel and Leave Analog open their question first; OK there gives `ACT_SCAN` / `ACT_LEAVE`.
  - opening Recordings returns `ACT_CLIPS_LIST`; on the clips row left/right give `ACT_CLIP_STEP`, OK `ACT_CLIP_PLAY`.
  - every `menu_setting_t` value is returned by exactly one row.
- [ ] **Step 2:** Run `pytest tests/test_goggles_ui.py -v -k menu`. Expected: FAIL.
- [ ] **Step 3:** Implement `n3_menu.h` (only `<stdint.h>`; time is always passed in).
- [ ] **Step 4:** Run again. Expected: PASS.
- [ ] **Step 5:** Commit.

### Task 3: HUD logic

**Files:** Create `n3_hud.h`; extend `test_n3_ui.c` with suite `hud`.

**Interfaces, produces:**

```c
typedef enum { WARN_NONE, WARN_WEAK, WARN_NO_SIGNAL, WARN_NOTICE } hud_warn;   /* higher wins */
typedef struct { int locked_once; uint64_t good_since, bad_since, unlocked_since, tuned_at; int weak; } hud_state;
typedef struct { int bars; hud_warn warn; int card; } hud_view;
/* levels to set on a real drone signal: the only place they are written */
static const int k_hud_bars_db[4] = { -68, -62, -55, -45 };
#define HUD_LOCK_NONE 20u   /* below: no picture lock */
#define HUD_LOCK_WEAK 60u
#define HUD_LOCK_GOOD 80u
static void hud_tuned(hud_state *h, uint64_t now);
static hud_view hud_update(hud_state *h, uint32_t lock, int db, uint64_t frame_age_us, int notice, uint64_t now);
```

- [ ] **Step 1: Write the failing tests** (suite `hud`):
  - bars: -44 gives 4, -50 3, -60 2, -65 1, -70 0; any level with lock below 20 gives 0.
  - weak: lock 59 for 999 ms none, 1000 ms `WARN_WEAK`; then 81 for 1999 ms still weak, 2000 ms none; 70 changes nothing.
  - no signal: lock 0 for 1 s gives `WARN_NO_SIGNAL`; with `notice` set `WARN_NOTICE` wins.
  - card: never locked since `hud_tuned` for 2999 ms no, 3000 ms yes; gone on the first lock; after a lock, 60 s of static gives no card; `frame_age_us` 1999999 no, 2000000 yes.
- [ ] **Step 2:** Run with `-k hud`. Expected: FAIL.
- [ ] **Step 3:** Implement. **Step 4:** Run. Expected: PASS. **Step 5:** Commit.

### Task 4: Font and drawing

**Files:** Create `make_ui_font.ps1`, `n3_ui_font.h`, `n3_ui_draw.h`; extend `test_n3_ui.c` with suite `draw`; modify `THIRD_PARTY_NOTICES.md`.

**Interfaces:**
- Consumes: `n3_menu`, `hud_view`.
- Produces:

```c
typedef struct { uint8_t w, adv; int8_t x, y; uint8_t h; uint16_t at; } ui_glyph;  /* at: offset into coverage bytes */
enum { UI_SMALL, UI_TEXT, UI_LARGE };                     /* 12, 16, 21 px */
static int ui_text_width(int size, const char *s);
static void ui_text(uint32_t *canvas, int x, int y, int size, const char *s, uint32_t fg, uint32_t bg);
typedef struct {
    const n3_menu *menu; const hud_view *hud;
    const char *channel; unsigned mhz; int db;            /* "A1" */
    int rec_s, goggles_mv, status_line;                   /* rec_s -1: not recording; mv 0: unknown */
    const char *notice; const char *clip;
    const char *value[10];                                /* by menu_setting_t */
    unsigned anim_ms;
} ui_view;
/* Clears the areas it drew last time, draws, returns the areas in use (0..3), topmost first. */
static unsigned ui_draw(uint32_t *canvas, const ui_view *v, overlay_rect out[3]);
```

Font: Roboto Medium, Apache-2.0, from a file already on the development PC. The tool takes `-Font <path>`, uses WPF `GlyphTypeface`, covers ASCII 32..126 plus `‹ › ●` (text is UTF-8), and writes the header with the font's name, version and licence in a comment. The header is committed, so building needs no font. Colours: panel `0xFF10151B`, text `0xFFE8EDF2`, muted `0xFF9FB0BF`, selected `0xFFF2C94C` with text `0xFF14181D`, red `0xFFFF6B63`.

- [ ] **Step 1: Write the failing tests** (suite `draw`), for every page, every row and the longest values (`MP4 + HUD`, `DJI_0005.MP4`, `5945 MHz`, notice of 40 characters):
  - every written pixel has alpha 0xFF and lies inside a returned area; the panel stays within x 20..310, y 34..322;
  - label and value of a row never overlap; nothing is cut off (a longer notice is shortened with `...`);
  - the card is drawn only with `card` set and the menu closed; a warning with the menu open starts right of the panel;
  - `status_line` 0: no channel or voltage, but recording time and warning stay; `goggles_mv` 0: nothing at the right;
  - 7945 mV is drawn as `7.9 V`;
  - changing from a tall page to a short one leaves no pixel behind; same input twice gives the same canvas.
- [ ] **Step 2:** Run with `-k draw`. Expected: FAIL.
- [ ] **Step 3:** Write the font tool, generate `n3_ui_font.h`, implement `n3_ui_draw.h`.
- [ ] **Step 4:** Run. Expected: PASS. Then write the eight canvases of the approved drawing as PNG, compare them by eye with the drawing and show them to the user.
- [ ] **Step 5:** Add Roboto to `THIRD_PARTY_NOTICES.md`. Commit.

---

**Stop here until the other session has committed.** Then merge its commit into this branch, run the full suite, and go on. Never copy its uncommitted files.

### Task 5: Readings

**Files:** Modify `n3_hud.h`, `n3_analog_disp.c`; extend suites `hud`.

**Interfaces, produces:**

```c
typedef struct { char stamp[24]; int mv; uint64_t changed_at; int seen; } batt_state;
static void batt_feed(batt_state *b, const char *tail, size_t n, uint64_t now);  /* last line holding "cur_vol:" */
static int batt_mv(const batt_state *b, uint64_t now);                           /* 0 when unknown or older than 120 s */
typedef struct { int band, ch; } tuned_channel;                                  /* R F E B A index, or -1; ch 0-based */
static int status_tuned(const char *status, char name[4], tuned_channel *out);   /* "H3" gives name, band -1 */
```

- [ ] **Step 1: Write the failing tests:** two reads with a newer line time give 7945; the first read alone gives 0, because its age is unknown; the same line for 120 s gives 0; voltages outside 5000..10000 are ignored; a line cut at the start of the buffer is ignored; empty input gives 0. `tuned_band=0`, `tuned_ch=1` gives `A1` and menu band 4; `4`,`5` gives `R5`, band 0; `9`,`3` gives `H3`, band -1. On the source: the log is opened only in the reader thread.
- [ ] **Step 2:** Run. Expected: FAIL.
- [ ] **Step 3:** Implement the parsers and `ui_reader_main` in `n3_analog_disp.c`: normal scheduling, `nice` +10, cores 1 to 3, as `svc_main`. It reads `analog.status` every 250 ms, and the last 256 KiB of `/blackbox/system/system.log` (64 KiB misses the voltage line 15 % of the time in the saved log) at 0 s, 5 s and then every 30 s. Results go to the display thread through one mutex held only for the copy.
- [ ] **Step 4:** Run. Expected: PASS. **Step 5:** Commit.

### Task 6: Keys, actions and channel memory

**Files:** Modify `n3_analog_disp.c`, `n3_dvr.h`, `n3_hud.h`, `tests/test_wave3_dvr.py`, `tests/test_wave2_hardening.py`.

**Interfaces:**
- Consumes: Tasks 2 and 5.
- Produces: `static void apply_setting(input_ctl_t *ic, menu_setting_t set, int delta)`, `static void run_action(input_ctl_t *ic, menu_action a)`, `static int scan_found(const char *results)` (1 if any data line ends in ` 1`), `n3_menu menu` in `input_ctl_t` instead of `menu_open` and `menu_cursor`.

- [ ] **Step 1: Write the failing tests.** `scan_found` on a report with a hit, without one, and empty. On the source:
  - `apply_setting` holds the same command strings as `apply_menu_change` does at the branch point (compare the two sets from git);
  - no `send_tune(` in `input_poll`; no double-tap exit (`last_back_tap_us` gone); the 1.2 s hold is unchanged;
  - joystick present means `guard_on && fds[3] >= 0` (`omc_keys`; before the guard, DJI's own screen would also get the keys), passed to `menu_stick` on every poll;
  - `test_display_thread_never_scans_opens_or_spawns` checks `run_action` instead of `apply_menu_change`.
- [ ] **Step 2:** Run. Expected: FAIL.
- [ ] **Step 3: Implement.**
  - A key during a clip ends playback and is used up, as today.
  - `ACT_TUNE`: `send_tune`, `hud_tuned`, save `analog.conf` and `choice.conf` (`"<band> <ch>\n"`, 0-based, R F E B A). The channel Analog starts on is saved the same way, once, at start.
  - A channel read from the status file that differs for two reads in a row and is not our own pending change is taken over with `menu_tuned` and `hud_tuned`, and saved when it is in the grid.
  - `ACT_SCAN`: remember the channel and the modification time of `scan-results.txt`, send `search common`. When the file is new and `shm->mode` is 1 again: without a hit, tune back and show "No channel found"; with a hit, take over the status channel. Nothing is saved while a scan runs.
  - `ACT_LEAVE`: `g_stop = 1`. `ACT_RECORD`, clips: the existing functions. `clip` shows `DJI_0005.MP4`, `None`, `Looking...`, `Opening...` or, while recording, `Stop recording first`.
  - Notices become sentences: `REC SAVED x` "Saved x", `REC NEW FILE x` "New file x", `REC STOPPED` "Recording stopped", `REC ERROR - AVI STOPPED` "Recording failed", `REC STALLED - RESTARTING` "Recording stalled, restarting", `MP4 START FAILED - RECORDING AVI` "MP4 failed, recording AVI", `CLIP COULD NOT BE OPENED` "Clip can't be opened", `NO SD CARD - NOT RECORDING` "No SD card, not recording" (new in the other session's work: no card, no recording, in any format). The stderr text stays as it is, and `test_osd_notice_for_stop_rollover_and_error` checks both.
- [ ] **Step 4:** Run the full suite. Expected: PASS. **Step 5:** Commit.

### Task 7: Drawing on the live picture

**Files:** Modify `n3_analog_disp.c`, `n3_overlay_yuv.h`, `test_n3_overlay_yuv.c`, `tests/test_wave2_hardening.py`, `tests/test_wave3_dvr.py`.

**Interfaces:** Consumes `ui_draw`. Removes `draw_quick_menu` and the row defines. Keeps `draw_osd_banner`, `draw_text` and `glyph_5x7` (used by `n3_avc.h`, the test picture, start-up and playback).

- [ ] **Step 1: Write the failing tests.** `test_n3_overlay_yuv.c` with four areas, still byte-identical to the per-pixel reference. On the source:
  - rows prepared in advance stop at `(first used row * 3) & ~1` of the last drawn frame;
  - if this frame's topmost area starts above `staged.done_y / 3`, the prepared rows are not used (`staged_ok` 0), so no part of a newly opened panel can be missing;
  - the stale picture still turns grey after `STALE_FRAME_US` and calls `ui_draw`;
  - the receiver's top strip is left out while `avi_active`.
- [ ] **Step 2:** Run. Expected: FAIL.
- [ ] **Step 3: Implement the three paths.**
  - Hybrid: `ui_draw` areas plus the receiver's top strip.
  - Quality 16:9, menu closed, no card: one text line through the existing `osd` argument, such as `A1 5865 | -44 DB`, with ` | REC 02:14` or the warning added. `status_line` 0 leaves only the recording time and the warning.
  - Everything else, including a stale picture: `ui_draw` on the 640x360 canvas, as the old menu did.
- [ ] **Step 4:** Run the full suite, and compile the renderer into `build/` with `-Wall -Wextra` and no new warnings. Expected: PASS.
- [ ] **Step 5:** Commit.

### Task 8: Bundle, docs, review

- [ ] **Step 1:** Run `powershell -NoProfile -ExecutionPolicy Bypass -File device/analog-sdr/build_userspace.ps1`. Expected: only `n3_analog_disp`, `mod_n3_menu.so`, `analog.stamp` and `SHA256SUMS.txt` change. If the daemon or loader differs, stop and find out why.
- [ ] **Step 2:** Update `README.md` (menu, keys, HUD), `docs/AGENT_KT.md` (files, row types, 60 s and 0.5 s rules), `docs/ANALOG_RESEARCH.md` (row type table, battery log finding), `CHANGELOG.md`, `CLAUDE.md` (file map, MIT list). Mark everything as tested on the PC only.
- [ ] **Step 3:** Run the full suite. Expected: PASS, no fewer than the baseline plus the new tests.
- [ ] **Step 4:** Commit. Then a fresh reviewer checks the whole branch against the spec.

### Task 9: Goggles test (needs the user's go-ahead and free goggles)

Use the n3-analog-bench skill. Temporary files first; the Settings page needs the normal menu install with its backup and 40 % battery checks.

- [ ] **Step 1:** Renderer from `/data`, drone on: 59.9 fps or better and `work_us` at most 10500 for 2 minutes each with the HUD only, the main page, the channel page, 16:9 and 4:3.
- [ ] **Step 2:** OK in the first seconds: loading screen, then the menu by itself. Every page with the joystick. A stray push closes after 5 s. Holding Back leaves.
- [ ] **Step 3:** Drone off in flight mode: label, no card. Start with the drone off: card after 3 s. Scan with the drone off: old channel back. Scan with it on: right channel in HUD and Settings.
- [ ] **Step 4:** Voltage shown and falling over 15 minutes, in an app start and in a Settings start. If it stays empty or frozen, remove the item.
- [ ] **Step 5:** Walk away with the drone or add attenuation, note level and lock values, and set `k_hud_bars_db` and `HUD_LOCK_*`.
- [ ] **Step 6:** After installing the menu: every Settings row works, the Start Analog title follows the channel, the crash guard log stays quiet over five starts. Rows that fail switch to the list type.
- [ ] **Step 7:** Record MP4, MP4 + HUD and AVI; play each back. The user judges readability in the goggles.
- [ ] **Step 8:** Restore stock state and check it. Update the docs with what was measured. Commit.
