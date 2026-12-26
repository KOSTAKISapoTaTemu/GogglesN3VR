# Analog on the goggles: status corners and tiles

Date: 2026-12-20 (first draft 2026-12-17). Status: look chosen by the user in the mock-up, this text waits for
approval. Nothing is built.

Drawing: [screens](2026-12-17-analog-simple-screen/screens.png). Its values are examples. Where it differs
from this text, this text wins.

Replaces the parts "In-flight menu" (look and page layout) and "HUD: Corners" of the
[2026-12-15 design](2026-12-15-analog-goggles-ui-design.md). Channel memory, the joystick rules, the
loading times and Settings > Analog stay as they are there.

## Why

Pilots already have the drone's own OSD on the picture. The goggles should add very little to it, and
their settings should be easy to reach and look modern.

## What the user decided

- While flying: signal, goggles battery in percent, and recording only while it records, small, at the
  bottom right.
- Text next to the signal bars: the receiver's reading in dB, not a word.
- Battery percent: DJI's own number.
- Every setting follows the default in the code at build time.
- At the bottom left: antenna, frequency and bandwidth, with icons in the same style as the bottom right.
- The four "smart touches" below: hiding the bottom left when nothing changed, icons that carry meaning, a
  signal trend arrow, and a minutes-and-seconds recording timer.
- Settings: the panel of tiles, on the left, smaller than the first draft, solid dark tiles, font Barlow.
- The rarely used settings sit behind More in groups. A short helper line under the tiles in More and its
  groups explains the selected tile and its current value. The first page has no helper line.
- Not wanted: a look-alike of DJI's menus, see-through or blurred ("glass") tiles, the shrinking signal line,
  the airwaves map, the four-way shortcuts and the crash helper.

Everything else here is a proposal.

## Goals

1. Small corners while flying; nothing in the middle of the picture unless something needs saying.
2. One rule for all settings: move to a tile, press OK.
3. Every setting that can be changed today can still be changed, with the same values and defaults.
4. 59.9 fps or better and at most 10.5 ms of work per frame with the panel open.

Not included: new radio or recorder features, automatic recording, Settings > Analog, the PC stream's
battery box, and the text drawn into "MP4 + HUD" recordings.

It has failed if the panel crosses the middle of a live picture (x 320), if the frame rate drops, or if a
wrong value is shown instead of none.

## Corners

Units are those of the 640x360 layout. Barlow, 12 units, white with a thin dark outline, no box behind.
Icons are drawn shapes in the text colour, about the text's height. Both corners sit on one line at y 340 to
354, 12 units from the edge.

**Bottom right**, from left to right:

| Part | Shows |
|---|---|
| Signal | Four bars, same levels as today, then the receiver's reading, "-42 dB". Amber with one bar or while the picture is weak. Crossed out and "No signal" after 1 s without a picture |
| Trend | A small ▲ or ▼ after the dB when the reading rose or fell by 3 dB or more over the last 2 s. ▼ is amber. Nothing otherwise |
| Battery | Battery icon filled to the level, and the percentage, "82 %". Amber below 20 %. Not drawn when there is no reading from the last 2 minutes |
| Recording | Only while recording: red dot blinking once a second, and minutes and seconds, "2:15" |

**Bottom left**, from left to right:

| Part | Shows |
|---|---|
| Antenna | Antenna icon and the mode that is actually running: Quad, Dual, Auto, Ant 2, Ant 3. The icon's waves count the antennas joined: two for Quad, one for Dual, none for one antenna |
| Frequency | Wave icon and the channel's MHz, "5806" |
| Bandwidth | Double arrow and "10 MHz" or "20 MHz". The arrow is short at 10 MHz and long at 20 MHz |

- **Smart hide.** The bottom left shows for 6 s after the start, after a change of channel, antenna setting or
  bandwidth, and after a fallback (Quad to Dual or to one antenna), while the panel is open, and while the signal has one bar or none. Otherwise it is not
  drawn.
