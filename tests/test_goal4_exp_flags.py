# SPDX-License-Identifier: GPL-3.0-or-later
"""Goal 4 weak-signal decoder filters (weak_adapt, chroma_smooth) and the two radio-side features that came with them
(pa_prearm, bw5_v2): the receiver turns all four on by default since v0.6.0. Each one goes off for good with the file
ODJI_DIR/no_<name> at start, or for the session with analog.cmd set-<name> 0 (the goggles menu's Advanced rows send
set-chroma-smooth / set-weak-adapt).

The decoder library itself is unchanged by them: its cvbs_cfg_t fields stay 0 unless a caller sets them (and are
ignored without the ext magic), and with both off its output stays byte-identical to main, apart from the noisy
cases the v0.6.2 despiker moved on purpose (V062_DESPIKER_CASES). The identity itself is the
golden-hash check in sdr/cvbs/test_cvbs_quality.c (suite cvbs_quality in test_analog_native.py). This file checks
the wiring and, when the main ref is there, rebuilds main's decoder and compares hashes. Offline checks only."""

from __future__ import annotations

import os
import re
import shutil
import subprocess
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[1]
ROOT = REPO / "device" / "analog-sdr"
CVBS = ROOT / "sdr" / "cvbs"
DAEMON = (ROOT / "s2_sdr_daemon_n3.c").read_text(encoding="utf-8").replace("\r\n", "\n")
MENU = (ROOT / "n3_menu.h").read_text(encoding="utf-8").replace("\r\n", "\n")
DISP = (ROOT / "n3_analog_disp.c").read_text(encoding="utf-8").replace("\r\n", "\n")

FLAGS = {  # analog.cmd prefix: (global, flag_file, default_on)
    "set-weak-adapt ": ("g_weak_adapt", "no_weak_adapt", True),
    "set-chroma-smooth ": ("g_chroma_smooth", "exp_chroma_smooth", False),
}
# All four startup-flag features: (global, flag_file, analog.cmd prefix, default literal, default_on)
STARTUP_FLAGS = (
    ("g_weak_adapt", "no_weak_adapt", "set-weak-adapt ", "1", True),
    ("g_chroma_smooth", "exp_chroma_smooth", "set-chroma-smooth ", "0", False),
    ("g_pa_prearm", "no_pa_prearm", "set-pa-prearm ", "1u", True),
    ("g_bw5_v2", "no_bw5_v2", "set-bw5-v2 ", "1u", True),
)


def _function(src: str, name: str) -> str:
    start = re.search(rf"^(?:static )?[\w ]+\**\b{name}\([^;{{]*\)\s*\{{", src, re.M)
    assert start, name
    return src[start.start():src.index("\n}", start.start()) + 2]


@pytest.mark.parametrize("prefix", sorted(FLAGS))
def test_flag_is_on_by_default_with_an_opt_out(prefix: str) -> None:
    var, flag_file, default_on = FLAGS[prefix]
    path = "PATH_" + flag_file.upper()
    assert f'#define {path}' in DAEMON and f'ODJI_DIR "/{flag_file}"' in DAEMON
    lit = "1" if default_on else "0"
    assert re.search(rf"^static int {var}\s*= {lit};", DAEMON, re.M), var
    main = _function(DAEMON, "c_main")
    expr = f"{var} = path_exists({path}) ? 0 : 1;" if default_on else f"{var} = path_exists({path}) ? 1 : 0;"
    assert expr in main
    # the analog.cmd handler: its own offset, 0|1 only, next to the other decoder commands
    m = re.search(rf'starts_with\(line, "{re.escape(prefix)}"\)\) \{{\s*{var} = parse_dec\(line \+ (\d+)\) \? 1 : 0;', DAEMON)
    assert m and int(m[1]) == len(prefix), prefix
    assert DAEMON.count(f'"{prefix}"') == 1
    assert DAEMON.index('"set-auto-level "') < DAEMON.index(f'"{prefix}"') < DAEMON.index('"set-bw "')


