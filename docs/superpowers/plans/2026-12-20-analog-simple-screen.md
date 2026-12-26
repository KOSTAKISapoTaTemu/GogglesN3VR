# Analog Status Corners and Tiles Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the goggles' Analog list menu and HUD corners with the approved tile panel, two status corners
and helper lines, drawn in Barlow with our own icons, without slowing the live picture.

**Architecture:** The pure parts stay pure and PC-tested: `n3_menu.h` (pages as tile grids and key handling),
`n3_hud.h` (battery percent, signal trend, smart hide, antenna parsing), `n3_ui_draw.h` (lists of boxes, texts
and icons). `n3_analog_disp.c` only gathers readings into a `ui_view` and runs menu actions, as today. Icons become
extra glyphs in a second generated table, one list item each, so the 128-item list still holds the busiest page.

**Tech Stack:** C (host gcc for tests, NDK clang for the goggles), PowerShell 5.1 + WPF for the font and icon
generators, pytest.

**Spec:** `docs/superpowers/specs/2026-12-17-analog-simple-screen-design.md` (approved 2026-12-20). Mock-up for
look questions: https://claude.ai/artifact/F733V3TYGvtu9wZN2MYcc8 . Where the two differ, the spec wins.

## Global Constraints

- Units are the 640x360 layout, 3 display pixels each (`UI_SCALE 3`); drawing stays row-by-row in `ui_compose`.
- At most `UI_ITEMS` (128) items and `UI_AREAS` (3) areas, topmost first, every item inside one.
- Panel: x 14, y 30, width 191 (two half tiles 93 + gap 5 + 93), never right of x 320, never below y 240.
- Corners: 12 units from the edge, baseline about y 351; 4:3 stacks into the 80-unit side bars.
- Every setting keeps today's values, order, commands and defaults from `n3_menu.h` / `n3_analog_disp.c`
  (`MENU_CHROMA_SMOOTH_DEFAULT` is whatever the code says at build time).
- Fonts: Barlow Medium and Barlow Bold (SIL OFL 1.1). Only the generated `n3_ui_font.h` and `LICENSE-Barlow.txt`
  enter the repository; no TTF files. Download Barlow only after the user says yes.
- Licences: our new files are `GPL-3.0-or-later`. Include no AnalG3N-derived file in `n3_analog_disp.c`.
- No receiver, radio, guard or `/vendor` change; no new `analog.conf` key.
- No AI or model names, and no Co-Authored-By lines, in commits, code or docs.
- `.sh` files stay LF. PowerShell 5.1: no `&&` / `||`.
- After every task: `.\.venv\Scripts\python.exe -m pytest -v tests` passes.
- Copy is exact as written in the spec (tile labels, values, helper texts, messages).

## Review Focus

1. Antenna `ant_active` changing every second while set to Auto: the left corner must not keep reappearing
   (smart-hide key ignores which antenna Auto uses). Test in Task 3.
2. A DJI log line with `cur_vol:` but no `capacity:`, or `capacity:` outside 0..100: battery shows nothing
   rather than a wrong number. Test in Task 3.
3. Recording format changed while recording: value stays and the helper says "Stop recording first". Test in Task 5.
4. The busiest screen (channel page + both corners + a red message, 4:3) stays within 128 items and 3 areas.
   Test in Task 6.
5. Signal dropping to no picture while the panel is open: corners still drawn, no overlap with the panel, "No
   signal" text fits. Test in Task 6.

---

### Task 0: Preflight

**Files:** none changed.

- [ ] **Step 1: Check the tree.** Run `git status --short device/analog-sdr`. If `n3_menu.h`, `n3_analog_disp.c`,
  `n3_hud.h`, `n3_ui_draw.h`, `n3_channel.h`, `n3_dvr.h` or `test_n3_ui.c` have changes that are not yours, stop and
  ask the user whether that other work is committed first (on 2026-12-20 `n3_menu.h` had an uncommitted Chroma
  smooth default change from another session).
- [ ] **Step 2: Branch.** `git switch -c ui/simple-screen` from `dev`.
- [ ] **Step 3: Baseline.** `.\.venv\Scripts\python.exe -m pytest -v tests` → all pass. Record the count.

---

### Task 1: Barlow in two faces

**Files:**
- Modify: `device/analog-sdr/make_ui_font.ps1`, `device/analog-sdr/n3_ui_font.h` (generated),
  `device/analog-sdr/n3_ui_draw.h` (size enum and `ui_up` / `ui_down`), `THIRD_PARTY_NOTICES.md`,
  `.github/workflows/ci.yml`, `tests/test_goggles_ui.py`, `tests/test_licenses.py` (comment only)
