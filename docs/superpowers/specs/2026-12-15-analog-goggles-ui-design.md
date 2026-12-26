# Analog on the goggles: menu and HUD

Date: 2026-12-15. Status: approved by the user on 2026-12-15. Nothing is built.

Drawing: [final screens](2026-12-15-analog-goggles-ui/analog-final-screens.png). Values in it are examples.
It shows the look. Where it differs from this text, this text wins.

## Why

Analog on the goggles works, but its screens were built for testing. Starting Analog is hidden
inside "Analog Mode", the in-flight menu is 18 tiny rows over the middle of the picture, a stray
joystick push changes the channel in flight, and the HUD looks the same when all is well and when
it is not. A pilot should be able to start, change channel, record and see trouble without learning
the system.

## What the user decided

- Both menus are redesigned: Settings > Analog and the in-flight menu.
- In flight: the side panel (menu design 1).
- HUD: Corners (HUD design 1).
- Until the joystick works, the menu shows a loading screen.
- Back is only a back button. Moving in the menu is done with the 5D joystick.

Everything else below is a proposal made while writing this design.

## Goals

1. Start Analog from Settings with one press, on the channel used last.
2. No accidental channel change, scan or exit in flight.
3. All 18 current functions stay reachable, the everyday ones first.
4. Signal, recording and goggles battery voltage readable at a glance; trouble is announced.
5. 60 fps with the menu open, as today, with the default decoder (Hybrid).

## Not included

- The PC stream's own small battery/temperature box.
- The channel-scan progress card (drawn by the receiver program) and the test picture. Both keep their look.
- New radio or recorder features. Recording files and formats stay as they are.
- Favourite or recent channels in Settings (menu design 3).
- The HUD drawn into "MP4 + HUD" recordings. It has its own drawing code (`n3_avc.h`) and stays as it is.

It has failed if anything covers the centre of a live picture, if fps drops with the menu open, or if a
wrong value is shown instead of none.

## Constraints

- All rules in CLAUDE.md hold: no new `/vendor` files, installs only through `analog.py`, no radio
  reset changes, menu hooks still stand down when a symbol is missing.
- The overlay is 640x360, enlarged 3x, and each pixel is either solid or see-through. Text is
  smoothed only against a solid panel.
- The joystick is available only once DJI's screen program is attached, about 24 s after the start, later
  on the slow start path. It is never available when Settings > Analog is not installed or the guard is
  switched off. Then only OK and Back exist.
- `n3_analog_disp.c` is being edited in the main checkout by another session. Work starts from that
  session's committed result.

## Approaches considered

| | Trade-off | Result |
|---|---|---|
| Side panel | Familiar list; covers the left side while open | **Chosen by the user** |
| Bottom bar | Covers least; can hide flight info at the bottom | Not chosen |
| Joystick pad | Fastest; the directions have to be learned | Not chosen |

HUD: Corners was chosen over "One line" (always covers a full strip) and "Only when needed" (an empty
screen does not say whether all is well).

## In-flight menu

Panel at x 20, at most 290 px wide, so it always ends left of the centre (x 320), and never below y 322. Dark solid panel, yellow
selected row, value right-aligned. Title row shows the page name; the main page adds channel and dB.

| Page | Rows |
|---|---|
| Main | Record (Start / Stop mm:ss), Channel, Find my channel, Picture, Recordings, Advanced, Leave Analog |
| Picture | Shape (16:9 / 4:3), Colour (30-120 %, steps of 10), Black and white (On / Off), Video system (Auto / NTSC / PAL), Status line (On / Off) |
| Recordings | Format (MP4 clean / MP4 + HUD / AVI), Play clips (left/right picks, OK plays) |
| Advanced | Decoder (Hybrid / Quality), Auto level, Antenna (Auto / 2 / 3 / Dual), NTSC V-sign (+1 / -1), Radio width (read only) |

Each row sends exactly the command its old row sent. "Close menu" is replaced by Back.

**Keys:** joystick up/down move, left/right change a value. OK opens, changes or starts. Back goes up one
page, and closes the menu from the main page. Back never moves the selection.

**Loading screen:** if OK is pressed before the joystick device is there, the panel opens with "Loading menu"
and a moving bar without a percentage, because the time varies. The video keeps running. OK does nothing and
Back closes the panel. When the joystick device appears, an open loading screen turns into the main page; a
closed one stays closed. OK is ignored for the first half second after that change, so an impatient press does
not start a recording. If the joystick goes away during a session, for example while the radio restarts,
the loading screen replaces an open menu.

**If the joystick does not come** within 60 s of the start, or of going away, the panel shows only Record and
the text "The joystick is not available. Change channels in the PC app." OK starts and stops a recording and
Back closes the panel. If the joystick appears later, the normal menu returns.

Today every row can be reached with Back taps before the joystick works. That goes away.

**Channel page:** a grid of the 40 channels (R F E B A, 1-8). The current channel is outlined, the
cursor filled. The name and MHz of the cursor are shown in large text. OK switches and closes the
menu; Back keeps the current channel.

**With the menu closed:** OK opens the menu. Any joystick direction opens the channel page with the
cursor on the current channel. It no longer tunes. Opened this way, the page closes by itself after 5 s
without a key, so a stray push goes away again, and OK straight after it changes nothing.

**Confirm pages.** "Find my channel" and "Leave Analog" ask first, because both take the picture away.
OK goes ahead, Back means no.

**Leaving:** holding Back for 1.2 s still leaves at once. The double tap on Back that leaves Analog
today is removed, because Back is now tapped quickly to go up pages.

**During a clip:** any key ends playback, as today.

## Channel memory

