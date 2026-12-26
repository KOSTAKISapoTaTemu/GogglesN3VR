# SPDX-License-Identifier: GPL-3.0-or-later
"""Rounded cards, buttons and lists made from plain Tk widgets."""

from __future__ import annotations

import tkinter as tk
from typing import Callable, Sequence

from . import sprites
from .theme import BG, BLUE, CARD, FG, INK, INK_BLUE, INK_RED, LINE, MUTED, RAISE, RED, SOFT, SUB, Theme, blend

Command = Callable[[], None]


class Box(tk.Frame):
    """A filled area with rounded corners."""

    def __init__(self, parent: tk.Misc, theme: Theme, *, bg: str = CARD, outside: str = BG, radius: int = 20) -> None:
        super().__init__(parent, bg=bg, bd=0, highlightthickness=0)
        self.theme = theme
        r = theme.px(radius)
        for where, relx, rely in (("nw", 0, 0), ("ne", 1, 0), ("sw", 0, 1), ("se", 1, 1)):
            tk.Label(self, image=theme.corner(r, bg, outside, where), bd=0, bg=bg, highlightthickness=0).place(
                relx=relx, rely=rely, anchor=where  # type: ignore[arg-type]
            )


def frame(parent: tk.Misc) -> tk.Frame:
    return tk.Frame(parent, bg=parent["bg"], bd=0, highlightthickness=0)


class Text(tk.Label):
    """A label. With ``wrap`` it breaks lines to fit its own width."""

    def __init__(
        self, parent: tk.Misc, text: str, font: tuple[str, int], *, fg: str = FG, wrap: bool = False,
        anchor: str = "w",
    ) -> None:
        super().__init__(parent, text=text, font=font, fg=fg, bg=parent["bg"], bd=0, padx=0, pady=0,
                         anchor=anchor, justify="center" if anchor == "center" else "left")  # type: ignore[arg-type]
        if wrap:
            self.bind("<Configure>", self._wrap)

    def _wrap(self, event: tk.Event) -> None:
        # str() first: Python 3.10 and 3.11 return a Tcl_Obj here, which int() refuses.
        if abs(int(str(self["wraplength"])) - event.width) > 1:
            self.configure(wraplength=event.width)


_KINDS = {  # fill, text
    "main": (FG, INK), "ghost": (RAISE, FG), "danger": (RED, INK_RED), "warn": (RAISE, RED),
    "chip": (SOFT, FG), "chip_on": (BLUE, INK_BLUE), "nav": (BG, SUB), "nav_on": (RAISE, FG),
    "tab": (CARD, SUB), "tab_on": (RAISE, FG),
}


