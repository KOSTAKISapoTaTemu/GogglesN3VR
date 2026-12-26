# SPDX-License-Identifier: GPL-3.0-or-later
"""Regressions for GitHub issue #26 and the v0.4.2 / v0.6.2 field reports on Persistent Root.

1. persist.sh re-arms the next boot in the foreground, before any background job, so a short
   boot (reboot,sysmode) that ends before the background job runs no longer disarms it.
   Three early boots in a row still delay the re-arm by 8 s and skip on_boot.sh.
2. install_persistent_root joins its dji_services steps with && and only succeeds when the
   installed persist.sh has the SHA-256 of PERSIST_SCRIPT.
3. backup_persistent_root_state reads /cache/upgrade_test through a dji_services copy.
4. on_boot.sh and persist.sh prune the per-boot markers of earlier boots and cap the logs.

All shell logic runs in a real POSIX shell with stubs; nothing here touches hardware."""

from __future__ import annotations

import json
import re
import subprocess
from pathlib import Path

import pytest

from openn3display.bundle import BOOT_HOOK_TEXT
from openn3display.config import StreamConfig
from openn3display.device import (
    DEVICE_SCRATCH,
    PERSIST_ARMED_CMD,
    PERSIST_DIR,
    PERSIST_HASH,
    PERSIST_RECORD,
    PERSIST_SCRIPT,
    DeviceController,
)
from test_device_and_mod import _boot
from test_issue25_recovery_guards import _on_boot
from test_wave4_lifecycle import _run_sh

BOOT_ID = "11111111-2222-3333-4444-555555555555"
TAG = b"upgrade_tag:client_saved_cmd_size\nvalue:0x3c\n"


def _ok(out: str = "", rc: int = 0) -> subprocess.CompletedProcess[str]:
    return subprocess.CompletedProcess(["adb"], rc, out, "")


# ------------------------------------------------------------------ 1) foreground re-arm


def _foreground(tmp: Path, early: int | None) -> tuple[bool, str, str]:
    """Run sections 0 and 1 of persist.sh up to the first background job, and nothing after.

    This is a boot that ends before any background job gets to run. Returns (armed, early_boots, log).
    """
    s = PERSIST_SCRIPT
    sec1 = s.index("# 1)")
    part = s[s.index("# 0)"):s.index("\n(\n", sec1)]
    part = part.replace("/cache/upgrade_test/", "./up/")
    part = re.sub(r'CMD="[^"]*"', f'CMD="{PERSIST_ARMED_CMD}"', part)
    up = tmp / "up"
    up.mkdir()
    (up / "persist.sh").touch()
    if early is not None:
        (up / "early_boots").write_text(f"{early}\n")
    script = """BOOT=5
log() { echo "$1" >> ./log; }
sync() { :; }
busybox() { "$@"; }
sleep() { echo "SLEPT $1" >> ./log; }
""" + part
    res = _run_sh(script, tmp)
    assert res.returncode == 0, res.stderr.decode()
    cmd, info = up / "UP_INFO_BLK_UP_TEST_SAVED_CMD", up / "upgrade_info"
    armed = cmd.is_file() and cmd.read_text() == PERSIST_ARMED_CMD and info.read_bytes() == TAG
    log = (tmp / "log").read_text() if (tmp / "log").exists() else ""
    return armed, (up / "early_boots").read_text().strip(), log


@pytest.mark.parametrize("early", [None, 0, 1, 2])
def test_trigger_is_written_before_any_background_job(tmp_path: Path, early: int | None) -> None:
    armed, count, log = _foreground(tmp_path, early)
    assert armed
    assert count == str((early or 0) + 1)
    assert "rearmed_boot_5_" in log and "len=60" in log
    assert "SLEPT" not in log


def test_three_early_boots_leave_the_trigger_to_the_delayed_background_job(tmp_path: Path) -> None:
    armed, count, log = _foreground(tmp_path, 3)
    assert not armed and count == "4" and "rearmed" not in log