- Create: `device/analog-sdr/LICENSE-Barlow.txt` (OFL.txt from Barlow's release)
- Delete: `device/analog-sdr/LICENSE-Roboto.txt`
- Test: `device/analog-sdr/test_n3_ui.c` (`draw_font`)

**Interfaces:**
- Produces: `enum { UI_LABEL, UI_STATUS, UI_BODY, UI_VALUE, UI_TITLE, UI_FONTS };` in `n3_ui_draw.h`, replacing
  `UI_SMALL, UI_TEXT, UI_LARGE`. Faces and heights: LABEL Medium 10 u (30 px), STATUS Medium 12 u (36 px), BODY
  Medium 13 u (39 px), VALUE Bold 13 u (39 px), TITLE Bold 17 u (51 px). `ui_font[UI_FONTS][UI_GLYPHS]` in that
  order. `ui_up[] = {30, 36, 39, 39, 51}`, `ui_down[] = {10, 12, 13, 13, 17}`.
- Until Task 6 replaces them, today's pages use `UI_SMALL→UI_LABEL`, `UI_TEXT→UI_BODY`, `UI_LARGE→UI_TITLE`
  (rename in place; no aliases left behind).

- [ ] **Step 1: Ask the user** for the go-ahead to download Barlow (Medium and Bold TTF and `OFL.txt`) from the
  Barlow project's own GitHub release into a new empty folder outside the repository. Do not continue without it.
- [ ] **Step 2: Update the font-licence test** in `tests/test_goggles_ui.py::test_font_licence_travels_with_the_font`:

```python
assert "SPDX-License-Identifier: OFL-1.1" in header and "Barlow Medium" in header and "Barlow Bold" in header
assert "SIL OPEN FONT LICENSE Version 1.1" in _source("LICENSE-Barlow.txt")
assert "n3_ui_font.h" in notices and "Barlow" in notices and "Roboto" not in notices
assert "device/analog-sdr/LICENSE-Barlow.txt" in (repo / ".github/workflows/ci.yml").read_text(encoding="utf-8")
assert not list(ROOT.glob("*.ttf")) and not list(ROOT.glob("*.otf"))
```

- [ ] **Step 3: Run it** `.\.venv\Scripts\python.exe -m pytest -v tests/test_goggles_ui.py -k font_licence` → FAIL.
- [ ] **Step 4: Change `make_ui_font.ps1`** to take `-Medium <path> -Bold <path>`, check each face's family/face
  name (`Barlow Medium`, `Barlow Bold`) and that its licence text matches `SIL Open Font License`, and emit the five
  face/size tables above in one `ui_font[5][UI_GLYPHS]` plus one `ui_font_bits[]`. Same 97 characters, same
  rasteriser. Header comment: `SPDX-License-Identifier: OFL-1.1`, both version strings, the Barlow copyright line,
  "Changed from the original: drawn as pixels at 30, 36, 39, 39 and 51 px by make_ui_font.ps1. Do not edit."
  Update the script's own top comment.
- [ ] **Step 5: Generate** `powershell -NoProfile -File device/analog-sdr/make_ui_font.ps1 -Medium <dir>\Barlow-Medium.ttf -Bold <dir>\Barlow-Bold.ttf`.
  Copy `OFL.txt` to `LICENSE-Barlow.txt`, delete `LICENSE-Roboto.txt`, update the notices row (and the CI-artifact
  sentence near line 274) and `ci.yml` line 196.
- [ ] **Step 6: Rename the size enum** in `n3_ui_draw.h` and every use in `n3_ui_draw.h` / `test_n3_ui.c`.
  Update `draw_font` to check, for each of the 5 sizes, that "Hg" is drawn with coverage and that BODY and VALUE
  differ in width for "Search" (Bold is wider).
- [ ] **Step 7: Run** `.\.venv\Scripts\python.exe -m pytest -v tests/test_goggles_ui.py tests/test_licenses.py` → PASS.
- [ ] **Step 8: Commit** "ui: draw the goggles UI in Barlow Medium and Bold" with exactly the files above.

---

### Task 2: Icons as glyphs

**Files:**
- Create: `device/analog-sdr/make_ui_icons.ps1`, `device/analog-sdr/n3_ui_icons.h` (generated, GPL-3.0-or-later)
- Modify: `device/analog-sdr/n3_ui_draw.h` (item kind, `ui_icon`, `ui_text_row` reads either table)
- Test: `device/analog-sdr/test_n3_ui.c` (`draw_icons`, added to `suite_draw`), `tests/test_goggles_ui.py`

**Interfaces:**
- Produces in `n3_ui_icons.h`: `enum { UI_IC_CHANNEL, UI_IC_FIND, UI_IC_SHAPE, UI_IC_COLOUR, UI_IC_STATUS,
  UI_IC_CLIPS, UI_IC_MORE, UI_IC_LEAVE, UI_IC_ANT0, UI_IC_ANT1, UI_IC_ANT2, UI_IC_WAVE, UI_IC_BW_SHORT,
  UI_IC_BW_LONG, UI_IC_BATTERY, UI_IC_UP, UI_IC_DOWN, UI_ICONS };` `static const ui_glyph ui_icon[UI_ICONS];`
  `static const uint32_t ui_icon_bits[];` (same `ui_glyph` type as the font; `y` measured from the icon's
  vertical centre so callers place icons by centre line).
- Produces in `n3_ui_draw.h`: `static void ui_icon_at(ui_list *l, int x, int cy, int icon, uint32_t color);`
  (x, cy in units; one item; `ui_item.text == 2` marks an icon, its glyph index in `s[0]`). Returns nothing;
  `ui_icon_w(int icon)` returns the width in units.

Icon sources (our own shapes from the mock-up; strokes round-capped and round-joined, no fill unless marked):

| Icon | viewBox | Height | Shapes (stroke width in viewBox units) |
|---|---|---|---|
| CHANNEL | 0 0 20 20 | 14 u | `M10 11v8M6.5 10.5a4.5 4.5 0 1 1 7 0M4 13a8 8 0 1 1 12 0` 1.8 |
| FIND | 0 0 20 20 | 14 u | `M9 3.5a5.5 5.5 0 1 0 0 11a5.5 5.5 0 0 0 0-11M13 13l4.5 4.5` 1.8 |
| SHAPE | 0 0 20 20 | 14 u | `M4 5h12a2 2 0 0 1 2 2v6a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V7a2 2 0 0 1 2-2z` 1.8 |
| COLOUR | 0 0 20 20 | 14 u | `M10 2.5c3.5 4 5.5 6.5 5.5 9.5a5.5 5.5 0 0 1-11 0c0-3 2-5.5 5.5-9.5z` 1.8 |
| STATUS | 0 0 20 20 | 14 u | `M3 16v-2M8 16v-5M13 16V8M18 16V4` 1.8 |
| CLIPS | 0 0 20 20 | 14 u | `M6 4l10 6-10 6z` 1.8 |
| MORE | 0 0 20 20 | 14 u | `M3 6h8M15 6h2M3 14h2M9 14h8M13 4v4M7 12v4` 1.8 |
| LEAVE | 0 0 20 20 | 14 u | `M8 3H4v14h4M9 10h8M14 6.5l3.5 3.5-3.5 3.5` 1.8 |
| ANT0 | 0 0 14 15 | 12 u | mast `M7 6v8.3` 1.7; filled circle (7, 5.5) r 1.6 |
| ANT1 | 0 0 14 15 | 12 u | ANT0 + `M3.8 2.5a4.5 4.5 0 0 0 0 6M10.2 2.5a4.5 4.5 0 0 1 0 6` 1.4 |
| ANT2 | 0 0 14 15 | 12 u | ANT1 + `M1.3 .8a7.5 7.5 0 0 0 0 9.4M12.7 .8a7.5 7.5 0 0 1 0 9.4` 1.2 at 55 % coverage |
| WAVE | 0 0 18 10 | 8 u | `M1 5c1.5-5 3-5 4 0s2.5 5 4 0 2.5-5 4 0 2.5 5 4 0` 1.6 |
| BW_SHORT | 0 0 18 10 | 8 u | `M4 5h10M7 2 4 5l3 3M11 2l3 3-3 3` 1.5 |
| BW_LONG | 0 0 18 10 | 8 u | `M1 5h16M4 2 1 5l3 3M14 2l3 3-3 3` 1.5 |
| BATTERY | 0 0 24 12 | 9 u | rounded rect x 1 y 1 w 19 h 10 r 2.5, 1.6; `M22.5 4.5v3` 2 (the fill is a box, Task 7) |
| UP / DOWN | 0 0 10 10 | 6 u | filled triangle `M5 1 9 9H1z` / `M1 1h8L5 9z` |

- [ ] **Step 1: Write `draw_icons`**: for every icon, `ui_icon_at` adds exactly one item with `text == 2`;
  composing a blank 1920x1080 frame leaves coverage inside the item box and none outside; ANT0 < ANT1 < ANT2 in
  total coverage; BW_LONG wider than BW_SHORT; heights match the table within 1 unit.
- [ ] **Step 2: Add** `test_icons_are_ours` in `tests/test_goggles_ui.py`: `n3_ui_icons.h` starts with
  `SPDX-License-Identifier: GPL-3.0-or-later`, says "made by make_ui_icons.ps1", and `make_ui_icons.ps1` contains no
  file reads other than its own path table (no `.svg`/`.ttf` input).
- [ ] **Step 3: Run** `pytest -v tests/test_goggles_ui.py -k "draw or icons"` → FAIL.
- [ ] **Step 4: Write `make_ui_icons.ps1`**: the table above as data; WPF `Geometry.Parse`, strokes widened with a
  round-capped `Pen`, scaled to the height at 3 px per unit, rasterised exactly like `make_ui_font.ps1`, 4-bit,
  written to `n3_ui_icons.h`. Then teach `ui_text_row` to read `ui_icon_bits` for `text == 2` items (same loop,
  other table).
- [ ] **Step 5: Generate, run** the tests → PASS.
- [ ] **Step 6: Commit** "ui: own icons drawn as glyphs".

---

### Task 3: Readings — battery percent, signal trend, smart hide, antenna

**Files:**
- Modify: `device/analog-sdr/n3_hud.h`, `device/analog-sdr/n3_menu.h` (antenna label only),
  `device/analog-sdr/n3_channel.h` (`ui_readings`), `device/analog-sdr/n3_analog_disp.c` (reader thread)
- Test: `device/analog-sdr/test_n3_ui.c` (`suite_hud`, `suite_readings`)

**Interfaces:**
- `batt_state` gains `int pct;` (-1 none). `batt_feed` also takes `capacity:<n>` from the same line as `cur_vol:`.
- `static int batt_pct(const batt_state *b, uint64_t now);` → DJI's 0..100, or -1 when stale (same 2-minute rule
  as `batt_mv`), missing or out of range. With `#define HUD_BATT_FROM_MV 1` it returns
  `batt_pct_from_mv(batt_mv(b, now))` instead. Default `HUD_BATT_FROM_MV 0`, inside `#ifndef HUD_BATT_FROM_MV`.
