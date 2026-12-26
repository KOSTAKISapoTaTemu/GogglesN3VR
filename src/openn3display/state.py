# SPDX-License-Identifier: GPL-3.0-or-later
"""Central finite-state machine (AppState) and unified DeviceTaskRunner for OpenN3Display.

Replaces scattered lifecycle booleans, locks, and ad-hoc threads with validated
state transitions and a single serialized device task coordinator.
"""

from __future__ import annotations

import threading
from enum import Enum
from typing import Callable


class AppState(Enum):
    """Explicit lifecycle states for the OpenN3Display desktop application."""

    IDLE = "IDLE"
    PREPARING_RECEIVER = "STARTING..."
    STREAMING = "LIVE"
    STOPPING = "STOPPING..."
    RESTORING_STOCK = "RESTORING..."
    DEVICE_OP = "WORKING..."
    CLOSING = "CLOSING..."


ALLOWED_TRANSITIONS: dict[AppState, frozenset[AppState]] = {
    AppState.IDLE: frozenset({
        AppState.PREPARING_RECEIVER,
        AppState.DEVICE_OP,
        AppState.CLOSING,
    }),
    AppState.PREPARING_RECEIVER: frozenset({
        AppState.STREAMING,
        AppState.STOPPING,
        AppState.RESTORING_STOCK,
        AppState.IDLE,
        AppState.CLOSING,
    }),
    AppState.STREAMING: frozenset({
        AppState.STOPPING,
        AppState.RESTORING_STOCK,
        AppState.IDLE,
        AppState.CLOSING,
    }),
    AppState.STOPPING: frozenset({
        AppState.RESTORING_STOCK,
        AppState.IDLE,
        AppState.CLOSING,
    }),
    AppState.RESTORING_STOCK: frozenset({
        AppState.IDLE,
        AppState.CLOSING,
    }),
    AppState.DEVICE_OP: frozenset({
        AppState.IDLE,
        AppState.CLOSING,
    }),
    AppState.CLOSING: frozenset(),
}


class StateMachine:
    """Thread-safe finite-state machine with validated transitions and observer hook."""

    def __init__(self, on_change: Callable[[AppState, str], None] | None = None) -> None:
        self._lock = threading.Lock()
        self._state = AppState.IDLE
        self._label = AppState.IDLE.value
        self._on_change = on_change

    @property
    def state(self) -> AppState:
        with self._lock:
            return self._state

    @property
    def label(self) -> str:
        with self._lock:
            return self._label

    @property
    def is_idle(self) -> bool:
        return self.state == AppState.IDLE

    @property
    def is_streaming_lifecycle(self) -> bool:
        return self.state in (
            AppState.PREPARING_RECEIVER,
            AppState.STREAMING,
            AppState.STOPPING,
            AppState.RESTORING_STOCK,
        )

    @property
    def is_closing(self) -> bool:
        return self.state == AppState.CLOSING

    def transition(self, target: AppState, *, label: str = "") -> bool:
        """Transition to ``target`` if permitted by ALLOWED_TRANSITIONS."""
        cb: Callable[[AppState, str], None] | None = None
        new_label = label or target.value
        with self._lock:
            if target == self._state and new_label == self._label:
                return True
            if target != self._state and target not in ALLOWED_TRANSITIONS[self._state]:
                return False
            self._state = target
            self._label = new_label
            cb = self._on_change
        if cb is not None:
            cb(target, new_label)
        return True

    def force(self, target: AppState, *, label: str = "") -> None:
        """Unconditionally set state (used for terminal CLOSING or recovery)."""
        new_label = label or target.value
        with self._lock:
            self._state = target
            self._label = new_label
            cb = self._on_change
        if cb is not None:
            cb(target, new_label)


