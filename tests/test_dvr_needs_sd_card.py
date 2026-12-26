# SPDX-License-Identifier: GPL-3.0-or-later
"""Recording needs an SD card in the goggles, in every format (user decision, 2026-12-15)."""

from __future__ import annotations

import re

import pytest

# The goggles mount the card under /mnt/media_rw. Without one the folder is missing, or is
# a plain folder on the parent file system. The renderer answers a request by removing it.
STUBS = """
pgrep() {{ return 0; }}
sleep() {{ [ ! -e dvr.request ] || {{ cat dvr.request > asked; rm -f dvr.request; echo recording={after} > avc.status; }}; }}
stat() {{ case "$3" in */sdcard0) {card} ;; */media_rw) echo 7 ;; esac; }}
"""
CARD, NO_CARD, PLAIN_FOLDER = "echo 12", "return 1", "echo 7"


def _run(ctl, goggles, monkeypatch, card: str, action: str, preset: str = "auto", before: int = 0):
    run_dir = goggles.path("/data/local/tmp/odji")
    run_dir.mkdir(parents=True, exist_ok=True)
    (run_dir / "avc.status").write_bytes(f"recording={before}\n".encode())
    launcher = goggles.path("/data/dji/analog/n3_analog_launcher.sh")
    launcher.parent.mkdir(parents=True, exist_ok=True)
    launcher.write_bytes(b"# dvr.request\n")
    stubs = STUBS.format(card=card, after=0 if action == "stop" else 1 - before if action == "toggle" else 1)
    monkeypatch.setattr(ctl, "_has_adb", lambda: True)
    monkeypatch.setattr(ctl.dev, "shell", lambda cmd, timeout=20.0: goggles.shell(stubs + cmd, timeout))
    ok, msg = ctl.set_dvr(action, preset)
    return ok, msg, (run_dir / "asked").exists()


@pytest.mark.parametrize("card", [NO_CARD, PLAIN_FOLDER])
@pytest.mark.parametrize("action,preset", [("start", "auto"), ("start", "avi"), ("start", "mp4"),
                                           ("start", "mp4-osd"), ("toggle", "auto")])
def test_start_without_a_card_is_refused_at_once(ctl, goggles, monkeypatch, card, action, preset) -> None:
    ok, msg, asked = _run(ctl, goggles, monkeypatch, card, action, preset)
    assert not ok and msg == "No SD card in the goggles. Put one in to record."
    assert not asked


def test_start_with_a_card_still_works(ctl, goggles, monkeypatch) -> None:
    ok, msg, asked = _run(ctl, goggles, monkeypatch, CARD, "start")
    assert ok and asked and "recording active" in msg


@pytest.mark.parametrize("action", ["stop", "toggle"])
def test_a_running_recording_can_always_be_stopped(ctl, goggles, monkeypatch, action) -> None:
    ok, msg, asked = _run(ctl, goggles, monkeypatch, NO_CARD, action, before=1)
    assert ok and asked and "stopped" in msg


def test_help_does_not_promise_internal_storage(capsys) -> None:
    from openn3display import cli

    with pytest.raises(SystemExit):
        cli.main(["analog-dvr", "--help"])
    text = re.sub(r"\s+", " ", capsys.readouterr().out)
    assert "internal storage" not in text and "SD card" in text