- `static int batt_pct_from_mv(int mv);` → table 8400:100, 8000:85, 7600:60, 7300:35, 7000:15, 6600:0, straight
  lines between, clamped to 0..100, rounded; -1 for `mv <= 0`. (The 1 %-per-reading limit is applied by the caller
  only when `HUD_BATT_FROM_MV` is 1: `static int batt_pct_step(int shown, int target)` moves at most 1.)
- `typedef struct { int db[9]; uint64_t at[9]; unsigned n; } hud_trend;`
  `static int hud_trend_step(hud_trend *t, int db, uint64_t now);` → +1, -1 or 0. Keeps one sample per 250 ms for
  `HUD_TREND_US 2000000ULL`; returns the sign when the oldest kept sample is at least `HUD_TREND_MIN_US 1500000ULL`
  old and `|db - oldest| >= 3`.
- `typedef struct { char key[32]; uint64_t since; int have; } hud_left;`
  `static int hud_left_shown(hud_left *s, const char *key, int panel_open, int weak, uint64_t now);` → 1 for
  `HUD_LEFT_US 6000000ULL` after the key last changed (and on the first call), or while `panel_open` or `weak`.
- `static int status_ant(const char *status, char out[12]);` in `n3_hud.h` → 1 and the `ant_active=` value.
- `static int menu_ant_label(int setting, const char *active, char out[8]);` in `n3_menu.h` → returns the wave
  count (0, 1, 2) and writes the label. Setting `ANT_AUTO`: `ANT2`→"Auto 2", `ANT3`→"Auto 3", anything else "Auto",
  waves 0. Other settings: `QUAD4R`→"Quad"/2, `DUAL2+3`→"Dual"/1, `ANT2`→"Ant 2"/0, `ANT3`→"Ant 3"/0,
  `RX0`/`RX1`→"Auto"/0; empty `active` → the setting itself (Quad 2, Dual 1, Ant 2 0, Ant 3 0).
