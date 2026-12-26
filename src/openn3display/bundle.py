# SPDX-License-Identifier: GPL-3.0-or-later
"""The Analog files on the goggles: stage, verify, swap, undo and compare.

New files are pushed next to the old ones and checked there. The swap renames
file by file inside /data/dji/analog, because the goggles keep their own saved
settings (analog.conf, choice.conf) in that folder. The old files wait in
/data/dji/.analog_prev until the whole install or update has succeeded.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import hashlib
from pathlib import Path
import re
import tempfile
from typing import Any, Literal

from . import __version__
from .paths import bundled_analog_dir
from .update import version_key

ANALOG_FILES = (
    "die_probe",
    "s2_usb3_ctl",
    "s2_ap_hook.bin",
    "s2_cp_hook_n3.bin",
    "n3_cp_offsets.conf",
    "s2_sdr_daemon",
    "n3_analog_disp",
    "s2_rf_switch.sh",
    "n3_analog_launcher.sh",
    "n3_menu_supervisor.sh",
    "mod_n3_menu.so",
    "n3_lk_load",
    "analog.stamp",
)
# Every bundle since v0.3.4 has these. An install without one of them is damaged;
# an install that only lacks a later addition is just older.
CORE_FILES = ANALOG_FILES[:11]
# Pushed next to the bundle so n3_lk_load can check the radio hooks before it loads them.
SUMS_NAME = "SHA256SUMS.txt"
INFO_NAME = "install.info"

DEVICE_ANALOG_HOME = "/data/dji/analog"
STAGE_DIR = "/data/dji/.analog_new"
PREV_DIR = "/data/dji/.analog_prev"
BOOT_HOOK = "/data/dji/on_boot.sh"
MIN_FREE_KIB = 8 * 1024

BUNDLE_NAMES = (*ANALOG_FILES, SUMS_NAME, INFO_NAME)

# Persistent Root runs this at boot. It restores runtime copies, clears stale pre-reboot
# PID/IPC files, and starts the Settings > Analog supervisor. glasses_bound_at and
# hook_live carry the boot ID, so a stale one is ignored and a valid one (the settle
# time of a UI that is already up) must survive.
# Use `[ -f ... ]` (not `-x`): u:r:start_dji_system:s0 may be denied the SELinux
# execute check on system_data_file, while `/system/bin/sh <script>` only needs read.
BOOT_HOOK_TEXT = (
    "#!/system/bin/sh\n"
    "BOOT_ID=$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)\n"
    "case \"$BOOT_ID\" in ''|*[!0-9a-f-]*) exit 0 ;; esac\n"
    "mkdir -p /data/local/tmp/odji || exit 1\n"
    "mkdir \"/data/local/tmp/odji/boot_${BOOT_ID}.done\" 2>/dev/null || exit 0\n"
    # /data is ~488 MiB: drop the once-per-boot markers of earlier boots (they are empty
    # directories) and cut the append-only logs to their last 500 lines above 512 KiB.
    "for d in /data/local/tmp/odji/boot_*.done /data/local/tmp/odji/persist_boot_*.done; do\n"
    "    case \"$d\" in */boot_${BOOT_ID}.done|*/persist_boot_${BOOT_ID}.done) ;; *) rmdir \"$d\" 2>/dev/null || : ;; esac\n"
    "done\n"
    "for f in /data/local/tmp/odji/persist.log /data/local/tmp/odji/menu_supervisor.log "
    "/data/local/tmp/odji/rf-switch.log /data/local/tmp/odji/n3_menu.log /data/dji/glasses_menu.log; do\n"
    "    [ -f \"$f\" ] && [ $(wc -c < \"$f\") -gt 524288 ] 2>/dev/null && T=$(tail -n 500 \"$f\") && printf '%s\\n' \"$T\" > \"$f\" || :\n"
    "done\n"
    "rm -f /data/local/tmp/odji/menu_supervisor.pid /data/local/tmp/odji/menu_helper.pid "
    "/data/local/tmp/odji/glasses_stop /data/local/tmp/odji/glasses_start "
    "/data/local/tmp/odji/menu_trigger /data/local/tmp/odji/menu_guard "
    "/data/local/tmp/odji/analog-on /data/local/tmp/odji/analog-ack "
    "/data/local/tmp/odji/avc.status /data/local/tmp/odji/avc.request /data/local/tmp/odji/dvr.request\n"
    "rm -f /data/local/tmp/odji/sdr_daemon.pid /data/local/tmp/odji/disp.pid "
    "/data/local/tmp/odji/sdr_daemon.ready "
    "/data/local/tmp/odji/guard_reset /data/local/tmp/odji/guard_handoff\n"
    "rm -rf /data/local/tmp/odji/vendor_txn /data/local/tmp/odji/rf-switch.lock "
    "/data/local/tmp/odji/start.lock\n"
    "for f in die_probe s2_usb3_ctl; do [ -f /data/dji/analog/$f ] && cp /data/dji/analog/$f /data/local/tmp/$f && chmod 755 /data/local/tmp/$f; done\n"
    "for f in s2_ap_hook.bin s2_sdr_daemon n3_analog_disp s2_rf_switch.sh; do [ -f /data/dji/analog/$f ] && cp /data/dji/analog/$f /data/local/tmp/odji/$f && chmod 755 /data/local/tmp/odji/$f; done\n"
    "if [ -f /vendor/mod_n3_menu.so ] && [ -f /data/dji/analog/n3_menu_supervisor.sh ]; then\n"
    "    nohup /system/bin/sh /data/dji/analog/n3_menu_supervisor.sh </dev/null >/dev/null 2>&1 &\n"
    "fi\n"
)

_UNDO = f"""undo() {{
    trap - EXIT HUP INT TERM
    rc=0
    for f in {' '.join(BUNDLE_NAMES)}; do
        if [ -e ".analog_prev/$f" ]; then
            mv -f ".analog_prev/$f" "analog/$f" || rc=1
        elif [ -e ".analog_prev/.absent_$f" ]; then
            rm -f "analog/$f" || rc=1
        fi
    done
    if [ -e .analog_prev/.boot_hook ]; then
        mv -f .analog_prev/.boot_hook on_boot.sh || rc=1
    elif [ -e .analog_prev/.absent_boot_hook ]; then
        rm -f on_boot.sh || rc=1
    fi
    rm -rf .analog_new
    [ "$rc" != 0 ] || rm -rf .analog_prev
    rmdir analog 2>/dev/null
    sync
    return "$rc"
}}
"""

# The trap undoes a half-done swap when the cable is pulled (SIGHUP) or a rename fails.
SWAP_SCRIPT = (
    "cd /data/dji || exit 1\n"
    + _UNDO
    + f"""[ ! -e .analog_prev ] || {{ echo UNFINISHED; exit 3; }}
