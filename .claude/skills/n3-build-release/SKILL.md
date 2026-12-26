---
name: n3-build-release
description: Cross-compilation, stripping, SHA-256 manifest verification, pytest/C test execution, portable Windows packaging, and GitHub Actions CI parity for OpenN3Display. Invoke whenever modifying C/C++ device or host sources, rebuilding ARM64/ARMv7-M/Windows binaries, syncing device/prebuilt manifests, running tests, or preparing build_exe.ps1 releases.
---

# OpenN3Display Build, Verification & Packaging

Use these exact verified toolchains and build scripts so source edits, prebuilt binaries, `SHA256SUMS.txt` manifests, and PyInstaller bundles never drift out of sync.

## 1. Toolchains Verified on This Machine / Project

| Target | Source Files | Toolchain | Manifest |
|---|---|---|---|
| **N3 ARM64 Analog Userspace** (`s2_sdr_daemon`, `n3_analog_disp`, `mod_n3_menu.so`) | `device/analog-sdr/*.c`, `sdr/cvbs/*.c` | Android NDK `26.1.10909125` (`clang.exe`, `aarch64-linux-android28-clang.cmd`, `llvm-strip.exe`) | `device/prebuilt/analog/SHA256SUMS.txt` |
| **N3 ARM64 PC Receiver** (`n3_video0_rx`) | `device/video0-rx/n3_video0_rx.c` | `aarch64-linux-android28-clang` (`device/video0-rx/build.sh`) | `device/prebuilt/SHA256SUMS.txt` |
| **Sparrow2 Cortex-M7 Firmware Hooks** (`s2_ap_hook.bin`, `s2_cp_hook_n3.bin`) | `device/analog-sdr/s2_ap_hook.c` + `.ld`, `s2_cp_hook_n3.c` + `.ld` | `Arm.GnuArmEmbeddedToolchain` (`arm-none-eabi-gcc` `14.2.x` on PATH) | `device/prebuilt/analog/SHA256SUMS.txt` |
| **Windows Native DXGI/NVENC Sender** (`n3_dxgi_nvenc.exe`) | `host/dxgi-nvenc-sender/n3_dxgi_nvenc.cpp` | `MartinStorsjo.LLVM-MinGW.UCRT` (`x86_64-w64-mingw32-clang++.exe`) | `host/dxgi-nvenc-sender/SHA256SUMS.txt` |
| **Windows Host App & Portable ZIP** | `src/openn3display/*.py` | Python `.venv` (`pytest`, `pyinstaller`) + `build_exe.ps1` | — |

## 2. ARM64 N3 Analog Build (`build_userspace.ps1`)

Run whenever `s2_sdr_daemon_n3.c`, `sdr/*`, `n3_analog_disp.c`, `n3_scale_yuv.h`, `n3_guard.h`, `n3_dvr.h`, `n3_avc.h`, `n3_mp4.h`, `n3_mjdec.h`, `n3_play.h`, `mod_n3_menu.c`, or `device/analog-sdr/*.sh` change:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File device/analog-sdr/build_userspace.ps1
```

What it enforces automatically:
- Builds `s2_sdr_daemon` as freestanding static ELF (`-mcpu=cortex-a53 -mtune=cortex-a55 -mno-outline-atomics -O3`), `n3_analog_disp` (`-O3 -mcpu=cortex-a55 -ldl`), and `mod_n3_menu.so` (`-shared -fPIC -O2 -ldl`).
- Strips all three with `llvm-strip.exe` into `device/prebuilt/analog/`.
- Rejects any `\r` (CRLF) inside `device/analog-sdr/*.sh`, copies LF scripts to `device/prebuilt/analog/`, and rewrites `device/prebuilt/analog/SHA256SUMS.txt`.
- **Never alters `s2_ap_hook.bin` or `s2_cp_hook_n3.bin` (`throw "Unexpected change"` guard).**

## 3. Sparrow2 ARM Cortex-M7 Firmware Hooks (Caution)

- Memory budgets in linker scripts are tight and hardware-pinned:
  - `s2_ap_hook.ld`: `HOOK_ITCM (rx)` `0x00051000` (`LENGTH = 24K`), `HOOK_RAM (rw)` `0x61180000` (`512K`, `g_diag` pinned at start via `.bss.odji_diag`).
  - `s2_cp_hook_n3.ld`: `CP_ITCM (rx)` `0x0006e500` (`LENGTH = 6912`), `CP_RAM (rw)` `0x611fe000` (`4K`).
- Only update `device/prebuilt/analog/s2_ap_hook.bin` or `s2_cp_hook_n3.bin` (and their `SHA256SUMS.txt` hashes) after validating both section sizes (`<= 24K` AP / `<= 6912 B` CP), `0x00051001` entry thumb bit, and live N3 bench stability.
- Keep `N3_FAST_GAIN_BENCH` **disabled** and `[1,1]/2 shadd16` **enabled** (`#ifndef CP_NO_IF_LPF`).

## 4. Native Windows DXGI/NVENC Sender (`host/dxgi-nvenc-sender/build.ps1`)

Run whenever editing `host/dxgi-nvenc-sender/n3_dxgi_nvenc.cpp`:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File host/dxgi-nvenc-sender/build.ps1
```

This compiles statically with `x86_64-w64-mingw32-clang++.exe`, updates `host/dxgi-nvenc-sender/SHA256SUMS.txt` (`build_exe.ps1` verifies this SHA-256 strictly and aborts on mismatch), and runs `--version` and `--self-test`.

Note CI parity in `.github/workflows/ci.yml`:
- `c-unit-tests` runs `device/pc-display/test_host.sh` and `test_pc_omx.sh` under ASan + UBSan (`ubuntu-latest`).
- `python-matrix-tests` tests Python `3.10`, `3.11`, `3.12`.
- `build-native-sender` compiles `n3_dxgi_nvenc.cpp` and smoke-tests `--version`, invalid bounds (`exit 2`), and `--probe` (`exit 0 or 3` on headless VM).

## 5. Full Test & Packaging Gates

1. **Always run the full Python + C unit test suite after edits:**
   ```powershell
   .\.venv\Scripts\python.exe -m pytest -v tests
   ```
   Verify zero failures and zero unintended skips.
2. **Verify bundle integrity before committing:**
   Confirm `openn3display.analog.verify_analog_bundle()` passes and `git status` shows no stray `.log`, `.avi`, or temporary build artifacts tracked accidentally.
3. **Build Windows executable / portable folder (only when requested or cutting a release):**
   ```powershell
   .\build_exe.ps1 -Portable
   ```
   Verify `dist\OpenN3Display\OpenN3Display.exe --help` exits `0` cleanly.
