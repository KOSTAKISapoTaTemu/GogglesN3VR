# SPDX-License-Identifier: GPL-3.0-or-later
"""device/compatibility.json is the only source of compat.py's checks (issue #29 item 6).

The firmware probe is built from each target's firmware_prop_keys and firmware_version_files,
min_app_version/max_app_version are enforced before the goggles are queried, and a key the code
does not read is rejected instead of being silently ignored.
"""

from __future__ import annotations

import copy
import json
from pathlib import Path
import re
from unittest.mock import MagicMock

import pytest

from openn3display import __version__, compat
from openn3display.compat import (
    app_version_problem,
    check_device_compatibility,
    firmware_probe_sources,
    identity_probe_command,
    load_compatibility_manifest,
)

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "device" / "compatibility.json"

# What compat.py probed before the probe came from the manifest (v0.4.2). On N3 the
# command must stay exactly this, so detection on the bench goggles is unchanged.
LEGACY_PROBE = (
    "echo DEV=$(getprop ro.product.device); "
    "echo FW0=$(getprop dji.prop.external_version); "
    "echo FW1=$(getprop ro.dji.version); "
    "echo FW2=$(getprop ro.build.display.id); "
    "echo FW3=$(getprop ro.build.version.incremental); "
    "echo FW4=$(cat /etc/dji_version 2>/dev/null | head -n 1)"
)


def _shipped() -> dict:
    return json.loads(MANIFEST.read_text(encoding="utf-8"))


def _write(tmp_path: Path, data: dict) -> Path:
    p = tmp_path / "compatibility.json"
    p.write_text(json.dumps(data), encoding="utf-8")
    return p


def _dev(stdout: str) -> MagicMock:
    dev = MagicMock()
    dev.shell.return_value = MagicMock(returncode=0, stdout=stdout, stderr="")
    return dev


# ---- the probe comes from the manifest ----------------------------------------


def test_shipped_probe_reads_firmware_prop_keys_then_files_and_matches_legacy() -> None:
    m = load_compatibility_manifest()
    target = m["targets"]["e3t_zv300"]
    assert target["firmware_prop_keys"] == [
        "dji.prop.external_version", "ro.dji.version", "ro.build.display.id", "ro.build.version.incremental",
    ]
    assert target["firmware_version_files"] == ["/etc/dji_version"]
    sources = firmware_probe_sources(m)
    assert sources == [("prop", k) for k in target["firmware_prop_keys"]] + [("file", "/etc/dji_version")]
    assert identity_probe_command(sources) == LEGACY_PROBE

    dev = _dev("DEV=e3t_zv300\nFW1=01.00.0900\n")
    assert check_device_compatibility(dev).ok
    assert dev.shell.call_args.args[0] == LEGACY_PROBE


def test_probe_command_is_built_from_a_changed_manifest(tmp_path: Path) -> None:
    data = _shipped()
    target = data["targets"]["e3t_zv300"]
    target["firmware_prop_keys"] = ["ro.vendor.fw_custom"]
    target["firmware_version_files"] = []
    path = _write(tmp_path, data)

    dev = _dev("DEV=e3t_zv300\nFW0=V 01.00.09.00\n")
    res = check_device_compatibility(dev, manifest_path=path, allow_unknown_firmware=False)
    assert res.ok and res.firmware_version == "01.00.0900"
    cmd = dev.shell.call_args.args[0]
    assert cmd == "echo DEV=$(getprop ro.product.device); echo FW0=$(getprop ro.vendor.fw_custom)"
    assert "dji.prop.external_version" not in cmd and "/etc/dji_version" not in cmd

    # A tag the probe never asked for is ignored.
    dev = _dev("DEV=e3t_zv300\nFW0=\nFW7=01.00.0900\n")
    res = check_device_compatibility(dev, manifest_path=path, allow_unknown_firmware=False)
    assert not res.ok and "could not be confirmed" in res.reason


def test_external_version_wins_and_dji_version_file_is_the_fallback() -> None:
    # dji.prop.external_version on N3 reads 01.00.09.00 (the launcher compares that string).
    res = check_device_compatibility(_dev("DEV=e3t_zv300\nFW0=01.00.09.00\nFW1=01.00.0800\n"))
    assert res.ok and res.firmware_version == "01.00.0900"
    # No property names the firmware: the first line of /etc/dji_version does.
    res = check_device_compatibility(_dev("DEV=e3t_zv300\nFW0=\nFW1=\nFW2=\nFW3=\nFW4=N3 01.00.0900 release\n"),
                                     allow_unknown_firmware=False)
    assert res.ok and res.firmware_version == "01.00.0900"
    res = check_device_compatibility(_dev("DEV=e3t_zv300\nFW4=01.00.1000\n"))
    assert not res.ok and "Unsupported firmware 01.00.1000" in res.reason


def test_each_target_uses_only_its_own_sources(tmp_path: Path) -> None:
    data = _shipped()
    other = copy.deepcopy(data["targets"]["e3t_zv300"])
    other["product_name"] = "Hypothetical"
    other["firmware_prop_keys"] = ["ro.dji.version", "ro.other.fw"]
    other["firmware_version_files"] = []
    data["targets"]["zz_test"] = other
    path = _write(tmp_path, data)
    m = load_compatibility_manifest(path)
    sources = firmware_probe_sources(m)
    # One probe, every source once, in manifest order.
    assert sources[-1] == ("prop", "ro.other.fw") and len(sources) == len(set(sources)) == 6
    idx = sources.index(("prop", "ro.other.fw"))
    # ro.other.fw belongs to zz_test only: e3t_zv300 must not take its value.
    res = check_device_compatibility(_dev(f"DEV=e3t_zv300\nFW{idx}=01.00.0900\n"), manifest_path=path,
                                     allow_unknown_firmware=False)
    assert not res.ok and "could not be confirmed" in res.reason
    res = check_device_compatibility(_dev(f"DEV=zz_test\nFW{idx}=01.00.0900\n"), manifest_path=path)
    assert res.ok and res.device_id == "zz_test" and res.firmware_version == "01.00.0900"