- **Running, not chosen.** The antenna comes from `ant_active=` in `analog.status`: `QUAD4R` is Quad,
  `DUAL2+3` Dual, `ANT2` / `ANT3` Ant 2 / Ant 3, `RX0` / `RX1` Auto. So a 20 MHz start or a fallback shows the
  one antenna really in use. Without that line the setting is shown. *Builder's call, settled here:* with the
  setting on Auto it shows "Auto 2" or "Auto 3" ("Auto" alone on `RX0` / `RX1`), and Auto moving between
  antennas does not count as a change for smart hide. Bandwidth comes from `bw5_active`, as today.
- **dB is the receiver's own reading** (`signal_db`), the one the bars already use. It is not the drone's dBm.
- **4:3:** each corner stacks into three short lines in its black side bar, the right one right-aligned.
  They fit inside the 80-unit bars.
- **The Status tile** (On, Off) turns both corners off. It is today's `osd` key, so Settings > Analog keeps working.

**Battery percent** is DJI's own number, so it matches what DJI's screens show. It is the `capacity:` field of
the same `cur_vol:` line in DJI's system log that is read today for the voltage (`n3_hud.h`); the PC stream
already shows it (`n3_video0_rx.c`). *The user decided:* use DJI's number.

One saved Analog session (`ANALOG_RESEARCH.md` section 29.2) had DJI's number stuck at 87 while the voltage
fell from 8.06 to 7.74 V. So the measurement session at the end also checks that it moves during a long
Analog session. Only if it does not, the percentage is worked out from the voltage instead, with one table of
first guesses for the goggles' 2S pack, straight lines between the points, rounded to 1 % and moving at most
1 % a reading. The user is told before that switch is made.

| Volts | 8.4 | 8.0 | 7.6 | 7.3 | 7.0 | 6.6 |
|---|---|---|---|---|---|---|
| Percent | 100 | 85 | 60 | 35 | 15 | 0 |

**Messages.** The "Weak signal" and "No signal" labels go; the bars and the signal text say it. All of
today's short messages stay, with their wording, their 4 s and their red for failures. They sit centred
above the corners, also when the corners are off. One is new: "Now on R6" after a channel is picked in the
goggles, not after a search, a start or a change from the PC app. It never replaces a red message that is
still showing.

**No picture at all.** The card in the middle goes. Under the same conditions as today, a tile at the top
left says "No signal on R5" and "Is your drone on, and set to 5806 MHz?". With the panel open that tile is
hidden.

## Panel

Left edge x 14, top y 30, width 190, never below y 240. Solid dark tiles (`#10151b`) with round corners and
5 units between them; the picture shows through the gaps. The selected tile is white with dark text. A tile
has a small label (10 units) and its value (13 units, bold). Tiles on the first page also have an icon; tiles
in More and its groups have none. Tile height 37, half tiles 93 wide.

**First page** (no helper line)

| Left | Right |
|---|---|
| Channel: R5, 5806 MHz (full width) | |
| Record: Off or minutes | Find channel: Search |
| Shape: 16:9, 4:3 | Colour: 30 to 120 %, steps of 10, default 60 |
| Status: On, Off | Clips: Play |
| Settings: More | Analog: Leave |

**More**

| Left | Right |
|---|---|
| Picture (value "As it comes" or "Adjusted") | Filters (value "All on", "3 of 4 on", ...) |
| Receiver (value: the antenna setting) | Recording: MP4 clean, AVI, MP4 + HUD |
| Settings: Back (full width) | |

**Picture**: Brightness, Contrast | Sharpness, Gamma | Black and white, Video system | More: Back.
**Filters**: Streak filter, Mono comb | Chroma smooth, Weak-signal adapt | More: Back.
**Receiver**: Antenna, Decoder | Auto level, NTSC V-sign | Bandwidth (full width) | More: Back.

