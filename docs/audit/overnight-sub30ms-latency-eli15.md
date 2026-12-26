# Overnight run: Analog latency below 30 ms, plus a whole-codebase audit (2026-12-21)

Branch `overnight/latency-sub30ms` (from `dev`). Everything here was done offline: building, simulating and
host tests. No goggles were touched. Every claim about the goggles below is a model result or a code fact, and
the **Morning goggles test plan** at the end says how to check it on the hardware.

## How to read this

"Latency" here means the time from the moment the transmitter's camera sees something to the moment the
goggles' screen lights up with it ("antenna-to-photon"). `tools/audit/latency_model.py` adds up every step
(radio, USB, FM demodulation, decoding the picture, scaling it to 1920x1080, handing it to the screen, the
screen drawing it top to bottom) and runs 60 s of fake video through it 6 times. "Mean" is the average and
"p95" is the bad case: 95 frames out of 100 are faster than it.

The big idea, explained simply: the screen redraws 60 times a second, from the top row to the bottom row, like
a printer head going down a page. Today we wait until a whole picture (one "field") is finished, then hand it
to the screen, and the screen starts printing it at its next redraw. That waiting costs up to one whole redraw
(16.7 ms), and it is random how much, because the screen's clock and the camera's clock are not in step. So
the bad case (p95) can never drop below about 32.6 ms this way, even if every other step took zero time.

**Beam racing** (`exp_race`) hands the picture to the screen *before* it is finished, when the program is sure
the missing bottom part will be written before the screen's "printer head" gets there. The top of the picture
then appears up to one redraw earlier. If the guess is wrong, a strip of the old picture shows for one redraw (a
"tear"). The guess uses how long the previous picture took, plus a 1 ms safety margin.

## 1. Latency scoreboard

Model, latest-wins screen (VIDEO0 was measured to replace a waiting frame with a newer one, ANALOG_RESEARCH
§37.1), 60 s x 6 seeds, ms. "Before" is v0.6.2 on `dev`; "After" is this branch.