for f in {' '.join(BUNDLE_NAMES)}; do [ -f ".analog_new/$f" ] || {{ echo "MISSING $f"; exit 1; }}; done
mkdir -p analog .analog_prev || exit 1
trap 'undo; exit 1' EXIT HUP INT TERM
if [ -f on_boot.sh ]; then cp -p on_boot.sh .analog_prev/.boot_hook || exit 1
else : > .analog_prev/.absent_boot_hook || exit 1; fi
for f in {' '.join(BUNDLE_NAMES)}; do
    if [ -e "analog/$f" ]; then
        mv -f "analog/$f" ".analog_prev/$f" || exit 1
    else
        : > ".analog_prev/.absent_$f" || exit 1
    fi
    mv -f ".analog_new/$f" "analog/$f" || exit 1
done
sync
trap - EXIT HUP INT TERM
rm -rf .analog_new
echo SWAPPED
"""
)
UNDO_SCRIPT = (
    "cd /data/dji || exit 1\n"
    + _UNDO
    + "[ -d .analog_prev ] || { rm -rf .analog_new; echo NOTHING; exit 0; }\n"
    + "undo || exit 1\necho UNDONE\n"
)


def sums(text: str) -> dict[str, str]:
    """Parse `<sha256>  <path>` lines into {file name: hash}."""
    return {
        m[2].rsplit("/", 1)[-1]: m[1].lower()
        for m in re.finditer(r"^([0-9a-fA-F]{64})\s+\*?(\S+)\s*$", text, re.M)
    }


def bundle_hashes(bundle_dir: Path | None = None) -> dict[str, str]:
    """SHA-256 of every shipped file, read from the files themselves."""
    d = bundle_dir or bundled_analog_dir()
    return {n: hashlib.sha256((d / n).read_bytes()).hexdigest() for n in (*ANALOG_FILES, SUMS_NAME)}


def install_info_text(version: str = __version__) -> str:
    return f"version={version}\n"


def stage_bundle(dev: Any) -> tuple[bool, str]:
    """Push the new files to the staging folder. The installed version is not touched."""
    r = dev.shell("df -k /data 2>/dev/null | tail -n 1", timeout=8.0)
    cols = (r.stdout or "").split()
    if len(cols) >= 4 and cols[3].isdigit() and int(cols[3]) < MIN_FREE_KIB:
        return False, f"Not enough free space on the goggles ({int(cols[3]) // 1024} MB left, 8 MB needed)."
    ok, msg = dev.ensure_scratch()
    if not ok:
        return False, msg
    r = dev.shell(f"rm -rf {STAGE_DIR} && mkdir -p {STAGE_DIR}")
    if r.returncode:
        return False, f"Could not create {STAGE_DIR}: {(r.stderr or r.stdout).strip()}"
    d = bundled_analog_dir()
    with tempfile.TemporaryDirectory() as tmp:
        info = Path(tmp) / INFO_NAME
        info.write_bytes(install_info_text().encode("ascii"))
        for src in (*(d / n for n in (*ANALOG_FILES, SUMS_NAME)), info):
            r = dev.adb("push", str(src), f"{STAGE_DIR}/{src.name}", timeout=25.0)
            if r.returncode != 0:
                return False, f"Copying {src.name} failed: {(r.stderr or r.stdout).strip()}"
    r = dev.shell(f"chmod 755 {STAGE_DIR}/*")
    if r.returncode:
        return False, f"Could not set permissions: {(r.stderr or r.stdout).strip()}"
    return True, "New files copied."


def verify_stage(dev: Any) -> tuple[bool, str]:
    """Compare every staged file with this app's copy."""
    r = dev.shell(f"cd {STAGE_DIR} && sha256sum {' '.join((*ANALOG_FILES, SUMS_NAME))}", timeout=20.0)
    got = sums(r.stdout or "")
    bad = [n for n, h in bundle_hashes().items() if got.get(n) != h]
    if r.returncode or bad:
        return False, f"These files did not arrive intact: {', '.join(bad) or (r.stderr or '').strip()}"
    return True, "Every file matches."