Values, order and defaults are today's (`n3_menu.h`, `n3_analog_disp.c`): Brightness, Contrast and Gamma
-20 to +20 in steps of 5, default 0; Sharpness Off, Low, Medium, High; Streak filter, Mono comb and
Weak-signal adapt On, Chroma smooth Off (changed from On on 2026-12-20, uncommitted, for CPU headroom; the
menu always takes the receiver's default from `n3_menu.h`, whatever it is when this is built);
Antenna Auto, 2, 3, Dual, Quad, default Quad; Bandwidth "10 MHz" or "20 MHz next start"; Decoder Hybrid
(default) or Quality; Auto level Off (default) or On; NTSC V-sign +1 or -1.

**Helper line.** In More and its three groups, one line under the tiles, 24 units high, explains the
selected tile. Where the text depends on the value, it follows the value as it changes:

| Tile | Text |
|---|---|
| Picture | Brightness, contrast and more |
| Filters | Clean up a noisy picture |
| Receiver | Antenna, decoder, bandwidth |
| Recording | MP4 clean: MP4 of the picture alone. AVI: Bigger files, simple format. MP4 + HUD: MP4 with the goggles' text on it |
| Back (More) | Back to the first page |
| Back (groups) | Back to More |
| Brightness | Lifts or darkens everything |
| Contrast | Gap between dark and light |
| Sharpness | Off: Soft, with the least grain. Low, Medium: Crisper edges, more grain. High: Crispest edges, most grain |
| Gamma | Lifts or darkens the mid-tones |
| Black and white | Off: Full colour. On: Can be easier to see when weak |
| Video system | Auto: Finds NTSC or PAL by itself. NTSC: Always NTSC. PAL: Always PAL |
| Streak filter | Removes white noise streaks |
| Mono comb | Finer detail when colour is off |
| Chroma smooth | Calmer colours when weak |
| Weak-signal adapt | Less flicker on a weak signal |
| Antenna | Quad: Joins all 4 antenna inputs. Dual: Joins antennas 2 and 3. Auto: Uses the best single antenna. 2: Antenna 2 only. 3: Antenna 3 only |
| Decoder | Hybrid: The newer decoder, the normal one. Quality: The older decoder, to compare |
| Auto level | Off: The picture as the camera sends it. On: Evens out dark or bright scenes |
| NTSC V-sign | Try -1 if NTSC colours look wrong |
| Bandwidth | 10 MHz: Best on a weak signal. 20 MHz next start: Stronger colour, one antenna |

- **Keys.** The joystick moves between tiles and wraps at the edges. OK opens a page, starts an action or
  steps to the next value, and the change is visible at once. Back goes up one page (group, More, first page)
  and closes the panel from the first page, which then opens on Channel again. Coming back from a page selects
  the tile it was opened from.
- **Recording format** cannot change during a recording, as today. The helper line then says "Stop recording first".
- **Bandwidth** is never changed while streaming, as today: the choice is saved for the next start.

**Channel page.** Same place and scale. A tile shows the name and MHz of the cursor, below it the 40 channels
(R F E B A, 1 to 8). The cursor is white, the current channel outlined. A small blue dot marks channels that
stood out in the last search of this session. OK switches and closes; Back keeps the channel. Any joystick push
while flying opens this page, as today, and the same protection holds: it closes after 5 s without a key, and
a single push followed by OK changes nothing.

**Clips page.** Three clips at a time, newest first, the list scrolls. OK plays, any key ends the playback.
Without clips: "No recordings yet". During a recording: "Stop recording first".

**Questions.** "Find your channel?" and "Leave Analog?" have two tiles, and the safe one, "Stay", is selected.
Today OK alone says yes.

**While searching** the panel is closed, the corners are hidden and one tile at the top left tells what
happens, in both halves of a search. First the picture is gone and it says "Searching" with the MHz being
checked. Then the receiver tries the channels it found, the live picture is back, and it says "Trying R5,
5806 MHz".

**Before the joystick works:** one tile "Loading menu" with the moving bar. After 60 s without a joystick: the
Record tile and "Change channels in the PC app". OK records, Back closes.

## Approaches

| How to build it | Trade-off | |
|---|---|---|
| New pages on today's drawing code | Sharp, already fast enough for a panel of this size, testable on the PC. Needs icons, more text sizes and a text outline | **Chosen, builder's call** |
| Ready-made pictures of the tiles | Any look is possible, but values, states and sizes multiply the pictures | No |
| DJI's own menu library | Native look, but depends on DJI's screen program, which is not there at the start, and it draws over the live picture | No |
| See-through or blurred tiles | Asked about and dropped by the user. A tint costs a blend per pixel; a blur needs the rows around each row, which the row-by-row drawing does not have | No |

## How it is built

- `n3_menu.h`: pages become tables of tiles, each with its row and column, and three new group pages. The
  actions and settings stay the same, so every setting sends the command it sends today. Clips keep their
  cursor in `n3_dvr.h`.
- `n3_ui_draw.h`: tiles, helper line, corners, messages. Replaces the list panel, the corners, the cards and
  the labels.
- `n3_ui_icons.h` (new, GPL-3.0-or-later): our own icons with smooth edges, made by a small script. No icons
  from DJI or other projects.
- `n3_ui_font.h`: made again by `make_ui_font.ps1` from Barlow (SIL Open Font License 1.1) instead of Roboto,
  in the sizes the layout uses (10, 12, 13, 17 units at 3x). *Settled here:* two faces, Barlow Medium for
  labels, corners and helper lines and Barlow Bold for tile values, so the script learns to make more than one
  face. The TTF files come from Barlow's own release and are downloaded only with the user's OK. They are not
  shipped or kept in the repository: the script turns them into the letter tables in `n3_ui_font.h`, as it does
  for Roboto today, and only that header is in the repository and the goggles programs. Barlow's copyright
  notice and the OFL text are recorded in `THIRD_PARTY_NOTICES.md`, and the script checks the font's name and
  licence before it runs.
- `n3_hud.h`: reads DJI's `capacity:` next to the voltage, and adds the backup percent table, the signal trend
  and the smart-hide timer. The bar levels and the timing
  for weak and lost stay.
- `n3_analog_disp.c`: reads `ant_active=` with the other `analog.status` lines and passes the search results
  on. `analog.conf` gets no new key.
- No receiver change, no new `/vendor` files, no radio change, no change to the guard. No file that descends
  from AnalG3N is included in `n3_analog_disp.c`.

**Speed.** The corners are a few small icons and words; the cost is how much is on screen, not what it says.
Smart hide draws less. Only the panel (top left) and the corners (bottom) are drawn, and the rows prepared in
advance stay about as today. In 4:3 the stacked corners start higher (about y 300). The margin is thin (peaks
of 9.9 ms against 10.5 ms), so 4:3 with the panel open is measured carefully. *The user decided:* everything is
built first and measured on the goggles at the end, in one session. The measurement draws the real panel and
both stacked corners in their worst case, all text at full length. It passes when, over 60 s in each decoder,
no frame's work (`work_us` for Hybrid, `blit_us` for Quality) goes over 10.5 ms and the rate stays at 59.9 fps
or better. If 4:3 fails, it uses the single 16:9 line, which then lies over the picture; the user is told
before that is done. Keep that fallback cheap to switch to (one flag), since it may be needed late.

## Checks

On the PC: every tile reachable and sending today's command; Back from every page; the 5 s close; push and
OK changes nothing; "Stay" selected first; every helper text, for every value, fits its line; corners in both
picture shapes with every page, without overlap and inside the side bars in 4:3; nothing in the panel right of
x 320; longest texts fit; every `ant_active` value and a missing one; the trend at +3, -3 and +2 dB; smart hide
at 5.9 and 6.1 s; DJI's `capacity:` read from the log, missing, and out of range; the backup table at each point, between points and outside it; unknown battery; 0, 59, 60
and 3600 s of recording; old `analog.conf`. Full pytest, userspace build and checksums.

On the goggles, with the user's go-ahead: frame rate and work per frame with the panel open in 16:9 and 4:3, with
both decoders (`work_us` for Hybrid, `blit_us` for Quality); readability of the corners on bright and dark
pictures; signal levels; whether DJI's battery percent moves during a long Analog session; stock state at the end.

## Left to the builder

Exact positions within the limits above, icon shapes, outline thickness, the font sizes' pixel heights and
internal names.