def test_foreground_rearm_and_count_come_before_every_subshell() -> None:
    s = PERSIST_SCRIPT
    first_job = s.index("\n(\n")
    assert s.index("echo $((EARLY + 1)) > /cache/upgrade_test/early_boots") < first_job
    assert s.index('[ "$EARLY" -ge 3 ] || arm\nsync\n') < first_job
    assert s.index("arm() {") < first_job
    # The background job re-checks with the same function and never counts the boot again.
    job = s[first_job:s.index("# 2)")]
    assert "arm || exit 0" in job and "EARLY + 1" not in job
    assert s.count("$((EARLY + 1))") == 1


def test_boot_that_ends_after_one_second_stays_armed(tmp_path: Path) -> None:
    assert _boot(tmp_path, ends_after=1)


def test_early_boots_is_counted_once_per_boot(tmp_path: Path) -> None:
    (tmp_path / "up").mkdir()
    (tmp_path / "up" / "early_boots").write_text("1\n")
    assert _boot(tmp_path, ends_after=30)
    assert (tmp_path / "up" / "early_boots").read_text().strip() == "2"
    assert _boot(tmp_path)
    assert (tmp_path / "up" / "early_boots").read_text().strip() == "0"


@pytest.mark.parametrize(("ends_after", "armed"), [(7, False), (9, True)])
def test_after_three_early_boots_the_rearm_still_waits_8_s(tmp_path: Path, ends_after: int, armed: bool) -> None:
    (tmp_path / "up").mkdir()
    (tmp_path / "up" / "early_boots").write_text("3\n")
    assert _boot(tmp_path, ends_after=ends_after) is armed
    assert "rearm_delayed_boot_1 early_boots=3" in (tmp_path / "log").read_text()


def test_after_three_early_boots_on_boot_sh_is_still_skipped(tmp_path: Path) -> None:
    log = _on_boot(tmp_path, 3)
    assert "on_boot_skipped_boot_7 early_boots=3" in log
    assert not (tmp_path / "ran").exists()


# ------------------------------------------------------------------ 4a) persist.sh cleanup


def test_persist_prunes_old_markers_and_caps_its_logs(tmp_path: Path) -> None:
    s = PERSIST_SCRIPT
    part = s[s.index("LOG=/cache/upgrade_test/persist.log"):s.index("# 0)")]
    part = (part.replace("/cache/upgrade_test/", "./up/").replace("/data/local/tmp/odji", "./odji")
            .replace("/proc/sys/kernel/random/boot_id", "./boot_id"))
    (tmp_path / "boot_id").write_text(BOOT_ID + "\n")
    odji, up = tmp_path / "odji", tmp_path / "up"
    odji.mkdir()
    up.mkdir()
    for old in ("aaaa-1", "bbbb-2"):
        (odji / f"persist_boot_{old}.done").mkdir()
    (odji / "boot_aaaa-1.done").mkdir()  # on_boot.sh's marker: not persist.sh's to remove
    big = "".join(f"line {i:05d} " + "x" * 290 + "\n" for i in range(2000))
    (up / "persist.log").write_text(big)
    (odji / "persist.log").write_text("small\n")
    script = """getprop() { echo 42; }
id() { echo u:r:start_dji_system:s0; }
date() { echo 1700000000; }
""" + part
    res = _run_sh(script, tmp_path)
    assert res.returncode == 0, res.stderr.decode()
    marks = sorted(p.name for p in odji.iterdir() if p.is_dir())
    assert marks == ["boot_aaaa-1.done", f"persist_boot_{BOOT_ID}.done"]
    lines = (up / "persist.log").read_text().splitlines()
    assert len(lines) == 501 and lines[-2].startswith("line 01999 ")
    assert lines[-1].startswith("persist_ran_boot_42_")
    assert (odji / "persist.log").read_text().splitlines()[0] == "small"


# ------------------------------------------------------------------ 2) checked install


