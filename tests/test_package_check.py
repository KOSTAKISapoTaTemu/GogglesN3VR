# SPDX-License-Identifier: GPL-3.0-or-later
"""PC-side regression tests. No USB calls, device writes or executable test files."""

import hashlib
from unittest.mock import Mock

import pytest

from openn3display import device, flow, install, package_check, update
from openn3display.bundle import Installed
from openn3display.compat import CompatibilityResult
from openn3display.config import StreamConfig

OK = CompatibilityResult(True, "e3t_zv300", "01.00.0900", "")


def snapshot(data="older", menu="older", persist="on", interrupted=False):
    return install.Goggles(OK, Installed(data, menu, "0.5.0", interrupted), persist, battery=76)


@pytest.mark.parametrize("g", [
    snapshot(), snapshot("none", "none", "off"), snapshot("same", "same", "older"),
    snapshot(interrupted=True),
])
def test_incomplete_app_stops_before_first_step(g, monkeypatch):
    step = Mock()
    runner = install.Installer(StreamConfig(), on_step=step)
    monkeypatch.setattr(runner, "read", lambda: g)
    monkeypatch.setattr(install, "find_opendji_root", lambda _: "")
    monkeypatch.setattr(runner, "_do", lambda *_: pytest.fail("installation started"))
    out = runner.run()
    assert out == install.Outcome(False, package_check.INCOMPLETE, undo_pending=g.installed.interrupted)
    step.assert_not_called()
    view = flow.analog_view(flow.Model(setup="failed", outcome=out))
    assert view and view.title == "Check the PC app"
    assert (view.note == flow.PENDING) == g.installed.interrupted
    assert "install" not in {a for _, a, _ in view.buttons}


def test_current_and_newer_still_short_circuit(monkeypatch):
    runner = install.Installer(StreamConfig())
    monkeypatch.setattr(runner, "preflight", lambda: pytest.fail("unexpected preflight"))
    monkeypatch.setattr(runner, "read", lambda: snapshot("same", "same"))
    assert runner.run().ok
    newer = install.Goggles(OK, Installed("older", "older", "99.0.0"), "on")
    monkeypatch.setattr(runner, "read", lambda: newer)
    assert "newer" in runner.run(reinstall=True).message


def test_connection_error_points_to_the_package(monkeypatch):
    monkeypatch.setattr(device, "find_opendji_root", lambda *_: "")
    dev = device.DeviceController(StreamConfig())
    monkeypatch.setattr(dev, "shell", lambda *_a, **_k: Mock(returncode=1))
    ok, reason = dev.enable_adb_session(timeout_sec=0)
    assert not ok and reason == package_check.INCOMPLETE
    views = [
        flow.connect_view(flow.Model(connect="failed", connect_error=reason)),
        flow.stream_view(flow.Model(stream="failed", checks={"adb": ("fail", reason)})),
    ]
    for view in views:
        assert view and view.title == "Check the PC app"
        assert [a for _, a, _ in view.buttons][:2] == ["open_releases", "report"]


@pytest.fixture
def portable(tmp_path):
    app = tmp_path.resolve() / "Portable"
    folder = app / "opendji"
    data = b"# inert fixture"
    lines = []
    for rel in package_check.REQUIRED:
        file = folder / rel
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_bytes(data)
        lines.append(f"{hashlib.sha256(data).hexdigest()}  opendji/{rel}\n")
    (app / update.FILES_NAME).write_text("".join(lines), encoding="utf-8")
    return folder, update.Layout("portable", app, app / update.EXE_NAME)


def test_empty_root_does_not_fall_back_to_current_directory(portable, monkeypatch):
    root, _ = portable
    monkeypatch.chdir(root)
    assert not package_check.complete("")


@pytest.mark.parametrize("rel", package_check.REQUIRED)
def test_missing_empty_or_modified_component_fails(portable, rel):
    root, layout = portable
    assert package_check.complete(root, layout)
    file = root / rel
    file.write_bytes(b"# changed")
    assert not package_check.complete(root, layout)
    file.write_bytes(b"")
    assert not package_check.complete(root)
    file.unlink()
    assert not package_check.complete(root, layout)


@pytest.mark.parametrize("text", [None, "", "bad manifest", "0" * 64 + "  unrelated.txt"])
def test_portable_requires_manifest_coverage(portable, text):
    root, layout = portable
    listing = layout.target / update.FILES_NAME
    if text is None:
        listing.unlink()
    else:
        listing.write_text(text, encoding="utf-8")
    assert not package_check.complete(root, layout)


def test_external_folder_cannot_stand_in_for_missing_portable_files(portable):
    root, layout = portable
    outside = root.rename(layout.target.parent / "unlisted")
    assert not package_check.complete(outside, layout)


def test_corrupt_portable_stops_guided_update_before_backup(portable, monkeypatch):
    root, layout = portable
    monkeypatch.setattr(update, "detect_layout", lambda: layout)
    runner = install.Installer(StreamConfig(opendji_root=str(root)))
    monkeypatch.setattr(runner, "read", lambda: snapshot())
    monkeypatch.setattr(runner, "_do", lambda *_: pytest.fail("installation started"))
    (root / "tools/duml/duml/client.py").write_bytes(b"# damaged")
    assert runner.run() == install.Outcome(False, package_check.INCOMPLETE)


@pytest.mark.parametrize("kind", ["source", "single"])
def test_other_layouts_check_files_without_a_portable_manifest(portable, kind):
    root, layout = portable
    (layout.target / update.FILES_NAME).unlink()
    other = update.Layout(kind, layout.target, layout.exe)
    assert package_check.complete(root, other)
    (root / "tools/root/vendor_push.py").unlink()
    assert not package_check.complete(root, other)
