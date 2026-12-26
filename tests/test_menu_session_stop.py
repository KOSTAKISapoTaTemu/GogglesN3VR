# SPDX-License-Identifier: GPL-3.0-or-later
"""PC Stop during a session started from Settings > Analog (found live on 2026-12-15).

After a power-on that session runs as start_dji_system. su can neither see nor stop its
processes, so `stop` has to ask the session to end and wait for its own recovery."""

from __future__ import annotations

from pathlib import Path

import pytest

from test_wave4_lifecycle import _func, _read, _run_sh

BOOT = "11111111-2222-3333-4444-555555555555"


def _stop(tmp: Path, *, marker: str | None = f"{BOOT}:77", renderer_at: int = 0, ends_after: int | None = 4,
          ui_at: int = 0, hooked: int = 0) -> tuple[str, int]:
    """Run `stop`. The fake session starts its renderer at tick renderer_at, sees disp_stop, and is
    done ends_after ticks later; its UI is bound ui_at ticks after that."""
    src = _read("n3_analog_launcher.sh")
    funcs = "".join(_func(src, f) for f in ("mark_is_ours", "end_menu_session"))
    case = src[src.index("\n    stop)\n") + len("\n    stop)\n"):]
    case = case[:case.index(";;")]
    (tmp / "boot_id").write_bytes(f"{BOOT}\n".encode())
    if marker:
        (tmp / "menu_session").write_bytes(f"{marker}\n".encode())
    script = f"""RUN_DIR=.
MENU_SESSION=./menu_session
DISP_PID=./disp.pid
GFSK_MARK=./gfsk.saved; PERF_MARK=./perf.saved; MEDIA_MARK=./media.saved
T=0; SEEN=; DONE=
world() {{
    [ "$T" != {renderer_at} ] || [ ! -e menu_session ] || echo 5 > disp.pid
    if [ -z "$SEEN" ] && [ -e disp_stop ]; then
        [ -e disp.pid ] || echo "EARLY disp_stop"
        SEEN=$T
    fi
    if [ -n "$SEEN" ] && [ -z "$DONE" ] && [ {-1 if ends_after is None else ends_after} -ge 0 ] &&
       [ $((T - SEEN)) -ge {ends_after or 0} ]; then
        rm -f menu_session disp.pid; DONE=$T
    fi
}}
sleep() {{ T=$((T + 1)); world; }}
ui_sockets() {{ if [ -z "$SEEN" ] || {{ [ -n "$DONE" ] && [ $((T - DONE)) -ge {ui_at} ]; }}; then echo 1; else echo 0; fi; }}
hook_live() {{ [ {hooked} = 1 ]; }}
start_lock_wait() {{ return 0; }}
do_stop() {{ echo DIRECT; }}
world
""" + funcs.replace("/proc/sys/kernel/random/boot_id", "./boot_id") + f"main() {{\n{case}\n}}\nmain 2>&1\necho RC=$? T=$T\n"
    out = _run_sh(script, tmp).stdout.decode()
    return out, int(out.rsplit("T=", 1)[1])


def test_stop_lets_the_menu_session_end_itself(tmp_path: Path) -> None:
    out, _ = _stop(tmp_path, ends_after=20, ui_at=3)
    assert "ANALOG_STOPPED" in out and "DIRECT" not in out and "RC=0" in out
    assert not (tmp_path / "disp_stop").exists()


def test_stop_while_the_session_is_still_starting(tmp_path: Path) -> None:
    # prepare_live removes disp_stop, so a request before the renderer is up would be lost.
    out, ticks = _stop(tmp_path, renderer_at=15)
    assert "EARLY" not in out and "ANALOG_STOPPED" in out and ticks >= 15


@pytest.mark.parametrize("marker", [None, "an-older-boot:77"])
def test_stop_without_a_menu_session_is_unchanged(tmp_path: Path, marker: str | None) -> None:
    out, ticks = _stop(tmp_path, marker=marker)
    assert "DIRECT" in out and ticks == 0 and not (tmp_path / "disp_stop").exists()