def swap_bundle(dev: Any) -> tuple[bool, str]:
    """Rename the staged files into place and keep the old ones for undo_swap."""
    r = dev.shell(SWAP_SCRIPT, timeout=20.0)
    if r.returncode == 0 and "SWAPPED" in (r.stdout or ""):
        return True, "New files are in place."
    return False, f"Could not switch to the new files: {(r.stdout or r.stderr or '').strip() or 'no answer'}"


def undo_swap(dev: Any) -> tuple[bool, str]:
    """Put the previous files back. Safe to run when there is nothing to undo."""
    r = dev.shell(UNDO_SCRIPT, timeout=20.0)
    out = (r.stdout or "").strip()
    if r.returncode == 0 and ("UNDONE" in out or "NOTHING" in out):
        return True, out
    return False, f"Could not put the previous Analog files back: {out or (r.stderr or '').strip()}"


def finish_swap(dev: Any) -> bool:
    return dev.shell(f"rm -rf {PREV_DIR} {STAGE_DIR}").returncode == 0


# ------------------------------------------------------------- What is installed

FileState = Literal["none", "same", "older", "damaged"]


@dataclass(frozen=True)
class Installed:
    """What the goggles hold, compared with the files in this app."""

    data: FileState = "none"
    menu: FileState = "none"
    version: str = ""  # recorded by installs that write install.info
    interrupted: bool = False  # an earlier install or update was cut off
    hook_current: bool = True  # the boot hook is the one this app writes
    detail: tuple[str, ...] = field(default=())

    @property
    def newer(self) -> bool:
        return self.data != "same" and version_key(self.version) > version_key(__version__)

    @property
    def state(self) -> Literal["none", "same", "older", "damaged", "newer"]:
        if self.data == "none" and self.menu == "none":
            return "damaged" if self.interrupted else "none"
        if self.newer:
            return "newer"
        if self.interrupted and self.menu != "none":
            return "damaged"  # the files may match, but nobody saw the new menu work
        if "damaged" in (self.data, self.menu) or self.data == "none":
            return "damaged"
        if self.data == "same" and self.menu in ("same", "none"):
            return "same" if self.hook_current else "older"
        return "older"


