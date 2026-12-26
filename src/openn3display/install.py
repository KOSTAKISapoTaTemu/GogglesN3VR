# SPDX-License-Identifier: GPL-3.0-or-later
"""Guided install, update and repair of Analog on the goggles (no UI code)."""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Callable, Literal

from . import __version__, package_check
from . import bundle as _bundle
from .analog import AnalogController, verify_analog_bundle
from .bundle import Installed
from .compat import CompatibilityResult, check_device_compatibility
from .config import StreamConfig
from .device import PersistState
from .paths import find_opendji_root
from .usb_state import goggles_on_usb

Action = Literal["install", "update", "repair", "current", "newer"]
MIN_BATTERY = 40


@dataclass(frozen=True)
class Goggles:
    """One reading of the goggles. Reading changes nothing on them."""

    compat: CompatibilityResult
    installed: Installed
    persist: PersistState
    battery: int | None = None
    running: bool = False  # an Analog session or recording
    boot_id: str = ""

    @property
    def action(self) -> Action:
        """What the main button offers."""
        state = self.installed.state
        if state == "newer":
            return "newer"
        if state == "none" or (self.installed.menu == "none" and state != "damaged"):
            return "install"  # nothing there, or only the files for use with this PC
        if state == "damaged" or self.persist == "off":
            return "repair"
        return "update" if state == "older" or self.persist == "older" else "current"

    @property
    def pc_only(self) -> bool:
        return self.installed.menu == "none" and self.installed.data in ("same", "older")

    @property
    def version(self) -> str:
        """Version text for the goggles panel. Empty when nothing is installed."""
        if self.installed.data == "none" and self.installed.menu == "none":
            return ""
        if self.installed.state == "damaged":
            return "Unfinished" if self.installed.interrupted else "Damaged"
        if self.installed.data == "same":
            return __version__
        return self.installed.version or "Older version"


@dataclass(frozen=True)
class Step:
    key: Literal["backup", "copy", "check", "switch", "persist"]
    title: str
    detail: str


def steps(g: Goggles, *, reinstall: bool = False) -> tuple[Step, ...]:
    """The steps an install, update or repair will take, in order."""
    out: list[Step] = []
    first = g.installed.menu == "none" and g.installed.data == "none"
    if reinstall or g.installed.state != "same" or g.installed.menu == "none":
        out.append(Step("backup", "Back up your goggles", "Keeps a checked copy of their vendor files on this PC."))
        if first:
            out.append(Step("copy", f"Copy Analog {__version__}", "The receiver, recorder and on-screen controls."))
        else:
            out.append(Step("copy", "Copy the new files next to the old ones",
                            "The installed version stays as it is until the switch."))
        out.append(Step("check", "Check the new files", "Every file is compared with this app's copy."))
        if g.installed.menu == "none":
            out.append(Step("switch", "Add Settings > Analog",
                            "A new page in the goggles' own menu. The menu restarts once."))
        else:
            out.append(Step("switch", f"Switch to {__version__}", "The goggles' menu restarts once."))
    if g.persist == "off":
        out.append(Step("persist", "Install Persistent Root",
                        "Keeps ADB on after a restart, so Analog can start with the goggles."))
    elif g.persist == "older":
        out.append(Step("persist", "Update Persistent Root", "Its start-up script has changed."))
    return tuple(out)


@dataclass(frozen=True)
class Outcome:
    ok: bool
    message: str
    failed: str = ""  # key of the step that failed, "" if nothing was started
    changed: bool = False  # the new Analog files are on the goggles
    undo_pending: bool = False  # going back did not finish; the next install does it first