class FakeGoggles:
    def __init__(self, monkeypatch, tmp_path: Path, *, digest: str = PERSIST_HASH, fail_step: int = 0) -> None:
        self.dev = DeviceController(StreamConfig(auto_enable_adb=False))
        self.digest, self.fail_step = digest, fail_step
        self.armed = False
        self.dji: list[str] = []
        self.shell_cmds: list[str] = []
        monkeypatch.setattr(self.dev, "adb", lambda *a, timeout=15.0: _ok())
        monkeypatch.setattr(self.dev, "shell", self.shell)
        monkeypatch.setattr(self.dev, "run_in_dji_services", self.run_in_dji_services)
        monkeypatch.setattr(self.dev, "backup_persistent_root_state", lambda backup_root=None: tmp_path / "bkp")

    def shell(self, cmd: str, timeout: float = 20.0) -> subprocess.CompletedProcess[str]:
        self.shell_cmds.append(cmd)
        if "ro.product.device" in cmd:
            return _ok("DEV=e3t_zv300\nFW1=01.00.0900\n")
        if f"cat {DEVICE_SCRATCH}/pchk" in cmd:
            return _ok(f"{self.digest}  {PERSIST_DIR}/persist.sh\n" if self.armed else "NO\n")
        return _ok()

    def run_in_dji_services(self, cmd: str, timeout: float = 45.0) -> tuple[int, str]:
        self.dji.append(cmd)
        if self.fail_step and len(self.dji) == self.fail_step:
            return 1, "cp: No space left on device"
        if "upgrade_info" in cmd and "cp " in cmd:
            self.armed = True
        return 0, ""

    @property
    def recorded(self) -> bool:
        return any(PERSIST_RECORD in c and c.startswith("echo ") for c in self.shell_cmds)


def test_install_steps_are_joined_with_and(monkeypatch, tmp_path: Path) -> None:
    g = FakeGoggles(monkeypatch, tmp_path)
    ok, msg = g.dev.install_persistent_root()
    assert ok, msg
    step1, step2, probe = g.dji
    assert step1 == (f"mkdir -p {PERSIST_DIR} && cp {DEVICE_SCRATCH}/persist.sh.stage {PERSIST_DIR}/persist.sh && "
                     f"chmod 755 {PERSIST_DIR}/persist.sh")
    assert step2 == (f"cp {DEVICE_SCRATCH}/blk.stage {PERSIST_DIR}/UP_INFO_BLK_UP_TEST_SAVED_CMD && "
                     f"cp {DEVICE_SCRATCH}/tag.stage {PERSIST_DIR}/upgrade_info && sync")
    assert ";" not in step1 and ";" not in step2
    assert "sha256sum $P/persist.sh" in probe
    assert all(len(c) < 250 for c in g.dji)
    assert g.recorded


@pytest.mark.parametrize("step", [1, 2])
def test_a_failed_install_step_is_reported(monkeypatch, tmp_path: Path, step: int) -> None:
    g = FakeGoggles(monkeypatch, tmp_path, fail_step=step)
    ok, msg = g.dev.install_persistent_root()
    assert not ok and "rc=1" in msg and "No space left" in msg
    assert len(g.dji) == step and not g.recorded


@pytest.mark.parametrize("digest", ["0" * 64, "ARMED"])
def test_install_rejects_a_persist_sh_with_the_wrong_hash(monkeypatch, tmp_path: Path, digest: str) -> None:
    g = FakeGoggles(monkeypatch, tmp_path, digest=digest)
    ok, msg = g.dev.install_persistent_root()
    assert not ok
    assert "SHA-256" in msg and PERSIST_HASH in msg
    assert not g.recorded


