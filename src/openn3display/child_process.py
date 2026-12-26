# SPDX-License-Identifier: GPL-3.0-or-later
"""End the sender together with the app, also when the app crashes or is ended in Task Manager."""

from __future__ import annotations

import ctypes
import subprocess
import sys
import threading

_KILL_ON_JOB_CLOSE, _EXTENDED_LIMITS = 0x2000, 9
_lock = threading.Lock()
_job = 0  # open until this process ends; Windows then ends everything in it


def _open_job() -> int:
    from ctypes import wintypes

    class Basic(ctypes.Structure):
        _fields_ = [("PerProcessUserTimeLimit", ctypes.c_int64), ("PerJobUserTimeLimit", ctypes.c_int64),
                    ("LimitFlags", wintypes.DWORD), ("MinimumWorkingSetSize", ctypes.c_size_t),
                    ("MaximumWorkingSetSize", ctypes.c_size_t), ("ActiveProcessLimit", wintypes.DWORD),
                    ("Affinity", ctypes.c_size_t), ("PriorityClass", wintypes.DWORD),
                    ("SchedulingClass", wintypes.DWORD)]

    class Extended(ctypes.Structure):
        _fields_ = [("Basic", Basic), ("IoInfo", ctypes.c_uint64 * 6), ("ProcessMemoryLimit", ctypes.c_size_t),
                    ("JobMemoryLimit", ctypes.c_size_t), ("PeakProcessMemoryUsed", ctypes.c_size_t),
                    ("PeakJobMemoryUsed", ctypes.c_size_t)]

    k = _kernel32()
    job = k.CreateJobObjectW(None, None)
    limits = Extended()
    limits.Basic.LimitFlags = _KILL_ON_JOB_CLOSE
    if job and not k.SetInformationJobObject(job, _EXTENDED_LIMITS, ctypes.byref(limits), ctypes.sizeof(limits)):
        k.CloseHandle(job)
        job = 0
    return job or 0


def _kernel32() -> ctypes.WinDLL:
    from ctypes import wintypes

    k = ctypes.WinDLL("kernel32", use_last_error=True)
    k.CreateJobObjectW.restype = wintypes.HANDLE
    k.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
    k.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
    k.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    k.CloseHandle.argtypes = [wintypes.HANDLE]
    return k


def end_with_app(proc: subprocess.Popen) -> bool:
    """Tie ``proc`` to this process. False if Windows refused; the stream still works then."""
    global _job
    handle = getattr(proc, "_handle", None)
    if sys.platform != "win32" or handle is None:
        return False
    with _lock:
        _job = _job or _open_job()
        return bool(_job and _kernel32().AssignProcessToJobObject(_job, int(handle)))