class Installer:
    """Runs the steps in order. Reports each as (key, "run" | "done" | "fail", text)."""

    def __init__(
        self,
        cfg: StreamConfig,
        on_log: Callable[[str], None] | None = None,
        on_step: Callable[[str, str, str], None] | None = None,
    ) -> None:
        self.cfg = cfg
        self.analog = AnalogController(cfg, on_log=on_log)
        self.dev = self.analog.dev
        self.on_step = on_step or (lambda *_: None)

    def read(self) -> Goggles:
        """Read everything the app needs to know. Needs ADB; raises RuntimeError without it."""
        boot = self.dev.shell("cat /proc/sys/kernel/random/boot_id", timeout=8.0)
        if boot.returncode:
            raise RuntimeError((boot.stderr or boot.stdout or "ADB is not answering").strip())
        return Goggles(
            compat=check_device_compatibility(self.dev, allow_unknown_firmware=False),
            installed=self.analog.inspect(),
            persist=self.dev.persistent_root_state(),
            battery=self.dev.read_telemetry().battery_percent,
            running=not self.analog.is_idle(),
            boot_id=boot.stdout.strip(),
        )

    def preflight(self) -> tuple[bool, str]:
        """Everything that can be known before the first change."""
        # Every non-empty guided plan needs the PC helper at switch or persist.
        # Reject incomplete apps before backup, staging or recovery can run.
        if not package_check.complete(find_opendji_root(self.cfg.opendji_root)):
            return False, package_check.INCOMPLETE
        for check in (verify_analog_bundle, self.analog.validate_menu_binaries):
            ok, msg = check()
            if not ok:
                return False, msg
        if goggles_on_usb() == "needs_driver":
            return False, "This PC needs the USB driver before the goggles' menu can be changed."
        return self.analog.menu_preflight(check_backup=False)

    def run(self, *, reinstall: bool = False) -> Outcome:
        try:
            g = self.read()
        except Exception as exc:
            return Outcome(False, str(exc))
        if g.action == "newer":
            return Outcome(False, "The goggles have a newer version than this app. Get the newest app first.")
        todo = steps(g, reinstall=reinstall)
        if not todo:
            return Outcome(True, "Already up to date.")
        try:
            ok, msg = self.preflight()
        except Exception as exc:
            ok, msg = False, str(exc)
        if not ok:
            return Outcome(False, msg, undo_pending=g.installed.interrupted)

        changed = False
        for step in todo:
            self.on_step(step.key, "run", "")
            try:
                ok, msg = self._do(step.key, g)
            except Exception as exc:
                ok, msg = False, str(exc) or type(exc).__name__
            if not ok:
                self.on_step(step.key, "fail", msg)
                return Outcome(False, msg, step.key, changed, self._undo_pending())
            self.on_step(step.key, "done", msg)
            changed = changed or step.key == "switch"
        return Outcome(True, msg, changed=changed)

    def _do(self, key: str, g: Goggles) -> tuple[bool, str]:
        if key == "backup":
            return self._backup(g)
        if key == "copy":
            ok, msg = self.analog.undo_unfinished_install()
            return _bundle.stage_bundle(self.dev) if ok else (False, msg)
        if key == "check":
            return _bundle.verify_stage(self.dev)
        if key == "switch":
            return self.analog.switch_version()
        return self.dev.install_persistent_root()

    def _backup(self, g: Goggles) -> tuple[bool, str]:
        from .mod_manager import ModManager, verify_vendor_backups

        ok, msg = verify_vendor_backups(self.cfg.backup_dir)
        if ok:
            return True, "Your earlier backup is complete."
        if g.installed.menu != "none" and (Path(self.cfg.backup_dir) / "vendor.img").exists():
            # A new copy would hold the changed menu and replace the one made before it.
            return False, f"The backup in {self.cfg.backup_dir} is damaged ({msg}). Move it away, then try again."
        return ModManager(self.cfg, on_log=self.analog.on_log).backup_vendor_partitions()

    def _undo_pending(self) -> bool:
        try:
            return self.analog.inspect().interrupted
        except Exception:
            return True  # can't tell: the cable may be out

    def after_restart(self, old_boot_id: str) -> Literal["waiting", "starting", "ready", "no_menu"]:
        """Where the goggles are after being switched off and on."""
        try:
            r = self.dev.shell(
                "b=$(cat /proc/sys/kernel/random/boot_id); echo BOOT=$b; cd /data/local/tmp/odji || exit 0; "
                '[ ! -e "boot_$b.done" ] || echo HOOK=1; [ ! -e no_menu ] || echo OFF=1; '
                'p=$(cat menu_supervisor.pid 2>/dev/null); [ -z "$p" ] || echo SUP=1',
                timeout=6.0,
            )
        except Exception:
            return "waiting"
        lines = (r.stdout or "").split()
        boot = next((ln[5:] for ln in lines if ln.startswith("BOOT=")), "")
        if r.returncode or not boot or boot == old_boot_id:
            return "waiting"
        if "OFF=1" in lines:
            return "no_menu"
        return "ready" if "HOOK=1" in lines and "SUP=1" in lines else "starting"