def test_stop_takes_over_when_the_session_does_not_end(tmp_path: Path) -> None:
    out, ticks = _stop(tmp_path, ends_after=None)
    assert "WARN:" in out and "DIRECT" in out and 250 <= ticks <= 400
    assert not (tmp_path / "disp_stop").exists()


def test_stop_does_not_report_success_while_the_radio_is_hooked(tmp_path: Path) -> None:
    # Start c1 on 2026-12-15: the PC said OK while the radio still ran the Analog image.
    out, _ = _stop(tmp_path, hooked=1)
    assert "ANALOG_STOPPED" not in out and "DIRECT" in out


def test_supervisor_marks_the_whole_session() -> None:
    src = _read("n3_menu_supervisor.sh")
    body = src[src.index('log "Menu triggered Analog'):]
    mark, start = body.index('> "$MENU_SESSION"'), body.index("start-menu")
    assert mark < start
    # Removed on both ways out, and only after the UI is back.
    still_bound = body.index("Analog session ended with UI still bound")
    assert body.index('rm -f "$MENU_SESSION"', still_bound) < body.index("continue", still_bound)
    assert body.rindex('rm -f "$MENU_SESSION"') > body.rindex("launch_glasses_with_menu_once")
    assert '"$RUN_DIR/menu_session"' in src and '"$RUN_DIR/menu_session"' in _read("n3_analog_launcher.sh")


def test_a_marker_from_another_boot_is_cleaned_up() -> None:
    src = _read("n3_analog_launcher.sh")
    stale = src[src.index("    cleanup-stale)"):]
    assert "$MENU_SESSION" in stale[:stale.index("done")]


def _restart(tmp: Path, *, restarts: bool) -> str:
    """The old session ends, and Start Analog is pressed again before the stop has finished checking."""
    src = _read("n3_analog_launcher.sh")
    funcs = "".join(_func(src, f) for f in ("mark_is_ours", "end_menu_session", "start_lock_wait"))
    case = src[src.index("\n    stop)\n") + len("\n    stop)\n"):]
    case = case[:case.index(";;")]
    (tmp / "boot_id").write_bytes(f"{BOOT}\n".encode())
    (tmp / "menu_session").write_bytes(f"{BOOT}:77\n".encode())
    (tmp / "disp.pid").write_bytes(b"5\n")
    script = f"""RUN_DIR=.
MENU_SESSION=./menu_session
DISP_PID=./disp.pid
START_LOCK=./start.lock
GFSK_MARK=./gfsk.saved; PERF_MARK=./perf.saved; MEDIA_MARK=./media.saved
T=0
sleep() {{
    T=$((T + 1))
    [ "$T" != 3 ] || rm -f menu_session disp.pid
    if [ "$T" = 8 ] && [ {int(restarts)} = 1 ]; then echo {BOOT}:77 > menu_session; echo {BOOT}:99 > gfsk.saved; fi
}}
ui_sockets() {{ if [ "$T" -ge 8 ]; then echo 1; else echo 0; fi; }}
hook_live() {{ return 1; }}
start_lock_acquire() {{ return 0; }}
start_lock_release() {{ :; }}
do_stop() {{ echo RADIO_RESET; }}
""" + funcs.replace("/proc/sys/kernel/random/boot_id", "./boot_id") + f"main() {{\n{case}\n}}\nmain 2>&1\necho RC=$?\n"
    return _run_sh(script, tmp).stdout.decode()


def test_stop_leaves_a_session_alone_that_was_started_meanwhile(tmp_path: Path) -> None:
    # Goggles, 2026-12-16 02:39: the stop took the new session's markers for a failed clean-up, reset
    # the radio and asked for the DJI screen while the new start was resetting the radio as well.
    out = _restart(tmp_path, restarts=True)
    assert "RADIO_RESET" not in out and "ANALOG_RESTARTED" in out and "RC=0" in out
    assert (tmp_path / "menu_session").exists() and not (tmp_path / "disp_stop").exists()


