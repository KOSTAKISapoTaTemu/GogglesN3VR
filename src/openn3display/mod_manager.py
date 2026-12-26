# SPDX-License-Identifier: GPL-3.0-or-later
"""Read-only backup and verification of the `/vendor` and `vendor_2` partitions.

The native menu's `/vendor` writes live in `analog.py` (two-domain transaction with rollback).
"""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import sys
from typing import Callable

from .config import StreamConfig
from .device import DeviceController


def file_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def verify_vendor_backups(backup_dir: str) -> tuple[bool, str]:
    """Verify `vendor.img` and `vendor_2.img` against `manifest.json` SHA-256 digests."""
    bdir = Path(backup_dir)
    manifest_path = bdir / "manifest.json"
    if not manifest_path.is_file():
        return False, f"manifest.json not found in {bdir}"

    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except Exception as exc:
        return False, f"Failed reading manifest.json: {exc}"
    if not isinstance(manifest, dict):
        return False, f"Invalid manifest.json: expected JSON object, got {type(manifest).__name__}"

    parts = manifest.get("partitions", manifest)
    checked: list[str] = []
    for name in ("vendor", "vendor_2"):
        img = bdir / f"{name}.img"
        if not img.is_file():
            return False, f"Missing backup image: {img}"
        expected = None
        if isinstance(parts, dict) and name in parts:
            entry = parts[name]
            expected = entry.get("sha256") if isinstance(entry, dict) else None
        elif isinstance(parts, list):
            for entry in parts:
                if isinstance(entry, dict) and entry.get("name") == name:
                    expected = entry.get("sha256")
                    break
        if not isinstance(expected, str) or not expected.strip():
            return False, f"Invalid or missing sha256 for '{name}' in manifest.json"
        expected = expected.strip()
        actual = file_sha256(img)
        if actual.lower() != expected.lower():
            return False, f"SHA-256 mismatch for {img.name}: expected {expected[:12]} got {actual[:12]}"
        checked.append(f"{img.name}=OK")
    return True, ", ".join(checked)


class ModManager:
    """Makes the read-only `/vendor` partition backup that the menu install requires."""

    def __init__(self, cfg: StreamConfig, on_log: Callable[[str], None] | None = None) -> None:
        self.cfg = cfg
        self.dev = DeviceController(cfg, on_log=on_log)
        self.on_log = on_log

    def _log(self, msg: str) -> None:
        if self.on_log:
            self.on_log(msg)

    def backup_vendor_partitions(self, backup_dir: str | None = None) -> tuple[bool, str]:
        """Read-only dump of `/dev/block/by-name/vendor` and `vendor_2` with SHA-256 manifest.

        A complete backup is never replaced: it may be the only copy from before the menu was installed.
        """
        bdir = Path(backup_dir or self.cfg.backup_dir)
        ok, _details = verify_vendor_backups(str(bdir))
        if ok:
            return True, f"The backup in {bdir} is complete and was kept. Choose another folder to make a new one."
        bdir.mkdir(parents=True, exist_ok=True)
        temps = {name: bdir / f".{name}.img.tmp" for name in ("vendor", "vendor_2")}
        try:
            return self._dump_vendor(bdir, temps)
        finally:
            for tmp in temps.values():
                try:
                    tmp.unlink(missing_ok=True)
                except OSError:
                    pass

    def _dump_vendor(self, bdir: Path, temps: dict[str, Path]) -> tuple[bool, str]:
        """Read both partitions, then put both images and the manifest in place together."""
        parts: dict[str, dict[str, object]] = {}
        backed_up: list[str] = []

        for name, tmp_img in temps.items():
            dev_node = f"/dev/block/by-name/{name}"
            self._log(f"Computing device SHA-256 for {dev_node} (read-only)...")
            r_sha = self.dev.shell(f"sha256sum {dev_node}", timeout=60.0)
            if r_sha.returncode != 0 or not r_sha.stdout.strip():
                return False, f"Failed reading {dev_node} SHA-256: {r_sha.stderr or r_sha.stdout}"
            dev_sha = r_sha.stdout.strip().split()[0].lower()

            self._log(f"Streaming {dev_node} -> {tmp_img.name} (zero writes to goggles)...")
            flags = 0x08000000 if sys.platform == "win32" else 0  # CREATE_NO_WINDOW
            import subprocess
            import threading

            proc: subprocess.Popen | None = None
            watchdog: threading.Timer | None = None
            timed_out = threading.Event()
            h = hashlib.sha256()
            total = 0
            err_b = b""
            try:
                proc = subprocess.Popen(
                    self.dev.adb_command("exec-out", f"dd if={dev_node} bs=1048576 2>/dev/null"),
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    creationflags=flags,
                )

                def _abort_stalled(p: subprocess.Popen = proc) -> None:
                    timed_out.set()
                    try:
                        p.kill()
                    except Exception:
                        pass

                watchdog = threading.Timer(180.0, _abort_stalled)
                watchdog.daemon = True
                watchdog.start()

                assert proc.stdout is not None
                with tmp_img.open("wb") as f:
                    while True:
                        chunk = proc.stdout.read(262144)
                        if not chunk:
                            break
                        f.write(chunk)
                        h.update(chunk)
                        total += len(chunk)
                    f.flush()
                _, err_b = proc.communicate(timeout=30.0)
                if timed_out.is_set():
                    raise TimeoutError("dd stream timed out after 180s")
            except Exception as exc:
                if proc is not None:
                    try:
                        proc.kill()
                        proc.communicate(timeout=5.0)
                    except Exception:
                        pass
                return False, f"Backup stream interrupted for {name}: {exc}"
            finally:
                if watchdog is not None:
                    watchdog.cancel()

            if proc.returncode != 0 or total == 0:
                return False, f"Backup dump failed for {name} (rc={proc.returncode}, bytes={total}): {err_b.decode('utf-8', 'replace')}"
            host_sha = h.hexdigest().lower()
            if host_sha != dev_sha:
                return False, f"Backup SHA-256 mismatch for {name}: device={dev_sha[:12]} host={host_sha[:12]}"

            parts[name] = {"size": total, "sha256": host_sha}
            backed_up.append(f"{name}.img ({total // (1024 * 1024)} MiB, sha256={host_sha[:12]})")

        manifest = {"created_by": "OpenN3Display", "device_class": "e3t", "partitions": parts}
        manifest_path = bdir / "manifest.json"
        tmp_manifest = bdir / ".manifest.json.tmp"
        tmp_manifest.write_text(json.dumps(manifest, indent=1) + "\n", encoding="utf-8")
        for name, tmp_img in temps.items():
            tmp_img.replace(bdir / f"{name}.img")
        tmp_manifest.replace(manifest_path)
        self._log(f"Saved verified vendor backup manifest: {manifest_path}")
        return True, "Backed up & verified: " + ", ".join(backed_up)