- `ui_readings` gains `int goggles_pct;` and `char ant_active[12];`, filled by the reader thread in
  `n3_analog_disp.c` from the same reads it does today.

- [ ] **Step 1: Write tests** in `suite_readings`:
  - `cur_vol:8314,soc_warning:0,capacity:96,bat_charge:2` twice with different stamps → `batt_pct == 96`;
    `capacity:101` → -1; line without `capacity:` → -1 while `batt_mv` is still known; stale after 120 s → -1.
  - `batt_pct_from_mv`: 8400→100, 8000→85, 7800→73, 7000→15, 6600→0, 9000→100, 6000→0, 0→-1.
  - `batt_pct_step(80, 70) == 79`, `batt_pct_step(80, 80) == 80`.
  - `status_ant("...\nant_active=QUAD4R\n...")` → "QUAD4R"; missing → 0.
  - `menu_ant_label` for every row of the mapping above, and `(ANT_QUAD, "")` → "Quad", 2.
- [ ] **Step 2: Write tests** in `suite_hud`:
  - trend: steady -50 for 3 s → 0; -50 then -47 at +2 s → +1; -50 then -53 → -1; -50 then -48 → 0; a single sample → 0.
  - smart hide with key "R5|4|0|2": shown at 0 and 5.9 s, hidden at 6.1 s; shown while `panel_open`; shown while
    `weak`; a new key at 10 s shows again until 15.9 s.
  - Review Focus 1: keys built for Auto with `ant_active` alternating ANT2/ANT3 every second (label differs, waves 0)
    are equal, so it hides at 6.1 s. The key is `channel|setting|wide|waves` — never the label.
