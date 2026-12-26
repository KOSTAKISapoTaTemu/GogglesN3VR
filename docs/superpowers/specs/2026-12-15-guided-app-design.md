# Guided install, safe updates and the new window

**Why:** the app can't tell an older install from a current one, so people uninstall and reinstall. It also
changes files on the goggles before its own checks have passed, and turns the DJI screen off before it knows
a stream can work.

**Approved in mockups** (2026-12-15): page order Analog, Stream, Device, Logs; a goggles panel on the left;
a four-step guided install (Connect, Review, Install, Restart); update in place; checks before a stream.

## What the Analog button says

| On the goggles | Button |
|---|---|
| Nothing | Install Analog |
| Older or different files | Update |
| Half-installed, damaged, or menu without Persistent Root | Repair |
| Same files | Up to date (Reinstall, Uninstall) |
| Installed by a newer app | No button; says to get the newer app |

Files are compared by SHA-256 because `__version__` stays the same across builds. Each install also records its
app version in `/data/dji/analog/install.info`; installs made before this have no record and show "Older version".

## How an update stays safe

1. Check model, firmware, battery (40%), backup and that Analog is idle. Nothing has changed yet.
2. Push the new files to `/data/dji/.analog_new` and compare every SHA-256.
3. Swap file by file with renames. Old files wait in `/data/dji/.analog_prev`. Saved settings
   (`analog.conf`, `choice.conf`) live in the same folder and are never touched.
4. Run the existing `/vendor` menu transaction.
5. On any failure undo both. If the cable is out, the next attempt undoes it first.
6. Replace Persistent Root's boot script last, and only when it differs. Its failure doesn't undo Analog.

Older files installed without the menu ("this PC only") are refreshed when Analog starts from the PC.

Persistent Root counts as on when its script has run this boot (readable over ADB). Only when that marker is
missing does the app ask through the USB helper, which restarts ADB and needs the WinUSB driver.

## Checks before a stream

In `DeviceController.start_receiver`, so the window and the CLI share them, and all before the DJI screen goes
off: goggles connected and driver ready, ADB, model and firmware, Analog off, encoder, fast network (RNDIS only).

## The window

Native Tk widgets with nine-slice images for the rounded cards, buttons and chips. CustomTkinter is not used:
it was dropped for 73 ms resizes (`docs/RESEARCH.md`, item 7). Icons and the goggles picture are one
pre-rendered PNG sheet per display scale, made by `tools/render_ui_assets.py`.

| File | Owns |
|---|---|
| `bundle.py` | Files on the goggles: staging, swap, undo, comparison |
| `install.py` | The order of steps for install, update and repair |
| `stream_checks.py` | Checks before a stream |
| `usb_state.py` | Finding the goggles on USB without ADB or a driver |
| `flow.py` | Which screen to show for a given state (no Tk) |
| `ui/` | Theme, widgets and the four pages |
| `app.py` | Threads, state and what buttons do |

## Not included

Downloading app updates, a version bump, and changes to goggles-side code.

## Needs real goggles before release

One update from an older install, one failed update (cable pulled), the restart check, "Stop Analog and stream",
and connecting from a PC that never had the WinUSB driver.