def test_daemon_startup_defaults_and_opt_out_files(tmp_path: Path) -> None:
    """c_main's own lines for the four features, run for every combination of flag files."""
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    main = _function(DAEMON, "c_main")
    lines, defines, globals_ = [], [], []
    for var, flag_file, prefix, lit, _ in STARTUP_FLAGS:
        path = "PATH_" + flag_file.upper()
        defines.append(re.search(rf"^#define {path} .*$", DAEMON, re.M)[0])
        decl = re.search(rf"^static (?:volatile )?(?:int|u32) {var}\s*= (\w+);", DAEMON, re.M)
        assert decl and decl[1] == lit, var
        globals_.append(decl[0])
        start = main.index(f"    {var} = path_exists({path})")
        lines.append(main[start:main.index(";", start) + 1])
        # the session command: its own offset, any non-zero is on
        m = re.search(rf'starts_with\(line, "{re.escape(prefix)}"\)\) \{{\s*{var} = \(?parse_dec\(line \+ (\d+)\)', DAEMON)
        assert m and int(m[1]) == len(prefix), prefix
    names = [v for v, *_ in STARTUP_FLAGS]
    code = ("#include <stdio.h>\n#include <string.h>\n#include <stdint.h>\ntypedef uint32_t u32;\n"
            '#define ODJI_DIR "/data/local/tmp/odji"\n' + "\n".join(defines) + "\n" + "\n".join(globals_) + r'''
static unsigned present;   /* bit i: flag file i exists */
static const char *const files[] = { @FILES@ };
static int path_exists(const char *p)
{
    for (unsigned i = 0; i < sizeof files / sizeof files[0]; i++) if (!strcmp(p, files[i])) return (present >> i) & 1u;
    return 0;
}
static void out_str(const char *s) { (void)s; }
int main(void)
{
    for (present = 0; present < 16u; present++) {
@LINES@
        printf("%u%u%u%u ", (unsigned)@V0@, (unsigned)@V1@, (unsigned)@V2@, (unsigned)@V3@);
    }
    return 0;
}''')
    code = (code.replace("@FILES@", ", ".join("PATH_" + o.upper() for _, o, *_ in STARTUP_FLAGS))
                .replace("@LINES@", "\n".join(lines))
                .replace("@V0@", names[0]).replace("@V1@", names[1]).replace("@V2@", names[2]).replace("@V3@", names[3]))
    src, exe = tmp_path / "flags.c", tmp_path / "flags.exe"
    src.write_text(code, encoding="utf-8")
    subprocess.run([compiler, "-std=gnu11", "-Wall", "-Werror", "-Wno-unused-function", str(src), "-o", str(exe)],
                   check=True, timeout=90)
    out = subprocess.run([str(exe)], capture_output=True, text=True, check=True, timeout=30).stdout.split()
    # each file flips exactly its own feature from its default
    want = [
        "".join(
            ("0" if (p >> i) & 1 else "1") if default_on else ("1" if (p >> i) & 1 else "0")
            for i, (*_, default_on) in enumerate(STARTUP_FLAGS)
        )
        for p in range(16)
    ]
    assert out == want


def test_menu_defaults_match_the_receiver() -> None:
    """The menu matches the receiver defaults (weak_adapt on, chroma_smooth off), and sends them at start only when
    the saved choice differs from the default."""
    assert "#define MENU_CHROMA_SMOOTH_DEFAULT 0" in MENU and "#define MENU_WEAK_ADAPT_DEFAULT 1" in MENU
    tuning = _function(DISP, "send_picture_tuning")
    assert "if (ic->chroma_smooth != MENU_CHROMA_SMOOTH_DEFAULT)" in tuning
    assert "if (ic->weak_adapt != MENU_WEAK_ADAPT_DEFAULT)" in tuning
    setting = _function(DISP, "apply_setting")
    for kind, field, cmd in (("SET_CHROMA_SMOOTH", "chroma_smooth", "set-chroma-smooth"),
                             ("SET_WEAK_ADAPT", "weak_adapt", "set-weak-adapt")):
        case = setting[setting.index(f"case {kind}:"):]
        case = case[:case.index("break;")]
        assert f"ic->{field} = !ic->{field};" in case and f'"{cmd} %d\\n", ic->{field}' in case
        assert "send_analog_cmd(ic->cmd_path, cmd);" in case       # live, this session


def test_raw_decoder_defaults_stay_off() -> None:
    """Only the daemon turns the filters on; the library never does, so its golden hashes keep meaning 'off'."""
    lib = "".join((CVBS / n).read_text(encoding="utf-8") for n in ("cvbs.c", "cvbs_sync.c", "cvbs_line.c",
                                                                 "cvbs_field.c", "cvbs_yuv.c"))
    assert re.findall(r"\b(?:weak_adapt|chroma_smooth)\s*=(?!=)[^;]*;", lib) == ["weak_adapt = k->chroma_smooth = 0;"]
    bench = (CVBS / "test_cvbs_quality.c").read_text(encoding="utf-8")
    assert "c->weak_adapt = c->chroma_smooth = 0;" in bench    # the default-output hash case


def test_decoder_config_gets_the_flags_as_0_or_1() -> None:
    cfg = _function(DAEMON, "demod_ensure_config")
    assert "c.weak_adapt    = (u8)(g_weak_adapt ? 1 : 0);" in cfg
    assert "c.chroma_smooth = (u8)(g_chroma_smooth ? 1 : 0);" in cfg
    assert cfg.index("c.ext_magic") < cfg.index("c.weak_adapt")


def test_decoder_ignores_the_fields_without_the_magic() -> None:
    src = (CVBS / "cvbs.c").read_text(encoding="utf-8")
    gate = src[src.index("if (k->ext_magic != CVBS_CFG_EXT_MAGIC) {"):]
    gate = gate[:gate.index("}")]
    assert "k->weak_adapt = k->chroma_smooth = 0;" in gate