- [ ] **Step 3: Run** `pytest -v tests/test_goggles_ui.py -k "hud or readings"` → FAIL.
- [ ] **Step 4: Implement** the functions above and fill the two `ui_readings` fields in the reader thread
  (`status_ant` from the status text it already reads; `batt_pct(&batt, now_us())` next to `batt_mv`).
- [ ] **Step 5: Run** → PASS. **Commit** "ui: battery percent from DJI, signal trend, smart hide, running antenna".

---

### Task 4: Tile pages and keys

**Files:**
- Modify: `device/analog-sdr/n3_menu.h`
- Test: `device/analog-sdr/test_n3_ui.c` (`suite_menu` rewritten: `menu_opening`, `menu_no_stick`,
  `menu_tiles`, `menu_groups`, `menu_questions`, `menu_clips`, `menu_channel`, `menu_actions`)

**Interfaces:**
- Pages: `MP_CLOSED, MP_LOADING, MP_NOSTICK, MP_MAIN, MP_CHANNEL, MP_MORE, MP_PICTURE, MP_FILTERS, MP_RECEIVER,
  MP_CLIPS, MP_ASK_SCAN, MP_ASK_LEAVE` (`MP_RECORDINGS`, `MP_ADVANCED`, `k_menu_*`, `MENU_PAGE_ROWS`,
  `menu_first_row`, `menu_row_kind`, `MAIN_*`, `ROW_CLIPS` go).
- Tile kinds: settings are their `menu_setting_t`; then `enum { TILE_CHANNEL = SET_COUNT, TILE_RECORD, TILE_FIND,
  TILE_CLIPS, TILE_MORE, TILE_LEAVE, TILE_PICTURE, TILE_FILTERS, TILE_RECEIVER, TILE_BACK, TILE_STAY, TILE_YES,
  TILE_NONE = 0xFF };`
- `static int menu_rows(menu_page_t p); static int menu_cols(menu_page_t p, int row);
  static int menu_tile(menu_page_t p, int row, int col);` from these tables:
  - MAIN: `{CHANNEL}`, `{RECORD, FIND}`, `{SET_ASPECT, SET_SATURATION}`, `{SET_STATUS_LINE, CLIPS}`, `{MORE, LEAVE}`
  - MORE: `{PICTURE, FILTERS}`, `{RECEIVER, SET_FORMAT}`, `{BACK}`
  - PICTURE: `{SET_BRIGHTNESS, SET_CONTRAST}`, `{SET_SHARPNESS, SET_GAMMA}`, `{SET_BW, SET_STANDARD}`, `{BACK}`
  - FILTERS: `{SET_DESPIKE, SET_MONO_COMB}`, `{SET_CHROMA_SMOOTH, SET_WEAK_ADAPT}`, `{BACK}`
  - RECEIVER: `{SET_ANTENNA, SET_DECODER}`, `{SET_AUTOLEVEL, SET_VSIGN}`, `{SET_RF_BW}`, `{BACK}`
  - ASK_SCAN / ASK_LEAVE: `{STAY, YES}`