def test_check_reports_armed_with_a_hash_and_stays_compatible(monkeypatch, tmp_path: Path) -> None:
    g = FakeGoggles(monkeypatch, tmp_path, digest="ab" * 32)
    assert g.dev.check_persistent_root() == (False, "NOT INSTALLED")
    g.armed = True
    armed, detail = g.dev.check_persistent_root()
    assert armed and detail.startswith("ARMED")
    assert g.dev._probe_persistent_root()[1] == "ab" * 32
    g.digest = "ARMED"  # output of the probe before issue #26
    assert g.dev.check_persistent_root()[0]
    assert g.dev._probe_persistent_root()[1] == ""


def test_check_reports_unknown_when_dji_services_fails(monkeypatch, tmp_path: Path) -> None:
    g = FakeGoggles(monkeypatch, tmp_path)
    monkeypatch.setattr(g.dev, "run_in_dji_services", lambda cmd, timeout=45.0: (4, "no USB driver"))
    armed, detail = g.dev.check_persistent_root()
    assert not armed and "rc=4" in detail and "no USB driver" in detail


# ------------------------------------------------------------------ 3) backup via dji_services


def _backup_shell(files: dict[str, str], calls: list[str], *, fail_on: str = ""):
    scratch = f"{DEVICE_SCRATCH}/pbak/"

    def shell(cmd: str, timeout: float = 20.0) -> subprocess.CompletedProcess[str]:
        calls.append(cmd)
        if fail_on and fail_on in cmd:
            raise subprocess.TimeoutExpired(cmd, timeout)
        m = re.search(r'if \[ -f "([^"]+)" \]', cmd)
        if m:
            path = m[1]
            if path.startswith(scratch) and path[len(scratch):] in files:
                return _ok("EXISTS\n" + files[path[len(scratch):]])
            return _ok("ABSENT\n")
        return _ok()

    return shell


def test_backup_reads_cache_through_a_dji_services_copy(monkeypatch, tmp_path: Path) -> None:
    dev = DeviceController(StreamConfig())
    dji: list[str] = []
    calls: list[str] = []
    monkeypatch.setattr(dev, "run_in_dji_services", lambda cmd, timeout=45.0: (dji.append(cmd), (0, ""))[1])
    files = {"persist.sh": "#!/system/bin/sh\necho old\n", "UP_INFO_BLK_UP_TEST_SAVED_CMD": PERSIST_ARMED_CMD}
    monkeypatch.setattr(dev, "shell", _backup_shell(files, calls))

    bdir = dev.backup_persistent_root_state(backup_root=tmp_path)

    assert len(dji) == 1 and len(dji[0]) < 250
    assert f"cd {PERSIST_DIR}" in dji[0] and f"{DEVICE_SCRATCH}/pbak" in dji[0] and "chmod" in dji[0]
    assert (bdir / "persist.sh").read_text() == files["persist.sh"]
    assert (bdir / "UP_INFO_BLK_UP_TEST_SAVED_CMD").read_text() == PERSIST_ARMED_CMD
    manifest = json.loads((bdir / "manifest.json").read_text(encoding="utf-8"))
    assert manifest["read_from"] == f"{DEVICE_SCRATCH}/pbak"
    assert manifest["files"]["persist.sh"]["existed"] is True
    assert manifest["files"]["upgrade_info"] == {"existed": False}
    assert calls[-1] == f"rm -rf {DEVICE_SCRATCH}/pbak"
    assert not any(f'"{PERSIST_DIR}/' in c for c in calls)


def test_backup_scratch_copy_is_removed_even_when_a_read_fails(monkeypatch, tmp_path: Path) -> None:
    dev = DeviceController(StreamConfig())
    calls: list[str] = []
    monkeypatch.setattr(dev, "run_in_dji_services", lambda cmd, timeout=45.0: (0, ""))
    monkeypatch.setattr(dev, "shell", _backup_shell({}, calls, fail_on="UP_INFO_BLK"))
    with pytest.raises(subprocess.TimeoutExpired):
        dev.backup_persistent_root_state(backup_root=tmp_path)
    assert calls[-1] == f"rm -rf {DEVICE_SCRATCH}/pbak"


