---
name: n3-ui-vendor
description: DJI Goggles N3 native menu (mod_n3_menu.c), Embedded Wizard VMT hooking, GRAP0/VIDEO0 guard lease, 5D joystick/uinput lifecycle, dual-SELinux supervision (n3_menu_supervisor.sh), and transactional /vendor deployment (analog.py + elf_validate.py). Invoke whenever working on Settings > Analog menu, guarded mode, 5D input, mod_n3_menu.so, or /vendor install/uninstall flows.
---

# N3 Native Menu, UI Guard, 5D Input & `/vendor` Transactions

Use this guide when editing `mod_n3_menu.c`, `n3_guard.h`, `n3_dvr.h`, `n3_menu_supervisor.sh`, guarded paths in `n3_analog_launcher.sh`, or `/vendor` deploy/remove code in `src/openn3display/analog.py` and `device.py`.

## 1. SELinux Context Split (Critical Architecture Constraint)

N3 runs SELinux **Enforcing** across three distinct contexts (`docs/AGENT_KT.md` §2.2):

| Context | Owner | Can Do | Cannot Do |
|---|---|---|---|
| `u:r:su:s0` | `adb shell`, watcher supervisor | Remount `/vendor` `rw`/`ro`, run `/data/dji/analog/*`, write `/data/local/tmp/odji/*` | `execute_no_trans` on `/vendor/odji_*`, read `/cache/upgrade_test/`, write `vendor_file` |
| `u:r:dji_services:s0` | `dji_glasses`, `dji_blackbox`, menu `helper` | Exec `/vendor/odji_*` and `/vendor/mod_n3_menu.so`, write `/vendor/*` when `rw`, read/write `/cache/upgrade_test/` | Execute or `LD_PRELOAD` anything inside `/data/*` |
| `u:r:start_dji_system:s0` | `/cache/upgrade_test/persist.sh` (cold boot) | Invoke `/vendor/odji_*` flat binaries and launch supervisor helper | Execute binaries directly from `/data/dji/analog/*` |

**Implication:**
- `n3_analog_launcher.sh` and `s2_rf_switch.sh` inspect `/proc/self/attr/current` (`CUR_CTX`): under `:su:` they run `/data/dji/analog/*`; under `dji_services`/`start_dji_system` they run `/vendor/odji_*` flat binaries (`mkdir` under `/vendor/` is avoided).
- Keep all IPC (`menu_trigger`, `analog.cmd`, `analog.status`, `analog-on`, `analog-ack`, `dvr.request`, `no_menu`, `no_guard`, `disp.pid`) in `/data/local/tmp/odji/` (`shell_data_file`), never `/tmp`.

## 2. Transactional `/vendor` Menu Install & Uninstall (`analog.py`)

Never bypass `src/openn3display/analog.py` preflight and rollback checks when touching `/vendor/`:
1. **Preflight checks:** `compatibility.json` match, persistent root armed cleanly (required for cold-boot native menu), battery >= 40%, offline ELF64 + `SHA256SUMS.txt` verification (`elf_validate.py`), verified `/vendor` partition backup (`C:\n3-backup`), and unmodified stock mod MD5s.
2. **Atomic transaction window:** `su` remounts `/vendor` `rw`, single consolidated `dji_services` script installs/renames flat files in `/vendor/` and verifies target MD5s, and `finally:` unconditionally runs `mount -o remount,ro /vendor`.
3. **Single UI instance rule:** Never start `dji_glasses` via both `setprop dji.glasses_service 1` and direct `LD_PRELOAD=/vendor/mod_n3_menu.so /system/bin/dji_glasses -g -f` concurrently. Always `setprop dji.glasses_service 0` first, wait until `@/duss/mb/0x1c00` count hits `0`, and use single-claim locks (`claim_once` in `n3_menu_supervisor.sh`). Duplicate `dji_glasses` floods `plane 5` errors and breaks the UI guard.

## 3. Embedded Wizard (`mod_n3_menu.c`) Rules

- VMT targets on `e3t_zv300` `01.00.0900`: `UavMenuTree::DefineMenu` = slot 11, `DuMenuItemsItemCollection::MenuItemDataByEnum` = slot 11.
- `Selector5` (`type=3`) requires a `RadioGroup5` (`type=7`) child submenu.
- When cloning `MxBindableMenuItemSelectorDataSource`, restore `+0x00` and `+0x18` VMT pointers **after** `EwNewObjectIndirect` because `__Init` resets them to base.
- Maintain fallback flags cleanly:
  - `/data/local/tmp/odji/no_menu` stands down menu hooks cleanly.
  - Crash guard (`check_crash_guard`): a `dji_glasses` start less than 30 s after the previous one is a quick restart, and the third quick restart in a row stands the hooks down. A start 30 s or more after the previous one resets the count.

## 4. Guarded Mode & 5D Joystick Lifecycle (`n3_guard.h`, `n3_dvr.h`, `n3_analog_launcher.sh`)

- **Startup order invariant:** Always start Analog with `dji_glasses` **stopped** → prepare RF (`s2_rf_switch.sh`) → start `s2_sdr_daemon` & `n3_analog_disp` → `attach_guard_async` waits until `analog.status` `frames=` advances for 4 consecutive checks before restarting `dji_glasses` and entering the guard. Never reset Sparrow2 while `0x1c00` is bound.
- **Renderer lease check:** `n3_dvr.h` enters guarded behavior once `/data/local/tmp/odji/analog-on` and `analog-ack` match (no `N3_GUARDED` env dependency).
- **Display planes & GOT hooks (`n3_guard.h`):**
  - Interpose GOT `JUMP_SLOT` entries (zero `.text` patches): `EwBspKeyEventProcess`, `EwBspTouchEventProcess`, `duss_hal_display_plane_blending_set` (`ui_blend` is 24 bytes: `_Static_assert(sizeof(ui_blend) == 24)`), and `RecordManager::bgRecTask` (`words = {0x10, 1}`).
  - Plane mapping on N3: `VIDEO0 = 4`, `GRAP0 = 5`, `GRAP1 = 6`.
- **5D joystick uinput ownership:** Physical OK/Back is `event0` (`gpio_keys`), whereas `event1` (`ext_touch`), `event2` (`ext_key`), and `event3` (`omc_keys`, the 5D joystick) are virtual `uinput` devices recreated on each `dji_glasses` startup. `n3_analog_disp.c` must retry missing `/dev/input/event*` nodes and reopen them on `ENODEV` / guard attachment.
- **Menu session PID tracking:** `/vendor/odji_n3_analog_disp` exceeds 15-char `comm` truncation (`pgrep -x n3_analog_disp` misses it) — always track via `/data/local/tmp/odji/disp.pid` + `kill -0`.
