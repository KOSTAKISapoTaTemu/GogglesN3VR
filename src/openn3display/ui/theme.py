# SPDX-License-Identifier: GPL-3.0-or-later
"""Colours, fonts, display scaling and pictures."""

from __future__ import annotations

import ctypes
from pathlib import Path
import sys
import tkinter as tk
from tkinter import font as tkfont

from . import sprites

BG, CARD, SOFT, RAISE, LINE = "#0e0f11", "#17181b", "#1f2125", "#2a2d32", "#2c2f35"
FG, SUB, MUTED = "#f3f4f6", "#a4a9b2", "#8b909a"
BLUE, OK, AMBER, RED = "#6aa9ff", "#4cc38a", "#f0b64a", "#ff7b72"
INK = "#111214"  # text on light buttons
INK_BLUE = "#0b1626"  # text on blue
INK_RED = "#1d0b09"  # text on red

TONES = {"sub": SUB, "ok": OK, "blue": BLUE, "amber": AMBER, "red": RED}


def make_dpi_aware() -> None:
    """Ask Windows not to stretch the window, so it stays sharp. Call before creating Tk."""
    if sys.platform == "win32":
        try:
            ctypes.windll.shcore.SetProcessDpiAwareness(1)
        except (AttributeError, OSError):
            pass


def blend(a: str, b: str, t: float) -> str:
    """Colour between a (t = 0) and b (t = 1)."""
    pairs = [(int(a[i:i + 2], 16), int(b[i:i + 2], 16)) for i in (1, 3, 5)]
    return "#" + "".join(f"{round(x + (y - x) * t):02x}" for x, y in pairs)


class Theme:
    """Sizes, fonts and pictures for one window at its display scaling."""

    def __init__(self, root: tk.Misc) -> None:
        self.root = root
        dpi = root.winfo_fpixels("1i")
        self.scale = max(1.0, min(3.0, dpi / 96.0))
        known = set(tkfont.families(root))

        def family(*names: str) -> str:
            return next((n for n in names if n in known), "TkDefaultFont")

        text = family("Segoe UI Variable Text", "Segoe UI")
        strong = family("Segoe UI Variable Text Semibold", "Segoe UI Semibold", "Segoe UI")
        display = family("Segoe UI Variable Display Semib", "Segoe UI Variable Display Semibold", "Segoe UI Semibold")
        mono = family("Cascadia Mono", "Consolas", "Courier New")
        # Negative sizes are pixels, which keeps the layout the same at every scaling.
        self.small = (text, -self.px(13))
        self.body = (text, -self.px(15))
        self.label = (text, -self.px(14))
        self.label_bold = (strong, -self.px(14))
        self.small_bold = (strong, -self.px(13))
        self.bold = (strong, -self.px(15))
        self.name = (display, -self.px(17))
        self.title = (display, -self.px(28))
        self.channel = (display, -self.px(44))
        self.mono = (mono, -self.px(13))
        self._corners: dict[tuple[int, str, str, str], tk.PhotoImage] = {}
        self._pictures: dict[str, tk.PhotoImage] = {}
        self._sheet: tk.PhotoImage | None = None
        want = round(self.scale * 100)
        self._percent = max((s for s in sprites.SCALES if s <= want), default=sprites.SCALES[0])

    def px(self, value: float) -> int:
        return round(value * self.scale)

    def corner(self, radius: int, inside: str, outside: str, where: str) -> tk.PhotoImage:
        """A smooth quarter circle. ``radius`` is in real pixels, ``where`` is nw, ne, sw or se."""
        key = (radius, inside, outside, where)
        img = self._corners.get(key)
        if img is None:
            ramp = [blend(outside, inside, i / 16) for i in range(17)]
            rows = []
            for y in range(radius):
                dy = radius - y - 0.5 if where[0] == "n" else y + 0.5
                row = []
                for x in range(radius):
                    dx = radius - x - 0.5 if where[1] == "w" else x + 0.5
                    cover = radius + 0.5 - (dx * dx + dy * dy) ** 0.5
                    row.append(ramp[round(16 * min(1.0, max(0.0, cover)))])
                rows.append("{" + " ".join(row) + "}")
            img = tk.PhotoImage(master=self.root, width=radius, height=radius)
            img.put(" ".join(rows))
            self._corners[key] = img
        return img

    def picture(self, name: str) -> tk.PhotoImage:
        img = self._pictures.get(name)
        if img is None:
            if self._sheet is None:
                path = Path(__file__).resolve().parent / "assets" / f"sheet-{self._percent}.png"
                self._sheet = tk.PhotoImage(master=self.root, file=str(path))
            x, y, w, h = sprites.box(name)
            # Round the edges, not the sizes: at 125 % a rounded size reaches one pixel into the
            # next picture, or outside the sheet, which Tk refuses.
            left, top, right, bottom = (round(v * self._percent / 100) for v in (x, y, x + w, y + h))
            img = tk.PhotoImage(master=self.root, width=right - left, height=bottom - top)
            img.tk.call(img, "copy", self._sheet, "-from", left, top, right, bottom)
            self._pictures[name] = img
        return img

    def picture_room(self, name: str) -> tuple[int, int]:
        """Width and height to keep free for a picture. At 125 % pictures of one kind differ by a pixel."""
        _x, _y, w, h = sprites.box(name)
        return round(w * self._percent / 100), round(h * self._percent / 100)