@pytest.mark.parametrize("failure", ["rc", "raise"])
def test_backup_falls_back_to_su_when_dji_services_is_unavailable(monkeypatch, tmp_path: Path, failure: str) -> None:
    dev = DeviceController(StreamConfig())
    calls: list[str] = []

    def helper(cmd: str, timeout: float = 45.0) -> tuple[int, str]:
        if failure == "raise":
            raise RuntimeError("USB helper missing")
        return 1, "OpenDJI not found"

    monkeypatch.setattr(dev, "run_in_dji_services", helper)
    monkeypatch.setattr(dev, "shell", _backup_shell({}, calls))
    bdir = dev.backup_persistent_root_state(backup_root=tmp_path)
    manifest = json.loads((bdir / "manifest.json").read_text(encoding="utf-8"))
    assert manifest["read_from"] == PERSIST_DIR
    assert all(f'"{PERSIST_DIR}/' in c for c in calls)
    assert not any("rm -rf" in c for c in calls)


# ------------------------------------------------------------------ 4b) on_boot.sh cleanup


def _run_boot_hook(tmp: Path) -> None:
    hook = (BOOT_HOOK_TEXT.replace("/data/local/tmp", "./tmp").replace("/data/dji", "./dji")
            .replace("/vendor/", "./vendor/").replace("/proc/sys/kernel/random/boot_id", "./boot_id"))
    (tmp / "boot_id").write_text(BOOT_ID + "\n")
    res = _run_sh(hook, tmp)
    assert res.returncode == 0, res.stderr.decode()


def test_on_boot_keeps_only_this_boots_markers(tmp_path: Path) -> None:
    odji = tmp_path / "tmp" / "odji"
    odji.mkdir(parents=True)
    (tmp_path / "dji").mkdir()
    for name in ("boot_aaaa-1.done", "boot_bbbb-2.done", "persist_boot_aaaa-1.done",
                 f"persist_boot_{BOOT_ID}.done"):
        (odji / name).mkdir()
    (odji / "keep_me").mkdir()
    _run_boot_hook(tmp_path)
    assert sorted(p.name for p in odji.iterdir() if p.is_dir()) == [
        f"boot_{BOOT_ID}.done", "keep_me", f"persist_boot_{BOOT_ID}.done"]


def test_on_boot_caps_logs_above_512_kib(tmp_path: Path) -> None:
    odji = tmp_path / "tmp" / "odji"
    odji.mkdir(parents=True)
    dji = tmp_path / "dji"
    dji.mkdir()
    big = "".join(f"line {i:05d} " + "y" * 290 + "\n" for i in range(2000))
    capped = [odji / "persist.log", odji / "menu_supervisor.log", odji / "rf-switch.log",
              odji / "n3_menu.log", dji / "glasses_menu.log"]
    for f in capped:
        f.write_text(big)
    small = "a\nb\n"
    (odji / "analog_start.log").write_text(big)  # not on the list: left alone
    (odji / "rf-switch.log").write_text(small)
    _run_boot_hook(tmp_path)
    for f in capped:
        if f.name == "rf-switch.log":
            assert f.read_text() == small
            continue
        lines = f.read_text().splitlines()
        assert len(lines) == 500 and lines[0].startswith("line 01500 ") and lines[-1].startswith("line 01999 "), f
        assert f.stat().st_size <= 524288
    assert (odji / "analog_start.log").read_text() == big


def test_on_boot_cleanup_runs_after_the_per_boot_claim() -> None:
    hook = BOOT_HOOK_TEXT
    claim = hook.index('mkdir "/data/local/tmp/odji/boot_${BOOT_ID}.done"')
    assert claim < hook.index("rmdir") < hook.index("n3_menu_supervisor.sh </dev/null")
    assert claim < hook.index("tail -n 500") < hook.index("n3_menu_supervisor.sh </dev/null")
    assert "rm -rf /data/local/tmp/odji/*" not in hook