class DeviceTaskRunner:
    """Unified coordinator for exclusive device operations and deduplicated background tasks."""

    def __init__(self, fsm: StateMachine, on_bg_error: Callable[[str], None] | None = None) -> None:
        self.fsm = fsm
        self._on_bg_error = on_bg_error
        self._bg_errors: set[str] = set()
        self._lock = threading.Lock()
        self._active_thread: threading.Thread | None = None
        self._active_critical = False
        self._cancel_event = threading.Event()
        self._bg_running: set[str] = set()

    @property
    def cancel_event(self) -> threading.Event:
        return self._cancel_event

    @property
    def has_active_exclusive(self) -> bool:
        with self._lock:
            return self._active_thread is not None and self._active_thread.is_alive()

    @property
    def has_active_critical(self) -> bool:
        """True while a task that must not be abandoned (a /vendor transaction) is running."""
        with self._lock:
            return self._active_critical and self._active_thread is not None and self._active_thread.is_alive()

    def submit_exclusive(
        self,
        target_state: AppState,
        label: str,
        work: Callable[[threading.Event], None],
        *,
        on_error: Callable[[Exception], None] | None = None,
        on_finally: Callable[[], None] | None = None,
        critical: bool = False,
    ) -> bool:
        """Start an exclusive device/stream task if currently IDLE.

        Returns False immediately if another exclusive task is active or app is closing.
        ``critical`` tasks run on a non-daemon thread so interpreter exit waits for
        them, and ``shutdown`` waits for them without a timeout.
        """
        with self._lock:
            if self._active_thread is not None and self._active_thread.is_alive():
                return False
            if not self.fsm.transition(target_state, label=label):
                return False
            self._cancel_event = threading.Event()
            cancel_ev = self._cancel_event

            def _runner() -> None:
                try:
                    work(cancel_ev)
                except Exception as exc:
                    if on_error is not None:
                        on_error(exc)
                finally:
                    # Clear the task and go back to IDLE in one step: a submit in between
                    # would see no task but a busy state, and be refused.
                    with self._lock:
                        self._active_thread = None
                        self._active_critical = False
                        if not self.fsm.is_closing:
                            self.fsm.transition(AppState.IDLE, label=AppState.IDLE.value)
                    if on_finally is not None:
                        on_finally()

            t = threading.Thread(target=_runner, name=f"odji-{target_state.name.lower()}", daemon=not critical)
            self._active_thread = t
            self._active_critical = critical
            try:
                t.start()
            except Exception:
                self._active_thread = None
                self._active_critical = False
                if not self.fsm.is_closing:
                    self.fsm.transition(AppState.IDLE, label=AppState.IDLE.value)
                raise
            return True

    def submit_background(self, name: str, work: Callable[[], None]) -> bool:
        """Run a lightweight read-only task deduplicated by ``name`` (no concurrent duplicates)."""
        with self._lock:
            if self.fsm.is_closing or name in self._bg_running:
                return False
            self._bg_running.add(name)

        def _bg() -> None:
            try:
                work()
            except Exception as exc:  # the packaged app has no console to print it on
                text = f"Background task {name} failed: {type(exc).__name__}: {exc}"
                with self._lock:
                    new = text not in self._bg_errors
                    self._bg_errors.add(text)
                if new and self._on_bg_error is not None:
                    self._on_bg_error(text)
            finally:
                with self._lock:
                    self._bg_running.discard(name)

        try:
            threading.Thread(target=_bg, name=f"odji-bg-{name}", daemon=True).start()
        except Exception:
            with self._lock:
                self._bg_running.discard(name)
            raise
        return True

    def cancel_active(self) -> None:
        """Signal the active exclusive task's cancellation event."""
        with self._lock:
            self._cancel_event.set()

    def begin_shutdown(self) -> None:
        """Accept no more work and cancel the active task, without waiting for it."""
        self.fsm.force(AppState.CLOSING)
        self.cancel_active()

    def shutdown(self, timeout: float = 45.0) -> bool:
        """Transition to CLOSING, cancel active work, and join the exclusive thread.

        Never call this on the Tk thread: a worker's ``after`` waits for that thread.
        """
        self.begin_shutdown()
        with self._lock:
            t = self._active_thread
            critical = self._active_critical
        if t is not None and t.is_alive():
            # Never abandon a /vendor transaction half-way: wait for it to finish.
            t.join(timeout=None if critical else timeout)
            return not t.is_alive()
        return True