def test_stop_reports_a_normal_end(tmp_path: Path) -> None:
    out = _restart(tmp_path, restarts=False)
    assert "ANALOG_STOPPED" in out and "RADIO_RESET" not in out and "ANALOG_RESTARTED" not in out


def _locks(tmp: Path, body: str) -> str:
    src = _read("n3_analog_launcher.sh")
    funcs = "".join(_func(src, f) for f in (
        "lockdir_stale", "start_lock_take", "start_lock_acquire", "start_lock_wait", "start_lock_release"))
    (tmp / "boot_id").write_bytes(f"{BOOT}\n".encode())
    head = "RUN_DIR=.\nSTART_LOCK=./start.lock\nSTART_LOCK_HELD=0\nT=0\n"
    return _run_sh(head + funcs.replace("/proc/sys/kernel/random/boot_id", "./boot_id") + body, tmp).stdout.decode()


def _held(tmp: Path, *, by_stop: bool) -> None:
    (tmp / "start.lock").mkdir()
    (tmp / "start.lock" / "boot_id").write_bytes(f"{BOOT}\n".encode())
    (tmp / "start.lock" / "pid").write_bytes(b"4242\n")
    if by_stop:
        (tmp / "start.lock" / "stop").write_bytes(b"")


def test_a_start_waits_for_a_stop_but_not_for_another_start(tmp_path: Path) -> None:
    for by_stop in (True, False):
        d = tmp_path / str(by_stop)
        d.mkdir()
        _held(d, by_stop=by_stop)
        out = _locks(d, "kill() { return 0; }\n"
                        'sleep() { T=$((T + 1)); [ "$T" != 5 ] || rm -rf start.lock; }\n'
                        "start_lock_wait start && echo GOT || echo REFUSED\necho T=$T\n")
        assert ("GOT\nT=5" if by_stop else "REFUSED\nT=0") in out


def test_a_stop_waits_for_a_start_and_marks_the_lock(tmp_path: Path) -> None:
    _held(tmp_path, by_stop=False)
    out = _locks(tmp_path, "kill() { return 0; }\n"
                           'sleep() { T=$((T + 1)); [ "$T" != 5 ] || rm -rf start.lock; }\n'
                           "start_lock_wait stop && echo GOT; [ -e start.lock/stop ] && echo MARKED\necho T=$T\n")
    assert "GOT\nMARKED\nT=5" in out


def test_a_lock_of_a_process_we_may_not_signal_is_not_stale(tmp_path: Path) -> None:
    # su gets "Permission denied" for a start_dji_system process, which is very much alive.
    for text, want in (("Permission denied", "BUSY"), ("Operation not permitted", "BUSY"), ("No such process", "STALE")):
        d = tmp_path / text.split()[0]
        d.mkdir()
        _held(d, by_stop=False)
        out = _locks(d, f'kill() {{ echo "kill: 4242: {text}" >&2; return 1; }}\n'
                        "if lockdir_stale start.lock; then echo STALE; else echo BUSY; fi\n")
        assert want in out


def test_every_start_and_stop_goes_through_the_lock() -> None:
    src = _read("n3_analog_launcher.sh")
    assert "if ! start_lock_wait start; then" in src
    stop = src[src.index("\n    stop)\n"):]
    stop = stop[:stop.index(";;")]
    assert stop.index("start_lock_wait stop") < stop.index("do_stop")


def test_supervisor_leaves_the_ui_to_whoever_owns_the_session() -> None:
    src = _read("n3_menu_supervisor.sh")
    body = src[src.index('log "Menu triggered Analog'):]
    assert body.index("= 3 ]") < body.index('echo 1 > "$CMD_START"')
    once = _func(src, "launch_glasses_with_menu_once")
    assert once.index("wait_radio_reset") < once.index("\n    launch_glasses_with_menu\n")


