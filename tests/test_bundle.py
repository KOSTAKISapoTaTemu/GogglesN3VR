# SPDX-License-Identifier: GPL-3.0-or-later
"""Safe install and update of the Analog files: staging, swap, undo and comparison."""

from __future__ import annotations

from pathlib import Path
import shutil

import pytest

from fake_goggles import FakeGoggles
from openn3display import bundle
from openn3display.analog import MENU_FILES, VENDOR_STAMP_NAME, AnalogController
from openn3display.paths import bundled_analog_dir

HOME = bundle.DEVICE_ANALOG_HOME


def put_old_install(goggles: FakeGoggles, *, menu: bool = False) -> dict[str, bytes]:
    """An install as v0.3.4 left it: no loader, no stamp, no install.info."""
    home = goggles.path(HOME)
    home.mkdir(parents=True, exist_ok=True)
    old = {n: f"old {n}".encode() for n in bundle.CORE_FILES}
    for n, data in old.items():
        (home / n).write_bytes(data)
    (home / "choice.conf").write_text("band=F\nch=4\n")
    (home / "analog.conf").write_text("preset=1\n")
    goggles.path(bundle.BOOT_HOOK).write_bytes(b"old hook\n")
    if menu:
        for src, dst in MENU_FILES.items():
            if src in old:
                goggles.path(f"/vendor/{dst}").write_bytes(old[src])
    return old


def put_current_menu(goggles: FakeGoggles) -> None:
    for src, dst in MENU_FILES.items():
        shutil.copyfile(bundled_analog_dir() / src, goggles.path(f"/vendor/{dst}"))


def is_old(goggles: FakeGoggles, old: dict[str, bytes]) -> bool:
    home = goggles.path(HOME)
    return (
        all((home / n).read_bytes() == d for n, d in old.items())
        and not (home / "n3_lk_load").exists()
        and not (home / bundle.INFO_NAME).exists()
        and goggles.path(bundle.BOOT_HOOK).read_bytes() == b"old hook\n"
        and not goggles.path(bundle.PREV_DIR).exists()
    )


def test_first_install_puts_every_file_in_place(ctl: AnalogController, goggles: FakeGoggles) -> None:
    assert ctl.inspect().state == "none"
    ok, msg = ctl.install_bundle()
    assert ok, msg
    found = ctl.inspect()
    assert (found.state, found.data, found.menu) == ("same", "same", "none")
    assert found.version == bundle.__version__
    assert not goggles.path(bundle.PREV_DIR).exists() and not goggles.path(bundle.STAGE_DIR).exists()
    assert goggles.path("/data/local/tmp/odji/s2_sdr_daemon").is_file()


def test_update_replaces_files_and_keeps_the_saved_settings(ctl: AnalogController, goggles: FakeGoggles) -> None:
    put_old_install(goggles)
    assert ctl.inspect().state == "older"
    ok, msg = ctl.install_bundle()
    assert ok, msg
    assert ctl.inspect().state == "same"
    assert (goggles.path(HOME) / "choice.conf").read_text() == "band=F\nch=4\n"
    assert (goggles.path(HOME) / "analog.conf").read_text() == "preset=1\n"


def test_files_are_never_pushed_over_the_installed_version(ctl: AnalogController, goggles: FakeGoggles) -> None:
    put_old_install(goggles)
    assert ctl.install_bundle()[0]
    assert goggles.pushed and all(p.startswith(f"{bundle.STAGE_DIR}/") for p in goggles.pushed)


@pytest.mark.parametrize("moment", ["push", "sha256sum die_probe", "trap 'undo; exit 1'"])
def test_a_cut_before_the_swap_leaves_the_old_version_alone(
    ctl: AnalogController, goggles: FakeGoggles, moment: str
) -> None:
    old = put_old_install(goggles)
    goggles.cut_on = lambda c: moment in c and "/data/dji/analog " not in c
    assert not ctl.install_bundle()[0]
    assert is_old(goggles, old)


def test_a_file_that_arrives_damaged_stops_the_update(
    ctl: AnalogController, goggles: FakeGoggles, monkeypatch: pytest.MonkeyPatch
) -> None:
    old = put_old_install(goggles)

    def adb(*args: str, timeout: float = 20.0):
        r = goggles.adb(*args, timeout=timeout)
        if args[0] == "push" and args[2].endswith("/s2_sdr_daemon"):
            goggles.path(args[2]).write_bytes(b"cut short")
        return r

    monkeypatch.setattr(ctl.dev, "adb", adb)
    ok, msg = ctl.install_bundle()
    assert not ok and "s2_sdr_daemon" in msg
    assert is_old(goggles, old)


def test_undo_restores_the_old_version_after_the_swap(ctl: AnalogController, goggles: FakeGoggles) -> None:
    old = put_old_install(goggles)
    assert bundle.stage_bundle(ctl.dev)[0]
    assert ctl.swap_bundle()[0]
    (goggles.path(HOME) / "choice.conf").write_text("band=R\n")  # changed on the goggles meanwhile
    assert ctl.undo_bundle()[0]
    assert is_old(goggles, old)
    assert (goggles.path(HOME) / "choice.conf").read_text() == "band=R\n"


