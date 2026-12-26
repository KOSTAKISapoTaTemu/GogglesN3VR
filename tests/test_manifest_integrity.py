# SPDX-License-Identifier: GPL-3.0-or-later
"""The checksum lists name every shipped file, and only those.

test_review_fixes.py checks that each listed file exists and matches. These tests check the other
direction: a binary that sits in a prebuilt folder without a line in its SHA256SUMS.txt would ship
without being verified. They compare the folders with their lists, never with fixed hashes, so a
rebuild that updates both stays green.
"""

from __future__ import annotations

import hashlib
from pathlib import Path
import re
import struct

import pytest

from openn3display.bundle import ANALOG_FILES, SUMS_NAME
from openn3display.elf_validate import validate_bytes, validate_executable_bytes

REPO = Path(__file__).resolve().parents[1]
PREBUILT = REPO / "device" / "prebuilt"
ANALOG = PREBUILT / "analog"
SENDER = REPO / "host" / "dxgi-nvenc-sender"
SCRIPTS = REPO / "device" / "analog-sdr"
LISTS = (PREBUILT, ANALOG, SENDER)
# Source files kept next to the sender binary; everything else in that folder ships.
SENDER_SOURCES = {"build.ps1", "n3_dxgi_nvenc.cpp", "nvEncodeAPI.h", "nvenc_api_ver.h"}
# build_userspace.ps1 strips these four with llvm-strip (docs/AGENT_KT.md section 5).
STRIPPED_BY_BUILD = ("s2_sdr_daemon", "n3_analog_disp", "n3_lk_load", "mod_n3_menu.so")
_LINE = re.compile(r"([0-9a-f]{64})  (\S+)")


def _entries(folder: Path) -> list[tuple[str, str]]:
    """(sha256, name) for every line of folder/SHA256SUMS.txt; a malformed line fails the test."""
    out = []
    for n, line in enumerate((folder / SUMS_NAME).read_text(encoding="ascii").splitlines(), 1):
        m = _LINE.fullmatch(line)
        assert m, f"{folder.name}/{SUMS_NAME} line {n} is not '<64 lowercase hex>  <name>': {line!r}"
        out.append((m[1], m[2]))
    return out


def _files(folder: Path) -> set[str]:
    return {p.name for p in folder.iterdir() if p.is_file() and p.name != SUMS_NAME}


@pytest.mark.parametrize("folder", LISTS, ids=lambda p: p.relative_to(REPO).as_posix())
def test_checksum_lists_are_well_formed_and_name_each_file_once(folder: Path) -> None:
    entries = _entries(folder)
    assert entries, f"{folder} has an empty {SUMS_NAME}"
    names = [(folder / name).resolve() for _sha, name in entries]
    assert len(names) == len(set(names)), f"{folder.name}/{SUMS_NAME} lists a file twice"
    for sha, name in entries:  # repeated here so a rebuilt file with a stale line names itself
        assert hashlib.sha256((folder / name).read_bytes()).hexdigest() == sha, name


@pytest.mark.parametrize("folder", (PREBUILT, ANALOG), ids=("prebuilt", "prebuilt/analog"))
def test_every_prebuilt_file_is_in_its_checksum_list(folder: Path) -> None:
    listed = {name for _sha, name in _entries(folder)}
    assert sorted(_files(folder) - listed) == [], f"files in {folder} that {SUMS_NAME} does not list"


def test_prebuilt_has_no_unexpected_subfolders() -> None:
    assert sorted(p.name for p in PREBUILT.iterdir() if p.is_dir()) == ["analog"]


def test_every_sender_binary_is_in_its_checksum_list() -> None:
    listed = {name for _sha, name in _entries(SENDER)}
    shipped = _files(SENDER) - SENDER_SOURCES
    assert shipped == listed, "host/dxgi-nvenc-sender holds a file that is neither a known source nor listed"
    assert "n3_dxgi_nvenc.exe" in listed


def test_the_analog_list_matches_what_the_app_pushes() -> None:
    """bundle.ANALOG_FILES is what Install copies to the goggles. A listed file it leaves out never
    reaches them, and a pushed file with no line is refused by verify_analog_bundle."""
    listed = [name for _sha, name in _entries(ANALOG)]
    assert sorted(listed) == sorted(ANALOG_FILES)
    assert _files(ANALOG) == set(ANALOG_FILES)


def test_shipped_scripts_equal_their_sources_in_both_directions() -> None:
    """test_analog_native.py checks source -> prebuilt; a prebuilt script with no source is caught here."""
    sources = {p.name for p in SCRIPTS.glob("*.sh")}
    shipped = {p.name for p in ANALOG.glob("*.sh")}
    assert {"n3_analog_launcher.sh", "s2_rf_switch.sh"} <= sources  # the folder was found
    assert shipped == sources
    for name in sorted(shipped):
        data = (ANALOG / name).read_bytes()
        assert data == (SCRIPTS / name).read_bytes(), name
        assert b"\r" not in data, name


def test_every_device_script_and_conf_has_unix_line_ends() -> None:
    """The goggles' sh reads a CR as part of the word. CI's grep covers device/analog-sdr and
    device/prebuilt/analog only; device/scripts, device/pc-display and device/video0-rx also ship scripts."""
    found = sorted(p for pattern in ("*.sh", "*.conf") for p in (REPO / "device").rglob(pattern))
    assert any(p.parent == REPO / "device" / "scripts" for p in found)
    assert [p.relative_to(REPO).as_posix() for p in found if b"\r" in p.read_bytes()] == []


def _section_names(data: bytes) -> set[str]:
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x3A)
    if not shoff or not shnum:
        return set()
    strtab = struct.unpack_from("<Q", data, shoff + shstrndx * shentsize + 0x18)[0]
    names = set()
    for i in range(shnum):
        off = strtab + struct.unpack_from("<I", data, shoff + i * shentsize)[0]
        names.add(data[off:data.index(b"\0", off)].decode("ascii", "replace"))
    return names


def _prebuilt_elves() -> list[Path]:
    return sorted(p for folder in (PREBUILT, ANALOG) for p in folder.iterdir()
                  if p.is_file() and p.read_bytes()[:4] == b"\x7fELF")


def test_every_prebuilt_elf_is_for_the_goggles() -> None:
    """An x86 host build committed by mistake would pass the checksum check and fail only on the goggles."""
    elves = _prebuilt_elves()
    assert {p.name for p in elves} >= {"n3_video0_rx", "s2_sdr_daemon", "n3_analog_disp", "n3_lk_load", "mod_n3_menu.so"}
    for p in elves:
        data = p.read_bytes()
        if p.suffix == ".so":
            validate_bytes(data, require_entry=False)
        else:
            validate_executable_bytes(data)
        assert ".debug_info" not in _section_names(data), f"{p.name} ships debug information"


@pytest.mark.parametrize("name", STRIPPED_BY_BUILD)
def test_binaries_from_the_build_script_are_stripped(name: str) -> None:
    assert ".symtab" not in _section_names((ANALOG / name).read_bytes()), f"{name} was not stripped"
