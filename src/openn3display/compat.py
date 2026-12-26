# SPDX-License-Identifier: GPL-3.0-or-later
"""Explicit device & firmware compatibility verification for DJI Goggles N3.

Everything the check uses comes from ``device/compatibility.json``:

- ``min_app_version`` / ``max_app_version``: the app versions this profile was written for.
  Outside that range the check fails before the goggles are queried.
- ``targets.<ro.product.device>``: one entry per supported hardware ID, with
  ``supported_firmware``, ``firmware_prop_keys`` (Android properties read with ``getprop``, in
  order of preference), ``firmware_version_files`` (files whose first line names the firmware,
  tried after the properties) and ``memory_signatures`` (read by ``n3_lk_load.h``; the parity
  is pinned by ``tests/test_batch2_native_loader.py``).

Unknown keys are rejected, so no field in the profile can be silently ignored.
"""

from __future__ import annotations

from dataclasses import dataclass
import json
from pathlib import Path
import re
from typing import Any

from . import __version__
from .paths import resource_root
from .update import is_version, version_key

_FW_VER_RE = re.compile(r"\b(\d{2}\.\d{2}\.\d{2})\.?(\d{2})\b")
_FW_TAG_RE = re.compile(r"FW(\d+)=(.*)")
# Names go into a shell command line: keep them to plain property names and absolute paths.
_PROP_KEY_RE = re.compile(r"[A-Za-z0-9_.-]+")
_FILE_RE = re.compile(r"/[A-Za-z0-9_.-]+(?:/[A-Za-z0-9_.-]+)*")
_SUPPORTED_FW_RE = re.compile(r"\d{2}\.\d{2}\.\d{4}")

SCHEMA_VERSION = 1
_TOP_KEYS = {"schema_version", "min_app_version", "max_app_version", "targets"}
_TARGET_KEYS = {"product_name", "supported_firmware", "firmware_prop_keys", "firmware_version_files",
                "memory_signatures"}


@dataclass(frozen=True)
class CompatibilityResult:
    ok: bool
    device_id: str
    firmware_version: str
    reason: str


def compatibility_manifest_path() -> Path:
    return resource_root() / "device" / "compatibility.json"


def _str_list(value: Any, where: str, pattern: re.Pattern[str], *, empty_ok: bool = False) -> list[str]:
    if not isinstance(value, list) or (not value and not empty_ok):
        raise ValueError(f"{where} must be a {'' if empty_ok else 'non-empty '}list")
    for item in value:
        if not isinstance(item, str) or not pattern.fullmatch(item) or ".." in item.split("/"):
            raise ValueError(f"{where} has an invalid entry {item!r}")
    if len(set(value)) != len(value):
        raise ValueError(f"{where} lists an entry twice")
    return value


def _validate_target(name: str, target: Any) -> None:
    where = f"targets.{name}"
    if not isinstance(target, dict):
        raise ValueError(f"{where} must be an object")
    unknown = sorted(set(target) - _TARGET_KEYS)
    if unknown:
        raise ValueError(f"{where} has unknown keys: {', '.join(unknown)}")
    if not isinstance(target.get("product_name"), str):
        raise ValueError(f"{where}.product_name must be a string")
    _str_list(target.get("supported_firmware"), f"{where}.supported_firmware", _SUPPORTED_FW_RE)
    _str_list(target.get("firmware_prop_keys"), f"{where}.firmware_prop_keys", _PROP_KEY_RE)
    _str_list(target.get("firmware_version_files", []), f"{where}.firmware_version_files", _FILE_RE,
              empty_ok=True)
    sigs = target.get("memory_signatures")
    if not isinstance(sigs, dict) or not all(
        isinstance(s, dict) and isinstance(s.get("addr"), str) and isinstance(s.get("expected"), str)
        for s in sigs.values()
    ):
        raise ValueError(f"{where}.memory_signatures must map names to {{addr, expected}}")


def validate_compatibility_manifest(data: Any) -> dict[str, Any]:
    """Check the whole profile. Raises ValueError naming the first problem."""
    if not isinstance(data, dict) or not isinstance(data.get("targets"), dict) or not data["targets"]:
        raise ValueError("the profile needs a non-empty 'targets' object")
    unknown = sorted(set(data) - _TOP_KEYS)
    if unknown:
        raise ValueError(f"unknown top-level keys: {', '.join(unknown)}")
    if data.get("schema_version") != SCHEMA_VERSION:
        raise ValueError(f"schema_version must be {SCHEMA_VERSION}, not {data.get('schema_version')!r}")
    for key in ("min_app_version", "max_app_version"):
        value = data.get(key)
        if not isinstance(value, str) or not is_version(value):
            raise ValueError(f"{key} must be a version string, not {value!r}")
    lo, hi = str(data["min_app_version"]), str(data["max_app_version"])
    if version_key(lo) > version_key(hi):
        raise ValueError(f"min_app_version {lo} is above max_app_version {hi}")
    for name, target in data["targets"].items():
        _validate_target(name, target)
    return data


def load_compatibility_manifest(path: Path | None = None) -> dict[str, Any]:
    p = path or compatibility_manifest_path()
    try:
        return validate_compatibility_manifest(json.loads(p.read_text(encoding="utf-8")))
    except ValueError as exc:  # json.JSONDecodeError is a ValueError too
        raise ValueError(f"Invalid compatibility manifest at {p}: {exc}") from exc