def test_closed_library_sources_do_not_include_the_decoder() -> None:
    for rel in ("device/analog-sdr/n3_analog_disp.c", "device/analog-sdr/mod_n3_menu.c",
                "device/video0-rx/n3_video0_rx.c", "host/dxgi-nvenc-sender/n3_dxgi_nvenc.cpp"):
        text = (REPO / rel).read_text(encoding="utf-8", errors="replace")
        assert not re.search(r'#\s*include\s*"[^"]*(sdr/|cvbs|s2_|atan2_)', text), rel


def _git(*args: str) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(["git", *args], cwd=REPO, capture_output=True, timeout=30)


def test_default_output_hashes_match_main(tmp_path: Path) -> None:
    """Build the bench against main's decoder sources and against this tree: the 'hash' lines must be equal."""
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler or not shutil.which("git"):
        pytest.skip("Host C compiler or git unavailable")
    assert compiler
    if _git("rev-parse", "--verify", "--quiet", "main^{commit}").returncode:
        pytest.skip("No main ref in this checkout")
    main_dir = tmp_path / "main"
    main_dir.mkdir()
    names = ("cvbs.c", "cvbs_sync.c", "cvbs_line.c", "cvbs_field.c", "cvbs_yuv.c", "cvbs.h", "cvbs_int.h",
             "cvbs_math.h", "cvbs_render.inc", "cvbs_std.h", "cvbs_yuv_neon.h", "channel.h", "test_cvbs.c")
    for name in names:
        blob = _git("show", f"main:device/analog-sdr/sdr/cvbs/{name}")
        if blob.returncode:
            pytest.skip(f"main has no {name}")
        (main_dir / name).write_bytes(blob.stdout)
    sdr = tmp_path / "sdr"  # test_cvbs.c includes ../video_lock.h
    sdr.mkdir()
    shutil.copy(ROOT / "sdr" / "video_lock.h", sdr / "video_lock.h")
    shutil.move(str(main_dir), str(sdr / "cvbs"))
    main_cvbs = sdr / "cvbs"
    for name in ("test_cvbs_quality.c", "test_neon_shim.h"):
        shutil.copy(CVBS / name, main_cvbs / name)
    extra = os.environ.get("N3_TEST_CFLAGS", "").split()
    inc = ["-I", str(ROOT.parent / "pc-display" / "include")]
    outs = []
    for tag, d in (("main", main_cvbs), ("tree", CVBS)):
        exe = tmp_path / f"q_{tag}.exe"
        srcs = [str(d / n) for n in ("test_cvbs_quality.c", "cvbs.c", "cvbs_sync.c", "cvbs_line.c", "cvbs_field.c", "cvbs_yuv.c")]
        subprocess.run([compiler, "-O3", *extra, *inc, *srcs, "-lm", "-o", str(exe)], check=True, timeout=120)
        run = subprocess.run([str(exe), "hash"], cwd=tmp_path, capture_output=True, check=True,
                             timeout=300 if extra else 120)
        outs.append([ln for ln in run.stdout.decode().splitlines() if ln.startswith("hash case")])
    main_h, tree_h = _hashes(outs[0]), _hashes(outs[1])
    assert main_h and sorted(main_h) == sorted(tree_h)
    assert not any("garbage" in ln for ln in outs[1])
    # Every case matches the stored v0.6.2 table, the one the cvbs_quality suite enforces in-binary
    assert tree_h == _stored_golden()
    # and stays byte-identical to main, except the noisy cases the v0.6.2 despiker moved on purpose (empty once
    # main has it)
    moved = {i for i in tree_h if tree_h[i] != main_h[i]}
    assert moved <= V062_DESPIKER_CASES, sorted(moved - V062_DESPIKER_CASES)


# Noisy cases whose output the v0.6.2 despiker (DSP_MIN 0.14f, DSP_RUN 4, cvbs_int.h) changed, as listed at GOLDEN[]
# in test_cvbs_quality.c. The quiet cases 0/1/6/7/10 must still equal main's decoder byte for byte; the hash
# fixture keeps sat_pct 60, and the lone burst outlier rule flags no line in any case.
V062_DESPIKER_CASES = {2, 3, 4, 5, 8, 9}


def _hashes(lines: list[str]) -> dict[int, tuple[int, int]]:
    out = {}
    for ln in lines:
        m = re.match(r"hash case\s+(\d+): ([0-9a-f]{16})\s+(\d+) fields", ln)
        assert m, ln
        out[int(m[1])] = (int(m[2], 16), int(m[3]))
    return out


def _stored_golden() -> dict[int, tuple[int, int]]:
    src = (CVBS / "test_cvbs_quality.c").read_text(encoding="utf-8")
    h = re.search(r"static const uint64_t GOLDEN\[NHCASE\] = \{(.*?)\};", src, re.S)[1]
    f = re.search(r"static const int GOLDEN_FIELDS\[NHCASE\] = \{(.*?)\};", src, re.S)[1]
    hs = [int(v, 16) for v in re.findall(r"0x([0-9a-f]+)ull", h)]
    fs = [int(v) for v in re.findall(r"\d+", f)]
    assert len(hs) == len(fs) == 11
    return {i: (hs[i], fs[i]) for i in range(len(hs))}