@pytest.mark.parametrize(("kind", "age", "waits"), [
    ("stop", 2, True), ("start", 2, False), ("stop", 500, False), (None, 0, False)])
def test_a_start_press_waits_in_the_supervisor_while_a_stop_runs(
        tmp_path: Path, kind: str | None, age: int, waits: bool) -> None:
    # The stop needs this supervisor to stop and start the UI, so it must not sit in start-menu meanwhile.
    src = _read("n3_menu_supervisor.sh")
    setup = ""
    if kind:
        _held(tmp_path, by_stop=kind == "stop")
        setup = f"touch -d @$(( $(date +%s) - {age} )) start.lock\n"
    out = _run_sh("RUN_DIR=.\n" + _func(src, "stop_running") + setup
                  + "if stop_running; then echo WAIT; else echo GO; fi\n", tmp_path).stdout.decode()
    assert ("WAIT" if waits else "GO") in out
    assert 'if [ -f "$TRIGGER" ] && ! stop_running; then' in src


@pytest.mark.parametrize(("boot", "ticks"), [(BOOT, 6), ("an-older-boot", 0)])
def test_the_dji_screen_waits_for_a_radio_reset(tmp_path: Path, boot: str, ticks: int) -> None:
    (tmp_path / "boot_id").write_bytes(f"{BOOT}\n".encode())
    (tmp_path / "rf-switch.lock").mkdir()
    (tmp_path / "rf-switch.lock" / "boot_id").write_bytes(f"{boot}\n".encode())
    func = _func(_read("n3_menu_supervisor.sh"), "wait_radio_reset").replace("/proc/sys/kernel/random/boot_id", "./boot_id")
    out = _run_sh("RUN_DIR=.\nT=0\nlog() { :; }\nsleep() { T=$((T + 1)); [ $T != 6 ] || rm -rf rf-switch.lock; }\n"
                  + func + "wait_radio_reset\necho T=$T\n", tmp_path).stdout.decode()
    assert f"T={ticks}" in out


def _tune(tmp: Path, *, session: str | None, renderer: bool) -> str:
    src = _read("n3_analog_launcher.sh")
    case = src[src.index("\n    tune)\n") + len("\n    tune)\n"):]
    case = case[:case.index(";;")]
    (tmp / "boot_id").write_bytes(f"{BOOT}\n".encode())
    if session:
        (tmp / "menu_session").write_bytes(f"{session}\n".encode())
    if renderer:
        (tmp / "disp.pid").write_bytes(b"5\n")
    funcs = "".join(_func(src, f) for f in ("mark_is_ours", "menu_session_live"))
    script = ("RUN_DIR=.\nMENU_SESSION=./menu_session\nDISP_PID=./disp.pid\ndaemon_running() { return 1; }\n"
              + funcs.replace("/proc/sys/kernel/random/boot_id", "./boot_id") + f"(\nset -- F 7 5860\n{case}\n)\n")
    return _run_sh(script, tmp).stdout.decode()


def test_the_pc_can_tune_a_session_started_on_the_goggles(tmp_path: Path) -> None:
    # su cannot see the receiver of such a session: every tune failed with "not running" (2026-12-16).
    out = _tune(tmp_path, session=f"{BOOT}:77", renderer=True)
    assert "TUNED band=F ch=7 freq=5860" in out
    assert (tmp_path / "analog.cmd").read_text().strip() == "set-mode analog band F ch 7 freq 5860"


@pytest.mark.parametrize(("session", "renderer"), [(None, True), ("an-older-boot:77", True), (f"{BOOT}:77", False)])
def test_tune_still_refuses_without_a_running_session(tmp_path: Path, session: str | None, renderer: bool) -> None:
    out = _tune(tmp_path, session=session, renderer=renderer)
    assert "not running" in out and not (tmp_path / "analog.cmd").exists()