class Button(tk.Canvas):
    """A rounded button. Works with mouse, Tab, Space and Enter."""

    def __init__(
        self, parent: tk.Misc, theme: Theme, text: str, command: Command | None = None, *, kind: str = "main",
        height: int = 46, pad: int = 22, radius: int | None = None, font: tuple[str, int] | None = None,
        detail: str = "", left: bool = False,
    ) -> None:
        self.theme = theme
        self.kind, self.text, self.detail, self.left = kind, text, detail, left
        self.command = command
        self.enabled = True
        self._hover = self._down = self._ring = False
        self._h = theme.px(height)
        self._r = theme.px(radius) if radius is not None else self._h // 2
        self._pad = theme.px(pad)
        self._font = font or theme.bold
        super().__init__(parent, height=self._h, width=10, bg=parent["bg"], bd=0, highlightthickness=0,
                         takefocus=True, cursor="hand2")
        self._fit()
        self.bind("<Configure>", lambda _e: self._draw())
        self.bind("<Enter>", lambda _e: self._set(hover=True))
        self.bind("<Leave>", lambda _e: self._set(hover=False, down=False))
        self.bind("<ButtonPress-1>", lambda _e: self._set(down=True))
        self.bind("<ButtonRelease-1>", self._release)
        self.bind("<space>", lambda _e: self.invoke())
        self.bind("<Return>", lambda _e: self.invoke())
        self.bind("<FocusIn>", lambda _e: self._set(ring=True))
        self.bind("<FocusOut>", lambda _e: self._set(ring=False))

    def _fit(self) -> None:
        wide = int(self.tk.call("font", "measure", self._font, self.text))
        self.configure(width=wide + 2 * self._pad)

    def update_button(self, *, text: str | None = None, kind: str | None = None, enabled: bool | None = None,
                      detail: str | None = None) -> None:
        now = (self.text, self.kind, self.enabled, self.detail)
        if text is not None and text != self.text:
            self.text = text
            self._fit()
        self.kind = kind or self.kind
        self.detail = self.detail if detail is None else detail
        if enabled is not None:
            self.enabled = enabled
        if now != (self.text, self.kind, self.enabled, self.detail):
            self.configure(cursor="hand2" if self.enabled else "arrow", takefocus=self.enabled)
            self._draw()

    def invoke(self) -> None:
        if self.enabled and self.command is not None:
            self.command()

    def _release(self, event: tk.Event) -> None:
        inside = self._down and 0 <= event.x < self.winfo_width() and 0 <= event.y < self.winfo_height()
        self._set(down=False)
        if inside:
            self.invoke()

    def _set(self, *, hover: bool | None = None, down: bool | None = None, ring: bool | None = None) -> None:
        old = (self._hover, self._down, self._ring)
        self._hover = self._hover if hover is None else hover
        self._down = self._down if down is None else down
        self._ring = self._ring if ring is None else ring
        if old != (self._hover, self._down, self._ring):
            self._draw()

    def _pill(self, inset: int, fill: str, outside: str) -> None:
        w, h = self.winfo_width(), self._h
        a, b, x, y = inset, inset, w - inset, h - inset
        r = min(self._r - inset, (y - b) // 2, (x - a) // 2)
        if r <= 0:
            return
        self.create_rectangle(a + r, b, x - r, y, fill=fill, width=0)
        self.create_rectangle(a, b + r, x, y - r, fill=fill, width=0)
        for where, cx, cy in (("nw", a, b), ("ne", x, b), ("sw", a, y), ("se", x, y)):
            self.create_image(cx, cy, image=self.theme.corner(r, fill, outside, where), anchor=where)  # type: ignore[arg-type]

    def _draw(self) -> None:
        self.delete("all")
        fill, ink = _KINDS[self.kind]
        if not self.enabled:
            fill, ink = (SOFT if self.kind in ("main", "ghost", "danger", "warn") else fill), MUTED
        elif self._down or self._hover:
            towards = "#000000" if self.kind in ("main", "danger", "chip_on") else "#ffffff"
            fill = blend(fill, towards, 0.14 if self._down else 0.07)
        inset = 0
        if self._ring and self.enabled:
            inset = self.theme.px(2)
            self._pill(0, BLUE if fill != BLUE else FG, str(self["bg"]))
        self._pill(inset, fill, (BLUE if fill != BLUE else FG) if inset else str(self["bg"]))
        w, h = self.winfo_width(), self._h
        x, anchor = (self._pad, "w") if self.left else (w // 2, "center")
        if self.detail:
            gap = self.theme.px(10)
            self.create_text(x, h // 2 - gap, text=self.text, font=self._font, fill=ink, anchor=anchor)  # type: ignore[arg-type]
            dim = ink if self.kind == "chip_on" or not self.enabled else SUB
            self.create_text(x, h // 2 + gap, text=self.detail, font=self.theme.small, fill=dim, anchor=anchor)  # type: ignore[arg-type]
        else:
            self.create_text(x, h // 2, text=self.text, font=self._font, fill=ink, anchor=anchor)  # type: ignore[arg-type]


def small_button(parent: tk.Misc, theme: Theme, text: str, command: Command | None, kind: str = "ghost") -> Button:
    return Button(parent, theme, text, command, kind=kind, height=40, pad=18, font=theme.label_bold)


class Choice(tk.Frame):
    """A row of chips; one is chosen."""

    def __init__(self, parent: tk.Misc, theme: Theme, options: Sequence[tuple[str, str, str]],
                 command: Callable[[str], None], *, height: int = 44) -> None:
        super().__init__(parent, bg=parent["bg"], bd=0, highlightthickness=0)
        self.value = ""
        self.chips: dict[str, Button] = {}
        for i, (value, text, detail) in enumerate(options):
            self.grid_columnconfigure(i, weight=1, uniform="chip")
            chip = Button(self, theme, text, lambda v=value: command(v), kind="chip", height=height, pad=16,
                          radius=12, detail=detail, left=bool(detail))
            chip.configure(width=10)
            chip.grid(row=0, column=i, sticky="ew", padx=(0 if i == 0 else theme.px(6), 0))
            self.chips[value] = chip

    def choose(self, value: str, *, enabled: bool = True) -> None:
        self.value = value
        for v, chip in self.chips.items():
            chip.update_button(kind="chip_on" if v == value else "chip", enabled=enabled)


class Select(tk.Frame):
    """A drop-down list that looks like a chip."""

    def __init__(self, parent: tk.Misc, theme: Theme, command: Callable[[str], None]) -> None:
        super().__init__(parent, bg=parent["bg"], bd=0, highlightthickness=0)
        self.command = command
        self.button = Button(self, theme, "", self._open, kind="chip", pad=14, radius=12, height=44, left=True)
        self.button.pack(fill="x")
        w, h = theme.px(12), theme.px(7)
        arrow = tk.Canvas(self, width=w, height=h, bg=SOFT, bd=0, highlightthickness=0, cursor="hand2")
        arrow.create_line(1, 1, w // 2, h - 1, w - 1, 1, fill=SUB, width=theme.px(2))
        arrow.place(relx=1.0, rely=0.5, x=-theme.px(16), anchor="e")
        arrow.bind("<Button-1>", lambda _e: self.button.invoke())
        self.menu = tk.Menu(self, tearoff=False, bg=SOFT, fg=FG, activebackground=BLUE, activeforeground=INK_BLUE,
                            font=theme.body, bd=0, relief="flat", activeborderwidth=0)

    def show(self, options: Sequence[tuple[str, str]], value: str) -> None:
        self.menu.delete(0, "end")
        for v, text in options:
            self.menu.add_command(label=f"  {text}  ", command=lambda x=v: self.command(x))
        self.button.update_button(text=dict(options).get(value, value))
        self.button.configure(width=10)

    def _open(self) -> None:
        self.menu.tk_popup(self.winfo_rootx(), self.winfo_rooty() + self.winfo_height())


class Switch(tk.Canvas):
    def __init__(self, parent: tk.Misc, theme: Theme, command: Callable[[bool], None]) -> None:
        self.theme = theme
        self.on = False
        self._wide, self._high = theme.px(46), theme.px(28)
        super().__init__(parent, width=self._wide, height=self._high, bg=parent["bg"], bd=0, highlightthickness=0,
                         takefocus=True, cursor="hand2")
        self._command = command
        self._ring = False
        for event in ("<Button-1>", "<space>", "<Return>"):
            self.bind(event, lambda _e: self._command(not self.on))
        self.bind("<FocusIn>", lambda _e: self._focus(True))
        self.bind("<FocusOut>", lambda _e: self._focus(False))
        self.show(False)

    def _focus(self, ring: bool) -> None:
        self._ring = ring
        self.show(self.on)

    def _round(self, x0: int, y0: int, x1: int, y1: int, fill: str, outside: str) -> None:
        r = (y1 - y0) // 2
        self.create_rectangle(x0 + r, y0, x1 - r, y1, fill=fill, width=0)
        for where, x, y in (("nw", x0, y0), ("ne", x1, y0), ("sw", x0, y1), ("se", x1, y1)):
            self.create_image(x, y, image=self.theme.corner(r, fill, outside, where), anchor=where)  # type: ignore[arg-type]

    def show(self, on: bool) -> None:
        self.on = on
        self.delete("all")
        track = BLUE if on else "#4a4e56"
        self._round(0, 0, self._wide, self._high, track, str(self["bg"]))
        m, d = self.theme.px(4), self._high - 2 * self.theme.px(4)
        d -= d % 2
        x = self._wide - m - d if on else m
        self._round(x, m, x + d, m + d, FG, track)
        if self._ring:
            self.create_rectangle(self.theme.px(14), self._high - 2, self._wide - self.theme.px(14), self._high, fill=FG, width=0)


def _show_picture(label: tk.Label, theme: Theme, name: str) -> None:
    """The label keeps its size from picture to picture, so nothing beside it moves."""
    width, height = theme.picture_room(name)
    label.configure(image=theme.picture(name), width=width, height=height)


class Mark(tk.Label):
    """The round state picture in front of a row. "now" spins."""

    def __init__(self, parent: tk.Misc, theme: Theme, mark: str) -> None:
        super().__init__(parent, bg=parent["bg"], bd=0)
        self.theme = theme
        self.mark = ""
        self._frame = 0
        self._job = ""
        self.show(mark)
        self.bind("<Destroy>", lambda _e: self._stop())

    def _stop(self) -> None:
        if self._job:
            self.after_cancel(self._job)
            self._job = ""

    def show(self, mark: str) -> None:
        if mark == self.mark:
            return
        self._stop()
        self.mark = mark
        if mark == "now":
            self._spin()
        else:
            _show_picture(self, self.theme, "warning" if mark == "warn" else mark)

    def _spin(self) -> None:
        if not self.winfo_viewable() and self.cget("image"):  # on a hidden page: rest
            self._job = self.after(500, self._spin)
            return
        _show_picture(self, self.theme, f"spin{self._frame}")
        self._frame = (self._frame + 1) % sprites.SPIN_FRAMES
        self._job = self.after(75, self._spin)


class Goggles(tk.Label):
    """The picture of the goggles. "find" moves."""

    def __init__(self, parent: tk.Misc, theme: Theme) -> None:
        super().__init__(parent, bg=parent["bg"], bd=0)
        self.theme = theme
        self.name = ""
        self._frame = 0
        self._job = ""

    def show(self, name: str) -> None:
        if name == self.name:
            return
        if self._job:
            self.after_cancel(self._job)
            self._job = ""
        self.name = name
        if name == "find":
            self._move()
        else:
            _show_picture(self, self.theme, name)

    def _move(self) -> None:
        _show_picture(self, self.theme, f"find{self._frame}")
        self._frame = (self._frame + 1) % 3
        self._job = self.after(400, self._move)


def separator(parent: tk.Misc, theme: Theme) -> tk.Frame:
    return tk.Frame(parent, bg=LINE, height=max(1, theme.px(1)), bd=0)


class Scroller(tk.Frame):
    """Holds one column. A scroll bar appears only when the window is too short for it."""

    def __init__(self, parent: tk.Misc, theme: Theme) -> None:
        super().__init__(parent, bg=BG, bd=0, highlightthickness=0)
        self.theme = theme
        self.canvas = tk.Canvas(self, bg=BG, bd=0, highlightthickness=0, width=10, height=10,
                                yscrollincrement=theme.px(24))
        self.canvas.pack(side="left", fill="both", expand=True)
        self.body = tk.Frame(self.canvas, bg=BG, bd=0, highlightthickness=0)
        self._win = self.canvas.create_window(0, 0, window=self.body, anchor="nw")
        self._bar = tk.Canvas(self, width=theme.px(10), bg=BG, bd=0, highlightthickness=0)
        self._shown = False
        self.canvas.configure(yscrollcommand=self._moved)
        self.canvas.bind("<Configure>", lambda _e: self.fit_soon())
        self.body.bind("<Configure>", lambda _e: self.fit_soon())
        self._fit_job = ""
        self._bar.bind("<B1-Motion>", self._drag)
        self._bar.bind("<Button-1>", self._drag)

    def fit_soon(self) -> None:
        """Fit now, and once more when wrapped texts have settled."""
        self.fit()
        if not self._fit_job:
            self._fit_job = self.after(40, self._fit_again)

    def _fit_again(self) -> None:
        self._fit_job = ""
        self.fit()

    def fit(self) -> None:
        w, h, need = self.canvas.winfo_width(), self.canvas.winfo_height(), self.body.winfo_reqheight()
        if w <= 10:
            return
        self.canvas.itemconfigure(self._win, width=w, height=max(h, need))
        self.canvas.configure(scrollregion=(0, 0, w, max(h, need)))
        if (need > h + 1) != self._shown:
            self._shown = not self._shown
            if self._shown:
                self._bar.pack(side="right", fill="y")
            else:
                self._bar.pack_forget()
                self.canvas.yview_moveto(0.0)

    def _moved(self, first: str, last: str) -> None:
        self._bar.delete("all")
        h = self._bar.winfo_height()
        self._bar.create_rectangle(self.theme.px(3), float(first) * h, self.theme.px(8), float(last) * h,
                                   fill="#4a4e56", width=0)

    def _drag(self, event: tk.Event) -> None:
        first, last = self.canvas.yview()
        self.canvas.yview_moveto(event.y / max(1, self._bar.winfo_height()) - (last - first) / 2)

    def wheel(self, event: tk.Event) -> None:
        if self._shown:
            self.canvas.yview_scroll(-1 if event.delta > 0 else 1, "units")
