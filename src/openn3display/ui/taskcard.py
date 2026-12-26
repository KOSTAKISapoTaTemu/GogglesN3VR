# SPDX-License-Identifier: GPL-3.0-or-later
"""Draws any flow.View. Updates in place while only texts, marks or colours change."""

from __future__ import annotations

import tkinter as tk
from typing import Callable

from ..flow import Row, View
from .theme import AMBER, BLUE, CARD, FG, RAISE, SOFT, SUB, Theme
from .widgets import Box, Button, Mark, Scroller, Text, frame, separator, small_button

STEP_NAMES = ("Connect", "Review", "Install", "Restart")
Allowed = Callable[[str], bool]


def bullet(parent: tk.Misc, theme: Theme, text: str, font: tuple[str, int]) -> tk.Frame:
    line = frame(parent)
    Text(line, "•", font, fg=SUB).pack(side="left", anchor="n", padx=(0, theme.px(8)))
    Text(line, text, font, wrap=True).pack(side="left", fill="x", expand=True)
    return line


class RowList(Box):
    """Rows with a mark, a title, a short text, and a word or a button on the right."""

    def __init__(self, parent: tk.Misc, theme: Theme, act: Callable[[str], None]) -> None:
        super().__init__(parent, theme, bg=SOFT, outside=str(parent["bg"]), radius=16)
        self._act = act
        self._rows: tuple[Row, ...] = ()
        self._parts: list[tuple[Mark, Text, Text, Button | None]] = []
        self._holder: tk.Frame | None = None

    def show(self, rows: tuple[Row, ...], allowed: Allowed = lambda _a: True) -> None:
        if [(r.title, r.button) for r in rows] != [(r.title, r.button) for r in self._rows]:
            self._build(rows)
        for row, (mark, detail, right, button) in zip(rows, self._parts):
            mark.show(row.mark)
            if row.detail != detail["text"] or not detail.winfo_manager():
                detail.configure(text=row.detail)
                if row.detail:
                    detail.pack(anchor="w", fill="x")
                else:
                    detail.pack_forget()
            if row.right != right["text"]:
                right.configure(text=row.right)
            if button is not None and row.button is not None:
                button.update_button(enabled=allowed(row.button[1]))
        self._rows = rows

    def _build(self, rows: tuple[Row, ...]) -> None:
        px = self.theme.px
        if self._holder is not None:
            self._holder.destroy()
        self._holder = holder = frame(self)
        holder.pack(fill="both", expand=True, padx=(px(16), px(10)), pady=px(3))
        self._parts = []
        for i, row in enumerate(rows):
            if i:
                separator(holder, self.theme).pack(fill="x")
            line = frame(holder)
            line.pack(fill="x", pady=px(8 if row.button else 10))
            mark = Mark(line, self.theme, row.mark)
            mark.pack(side="left", padx=(0, px(14)))
            button = None
            if row.button:
                button = small_button(line, self.theme, row.button[0], lambda a=row.button[1]: self._act(a))
                button.pack(side="right", padx=(px(8), 0))
            right = Text(line, row.right, self.theme.small, fg=SUB)
            right.pack(side="right", padx=(px(8), px(6)))
            words = frame(line)
            words.pack(side="left", fill="x", expand=True)
            Text(words, row.title, self.theme.bold).pack(anchor="w")
            self._parts.append((mark, Text(words, "", self.theme.small, fg=SUB, wrap=True), right, button))