def test_device_side_firmware_checks_read_the_same_sources() -> None:
    """n3_lk_load.c and s2_rf_switch.sh read the firmware the same way, in the same order."""
    keys = _shipped()["targets"]["e3t_zv300"]["firmware_prop_keys"]
    loader = (ROOT / "device" / "analog-sdr" / "n3_lk_load.c").read_text(encoding="utf-8")
    m = re.search(r"static const char \*const prop\[\] = \{([^}]*)\}", loader)
    assert m
    lk = re.findall(r'"([^"]+)"', m[1])
    assert lk == keys[: len(lk)]
    switch = (ROOT / "device" / "analog-sdr" / "s2_rf_switch.sh").read_text(encoding="utf-8")
    line = next(ln for ln in switch.splitlines() if "fw_raw=" in ln and "getprop " + lk[0] in ln)
    order = [line.index(k) for k in lk] + [line.index("/etc/dji_version")]
    assert order == sorted(order)


# ---- min_app_version / max_app_version ----------------------------------------


def test_shipped_range_covers_this_app() -> None:
    assert app_version_problem(load_compatibility_manifest()) == ""
    assert app_version_problem(load_compatibility_manifest(), __version__) == ""


@pytest.mark.parametrize("version, ok", [
    ("0.3.2", False), ("0.3.3a1", False), ("0.3.3", True), ("0.9.99", True), ("0.9.100", False),
    ("1.0.0", False), ("not-a-version", False),
])
def test_app_version_outside_the_range_fails_before_adb(version: str, ok: bool) -> None:
    dev = _dev("DEV=e3t_zv300\nFW1=01.00.0900\n")
    res = check_device_compatibility(dev, app_version=version)
    assert res.ok is ok
    if ok:
        dev.shell.assert_called_once()
    else:
        assert "outside the versions its compatibility profile covers (0.3.3 to 0.9.99)" in res.reason
        dev.shell.assert_not_called()


# ---- schema: nothing is silently ignored --------------------------------------


def test_shipped_manifest_has_only_fields_the_code_reads() -> None:
    data = _shipped()
    assert set(data) == compat._TOP_KEYS
    for target in data["targets"].values():
        assert set(target) <= compat._TARGET_KEYS
        assert "prebuilt_manifests" not in target
    # memory_signatures stays: n3_lk_load.h is checked against it (test_batch2_native_loader.py).
    assert len(data["targets"]["e3t_zv300"]["memory_signatures"]) == 5


def _broken(change) -> dict:
    data = _shipped()
    change(data, data["targets"]["e3t_zv300"])
    return data


BROKEN = {
    "unknown top-level key": lambda d, t: d.update(extra=1),
    "unknown target key": lambda d, t: t.update(prebuilt_manifests={"analog": "x"}),
    "schema_version 2": lambda d, t: d.update(schema_version=2),
    "schema_version missing": lambda d, t: d.pop("schema_version"),
    "min above max": lambda d, t: d.update(min_app_version="1.0.0"),
    "max missing": lambda d, t: d.pop("max_app_version"),
    "min not a version": lambda d, t: d.update(min_app_version="latest"),
    "no targets": lambda d, t: d.update(targets={}),
    "no prop keys": lambda d, t: t.update(firmware_prop_keys=[]),
    "prop keys missing": lambda d, t: t.pop("firmware_prop_keys"),
    "shell in a prop key": lambda d, t: t.update(firmware_prop_keys=["ro.dji.version;reboot"]),
    "space in a prop key": lambda d, t: t.update(firmware_prop_keys=["ro.dji.version x"]),
    "duplicate prop key": lambda d, t: t.update(firmware_prop_keys=["ro.dji.version", "ro.dji.version"]),
    "relative version file": lambda d, t: t.update(firmware_version_files=["etc/dji_version"]),
    "dotdot version file": lambda d, t: t.update(firmware_version_files=["/etc/../data/x"]),
    "shell in a version file": lambda d, t: t.update(firmware_version_files=["/etc/dji_version$(id)"]),
    "firmware format": lambda d, t: t.update(supported_firmware=["01.00.09.00"]),
    "no firmware": lambda d, t: t.update(supported_firmware=[]),
    "product name": lambda d, t: t.pop("product_name"),
    "memory signatures": lambda d, t: t.update(memory_signatures={"omc_check": "0x88c"}),
}


@pytest.mark.parametrize("name", sorted(BROKEN))
def test_invalid_manifest_fails_closed_before_adb(tmp_path: Path, name: str) -> None:
    path = _write(tmp_path, _broken(BROKEN[name]))
    with pytest.raises(ValueError, match="Invalid compatibility manifest"):
        load_compatibility_manifest(path)
    dev = _dev("DEV=e3t_zv300\nFW1=01.00.0900\n")
    res = check_device_compatibility(dev, manifest_path=path)
    assert not res.ok and res.reason.startswith("Compatibility manifest error:")
    dev.shell.assert_not_called()


def test_version_files_are_optional(tmp_path: Path) -> None:
    path = _write(tmp_path, _broken(lambda d, t: t.pop("firmware_version_files")))
    m = load_compatibility_manifest(path)
    assert all(kind == "prop" for kind, _ in firmware_probe_sources(m))
    assert check_device_compatibility(_dev("DEV=e3t_zv300\nFW1=01.00.0900\n"), manifest_path=path).ok