def app_version_problem(manifest: dict[str, Any], version: str = __version__) -> str:
    """Empty when this app version is inside the profile's min/max range, else the reason."""
    lo, hi = manifest["min_app_version"], manifest["max_app_version"]
    if version_key(lo) <= version_key(version) <= version_key(hi):
        return ""
    return (f"This app ({version}) is outside the versions its compatibility profile covers ({lo} to {hi}). "
            "Aborting before any device changes.")


def target_firmware_sources(target: dict[str, Any]) -> list[tuple[str, str]]:
    """Where a target's firmware version is read, in order of preference: ("prop", key) then ("file", path)."""
    return ([("prop", k) for k in target["firmware_prop_keys"]]
            + [("file", f) for f in target.get("firmware_version_files", [])])


def firmware_probe_sources(manifest: dict[str, Any]) -> list[tuple[str, str]]:
    """Every target's firmware sources, each once, in manifest order.

    The hardware ID is not known before the probe runs, so one ADB call reads all of them.
    """
    out: list[tuple[str, str]] = []
    for target in manifest["targets"].values():
        for src in target_firmware_sources(target):
            if src not in out:
                out.append(src)
    return out


def identity_probe_command(sources: list[tuple[str, str]]) -> str:
    """One shell line: DEV=<ro.product.device>, then FW<i>=<value of sources[i]>."""
    parts = ["echo DEV=$(getprop ro.product.device)"]
    for i, (kind, name) in enumerate(sources):
        if kind == "prop":
            parts.append(f"echo FW{i}=$(getprop {name})")
        else:
            parts.append(f"echo FW{i}=$(cat {name} 2>/dev/null | head -n 1)")
    return "; ".join(parts)


def extract_firmware_version(raw: str) -> str:
    """Extract and normalize a DJI `XX.XX.XXXX` (or `XX.XX.XX.XX`) firmware version string."""
    m = _FW_VER_RE.search(raw or "")
    return f"{m.group(1)}{m.group(2)}" if m else ""


def check_device_compatibility(
    dev: Any,
    *,
    manifest_path: Path | None = None,
    allow_unknown_firmware: bool = True,
    app_version: str = __version__,
) -> CompatibilityResult:
    """Verify connected goggles hardware ID and firmware version BEFORE modifying device state.

    Fails closed on:
    - An invalid compatibility manifest, or an app version outside its min/max range
    - ADB error or missing `ro.product.device`
    - Unsupported hardware ID (anything other than manifest targets, e.g. `e3t_zv300`)
    - Detected firmware version not in the target's `supported_firmware` list
    """
    try:
        manifest = load_compatibility_manifest(manifest_path)
    except Exception as exc:
        return CompatibilityResult(False, "", "", f"Compatibility manifest error: {exc}")

    problem = app_version_problem(manifest, app_version)
    if problem:
        return CompatibilityResult(False, "", "", problem)

    targets = manifest["targets"]
    sources = firmware_probe_sources(manifest)
    try:
        r = dev.shell(identity_probe_command(sources), timeout=6.0)
    except Exception as exc:
        return CompatibilityResult(False, "", "", f"Failed querying device identity: {exc}")

    if r.returncode != 0:
        err = (r.stderr or r.stdout or "").strip()
        return CompatibilityResult(False, "", "", f"ADB device identity probe failed: {err or r.returncode}")

    dev_id = ""
    values: dict[tuple[str, str], str] = {}
    for line in (r.stdout or "").splitlines():
        line = line.strip()
        if line.startswith("DEV="):
            dev_id = line[4:].strip()
            continue
        m = _FW_TAG_RE.fullmatch(line)
        if m and int(m[1]) < len(sources) and m[2].strip():
            values[sources[int(m[1])]] = m[2].strip()

    if not dev_id:
        return CompatibilityResult(False, "", "", "Could not read ro.product.device from goggles")

    target = targets.get(dev_id)
    if not isinstance(target, dict):
        supported = ", ".join(sorted(targets.keys()))
        return CompatibilityResult(
            False,
            dev_id,
            "",
            f"Unsupported goggles hardware '{dev_id}' (supported: {supported}). Aborting before any device changes.",
        )

    supported_fw = [str(v) for v in target["supported_firmware"]]
    detected_fw = ""
    for src in target_firmware_sources(target):  # only this target's sources, in its order
        v = extract_firmware_version(values.get(src, ""))
        if v:
            detected_fw = v
            break

    if detected_fw:
        if detected_fw not in supported_fw:
            return CompatibilityResult(
                False,
                dev_id,
                detected_fw,
                f"Unsupported firmware {detected_fw} on {dev_id} "
                f"(verified: {', '.join(supported_fw)}). Aborting before any device or memory changes.",
            )
        return CompatibilityResult(True, dev_id, detected_fw, f"Verified {dev_id} fw {detected_fw}")

    if not allow_unknown_firmware:
        return CompatibilityResult(
            False,
            dev_id,
            "",
            f"Firmware version could not be confirmed on {dev_id} (verified: {', '.join(supported_fw)})",
        )
    return CompatibilityResult(
        True,
        dev_id,
        "unknown",
        f"Hardware {dev_id} verified (firmware string not exposed; in-memory LK signatures will still be verified)",
    )
