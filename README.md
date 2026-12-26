<div align="center">

<img src="docs/images/banner.svg" alt="N3 Hub for DJI Goggles N3" width="100%">

<br><br>

[![CI](https://github.com/KOSTAKISapoTaTemu/GogglesN3VR/actions/workflows/ci.yml/badge.svg)](https://github.com/KOSTAKISapoTaTemu/GogglesN3VR/actions/workflows/ci.yml)
![Goggles](https://img.shields.io/badge/goggles-DJI%20N3-2a2d32)
![Firmware](https://img.shields.io/badge/firmware-01.00.0900-f0b64a)
![Windows](https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-6aa9ff)
![PC streaming latency](https://img.shields.io/badge/PC%20streaming-25--30%20ms-4cc38a)
![Analog](https://img.shields.io/badge/analog-60%20fps-4cc38a)
[![License](https://img.shields.io/badge/license-GPL--3.0--or--later-8b909a)](#license)

**N3 Hub** combines analog FPV and PC streaming for DJI Goggles N3. SteamVR integration is planned and is not available yet.

**[Quick start](#quick-start)** · **[Features](#features)** · **[How it works](#how-it-works)** · **[Documentation](#documentation)** · **[Uninstall](#uninstall)** · **[Support](#support-the-project)**

</div>

---

N3 Hub carries forward analog FPV and PC streaming from [OpenN3Display v0.6.3](https://github.com/nitinbngowda/OpenN3Display/tree/v0.6.3):

| Mode | What you get |
|---|---|
| 🖥️ **PC screen on the goggles** | Plug in USB-C, click **Start streaming** and fly your simulator in the goggles. 1080p at 60 fps, **25–30 ms** from screen to goggles. |
| 📡 **Analog FPV without a module** | The goggles' own radio receives 5.8 GHz analog video at **59.9–60.0 fps** in color. It only receives; transmitting is blocked in software. |

Neither needs a change to the goggles' system partitions while a PC is connected. To use Analog without a PC, the app adds a menu to the goggles, and you can remove it again.

## SteamVR

**Coming soon.** Head tracking and SteamVR support are in development. The current app does not send tracking data to SteamVR.

## Upstream and license

N3 Hub is derived from OpenN3Display v0.6.3 and is distributed under GPL-3.0-or-later, alongside the licenses listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). This project is independent and is not endorsed by DJI or the OpenN3Display maintainer.

> [!IMPORTANT]
> This works on **firmware `01.00.0900` only**. Don't update the goggles to `01.00.1000` or later: that closes the access the app needs.
> The project is unofficial and not connected to DJI. Use it at your own risk and read [Safety & Recovery](docs/SAFETY.md) first.

## Screenshots

These screenshots are inherited from OpenN3Display v0.6.3; they do not show the new SteamVR page.

<div align="center">
<table>
<tr>
<td width="50%"><img src="docs/images/app-stream.png" alt="The Stream page with connection, bitrate and encoder"></td>
<td width="50%"><img src="docs/images/app-analog.png" alt="The Analog page while receiving on channel R5"></td>
</tr>
<tr>
<td align="center"><b>Stream</b> your PC screen</td>
<td align="center"><b>Analog</b> with one click per channel</td>
</tr>
<tr>
<td colspan="2"><img src="docs/images/goggles-analog.png" alt="Analog on the goggles: status corners in flight, the first page of tiles, the channel grid and the Receiver tiles"></td>
</tr>
<tr>
<td colspan="2" align="center"><b>On the goggles:</b> flying with the status corners, the tile menu, the channel grid and <b>Settings &gt; Receiver</b></td>
</tr>
</table>
<sub>The app is shown with sample values. The goggles screens come from the real drawing code, over a painted background.</sub>
</div>

## Features

### 🖥️ PC streaming

- **One click, or `Ctrl+Alt+S`** from inside a fullscreen simulator.
- **Two connections.** *Fast* takes 25–30 ms and needs a one-time network setup that the app does for you. *Plug and play* needs no setup and is about 10 ms slower.
- **NVIDIA, Intel and AMD.** The app finds the hardware encoder by itself. NVIDIA is the fastest; the 25–30 ms were measured with it.
- **Older NVIDIA cards work too.** The sender picks the newest NVENC version your driver supports (API 12.2 to 13.1), so a GTX 970 or GTX 10xx on an older driver runs as well as a current RTX card.
- **Checks before it starts.** USB, ADB, firmware, Analog, encoder and network are checked while the DJI screen is still on. The first problem is shown with a button that fixes it.
- **Battery and temperature on the goggles**, not on your PC monitor.
- **The DJI screen comes back by itself** when you stop, close the app or lose the connection.
- **Everything in one download, and it updates itself.** The Portable and single-.exe releases include the OpenDJI helpers. **Check for updates** on the **Device** page downloads a new version, checks it and restarts the app.

### 📡 Analog FPV

- **All 40 channels** (bands A, B, E, F and R), from the app or with the joystick in flight.
- **Find channel** (on the goggles, or **Scan channels** in the app) searches for your drone and switches to it. With one transmitter on A1, 10 of 10 searches ended on the right channel ([test](docs/ANALOG_RESEARCH.md#324-the-new-version-on-the-goggles)).
- **Four antennas (QuadFusion).** By default the goggles combine all four antennas into one cleaner picture. Under **Settings > Receiver > Antenna** in the goggles menu you can choose Dual, Auto, 2 or 3 instead.
- **10 or 20 MHz bandwidth**, chosen under **Settings > Receiver > Bandwidth** in the goggles menu. 20 MHz runs at 60 fps on one antenna (Auto) and takes effect at the next start (the tile shows "20 MHz next start" until then).
- **Richer color and cleaner lines:** full saturation by default, plus filters that remove bright streaks and single-line color flashes. The four filters are under **Settings > Filters**: **Streak filter**, **Mono comb** and **Weak-signal adapt** are on by default, **Chroma smooth** can be turned on.
- **Recording to the SD card** as 1080p MP4 at about 60 fps, with AVI as a fallback. **Settings > Recording** picks *MP4 clean*, *MP4 + HUD* (with the goggles' text in the clip) or *AVI*. The **Clips** tile replays the newest clips on the goggles in real time, and the app copies the last one to the PC.
- **A simple HUD in the Barlow font**, drawn at the display's full 1920×1080 with its own icons. Bottom right: signal bars with dB and a trend arrow, the goggles' battery in percent, and the recording time. Bottom left: antenna, frequency and bandwidth; this corner hides itself after 6 s and comes back when the menu opens, the channel or antenna changes, or the signal gets weak. A weak signal turns the bars and dB amber; without a signal the corner reads **No signal** and a card asks whether the drone is on and on the right frequency. In 4:3 both corners stack in the black side bars.
- **A menu of tiles** at the top left. The first page has **Channel**, **Record**, **Find channel**, **Shape**, **Colour**, **Status**, **Clips**, **Settings** and **Analog** (to leave). **Settings** opens **Picture** (brightness, contrast, sharpness, gamma, black and white, video system), **Filters**, **Receiver** (antenna, decoder, auto level, NTSC V-sign, bandwidth) and **Recording**; a helper line under these tiles says what the selected one does. **Channel** opens a grid of all 40 channels, where a dot marks the ones that stood out in the last search.
- **Works without a PC** once installed: open **Settings > Analog** on the goggles.

### 🛟 Install and recovery

- **Install, Update or Repair.** The app compares the goggles with its own files and offers only what is needed. Updates keep your channel, settings and recordings.
- **Undo built in.** The vendor partitions are backed up before they are changed, every file is verified, and a failed switch puts the old version back.
- **One click to remove everything** and return to stock.
- **Support report** as a ZIP from the **Logs** page, without your Windows user name.

<details>
<summary><b>Technical details of Analog</b></summary>

<br>

- **Radio:** the Sparrow2 changes are in RAM only and disappear at power-off. At 10 MHz (15.36 MSPS) the radio's CP core combines all four antennas coherently (maximum-ratio combining) and streams 8-bit I/Q to the goggles. There, a NEON thread on the A55 cores runs a 9-tap 6 MHz complex IF low-pass filter, the FM demodulator and a click blanker. DUAL, AUTO, ANT2 and ANT3 stay selectable.
- **20 MHz:** selectable under **Settings > Receiver > Bandwidth** on the goggles and no longer experimental. It always runs AUTO on one antenna: 30.72 MSPS is averaged in pairs down to 15.36 MSPS, with the pipelined chord DC fit and the same A55 NEON IF filter, at 60 fps.
- **Dashed lines:** a DC tracker in the radio hook removes most of them. It is on by default since 16 December 2026. To turn it off, create `/data/local/tmp/odji/no_dcfit` on the goggles. Not tested yet: PAL, a start after a power-on, and an O4 link afterwards ([§33.7](docs/ANALOG_RESEARCH.md#337-the-tracker-ships-and-is-on-by-default-2026-12-16)).
- **Decoder:** 3-line adaptive comb filter for color, NEON, 640×480 motion-adaptive deinterlacing (`ADAPTIVE`) by default: no 16.7 ms stale field on motion as with the old `WEAVE` default. The streak filter, a clamp for single-line color burst and timing outliers, and the black-and-white line comb are on by default, and the receiver queues its next radio request early (L2), which halves the radio-to-host lag. To turn L2 off, create `/data/local/tmp/odji/no_pipe_epoch`. Measured on the goggles at 60 FPS on a strong signal; not tested yet at flight range, with PAL, or glass-to-glass ([§36](docs/ANALOG_RESEARCH.md#36-phase-1--phase-2-latency-reduction-and-picture-quality--live-goggles-ab-bench-2026-12-18)).
- **Renderer:** `n3_analog_disp` draws straight to `/dev/dji_display`. The default `HYBRID` mode needs 7.4–7.5 ms per frame in 16:9 and 9.2 ms in 4:3, of 16.7 ms available.
- **Recording:** hardware H.264 at 12 Mbit/s. It needs an SD card, keeps 256 MiB free, and a clip survives a crash with at most about 3 s lost. Replay on the goggles decodes in several threads straight to NV12, in real time.
- **Controls:** OK opens the tile menu, the joystick moves between tiles, OK on a setting steps to its next value, Back goes up one page, and holding Back for 1.2 s leaves Analog. A push of the joystick while the menu is closed opens the channel grid straight away. The menu shows `Loading menu` until DJI's joystick is ready, about 24 s after the start; if it is not ready after 60 s, OK only starts and stops recording and channels are changed from the PC app.
- **While Analog runs**, `dji_gfsk_agent` and `dji.media_server` are paused and started again afterwards.

Measurements, dead ends and memory maps are in [ANALOG_RESEARCH.md](docs/ANALOG_RESEARCH.md).

</details>

## Quick start

### What you need

- DJI Goggles N3 on firmware `01.00.0900`, with **Settings > About > OTG Wired Connection** set to **OFF**
- A Windows 10 or 11 PC (x64) and a USB-C cable
- For recording: an SD card in the goggles

### App availability

N3 Hub does not have a compiled release yet. Build the Windows app from source using the steps below. The app requires DJI Goggles N3 firmware `01.00.0900` for the upstream analog features.

When a release is published, connect the goggles with USB-C and open `N3Hub.exe`.
If prompted, install WinUSB only for **BULK Interface (Interface 4)** in Zadig, then click **Connect** in N3 Hub.
**PC screen:** open **Stream** and click **Start streaming**.<br>
   **Analog:** open **Analog**, click **Install** and restart the goggles when asked. The battery must be at 40 % or more.

The [setup guide](docs/SETUP.md) explains every step.

### From source

```powershell
git clone https://github.com/KOSTAKISapoTaTemu/GogglesN3VR.git
cd GogglesN3VR
python -m pip install -r requirements.txt
python -m pip install -e .
python -m openn3display
```

### Build the app

```powershell
# Portable folder and ZIP with everything inside
.\build_exe.ps1 -Portable

# Single .exe that uses the FFmpeg and ADB on your PC
.\build_exe.ps1
```

Both end up in `dist\`.

### Update

1. On the **Device** page, click **Check for updates**, then **Update app**. The download is checked before anything changes and the app restarts. Or unzip the new version yourself and open it. Your settings are kept in `%USERPROFILE%\.n3hub`.
2. Connect the goggles. If their version is older, the **Analog** page shows **Update now**. Don't uninstall first.
3. Restart the goggles when asked. The app checks that Analog came back.

PC streaming needs no update step: its receiver is copied again at each start.

## Command line

The same functions are available as `n3hub <command>`:

| Task | Commands |
|---|---|
| Stream | `stream`, `probe-gpu`, `restore` |
| Goggles | `status`, `enable-adb`, `install-persist`, `uninstall-persist`, `persist-status` |
| Backups | `backup-vendor`, `verify-backups` |
| Install Analog | `analog-status`, `analog-update`, `analog-install`, `analog-install-menu`, `analog-remove-menu`, `analog-uninstall`, `analog-uninstall-all` |
| Use Analog | `analog-start`, `analog-stop`, `analog-tune`, `analog-scan`, `analog-dvr`, `analog-synth` |

Examples are in the [setup guide](docs/SETUP.md#4-headless-cli-usage).

## How it works

```mermaid
flowchart LR
    subgraph PC["Windows PC"]
        A["Desktop<br/>(DXGI capture)"] --> B["Color conversion<br/>(D3D11, on the GPU)"] --> C["H.264 encoder<br/>(NVENC, 1.5-2.1 ms)"]
    end
    subgraph G["DJI Goggles N3"]
        D["n3_video0_rx"] --> E["Hardware decoder<br/>(2-5 ms)"] --> F["Display plane VIDEO0<br/>+ battery overlay"]
        R["5.8 GHz radio<br/>(Sparrow2, receive only)"] --> S["s2_sdr_daemon<br/>(video decoder)"] --> T["n3_analog_disp<br/>(scaling, menu, HUD)"] --> U["Display<br/>+ MP4 recording"]
    end
    C -->|"USB, TCP port 5572"| D
```

The upper path is PC streaming, the lower one is Analog. Only one of them runs at a time.

<details>
<summary><b>How the latency went from 95 ms to 25 ms</b></summary>

<br>

Measured by filming a millisecond clock on the PC next to the goggles.

| Step | What changed | Latency |
|---|---|---|
| Start | FFmpeg with CPU scaling, stock `/vendor` receiver | 95–100 ms |
| Receiver settings only | Reordering off, smaller input buffers | 95–100 ms |
| GPU encoding | `d3d11-nvenc` without CPU scaling | 50–60 ms |
| Fewer receiver buffers | 4 instead of 7, real timestamps | 38–52 ms |
| `n3_video0_rx` | Own receiver, nothing written to `/vendor` | 40–55 ms |
| **`n3_dxgi_nvenc.exe` (default)** | **Own sender instead of FFmpeg** | **25–30 ms** |

*Plug and play* (`usb-adb`) adds about 10 ms. Intel Quick Sync through FFmpeg measured 120 ms or more, because it buffers frames internally.

The result varies by a few milliseconds because the PC monitor and the goggles refresh independently. DJI's own O4 link takes about 24–32 ms. All variants are in [RESEARCH.md](docs/RESEARCH.md).

</details>

## Uninstall

Click **Uninstall** on the **Device** page, or run `n3hub analog-uninstall-all`. Then restart the goggles. That removes the Analog menu, its files and Persistent Root. Recordings stay on the goggles.

If you only streamed your PC screen, nothing starts with the goggles. A small receiver and its log stay in `/data/local/tmp/odji` until you uninstall.

## Documentation

| For users | |
|---|---|
| [Setup guide](docs/SETUP.md) | Installing, connecting, command line, building |
| [Safety & Recovery](docs/SAFETY.md) | What is written where, backups, getting back to stock |
| [Changelog](CHANGELOG.md) | What is new and what was tested |

| For developers | |
|---|---|
| [Knowledge transfer](docs/AGENT_KT.md) | Ground rules, address map, known traps, code map |
| [Analog research](docs/ANALOG_RESEARCH.md) | Radio, decoder, recording and bench results |
| [Streaming research](docs/RESEARCH.md) | Latency measurements, display and encoder findings |
| [Hardware census](docs/HARDWARE_AND_HEADTRACKING.md) | What is inside the N3, and head tracking |
| [References](docs/REFERENCES.md) | Every project and tool this builds on |
| [Contributing](CONTRIBUTING.md) | Safety, licensing and tests |

## Support the project

Bug reports help. Please attach the report from the **Logs** page.

## Credits

N3 Hub carries forward OpenN3Display v0.6.3 and its credits. OpenN3Display builds on the work of the DJI goggles research community:

- **[OpenDJI](https://github.com/open-dji/OpenDJI)** (MIT): N3 root and ADB research, the safe `/vendor` update method, the file validator and the first PC receiver.
- **AnalG3N** (GPL-3.0-or-later): the Sparrow2 receiver and the analog video decoder that ours descends from.
- **djAI** (MIT): the AVI picture decoder and the basis of the DC tracker.
- **OpenGoggles** (MIT): antenna and gain safeguards, and the NTSC color calibration.
- **analog-n3** (GPL-3.0-or-later): weak-signal lock and N3 calibration findings.
- **E420Z**: public documentation of the stream format.
- **free-visor, tinkerglass, OpenG3 and toolya**: published research. No code was copied from them.
- **[ArmasF31](https://github.com/ArmasF31/dji-goggles-n3-pc-stream)**: the idea of showing battery and temperature while streaming.

Tools: [NVIDIA Video Codec SDK](https://developer.nvidia.com/nvidia-video-codec-sdk), [Khronos OpenMAX IL](https://www.khronos.org/openmax/), [FFmpeg](https://ffmpeg.org/), [Android Platform-Tools](https://developer.android.com/tools/releases/platform-tools), [Zadig](https://github.com/pbatard/libwdi), [PyUSB](https://github.com/pyusb/pyusb), [libusb](https://libusb.info/), [PyInstaller](https://pyinstaller.org/) and the Barlow font. The full list with licenses is in [REFERENCES.md](docs/REFERENCES.md).

## License

Copyright (c) 2026 nitinbngowda and N3 Hub contributors. **N3 Hub is free software under the GNU General Public License, version 3 or later** ([LICENSE](LICENSE)).

- You may use, share, change and sell it. If you pass it on, changed or not, you have to pass on the source code and these same rights too.
- Our own programs that use DJI's or NVIDIA's closed libraries come with a [linking permission](THIRD_PARTY_NOTICES.md#11-linking-permission-gpl-30-section-7) for that.
- The analog radio and decoder code descends from AnalG3N and is under the same license.
- Files from OpenDJI and djAI stay under **MIT** ([LICENSE-MIT](LICENSE-MIT)).
- It comes without any warranty.
- Earlier versions stay under the license they came with: MIT up to v0.3.4, PolyForm Strict for our own code in v0.4.0 and v0.4.1.
- Bundled tools keep their own licenses. [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) lists every file.