- `n3_menu` gains `int col, main_col, more_row, more_col;` (`row` stays).
- Keys: Up/Down wrap rows and clamp `col` to the new row; Left/Right wrap within the row; OK on a setting →
  `ACT_SET` with `delta 1`; OK on a page tile opens it (CLIPS also returns `ACT_CLIPS_LIST`); RECORD → `ACT_RECORD`;
  STAY → back to MAIN on the tile it came from; YES → `ACT_SCAN` / `ACT_LEAVE` and close; BACK tile and Back key:
  group → MORE (on the group's tile), MORE → MAIN (on MORE), other pages → MAIN (on their tile), MAIN → closed and
  the next open starts on CHANNEL. On MP_CLIPS: Up/Down → `ACT_CLIP_STEP` with delta -1/+1, OK → `ACT_CLIP_PLAY`.
- Unchanged: loading/no-joystick timing, OK guard, the quick channel page (push opens it, 5 s close, push then OK
  changes nothing), `menu_tuned`, `menu_stick`, `menu_action`.

- [ ] **Step 1: Write the tests.** Key ones, as assertions:
  - open → MAIN, `menu_tile(MP_MAIN, m.row, m.col) == TILE_CHANNEL`; Down → RECORD; Right → FIND; Down → SET_SATURATION;
    Up ×4 from SET_SATURATION wraps to … CHANNEL with `col == 0`.
  - every setting in `menu_setting_t` except `SET_COUNT` is reachable from MAIN and OK on it returns `ACT_SET` with
    that setting and `delta == 1`.
  - MORE→PICTURE→Back key → MORE with the PICTURE tile selected; Back → MAIN on MORE; Back → closed; OK → MAIN on CHANNEL.
  - RECEIVER: Down twice → SET_RF_BW; Left/Right leave it there (one tile row).
  - ASK pages open on STAY; OK on STAY → MAIN on FIND (or LEAVE); Right, OK → `ACT_SCAN` (`ACT_LEAVE`) and closed.
  - CLIPS: opening returns `ACT_CLIPS_LIST`; Down → `ACT_CLIP_STEP` +1; Up → -1; OK → `ACT_CLIP_PLAY`.
  - existing channel and no-joystick tests kept, updated only for page names.
- [ ] **Step 2: Run** `pytest -v tests/test_goggles_ui.py -k menu` → FAIL.
- [ ] **Step 3: Implement** in `n3_menu.h`. `n3_ui_draw.h` and `n3_analog_disp.c` must still compile: give
  `ui_settings_page` / `ui_main_page` the minimum change to iterate the new tables (they are replaced in Task 5).
- [ ] **Step 4: Run** the whole `tests/test_goggles_ui.py` → PASS. **Commit** "ui: menu pages as tile grids".

---

### Task 5: Drawing the tile pages

**Files:**
- Modify: `device/analog-sdr/n3_ui_draw.h`
- Test: `device/analog-sdr/test_n3_ui.c` (`draw_pages`, `draw_help`, `draw_channel`, `draw_clips`, `draw_questions`)

**Interfaces:**
- `ui_view` gains: `int tall; int picture_adjusted; int filters_on; const char *clip_name[3]; int clip_pick;
  const char *clip_note;` (clip_note: `clip_text()` when it is not a file name, else NULL).
- Constants: `UI_TILE_X 14, UI_TILE_Y 30, UI_TILE_W 191, UI_TILE_HW 93, UI_TILE_H 37, UI_TILE_GAP 5, UI_HELP_H 19`.
  Tile colours: `UI_PANEL` (`0xFF10151B`) normal, white `0xFFFFFFFF` selected with `0xFF0B1016` text; labels
  `0xFFB9C4CF` (`0xFF3D4A57` on white).
- `static void ui_tile(ui_list *l, int x, int y, int w, int icon, const char *label, const char *value, int selected);`
  (`icon` -1 for none; label UI_LABEL, value UI_VALUE.)
- `static const char *ui_help(int tile, const char *value, int recording);` → the spec's helper table, exact
  copy. `recording && tile == SET_FORMAT` → "Stop recording first". Unknown → NULL (no line).
- Tile faces (label / value): CHANNEL "Channel" / name, MHz right-aligned in UI_BODY; RECORD "Record" / "Off" or
  "<n> min" (red dot box instead of an icon); FIND "Find channel" / "Search"; CLIPS "Clips" / "Play"; MORE
  "Settings" / "More"; LEAVE "Analog" / "Leave"; PICTURE "Picture" / "As it comes" or "Adjusted"; FILTERS
  "Filters" / "All on" or "<n> of 4 on"; RECEIVER "Receiver" / `value[SET_ANTENNA]`; BACK on MORE "Settings" /
  "Back", in groups "More" / "Back"; settings: today's labels except SET_ASPECT "Shape", SET_STATUS_LINE "Status",
  SET_FORMAT "Recording", SET_MONO_COMB "Mono comb", with `value[setting]`. Icons only on MAIN.
- Channel page: header tile (name UI_TITLE, MHz UI_BODY right), grid tile below with 40 cells; cursor white,
  tuned outlined, small blue dot (`0xFF69C3FF`) under channels in `hits`. Clips: up to 3 tiles of `clip_name`
  with CLIPS icon, `clip_pick` white; else one tile with `clip_note` ("No recordings yet" when there are none).
  Questions: a tile with title (UI_VALUE) and line (UI_LABEL), then STAY / YES half tiles ("Stay", "Search" or
  "Leave"). Loading: one tile "Loading menu" with today's moving bar. No joystick: RECORD tile and "Change channels
  in the PC app".

- [ ] **Step 1: Write the tests**: for MAIN, MORE, each group, CHANNEL, CLIPS (0, 1 and 5 clips), both questions,
  LOADING, NOSTICK — no text shortened ("..." absent), no two texts overlap, everything inside the panel
  (x 14..205, y 30..240), `list.count < UI_ITEMS`. `draw_help`: for every tile kind on MORE and the groups and for
  every value string today's `ui_now` can produce for it, the helper text is drawn unshortened inside the panel;
  `ui_help(SET_FORMAT, "AVI", 1)` is "Stop recording first" (Review Focus 3); MAIN draws no helper line.
- [ ] **Step 2: Run** `pytest -v tests/test_goggles_ui.py -k draw` → FAIL.
- [ ] **Step 3: Implement** the page drawers on `ui_tile`; delete `ui_panel`, `ui_row`, `ui_settings_page`,
  `ui_main_page`, `ui_text_page`, `ui_hint`.
- [ ] **Step 4: Run** → PASS. **Commit** "ui: tile pages with helper lines".

---

### Task 6: Corners, messages and the top-left tiles

**Files:**
- Modify: `device/analog-sdr/n3_ui_draw.h`
- Test: `device/analog-sdr/test_n3_ui.c` (`draw_hud`, `draw_card`, `draw_search`, `draw_busiest`)

**Interfaces:**
- `ui_view` gains: `int batt_pct; int trend; int left_shown; const char *ant_label; int ant_waves; int wide;
  const char *trying;` (`status_line`, `rec_s`, `db`, `hud`, `mhz` as today).
- `#define UI_CORNERS_STACK_43 1` inside `#ifndef UI_CORNERS_STACK_43` — 0 makes 4:3 use the single 16:9 line (the spec's fallback, one flag).
- `static void ui_corners(ui_list *l, const ui_view *v);` draws, when `status_line`:
  - right, right-aligned at x 628: four bars (today's sizes and levels) and `"%d dB"` or "No signal" (UI_STATUS),
    amber `0xFFFFC14D` when `hud->bars <= 1` or `hud->warn == WARN_WEAK`, bars crossed out with "No signal" when
    `hud->warn == WARN_NO_SIGNAL || hud->card`; UP/DOWN icon after it when `trend` (DOWN amber); BATTERY icon with a
    fill box 15·pct/100 wide (amber below 20) and `"%d %%"`, only when `batt_pct >= 0`; when `rec_s >= 0` a red dot
    (`UI_RED`, dimmed to 25 % on odd seconds of `anim_ms / 1000`) and `"%d:%02d"`.
  - left at x 12, only when `left_shown`: ANT0/1/2 by `ant_waves` + `ant_label`; WAVE + `mhz`; BW_LONG/BW_SHORT by
    `wide` + "20 MHz"/"10 MHz".
  - `tall && UI_CORNERS_STACK_43`: each side as three lines (baselines y 316, 334, 352) inside x 8..72 and 568..632.
  - All corner text and icons get a dark copy 2 display pixels right and down first (the outline; thickness is the
    builder's call within that).
  - One area covering the corner rows (full width).
- Messages: `ui_warning` keeps today's text, 4 s and red, sits centred at y 310 above the corners, centred right of
  the panel when it is open; "Weak signal" / "No signal" labels are removed.
- Closed page, no picture (`hud->card`): top-left tile "No signal on R5" / "Is your drone on, and set to 5806 MHz?"
  (two lines allowed). Searching (`searching`): top-left tile "Searching" / "<MHz> MHz"; `trying`: tile with that
  text. Corners are hidden while searching (`status_line` is 0 then, as today). `ui_card` and `ui_search_card` go.

- [ ] **Step 1: Write the tests**:
  - corners in 16:9 and 4:3, each with panel closed and every page open: corner items never overlap panel items;
    in 4:3 every corner item lies within x 8..72 or 568..632.
  - battery -1 → no battery item and no "%"; 82 → "82 %"; 15 → amber fill. Recording 0, 59, 60, 3600 s →
    "0:00", "0:59", "1:00", "60:00"; -1 → no dot.
  - trend +1 → UP drawn after the dB, -1 → DOWN; `left_shown` 0 → no left items; `wide` → BW_LONG and "20 MHz".
  - `UI_CORNERS_STACK_43` forced to 0 (compile the draw suite once with `-DUI_CORNERS_STACK_43=0` from pytest) →
    4:3 draws one line.
  - Review Focus 5: panel open on MAIN, `hud->warn = WARN_NO_SIGNAL` → "No signal" drawn unshortened, no overlap.
  - Review Focus 4 (`draw_busiest`): 4:3, CHANNEL page, both corners full, recording, a red message →
    `list.count < UI_ITEMS`, `list.areas <= UI_AREAS`, areas topmost first, every item inside an area.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS.
- [ ] **Step 5: Commit** "ui: status corners, messages and top-left tiles".

---

### Task 7: Wiring into the screen program

**Files:**
- Modify: `device/analog-sdr/n3_analog_disp.c` (`ui_now`, `run_action`), `device/analog-sdr/n3_dvr.h`
- Rebuild: `device/prebuilt/analog/n3_analog_disp`, `device/prebuilt/analog/SHA256SUMS.txt`
- Test: `tests/test_goggles_ui.py`

**Interfaces:**
- Consumes everything above. `ui_now` sets: `tall = !ic->aspect_16_9`; `picture_adjusted` = any of brightness,
  contrast, gamma, sharpness non-zero or `fast_bw`; `filters_on` = count of despike, mono_comb, chroma_smooth,
  weak_adapt; `batt_pct = ic->read.goggles_pct`; `trend = hud_trend_step(&ic->trend, shm->signal_db, now)` only
  while a picture is locked (else 0); `ant_waves = menu_ant_label(ic->ant_mode, ic->read.ant_active, ant)`;
  `wide = ic->read.wide_radio`; `left_shown = hud_left_shown(&ic->left, key, page != MP_CLOSED, hud.bars <= 1, now)`
  with key `"%s|%d|%d|%d"` of channel name, `ant_mode`, `wide`, waves; `trying` as the notice it builds today;
  clips from `clip_window()`.
- `n3_dvr.h`: `static unsigned clip_window(const char *names[3], int *pick);` — up to 3 names around `selected`,
  newest first (sort `clips[]` newest first in `browse()` by `stamp` if it is not already), returns how many.
- `run_action(ACT_TUNE)` also shows "Now on <name>" through `dvr_notify("menu tune", 0, ...)` unless a red notice
  is still showing (`dvr_notice_text() && dvr_notice_bad`). Searches, starts and PC-app changes do not.
- `input_ctl_t` gains `hud_trend trend; hud_left left;`.

- [ ] **Step 1: Write tests** in `tests/test_goggles_ui.py` on the source: `run_action`'s `ACT_TUNE` branch calls
  `dvr_notify` guarded by `dvr_notice_bad`; `chan_scan`/search paths do not; `ui_now` reads `goggles_pct` and
  `ant_active`; `n3_analog_disp.c` includes no AnalG3N-derived header (reuse the list in `THIRD_PARTY_NOTICES.md` §1).
  A C test in `suite_readings` for `clip_window` with 0, 1, 2, 5 clips and `selected` at 0, 2, 4.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** the full suite → PASS.
- [ ] **Step 5: Build** `powershell -NoProfile -ExecutionPolicy Bypass -File device/analog-sdr/build_userspace.ps1`
  → succeeds; `git diff --stat device/prebuilt/analog` shows `n3_analog_disp` and `SHA256SUMS.txt` (and nothing
  radio-related).
- [ ] **Step 6: Run** `.\.venv\Scripts\python.exe -m pytest -v tests` → all pass.
- [ ] **Step 7: Commit** "analog: wire the new screen into n3_analog_disp" with the sources, prebuilt binary and
  checksums.

---

### Task 8: Final checks and the goggles session

**Files:** `docs/ANALOG_RESEARCH.md` (new section with the measurements), maybe `n3_ui_draw.h` / `n3_hud.h` flags.

- [ ] **Step 1: Offline.** Full pytest, `build_userspace.ps1`, checksum parity. Write in the report what was
  verified offline.
- [ ] **Step 2: Ask the user** for a hardware session (use the `n3-analog-bench` skill; all of its safety rules apply).
- [ ] **Step 3: Measure** with the panel open on the CHANNEL page and both corners full: 60 s each for 16:9 and
  4:3, each with Hybrid (`work_us`) and Quality (`blit_us`). Pass: no frame over 10.5 ms and 59.9 fps or better.
  If 4:3 fails, tell the user before setting `UI_CORNERS_STACK_43 0`, rebuilding and measuring again.
- [ ] **Step 4: Battery.** During a long Analog session, log DJI's `capacity:` and `cur_vol:` every 30 s. If the
  percent does not move while the voltage falls, tell the user before setting `HUD_BATT_FROM_MV 1`.
- [ ] **Step 5: Look.** Corners readable on bright sky and dark ground; signal levels and trend behave on a real
  drone; smart hide comes back on a channel change.
- [ ] **Step 6: Return the goggles to `STOCK_DIGITAL`** (CLAUDE.md §2.9) and record the results in
  `docs/ANALOG_RESEARCH.md`, separating offline from on-goggles facts.
- [ ] **Step 7: Commit** "docs: goggles measurements of the new Analog screen".
