# SPDX-License-Identifier: GPL-3.0-or-later
"""Our code is GPL-3.0-or-later, code from OpenDJI and djAI stays MIT (THIRD_PARTY_NOTICES.md section 1)."""

from __future__ import annotations

from pathlib import Path
import re

import pytest

REPO = Path(__file__).resolve().parents[1]
MIT, GPL = "MIT", "GPL-3.0-or-later"
SOURCES = {".py", ".c", ".h", ".cpp", ".inc", ".ld", ".sh", ".ps1"}
OTHERS = {"nvEncodeAPI.h", "n3_ui_font.h"}  # NVIDIA and the Barlow font


def _files() -> dict[Path, str]:
    """Every source file of the project with the licence in its header."""
    found = {}
    for top in ("src", "host", "device", "tests", "tools"):
        for p in (REPO / top).rglob("*"):
            if p.suffix in SOURCES and p.name not in OTHERS and not p.name.startswith("OMX_"):
                head = p.read_text(encoding="utf-8", errors="replace")[:400]
                m = re.search(r"SPDX-License-Identifier: ([\w.-]+?)\.?(?=\s|$)", head)
                found[p] = m[1] if m else ""
    return found


def test_every_source_file_names_its_licence() -> None:
    assert [str(p) for p, lic in _files().items() if lic not in (MIT, GPL)] == []


def _with_includes(path: Path) -> set[Path]:
    """The file and every project file it includes, directly or through another one."""
    roots = (path.parent, REPO / "device/analog-sdr", REPO / "device/analog-sdr/sdr", REPO / "device/pc-display/include")
    seen: set[Path] = set()
    todo = [path.resolve()]
    while todo:
        p = todo.pop()
        if p in seen:
            continue
        seen.add(p)
        text = p.read_text(encoding="utf-8", errors="replace")
        for name in re.findall(r'^\s*#\s*include\s*"([^"]+)"', text, re.M):
            hit = next((d / name for d in (p.parent, *roots) if (d / name).is_file()), None)
            if hit:
                todo.append(hit.resolve())
    return seen


def _from_analg3n(path: Path) -> bool:
    analog = REPO / "device/analog-sdr"
    return analog / "sdr" in path.parents or path.parent == analog and path.name.startswith(("s2_", "atan2_"))


@pytest.mark.parametrize("program", ["device/analog-sdr/n3_analog_disp.c", "device/analog-sdr/mod_n3_menu.c",
                                     "device/video0-rx/n3_video0_rx.c", "host/dxgi-nvenc-sender/n3_dxgi_nvenc.cpp"])
def test_programs_with_closed_libraries_hold_no_analg3n_code(program: str) -> None:
    """The permission to link them (section 1.1) covers our own code only."""
    files = _with_includes(REPO / program)
    assert len(files) > 1  # the includes were found
    assert [str(p) for p in files if _from_analg3n(p)] == []
    assert "linking permission in THIRD_PARTY_NOTICES.md 1.1" in (REPO / program).read_text(encoding="utf-8")[:2000]


def test_the_search_for_analg3n_code_finds_it() -> None:
    assert any(_from_analg3n(p) for p in _with_includes(REPO / "device/analog-sdr/test_n3_media.c"))


def test_only_code_from_other_projects_is_mit() -> None:
    mit = {p.relative_to(REPO).as_posix() for p, lic in _files().items() if lic == MIT}
    other = {"device/api.h", "device/analog-sdr/n3_mjdec.h", "src/openn3display/elf_validate.py"}
    assert other <= mit
    assert [f for f in mit - other if not f.startswith(("device/pc-display/", "device/scripts/"))] == []


def test_packages_carry_every_licence_text() -> None:
    gpl = (REPO / "LICENSE").read_text(encoding="utf-8")
    assert "GNU GENERAL PUBLIC LICENSE" in gpl and "Version 3, 29 June 2007" in gpl
    assert gpl == (REPO / "device/analog-sdr/sdr/LICENSE").read_text(encoding="utf-8")
    assert (REPO / "LICENSE-MIT").read_text(encoding="utf-8").startswith("MIT License")
    build = (REPO / "build_exe.ps1").read_text(encoding="utf-8")
    ci = (REPO / ".github/workflows/ci.yml").read_text(encoding="utf-8")
    for name in ("LICENSE", "LICENSE-MIT", "THIRD_PARTY_NOTICES.md"):
        assert f'"{name}"' in build and re.search(rf"^\s+{re.escape(name)}$", ci, re.M), name
    # and the source: all of it in the ZIP, the commit's address beside the CI build
    assert "ls-files" in build and 'Join-Path $DistDir "source"' in build
    assert "Corresponding source:" in ci and re.search(r"^\s+SOURCE.txt$", ci, re.M)