def probe_script(vendor_names: tuple[str, ...], stamp: str) -> str:
    return (
        f"if cd {DEVICE_ANALOG_HOME} 2>/dev/null; then "
        f"sha256sum {' '.join(ANALOG_FILES)} 2>/dev/null | sed 's/^/D /'; "
        f"sed 's/^/S /' {SUMS_NAME} 2>/dev/null; sed 's/^/I /' {INFO_NAME} 2>/dev/null; fi; "
        f"[ ! -e {PREV_DIR} ] || echo CUT=1; "
        f"sha256sum {BOOT_HOOK} 2>/dev/null | sed 's/^/H /'; "
        "cd /vendor || exit 1; "
        f"sha256sum {' '.join(vendor_names)} 2>/dev/null | sed 's/^/V /'; "
        f"sed 's/^/T /' {stamp} 2>/dev/null; "
        'for f in .odji_prev_* .odji_absent_* .odji_stage_*; do [ ! -e "$f" ] || { echo CUT=1; break; }; done; '
        "echo PROBED=1"
    )


def _compare(
    got: dict[str, str], want: dict[str, str], claimed: dict[str, str], core: tuple[str, ...]
) -> tuple[FileState, tuple[str, ...]]:
    """Judge one set of files. ``claimed`` is the installed version's own checksum list."""
    if not got:
        return "none", ()
    if all(got.get(n) == h for n, h in want.items()):
        return "same", ()
    missing = [n for n in core if n not in got]
    changed = [n for n in got if n in claimed and claimed[n] != got[n]]
    lost = [n for n in claimed if n in want and n not in got and n not in missing]
    bad = tuple(sorted({*missing, *changed, *lost}))
    return ("damaged", bad) if bad else ("older", ())


def classify(out: str, menu_files: dict[str, str], stamp: str) -> Installed:
    """Turn probe_script output into an Installed. ``menu_files`` maps bundle to /vendor names."""

    def part(tag: str) -> str:
        return "\n".join(ln[2:] for ln in out.splitlines() if ln.startswith(f"{tag} "))

    want = bundle_hashes()
    del want[SUMS_NAME]  # its line endings depend on the checkout; the files themselves decide
    data, bad = _compare(sums(part("D")), want, sums(part("S")), CORE_FILES)
    stamped = dict(re.findall(r"^(\S+)=([0-9a-f]{64})$", part("T"), re.M))
    menu, menu_bad = _compare(
        sums(part("V")),
        {dst: want[src] for src, dst in menu_files.items()},
        {menu_files[n]: h for n, h in stamped.items() if n in menu_files},
        tuple(dst for src, dst in menu_files.items() if src in CORE_FILES),
    )
    info = re.search(r"^version=([0-9][0-9A-Za-z.]*)$", part("I"), re.M)
    hook = sums(part("H")).get(BOOT_HOOK.rsplit("/", 1)[-1], "")
    hook_current = hook == hashlib.sha256(BOOT_HOOK_TEXT.encode("ascii")).hexdigest()
    return Installed(
        data, menu, info[1] if info else "", "CUT=1" in out, hook_current or menu == "none", (*bad, *menu_bad)
    )
