---
name: n3-pc-stream-host
description: Windows host GUI/CLI (src/openn3display/), AppState FSM, DUML/RNDIS bring-up, zero-copy DXGI->D3D11->NVENC sender (host/dxgi-nvenc-sender/n3_dxgi_nvenc.cpp), Optimus multi-GPU routing, and direct VIDEO0 receiver (device/video0-rx/n3_video0_rx.c). Invoke when working on PC-to-goggles streaming, latency optimization, NVENC/DXGI capture, RNDIS/ADB device lifecycle, or the Windows Tkinter UI.
---

# OpenN3Display PC Streaming, DXGI/NVENC & Windows Host App

Use this guide when modifying Windows host orchestration (`src/openn3display/`), the native C++ sender (`host/dxgi-nvenc-sender/`), or the N3 `VIDEO0` receiver (`device/video0-rx/`).

## 1. End-to-End Architecture (`25–30 ms` Glass-to-Glass Target)

1. **Windows Native Sender (`host/dxgi-nvenc-sender/n3_dxgi_nvenc.cpp`):**
   - Captures desktop via **DXGI `IDXGIOutputDuplication`** (handles Optimus laptops where Adapter 0 Intel iGPU owns the panel while Adapter 1 NVIDIA dGPU hosts NVENC).
   - Converts sRGB → limited-range BT.709 NV12 via **D3D11 VideoProcessor**.
   - Encodes H.264 via **`nvEncodeAPI64.dll`** using bounded-QP VBR (`minQP=12`, `maxQP=34–36`, 2-frame VBV, `lowDelayKeyFrameScale=2`, explicit BT.709 VUI) — avoids the 2-second dark-screen IDR flashing seen with tight frame-1 CBR.
   - Sends length-prefixed Annex-B frames over RNDIS USB (`192.168.60.2`, or ADB reverse/TCP).
   - Caps its rate with `--max-fps`, sends an IDR on connect and on the receiver's request, and retries a dropped link for `--reconnect-sec` (`device/video0-rx/v0_link.h`, `docs/RESEARCH.md` §3.7).
   - Rebuild after edits with `host/dxgi-nvenc-sender/build.ps1` and keep `host/dxgi-nvenc-sender/SHA256SUMS.txt` synced (`build_exe.ps1` enforces it).

2. **N3 Direct Receiver (`device/video0-rx/n3_video0_rx.c`):**
   - Bypasses `/vendor` OMX completely (**zero `/vendor` writes**) and drives `/dev/ion0`, `/dev/vdec0` (`no_reorder=1`, `stride_align=256`), and `/dev/dji_display` via `libduml_hal.so` + `libduml_vcodec.so`.
   - Renders decoded PC stream onto `plane 4` (`VIDEO0`) and Battery/SoC Temp OSD onto `plane 5` (`gfx0`, `OSD_W=384` → `stride=1536` matching `256`-byte VOP alignment to avoid diagonal pixel shear).
   - Rebuild via `device/video0-rx/build.sh` (`aarch64-linux-android28-clang`) and keep `device/prebuilt/SHA256SUMS.txt` synced.

3. **Legacy `/vendor` Mod (`device/pc-display/`):**
   - Not used on the default `VIDEO0` path. Maintain backward safety and run ASan/UBSan host tests (`device/pc-display/test_host.sh`, `test_pc_omx.sh`).

## 2. Windows Python Host Rules (`src/openn3display/`)

- **UI & Concurrency (`state.py`, `app.py`):**
  - Keep GUI actions serialized through `AppState` FSM and `DeviceTaskRunner` — never spawn conflicting ADB/USB operations concurrently from Tkinter callbacks.
  - Refresh checklists and status cards atomically after install/uninstall/stop transitions so UI indicators never go stale.
  - Stop any active Analog session before running `uninstall_everything()`, and support cleaning older/prior-version installs safely even when newer markers aren't present.
- **Safety & Compatibility (`compat.py`, `device.py`, `elf_validate.py`):**
  - Enforce `device/compatibility.json` before persistent root (`/cache/upgrade_test` with pre-write backup) or `/vendor` operations.
  - Require explicit confirmation for persistent root, preserve clean distinction between session ADB unlock and persistent root, and always provide verified `Restore Stock UI`.
  - Keep `diagnostics.py` redacted/bounded (never dump broad private files).

## 3. Measurement & Verification Rules

- **Latency claims require physical camera measurement:** Never trust software/buffer timestamps alone (`ffmpeg` buffering skewed early measurements). Verify glass-to-glass changes with 120/240 FPS footage of a millisecond PC clock next to the goggles screen (`T_pc - T_goggles`).
- **Host-side regression gates:**
  ```powershell
  .\.venv\Scripts\python.exe -m pytest -v tests
  .\host\dxgi-nvenc-sender\n3_dxgi_nvenc.exe --self-test
  .\host\dxgi-nvenc-sender\n3_dxgi_nvenc.exe --probe
  ```
- **Packaged smoke check (after `.\build_exe.ps1 -Portable`):** Run `.\dist\OpenN3Display\OpenN3Display.exe --help` and confirm `0` exit code plus bundled binaries (`n3_dxgi_nvenc.exe`, `ffmpeg.exe`, `adb.exe`, `zadig-2.9.exe`, `device\prebuilt\`).