def test_undo_of_a_first_install_leaves_nothing_behind(ctl: AnalogController, goggles: FakeGoggles) -> None:
    assert bundle.stage_bundle(ctl.dev)[0]
    assert ctl.swap_bundle()[0]
    assert ctl.undo_bundle()[0]
    assert not goggles.path(HOME).exists() and not goggles.path(bundle.BOOT_HOOK).exists()
    assert ctl.undo_bundle()[0]  # nothing to undo is fine


def test_a_rename_that_fails_halfway_is_undone_on_the_goggles(goggles: FakeGoggles) -> None:
    old = put_old_install(goggles)
    assert bundle.stage_bundle(goggles)[0]
    broken = bundle.SWAP_SCRIPT.replace(
        '    mv -f ".analog_new/$f"', '    [ "$f" != n3_analog_disp ] || exit 1\n    mv -f ".analog_new/$f"'
    )
    assert broken != bundle.SWAP_SCRIPT
    assert goggles.shell(broken).returncode == 1
    assert is_old(goggles, old)


def test_the_next_install_undoes_an_unfinished_one_first(ctl: AnalogController, goggles: FakeGoggles) -> None:
    put_old_install(goggles, menu=True)
    assert bundle.stage_bundle(ctl.dev)[0]
    assert ctl.swap_bundle()[0]  # the cable goes out here: new /data files, old menu
    found = ctl.inspect()
    assert found.interrupted and found.state == "damaged"
    assert ctl.install_bundle()[0]
    assert not ctl.inspect().interrupted
    assert (goggles.path(HOME) / "choice.conf").read_text() == "band=F\nch=4\n"


def test_an_install_that_only_missed_its_cleanup_is_kept(ctl: AnalogController, goggles: FakeGoggles) -> None:
    put_old_install(goggles, menu=True)
    assert bundle.stage_bundle(ctl.dev)[0]
    assert ctl.swap_bundle()[0]
    put_current_menu(goggles)
    found = ctl.inspect()
    assert (found.data, found.menu, found.interrupted) == ("same", "same", True)
    assert ctl.undo_unfinished_install()[0]
    assert ctl.inspect().data == "same" and not goggles.path(bundle.PREV_DIR).exists()


def test_a_full_goggles_storage_is_refused(ctl: AnalogController, monkeypatch: pytest.MonkeyPatch) -> None:
    real = ctl.dev.shell
    monkeypatch.setattr(
        ctl.dev, "shell",
        lambda c, timeout=20.0: real("echo fs 100 95 4096 99% /data") if c.startswith("df ") else real(c, timeout),
    )
    ok, msg = ctl.install_bundle()
    assert not ok and "free space" in msg


# ------------------------------------------------------------------- what is installed


def test_missing_core_file_means_damaged(ctl: AnalogController, goggles: FakeGoggles) -> None:
    put_old_install(goggles)
    (goggles.path(HOME) / "n3_analog_disp").unlink()
    found = ctl.inspect()
    assert found.state == "damaged" and "n3_analog_disp" in found.detail


def test_changed_file_is_damaged_only_if_the_installed_version_disagrees(
    ctl: AnalogController, goggles: FakeGoggles
) -> None:
    assert ctl.install_bundle()[0]
    (goggles.path(HOME) / "s2_rf_switch.sh").write_bytes(b"half a file")
    assert ctl.inspect().state == "damaged"


def test_older_menu_asks_for_an_update(ctl: AnalogController, goggles: FakeGoggles) -> None:
    assert ctl.install_bundle()[0]
    put_old_install(goggles, menu=True)
    assert ctl.install_bundle()[0]
    found = ctl.inspect()
    assert (found.data, found.menu, found.state) == ("same", "older", "older")


def test_menu_without_the_analog_files_is_damaged(ctl: AnalogController, goggles: FakeGoggles) -> None:
    put_current_menu(goggles)
    assert ctl.inspect().state == "damaged"


def test_older_boot_hook_counts_only_with_the_menu(ctl: AnalogController, goggles: FakeGoggles) -> None:
    assert ctl.install_bundle()[0]
    goggles.path(bundle.BOOT_HOOK).write_bytes(b"old hook\n")
    assert ctl.inspect().state == "same"
    put_current_menu(goggles)
    assert ctl.inspect().state == "older"


@pytest.mark.parametrize(
    ("version", "state"), [("99.0.0", "newer"), ("0.0.1", "older"), (bundle.__version__, "older")]
)
def test_a_newer_version_is_recognised(
    ctl: AnalogController, goggles: FakeGoggles, version: str, state: str
) -> None:
    put_old_install(goggles)
    (goggles.path(HOME) / bundle.INFO_NAME).write_text(bundle.install_info_text(version))
    assert ctl.inspect().state == state


def test_unreadable_goggles_are_never_reported_as_empty(ctl: AnalogController, goggles: FakeGoggles) -> None:
    goggles.online = False
    with pytest.raises(RuntimeError, match="Could not read"):
        ctl.inspect()
    assert VENDOR_STAMP_NAME in MENU_FILES.values()