- The last tuned channel is written to `choice.conf` and `analog.conf` after every successful change:
  picker, scan, or a start from the app or Settings.
- A scan that finds no real signal (no hit in `scan_mask`) goes back to the previous channel, remembers
  nothing new, and says "No channel found". Today it tunes to the strongest noise.
- After a scan with a result, or a channel change from the PC app, the menu and HUD take over the channel the receiver picked (`tuned_band`, `tuned_ch`
  in `analog.status`; its band order is A B E F R L D U O H X). Today they keep showing the old one. A pick outside R F E B A (band H) is shown
  by name, has no outlined cell, and is not remembered.
- Settings > Analog re-reads `choice.conf` when it shows the values.

## HUD: Corners

| Where | Shows |
|---|---|
| Bottom left | 4 signal bars, channel name, MHz without unit |
| Right of it, only while recording | Red dot and mm:ss |
| Bottom right | "Goggles" and the battery voltage, such as 7.9 V |
| Above the bottom row, centred in the free area | One warning at a time |

Warnings, most important first: recording failed or stopped by itself, no signal, weak signal. Recording messages last 4 s as today, in plain words ("Recording stopped",
"Saved DJI_0005"). The others stay while true.

- **Status line Off** hides the corner items. Recording time and warnings still show.
- **Signal bars** follow the level: -45, -55, -62 and -68 dB for four to one, and none without picture lock.
  Saved logs show about -28 to -52 dB with a picture and -69 to -90 dB without one.
- **Weak signal** starts after 1 s with a picture lock score below 60 and ends after 2 s above 80.
  These levels are first guesses, set on a real drone signal later, in one table in the code.
- **No signal** is a warning label after 1 s without picture lock. When a drone is off the receiver sends
  static, which stays visible, because a breaking-up picture can still help the pilot.
- **The card in the middle** ("No signal on A1. Is your drone on, and set to A1, 5865 MHz? OK menu or
  scan") appears only when there is no picture to cover: nothing has locked for 3 s since the start or the
  last channel change, or frames have stopped for 2 s. It goes away as soon as a picture locks.
- **Frozen picture:** unchanged. 150 ms without a frame still replaces the old picture with grey.
- **Battery is a voltage, not a percentage.** The only known source during Analog is DJI's system log. In
  the saved Analog session (2026-12-14) the percentage stayed at 87 while the voltage fell from 8.06 to
  7.74 V, so the percentage cannot be trusted and there is no "battery low" warning in this version. A
  low-priority thread reads only the end of the log, every 30 s. Without a reading from the last 2 minutes,
  or if the log cannot be read in a menu start, nothing is drawn.
- **While recording AVI** the receiver draws its own red time at the top right. With the new HUD that copy
  is not shown.
- Fps leaves the HUD and stays in the log.
- **Decoder set to Quality:** this path can draw only one line of text without losing picture detail. It
  keeps one line with the same wording (channel, dB, recording time or the warning). The menu opens in the
  same new look, with today's speed on that path.

## Settings > Analog

| Row | Type | Does |
|---|---|---|
| Start Analog, value "A1 5865 MHz" | button | Writes the same start request as today |
| Band | list | as today |
| Channel | list | as today |
| Picture shape | list | `aspect169` in `analog.conf` |
| Recording | list | `dvr_mode` in `analog.conf` |
| Status line | switch | `osd` in `analog.conf` |
| Test picture | button | Same 6 s request as today |

Writes to `analog.conf` change one key, keep the others, and replace the file in one step. The switch,
button and "Before you fly" label rows are in DJI's library (`Switch4`, `Action4`, `Label4`) but have
never been used here. Their calls are first confirmed from DJI's own use of them. If a symbol is missing
or a row type does not work on the goggles, that row uses today's list type, which is proven; the label
is dropped. Start Analog must work either way.

## How it is built

- `n3_menu.h` (new, MIT): pages, keys and state only. It takes a key and returns an action, with no
  drawing, files or commands, so it can be tested on the PC.
- `n3_ui_draw.h` (new, MIT): text, panel, grid, HUD and icons on the 640x360 canvas. The old banner code
  stays for "MP4 + HUD" recordings and the test picture.
- `n3_ui_font.h` (new): one open-licence font turned into pixels at 12, 16 and 21 px, with its licence
  recorded in THIRD_PARTY_NOTICES.md. The Windows font in the drawings may not be shipped.
- `n3_analog_disp.c`: reads keys, runs the actions, collects the HUD values.
- `n3_overlay_yuv.h`: room for a fourth area. The rows prepared in advance stop above the topmost area
  in use.
- `mod_n3_menu.c`: the Settings page. No change to the hook points or the guard.

## Order

1. Settings > Analog. Its source is free of the other session's files, but the build also rewrites the shared
   checksums and stamp, so it is bundled only after step 2's starting point exists.
2. After the other session's commit: in-flight menu and channel memory.
3. HUD.
4. Goggles test, then docs and CHANGELOG.

## Checks

On the PC: every page and key; Back never moves the selection; the loading screen, the joystick arriving with the
panel open and closed, going away, and not coming within 60 s; all 18 old functions reachable and
sending the same commands; no tune without OK; the 5 s close; confirm pages; scan with a result, with none,
and with band H;
`analog.conf` keeps unknown keys; warnings' order and timing; nothing drawn outside its area; missing
symbols stand down. Full pytest, offline ELF check, checksums.

On the goggles, with the user's go-ahead: the Settings rows; the loading screen turning into the menu; 59.9 fps or better and no more than 10.5 ms of work per frame with the menu open; battery source;
signal levels on a real signal; readability by eye; stock state at the end.

## Left to the builder

Exact pixel positions within the limits above, icon shapes, the font, and the internal names.