| Case | Before mean | Before p95 | After mean | After p95 | On by default? |
|---|---|---|---|---|---|
| NTSC, whole-field push (today's path) | 30.2 | 37.8 | 30.2 | 37.8 | yes (see note 1) |
| **NTSC, beam racing `exp_race` (margin 1 ms)** | – | – | **17.6** | **25.0** | no, opt-in, morning test |
| PAL, whole-field push | 33.6 | 42.2 | 33.6 | 42.2 | yes |
| **PAL, beam racing `exp_race`** | – | – | **20.9** | **30.6** | no, opt-in, morning test |
| NTSC, screen locked to the source (genlock, not built) | – | – | 26.1 | 26.1 | needs research |
| NTSC, genlock + beam racing (not built) | – | – | 13.1 | 13.1 | needs research |
| Whole-field floor (every step free but the screen wait) | 24.8 | 32.6 | 24.8 | 32.6 | physics |

Beam racing tears on 0.37 % of redraws in the model (NTSC and PAL), mostly when the renderer has a rare 4 ms
hiccup on the last strip. A 2 ms margin brings that to 0.23 % for +0.9 ms mean; 0.5 ms gives 0.77 % for −0.4 ms.

Note 1. The default path got three things the model does not show, because they remove bad cases rather than
change the average: prestage in small chunks (a finished picture no longer waits for the renderer to finish a
strip on one core), L2 pipelining that comes back after a glitch (about 1 ms a field that used to be lost for the
rest of a session), and no session starting in the 36 fps Quality decoder by accident (`lat_us` about 40 ms).

**Did we get below 30 ms?** In the model, yes, with beam racing: NTSC 17.6 ms mean and 25.0 ms p95, PAL 20.9 ms
mean (p95 30.6 ms, just above). Without beam racing, no: on a screen that is not locked to the camera, waiting
for a whole field can never give p95 < 30 ms (the floor alone is 32.6 ms). That part is structural, not a
missing optimisation.

**What needs the morning:** beam racing is built and unit-tested, but it is off by default because three facts
can only be checked on the goggles. (1) Does VIDEO0 read the picture while it scans, or copy it at the push?
(2) How long before a vsync must a push happen to count for it (the "latch", assumed 0.3 ms)? (3) How many lines
after the vsync does row 0 start (assumed 41, the 1080p60 standard)? The probe (`exp_vsync`) measures the vsync
timing first; the race (`exp_race`) then shows its own late count, and a 240 fps camera shows the real gain.

## 2. Table 1: Latency reduction opportunities

| # | Idea (ELI15) | Where in Code | Est. Latency Saved (ms) | Status | Tradeoff / Notes |
|---|---|---|---|---|---|
| 1 | Hand the picture to the screen before it is finished, when the rest will be drawn ahead of the screen's scan (beam racing) | `n3_analog_disp.c` `race_decide`, `race_field_end`; rule in `n3_vsync.h` `n3_race_ok` | −12.6 mean, −12.8 p95 (NTSC model) | Flagged for Morning Test (`exp_race`) | 0.2–0.8 % torn redraws depending on margin; needs the screen to scan the surface live (no copy at push) |
| 2 | Listen for the screen's vsync and learn its exact rhythm (needed by #1, and shows the push-to-screen wait) | `vsync_probe_main` (HAL `duss_hal_display_wait_sync_signal`, one argument: the display instance) | 0 alone; enables #1 | Flagged for Morning Test (`exp_vsync`) | One FIFO 21 thread on core 3 that sleeps in the HAL; stops itself if the wait does not block |
| 3 | Make the screen redraw in step with the camera (genlock) | would use `duss_hal_display_timing_detail_set` / `set_frame_cycle` | −4.1 mean, −11.8 p95; −17 with #1 | Needs Research | A timing change is a display mode-set: risk of blank frames, and DJI's display stack owns the timing. The probe logs the 56-byte timing block to start from |
| 4 | Prestage in 64-row chunks and stop as soon as the field is complete, so the rest is drawn on all 3 cores | `try_prestage_yuv` (`PRESTAGE_CHUNK`) | 0–1.5 on fields whose last strip lands just before the commit | Fixed (default) | No pixel changes: every row is scaled on its own |
| 5 | Count frames that had to be redrawn from row 0 at the last moment (hidden 4–5 ms hitches) | `restage=` on the `shm3:` line | 0 (finds the hitches) | Fixed (default) | Bench plan asked for this counter |
| 6 | L2 pipelining (M7 starts the next USB batch early) no longer stays off for a whole session after one missing request | `s2_sdr_daemon_n3.c` `spec_retry_check` | ~1 per field (m7lag 1.25–2.0 → 0.25–1.0 ms, §36) for the rest of the session | Fixed (default) | A failed retry costs one 0.5 s stall; at most 2 retries before it stays off |
| 7 | Never start a session in the old Quality decoder because it was saved once | `load_and_apply_analog_conf` | ~35 (36 fps, `lat_us` ~40 ms vs ~4.4) | Fixed (default) | Quality still works for the session it is chosen in |
| 8 | Try the NV12 helper threads on other cores (A/B without a rebuild) | `helper_cores_read`, `render_lower` | 0–2 of `work_max_us` spikes (unknown) | Flagged for Morning Test (`exp_helper_cores`) | Cores 1–2 also carry the daemon's FIFO demod |
| 9 | Keep only the newest frame queued in VIDEO0 | `exp_disp_latest` (n3_disp_policy.h) | 0 on the goggles | Dead End | VIDEO0 is already latest-wins (`recyc_min_us` 12.7–15.2 < 16.9 ms) |
| 10 | Push every strip as its own frame | model policy `STRIP` | −7.5 mean | Dead End | Tears on 68.7 % of redraws |
| 11 | Late-latch the last strip only | model policy `LATE_LATCH` | −1.7 mean | Superseded by #1 | #1 does the same for every strip |
| 12 | Make the last decoder strip smaller than the others | `sdr/cvbs/cvbs.c` `strip_rows` | ~1 | Needs Research | Changes pixel output (golden hashes); would need its own opt-in and quality check |
| 13 | Let VIDEO0's hardware scaler stretch 640x480 to 1920x1080 | `duss_hal_display_plane_scale_set` | 0.9–1.4 (the scale at commit) | Needs Research | ABI and scaler quality unknown; the 4-tap scaler and OSD composition would move |
| 14 | Use DJI's vsync callback instead of a waiting thread | `display_register_vsync_callback` | same as #2 | Dead End for now | Callback signature unknown; #2 uses the documented-by-disassembly wait call |
| 15 | Wake on the recycle callback instead of 1 ms polling when all 4 surfaces are busy | `next_surface` | 0–1, rarely | Needs Research | Only when VIDEO0 holds every surface |
| 16 | Shorter header timeout for a pipelined request | `SPEC_HDR_TMO_MS` (500 ms) | removes 0.5 s stalls on a miss | Needs Research | Too short would call a slow M7 a missing request |
| 17 | Smaller I/Q demodulation batches | `iq_demod_main`, `IQ_SPSC_CHUNK`; `n3_iq_demod.h` 256-sample tiles | 0 | Dead End | The I/Q thread already takes whatever has arrived (up to 32 KiB, ~1 ms of QUAD I/Q) as soon as the USB thread wakes it; it never waits to fill a batch |
| 18 | PC streaming: let a frame that is a hair early through the 60 fps cap (a "60 Hz" monitor that really runs at 60.02 Hz had almost every frame held, up to a whole frame) | `device/video0-rx/v0_link.h` `v0_pace_ready` | 0.5–0.9 mean today (4–8 with a precise timer), and no more 16 ms bursts | Fixed (default) | Such a monitor is encoded at its own rate, at most 0.8 % above the cap; 75 and 144 Hz stay capped |
| 19 | PC streaming: ask Windows for a 1 ms timer (`timeBeginPeriod(1)`) | sender `main` | negative | Dead End | Simulated: raises the average hold on a capped 144 Hz monitor from 0.77 to 3.2 ms |
| 20 | PC streaming: let the goggles queue 2 frames instead of 3 | `src/openn3display/config.py` `video0_max_queued` | up to 16.7 when the PC sends faster than the panel shows | Flagged for Morning Test (existing setting, no rebuild) | More frames replaced if display callbacks come late |
| 21 | PC streaming: on dual-GPU laptops, shrink to 1080p NV12 on the Intel chip before the copy through the CPU (3.1 MB instead of 14.7 MB a frame at 1440p) | `n3_dxgi_nvenc.cpp` copy path | 2–4 | Needs Research | Moderate code risk; needs a PC measurement |
| 22 | PC streaming: on a still desktop send empty "still here" packets instead of re-encoding the same picture | `n3_dxgi_nvenc.cpp` repeat encodes | ~8 on the first frame after a pause | Needs Research (not built) | Still text would stop getting sharper |
| 23 | PC streaming: draw the mouse cursor on the GPU instead of reading it back every frame | `n3_dxgi_nvenc.cpp` cursor path | 0.2–1 | Needs Research | FPV sims usually hide the cursor |
| 24 | PC streaming: re-arm TCP quick-ack after each read on the goggles | `v0_rx_serve.h` | up to 40 on a keyframe slowed by TCP, usually 0 | Needs Research (not built) | One more system call per read (suspected effect) |
| 25 | PC streaming: no frame cap on 144 Hz monitors | host setting `--max-fps 0` | ~3 | Flagged for Morning Test (existing setting `max_fps`, no rebuild) | 2.4x the frames, less bitrate per frame |
| 26 | PC streaming: socket buffer sizes, slice output, 1-frame VBV, other decoder flags | sender / receiver | 0 | Dead End | No steady queue at 12 Mbps; the decoder needs whole frames; 1-frame VBV brings back dark-scene flashing |

## 3. Table 2: Bugs and issues

"Fixed?" Yes means fixed on this branch with a regression test that fails on the old code. Line numbers are
from the audit run.

| # | Issue (ELI15) | Area / File | Severity | Fixed? (Yes / No + Why) |
|---|---|---|---|---|
| 1 | One USB request that went missing turned L2 pipelining off for the rest of the session, about 1 ms lost on every field (old D4) | `s2_sdr_daemon_n3.c` `spec_read_hdr` | Medium | Yes: back on after 10 s, then 20 s (`tests/test_l2_retry.py`) |
| 2 | Choosing the Quality decoder once made every later session start in it: 36 fps and about 40 ms `lat_us` | `n3_analog_disp.c` `load_and_apply_analog_conf` | Medium | Yes: Quality lasts one session (conf harness in `test_phase1b_wiring.py`) |
| 3 | When the radio switch was busy, the menu supervisor gave up but kept its "starting the UI" lock, so the launcher's own UI start then failed | `n3_menu_supervisor.sh` | Medium | Yes |
| 4 | A guard that did not let go printed "ERROR:", so the PC app said the start failed while video was running (old S8) | `n3_analog_launcher.sh` | Medium | Yes |
| 5 | `status` and `scan` called the radio tool at a fixed path, so status could say "hook NO" while it worked (old S11) | `n3_analog_launcher.sh` | Low | Yes |
| 6 | The `.conf` reader took "x", "12x34" or 9-digit values as hex | `s2_rf_switch.sh` `is_hex_token` | Low | Yes |
| 7 | If the firmware version could not be read, the shell radio setup went ahead anyway; the compiled loader already refused (old S10) | `s2_rf_switch.sh` `cmd_setup` | Medium | Yes (`ALLOW_UNVERIFIED_FW=1` still opts out) |
| 8 | The daemon's debug `w32` command could write the page that tells the radio's second CPU where to store results, and that CPU does not check the address | `sdr/n3_mem_guard.h` | Medium | Yes |
| 9 | The recording ring and the MP4 writer disagreed on the end mark of the encoder's extra data, so a recording could fail | `n3_mp4.h` vs `n3_avc.h` | Low (suspected unreachable) | Yes |
| 10 | Pressing Stop while the PC sender was still starting was missed, so the stream did not stop | `src/openn3display/streamer.py` | Medium | Yes |
| 11 | A hand-edited settings file with the wrong kind of value (5572.0, "no", null) was accepted and crashed the app later, at startup in one case | `src/openn3display/config.py` | Medium | Yes: the bad key is reset with a warning |
| 12 | A settings file saved by Notepad or PowerShell 5.1 (with a hidden BOM mark) lost every setting | `config.py` `load_settings` | Medium | Yes |
| 13 | `analog-synth --duration 0` left the colour bars running forever with the DJI screen off | `cli.py`, `analog.py` | Medium | Yes: 1 to 600 s |
| 14 | A wrong `--band` or `--ch` gave a Python crash dump instead of a message | `cli.py` | Low | Yes |
| 15 | Tune sent the band to the goggles with spaces or line breaks left in | `analog.py` `tune` | Low | Yes |
| 16 | Saving a DVR clip to a folder that cannot be made crashed | `analog.py` | Low | Yes |
| 17 | The menu install trusted its callers to check the ELF64 files before touching `/vendor` | `analog.py` | Low | Yes: it checks them itself |
| 18 | PC streaming held back almost every frame of a "60 Hz" monitor that really runs a little fast | `device/video0-rx/v0_link.h` | Medium | Yes |
| 19 | "Monitor 2" could not stream a monitor plugged into the NVIDIA card of a laptop whose own screen is on the Intel chip | `n3_dxgi_nvenc.cpp` | Medium | Yes (the external-monitor case is not tested on hardware) |
| 20 | With two NVIDIA cards the encoder used the first one, even for a screen on the second (slow copy through the CPU) | `n3_dxgi_nvenc.cpp` | Low | Yes |
| 21 | The goggles receiver accepted `--max-queued 1`, which freezes the picture | `n3_video0_rx.c` | Low | Yes |
| 22 | CI said the pc-display tests ran with memory checkers (ASan/UBSan), but the scripts ignored the flags, so they never had | `.github/workflows/ci.yml` | Medium | Yes |
| 23 | The golden-output test was skipped on every CI run (the shallow checkout has no `main`) | `ci.yml`, `tests/test_goal4_exp_flags.py` | Medium | Yes |
| 24 | Tests could reach a real adb through a configured path, or kill the app's own adb server | `tests/conftest.py` | Medium | Yes |
| 25 | Tests did not block the Zadig download or its start with admin rights | `tests/conftest.py` | Low | Yes |
| 26 | Tests read the user's real `~/.openn3display/settings.json` | `tests/conftest.py` | Low | Yes |
| 27 | GitHub Actions were used by moving tags while the release job holds the signing key | `ci.yml`, `release.yml` | Medium | Yes: pinned to commits (checked against the tags) |
| 28 | A manual release run given a tag built the branch it was started from, not the tag | `release.yml` | Medium | Yes |
| 29 | The release tag was pasted straight into shell scripts; the whole workflow had write access | `release.yml` | Low | Yes |
| 30 | Two programs can take over the same dead lock at the same moment (old S6) | `s2_rf_switch.sh`, `n3_analog_launcher.sh` | Medium | No: it is the lock protocol around radio resets; needs a goggles test |
| 31 | A lock left by a killed radio switch blocks the UI for 120 s and then leaves no UI (owner not checked) | `n3_menu_supervisor.sh` | Medium | No: radio-reset vs UI ordering |
| 32 | A stale radio-switch lock can block guarded attach (suspected) | `n3_analog_launcher.sh` | Medium | No: same ordering |
| 33 | Closing the adb shell in the middle of a radio switch skips the automatic undo (old X11) | `s2_rf_switch.sh` | Medium | No: changes undo behaviour |
| 34 | The shell fallback loader skips the SHA-256 and CP-address checks the compiled loader does | `s2_rf_switch.sh` | Medium | No: radio staging path |
| 35 | Guarded-mode timers use the wall clock, so a clock jump ends or stretches guarded mode (old R5) | `n3_guard.h`, `n3_dvr.h` | Medium | No: changes guarded-mode behaviour |
| 36 | The hook's debug reads can touch L1C ITCM; its bench TX command has unbounded source and size | `s2_ap_hook.c` | Medium | No: the hooks have 3 B (AP) and 8 B (CP) free; report only |
| 37 | Smaller hook items: a signed overflow in channel scan, a read past what was checked in the QUAD seed, a possible endless wait | `s2_ap_hook.c` | Low | No: hooks |
| 38 | The launch lock has no age rule; the compiled loader's UI check ignores `init.svc` | launcher, `n3_lk_load.c` | Low | No: UI start ordering / radio guard binary |
| 39 | Recorder small items: a time difference that can wrap, a leaked file handle, numbering stops at DJI_9999, `nice +8` may fail | `n3_avc.h` | Low | No: for the next recorder change |
| 40 | Decoder small items: missing range checks in `apply_cfg`, counters that can grow without bound, an error code never sent | `sdr/cvbs/cvbs.c` | Low | No: touches decoder state and golden hashes |
| 41 | Conf save ignores write errors, `parse_dec` can overflow, the DVR file handle leaks into the radio switch child | renderer, daemon | Low | No |
| 42 | The menu's choice file is rewritten in place; its crash guard uses the wall clock; `conf_get_int` has no range check; the supervisor splits trigger lines with wildcard expansion | `mod_n3_menu.c`, `n3_conf.h`, supervisor | Low | No: stamped `.so` / our own input files |
| 43 | With `--max-fps` above `--fps` the encoder budgets for the lower rate (bitrate up to 2x) | `n3_dxgi_nvenc.cpp` | Low | No: needs a decision on which flag sets the rate |
| 44 | On old GPUs without the D3D11 video processor a resolution change freezes the stream silently | `n3_dxgi_nvenc.cpp` | Low | No: rare; proposal is a clear refusal |
| 45 | The receiver's timed waits use the wall clock (suspected) | `n3_video0_rx.c` | Low | No: small benefit, another binary change |
| 46 | FFmpeg for the signed release comes from a moving URL with no checksum; the adb fallback is not pinned | `release.yml` | Medium | No: someone has to choose a fixed build and its hash |
| 47 | Only 21 native suites run under ASan/UBSan | `ci.yml` | Medium | No: no ASan on this PC to prove the rest pass first |
| 48 | Older audit items re-checked and still open: D3 (DUAL latch keys on site 13 but N3 sync fails as 16/17), D6 (file writes on real-time threads), D7 (-3 ignored by search, set-nf and others), D8–D11, H1, H3, H5, H6, H8, H9, R3 (the FIFO display thread writes logs and conf), R4 (`next_surface` polling), C1–C5, X1–X10, X12, X13 | see `docs/audit/2026-12-20-analog-audit.md` | Low–Medium | No: unchanged tonight; S1–S4, S8, D1, D2, D5, R1, R2 are fixed, S10 and S11 partly |

## 4. Table 3: Gaps

| # | Gap (ELI15) | Area / File | Fixed? (Yes / No + Why) |
|---|---|---|---|
| 1 | Nobody has measured Analog glass-to-glass with a camera yet, so every latency number is a model or a log counter | bench | No: needs the 240 fps camera (morning Step 4) |
| 2 | No counter showed how often a frame had to be redrawn from row 0 at the last moment | `n3_analog_disp.c` | Yes: `restage=` on the `shm3:` line |
| 3 | No measurement of the panel's vsync timing existed before changing push timing | `n3_analog_disp.c` | Yes: opt-in `exp_vsync` (`vs_p_us`, `vs_jit_us`, `q_us`) |
| 4 | The Core 1–2 helper affinity A/B needed a rebuild | `n3_analog_disp.c` | Yes: opt-in `exp_helper_cores` |
| 5 | Beam racing and genlock were not in the latency model | `tools/audit/latency_model.py` | Yes: `--race` (tested) |
| 6 | Prebuilt binaries could ship without a checksum line; checksum lists could be malformed; the app's push list could drift from the checksum list | `device/prebuilt/`, `host/`, `bundle.py` | Yes: `tests/test_manifest_integrity.py` |
| 7 | A shipped script with no source copy was not caught; Windows line ends in other device scripts and `.conf` files were not checked | `device/**` | Yes |
| 8 | A PC build or an unstripped build could be committed as a goggles binary | `device/prebuilt/**` | Yes |
| 9 | The receiver's and renderer's copies of the shared picture layout were compared at only 4 offsets | `sdr/sdr_shm3.h`, `n3_analog_disp.c` | Yes: field by field (`tests/test_shm_layout.py`) |
| 10 | Untested: gain request parsing, the real `n3_cp_offsets.conf`, the FM phase table, the USB driver helper, the test stand-ins themselves | various | Yes: new tests |
| 11 | Two C test programs were never built or run | `sdr/test_n3_freeze.c`, `sdr/test_n3_log_ring.c` | Yes, and a forgotten C test now fails the suite |
| 12 | Screen-locked (genlock) or retimed panel | display HAL | No: a mode-set with blanking risk; needs research on the goggles |
| 13 | The `/vendor` menu install never checks the stock mod's MD5, which the project's safety rules ask for (old S7) | `src/openn3display/analog.py` | No: the repo has no reference MD5; it has to be captured from the bench goggles |
| 14 | The CLI has no top-level error handler: a goggles timeout prints a crash dump | `cli.py` | No: touches every command |
| 15 | `analog-uninstall` gives up when the launcher is missing (`analog-uninstall-all` works) | `analog.py` | No: device-side behaviour |
| 16 | The bundle's boot hook removes live locks (old S5) | `bundle.py` | No: lock ordering, needs a goggles test |
| 17 | The battery % may come from an old line of the goggles log (suspected) | `device.py` | No: unverified |
| 18 | Goggles logs go into the support ZIP unscrubbed (PC paths are scrubbed, nothing is uploaded) | `diagnostics.py` | No: low risk |
| 19 | Portrait monitors are streamed sideways; sizes above 1920x1080 are accepted | sender, receiver | No: needs rotation and display checks |
| 20 | The FFmpeg modes still count monitors per graphics chip, unlike the native sender now | `streamer.py` | No: separate change |
| 21 | The PC battery overlay reads up to 4 MiB of `system.log` every 3 s; a failed receiver setup does not bring the DJI UI back if the app is gone | `n3_video0_rx.c` | No |
| 22 | No test of the fp16 picture path the goggles run, nor of the NEON grain path; `n3_shm.h` attach and restart are untested | decoder, `n3_shm.h` | No: needs a tolerance model / Unix sockets (ubuntu job) |
| 23 | Hook fixes have almost no room (AP 3 B, CP 8 B free) | `s2_ap_hook.c`, `s2_cp_hook_n3.c` | No: needs code removed elsewhere plus a goggles test |
| 24 | The menu's log line still says "Kill switch" | `mod_n3_menu.c` | No: changing the string changes the stamped `.so` |
| 25 | The cost-model test skips in CI (no ARM toolchain there) | `tests/test_sim_diversity_2rx.py` | No |
| 26 | `AGENT_KT.md`, `ANALOG_RESEARCH.md` and the PC docs do not yet describe `exp_vsync`, `exp_race`, `exp_helper_cores`, `restage=`, the pacer slack or the all-adapter monitor count | docs | No: those files carry another session's uncommitted edits tonight; this report is the reference until then |

## 5. Morning goggles test plan (about 10 minutes)

Set the adb path once in PowerShell 5.1, then run each block in order. Every block pipes LF-only text to
`adb shell sh`. Only files under `/data/local/tmp/odji/` are written; nothing touches `/vendor` or `/system`.

```powershell
$adb = "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\Google.PlatformTools_Microsoft.Winget.Source_8wekyb3d8bbwe\platform-tools\adb.EXE"
```

**Step 1 (1 min). Install the branch build and start Analog on a known transmitter (R5 here).**

```powershell
.\.venv\Scripts\openn3display.exe analog-install
.\.venv\Scripts\openn3display.exe analog-start --band R --ch 5
```

**Step 2 (2 min). Baseline with no experiment.** Wait 60 s, then:

```powershell
@'
grep "shm3:" /data/local/tmp/odji/analog_disp.log | tail -n 5
grep -c "pipelining off" /data/local/tmp/odji/sdr_daemon.log
grep -c "ABORT: unsupported" /data/local/tmp/odji/rf-switch.log
grep "\[perf\]" /data/local/tmp/odji/sdr_daemon.log | tail -n 2
'@ -replace "`r`n", "`n" | & $adb shell sh
```

Pass: `fps=` 59.5 or more, `lat_us=` p50 4–5 ms (v0.6.2: 4.3–4.5), `restage=` 0 in most lines (1 after a menu
opens is fine), `l2=1` in `[perf]`, `0` for both counts (the second one counts radio setups the
firmware check refused; it is now stricter, so a refusal here means the version could not be read). Write down `lat_us`, `work_max_us` and `restage` as the baseline.

**Step 3 (1 min). vsync probe.**

```powershell
@'
touch /data/local/tmp/odji/exp_vsync
sleep 8
grep "exp_vsync" /data/local/tmp/odji/analog_disp.log | tail -n 3
grep "shm3:" /data/local/tmp/odji/analog_disp.log | tail -n 2
'@ -replace "`r`n", "`n" | & $adb shell sh
```

Pass: `exp_vsync probe on`, a `timing rc=0 words=...` line (copy it into the notes), then `vs_ok=1`,
`vs_p_us=` 16600–16700, `vs_jit_us=` under 500, `vs_err=0`, `q_us=` p50 between 0 and 16700. Fail: `probe
stopped` or `vs_ok=0` after 8 s → stop here, remove the flag (Step 6) and note the log lines: beam racing cannot
run without a vsync grid.

**Step 4 (3 min). Beam racing, margin 1 ms.**

```powershell
@'
echo 1000 > /data/local/tmp/odji/exp_race
sleep 20
grep "exp_race" /data/local/tmp/odji/analog_disp.log | tail -n 1
grep "shm3:" /data/local/tmp/odji/analog_disp.log | tail -n 5
'@ -replace "`r`n", "`n" | & $adb shell sh
```

Pass: `race=` 60 or more per 2 s line (of about 120 frames), `race_late=` at most 1 % of `race=`, `race_abort=`
0–1, `field_us=` 16683 ± 50 (NTSC) or 20000 ± 50 (PAL), `fps=` unchanged. Look at the goggles: wave a hand in
front of the camera. A horizontal band of an older picture that flickers often is a fail. Then do the 240 fps
glass-to-glass shot (LED at the camera, goggles screen) with and without the flag: pass is 8 ms or more less with
the flag (model: −12.6 ms mean). If `race_late=` is high: `echo 2000 > /data/local/tmp/odji/exp_race`. If the
gain is zero with no tears, the latch is longer than 0.3 ms: try `echo 1000 1000 > /data/local/tmp/odji/exp_race`.

**Step 5 (2 min, optional). Helper core A/B** (read at renderer start, so restart Analog):

```powershell
@'
echo 0 2 > /data/local/tmp/odji/exp_helper_cores
'@ -replace "`r`n", "`n" | & $adb shell sh
.\.venv\Scripts\openn3display.exe analog-stop
.\.venv\Scripts\openn3display.exe analog-start --band R --ch 5
```

After 60 s run the Step 2 block again. Pass for keeping it as a candidate: `work_max_us` maxima lower than the
baseline and `fps=` unchanged. Also check the log for `exp_helper_cores 0 2`.

**Step 6 (1 min). Clean up and return to stock.**

```powershell
@'
rm -f /data/local/tmp/odji/exp_vsync /data/local/tmp/odji/exp_race /data/local/tmp/odji/exp_helper_cores
'@ -replace "`r`n", "`n" | & $adb shell sh
.\.venv\Scripts\openn3display.exe analog-stop
@'
mount | grep " /vendor " | grep -c " ro,"
getprop init.svc.dji_glasses
getprop dji.glasses_service
grep -c 0x1c00 /proc/net/unix
getprop init.svc.dji_gfsk_agent
getprop init.svc.sys_perf_log
getprop init.svc.dji_media_server
'@ -replace "`r`n", "`n" | & $adb shell sh
```

Pass (STOCK_DIGITAL): `1`, `running`, `1`, `1`, `running`, `running`, `running`.

PC streaming is not in these 10 minutes. Its two candidates (Table 1 #20 and #25) are existing settings and
need a separate PC streaming session with the 240 fps camera; the pacer fix (#18) is on by default.

Also worth one look when there is time: choose **Settings > Decoder > Quality**, stop and start Analog, and check
the picture starts in Hybrid with the log line `saved preset=Quality not restored at start`.

## 6. What was verified where

| What | Offline (this run) | On the goggles |
|---|---|---|
| Race/genlock numbers | `tools/audit/latency_model.py --race`, `tests/test_latency_race_model.py` | Step 4 + 240 fps camera |
| Race rule, vsync grid, flag parsing | `test_n3_vsync.c` (incl. a 20,000-field jittered NTSC run: 0.30 % late, last row shown 11.8 ms sooner) | Steps 3–4 |
| Renderer wiring (opt-in gates, no double push, restage=, chunks) | `tests/test_exp_vsync_race.py`, `test_phase1b_wiring.py`, NDK build with `-Wall -Wextra`, no warnings | Steps 2–4 |
| L2 retry | `tests/test_l2_retry.py` (daemon code compiled around a fake clock) | only seen if a miss happens: `pipelining back on` in `sdr_daemon.log` |
| Quality not restored | conf harness in `test_phase1b_wiring.py` | optional check above |
| HAL calls (`wait_sync_signal`, `timing_detail_get`) | disassembly of `libduml_hal.so` / `libdisp_eng.so` only | Step 3 |
| Audit fixes (app, PC streaming, scripts, guards, tests, CI) | regression tests per row of Table 2 | PC streaming and script fixes only show on a normal session |
| Rebuilt binaries | `build_userspace.ps1` (daemon, renderer; loader and menu `.so` rebuild to the same bytes), receiver and sender rebuilt reproducibly; every `SHA256SUMS.txt` passes `sha256sum -c` | Step 1 installs them |
| Whole branch | `.\.venv\Scripts\python.exe -m pytest -q tests`: **1368 passed, 0 failed, 0 skipped** (512 s), run after the final rebuild | – |