class TaskCard(Scroller):
    """The card for guided steps, checks, questions and failures."""

    def __init__(self, parent: tk.Misc, theme: Theme, act: Callable[[str], None]) -> None:
        super().__init__(parent, theme)
        self._act = act
        self._view: View | None = None
        self._shape: object = None
        self._open = False
        self._card: Box | None = None
        self._buttons: list[Button] = []

    @staticmethod
    def _shape_of(v: View) -> object:
        """Everything that needs new widgets. The rest is updated in place."""
        return (
            v.title, v.step, bool(v.rows), v.numbers, v.numbers_title, v.columns, v.battery,
            v.details and v.details[0], bool(v.note), tuple(b[1:] for b in v.buttons),
        )

    def show(self, v: View, allowed: Allowed = lambda _a: True) -> None:
        if self._shape_of(v) != self._shape:
            self._build(v)
            self.canvas.yview_moveto(0.0)
        elif v != self._view:
            self._sub.configure(text=v.sub)
            if v.note:
                self._note.configure(text=v.note)
            if v.details:
                self._details.configure(text=v.details[1])
        self._view = v
        if v.rows:
            self._rows.show(v.rows, allowed)
        for button, (text, action, kind) in zip(self._buttons, v.buttons):
            button.update_button(text=text, kind=kind, enabled=allowed(action))
        self.fit_soon()

    def _build(self, v: View) -> None:
        t, px = self.theme, self.theme.px
        self._shape, self._open = self._shape_of(v), False
        old, self._card = self._card, Box(self.body, t)
        inner = frame(self._card)
        inner.pack(fill="both", expand=True, padx=px(28), pady=px(26))
        if v.step is not None:
            bar = frame(inner)
            bar.pack(fill="x", pady=(0, px(10)))
            for i in range(4):
                bar.grid_columnconfigure(i, weight=1, uniform="step")
                tk.Frame(bar, height=px(4), bg=BLUE if i <= v.step else "#33363c").grid(
                    row=0, column=i, sticky="ew", padx=(0 if i == 0 else px(6), 0)
                )
            text = "All done" if v.step >= 4 else f"Step {v.step + 1} of 4: {STEP_NAMES[v.step]}"
            Text(inner, text, t.small, fg=SUB).pack(anchor="w", pady=(0, px(16)))
        Text(inner, v.title, t.title, wrap=True).pack(anchor="w", fill="x")
        self._sub = Text(inner, v.sub, t.body, fg=SUB, wrap=True)
        self._sub.pack(anchor="w", fill="x", pady=(px(4), px(16)))
        if v.battery is not None:
            self._meter(inner, v.battery).pack(fill="x", pady=(0, px(16)))
        if v.numbers_title:
            Text(inner, v.numbers_title, t.bold).pack(anchor="w", pady=(0, px(8)))
        if v.numbers:
            self._numbers(inner, v.numbers).pack(fill="x", pady=(0, px(16)))
        self._rows = RowList(inner, t, self._act)
        if v.rows:
            self._rows.show(v.rows)
            self._rows.pack(fill="x", pady=(0, px(16)))
        if v.columns:
            self._columns(inner, v).pack(fill="x", pady=(0, px(16)))
        foot = frame(inner)
        foot.pack(side="bottom", fill="x")
        if v.details:
            self._toggle = Text(foot, "", t.label, fg=SUB)
            self._toggle.configure(cursor="hand2", takefocus=True, highlightthickness=1, highlightbackground=CARD,
                                   highlightcolor=BLUE)
            self._toggle.pack(anchor="w")
            self._details = Text(foot, v.details[1], t.label, fg=SUB, wrap=True)
            for event in ("<Button-1>", "<space>", "<Return>"):
                self._toggle.bind(event, lambda _event: self._flip())
            self._label_details(v.details[0])
        if v.note:
            self._note = Text(foot, v.note, t.small, fg=SUB, wrap=True)
            self._note.pack(anchor="w", fill="x", pady=(0, px(14)))
        self._buttons = []
        if v.buttons:
            line = frame(foot)
            line.pack(fill="x")
            for text, action, kind in v.buttons:
                b = Button(line, t, text, lambda a=action: self._act(a), kind=kind)
                b.pack(side="left", padx=(0, px(10)))
                self._buttons.append(b)
        self._card.pack(fill="both", expand=True)
        if old is not None:
            old.destroy()

    def _label_details(self, text: str) -> None:
        self._toggle.configure(text=("- " if self._open else "+ ") + text)

    def _flip(self) -> None:
        self._open = not self._open
        if self._view and self._view.details:
            self._label_details(self._view.details[0])
        if self._open:
            self._details.pack(anchor="w", fill="x", pady=(self.theme.px(4), 0))
        else:
            self._details.pack_forget()
        self.fit_soon()

    def _numbers(self, parent: tk.Misc, items: tuple[str, ...]) -> Box:
        t, px = self.theme, self.theme.px
        box = Box(parent, t, bg=SOFT, outside=CARD, radius=16)
        inner = frame(box)
        inner.pack(fill="x", padx=px(18), pady=px(11))
        r = px(24) // 2
        for i, text in enumerate(items, 1):
            line = frame(inner)
            line.pack(fill="x", pady=px(7))
            dot = tk.Canvas(line, width=2 * r, height=2 * r, bg=SOFT, bd=0, highlightthickness=0)
            for where, x, y in (("nw", 0, 0), ("ne", 2 * r, 0), ("sw", 0, 2 * r), ("se", 2 * r, 2 * r)):
                dot.create_image(x, y, image=t.corner(r, RAISE, SOFT, where), anchor=where)  # type: ignore[arg-type]
            dot.create_text(r, r, text=str(i), font=t.small_bold, fill=FG)
            dot.pack(side="left", anchor="n", padx=(0, px(14)))
            Text(line, text, t.body, wrap=True).pack(side="left", fill="x", expand=True)
        return box

    def _columns(self, parent: tk.Misc, v: View) -> tk.Frame:
        t, px = self.theme, self.theme.px
        holder = frame(parent)
        for i, (title, items) in enumerate(v.columns):
            holder.grid_columnconfigure(i, weight=1, uniform="col")
            box = Box(holder, t, bg=SOFT, outside=CARD, radius=16)
            box.grid(row=0, column=i, sticky="nsew", padx=(0 if i == 0 else px(10), 0))
            inner = frame(box)
            inner.pack(fill="both", expand=True, padx=px(18), pady=px(18))
            Text(inner, title, t.bold).pack(anchor="w", pady=(0, px(6)))
            for item in items:
                bullet(inner, t, item, t.label).pack(fill="x", pady=px(3))
        return holder

    def _meter(self, parent: tk.Misc, percent: int) -> Box:
        t, px = self.theme, self.theme.px
        box = Box(parent, t, bg=SOFT, outside=CARD, radius=16)
        inner = frame(box)
        inner.pack(fill="x", padx=px(20), pady=px(18))
        top = frame(inner)
        top.pack(fill="x", pady=(0, px(10)))
        Text(top, f"{percent}%", t.title).pack(side="left")
        Text(top, "40% needed", t.label, fg=SUB).pack(side="right", anchor="s")
        track = tk.Frame(inner, bg="#33363c", height=px(10))
        track.pack(fill="x")
        tk.Frame(track, bg=AMBER).place(relwidth=max(0, min(100, percent)) / 100, relheight=1)
        tk.Frame(track, bg=FG, width=px(2)).place(relx=0.4, relheight=1)
        return box
