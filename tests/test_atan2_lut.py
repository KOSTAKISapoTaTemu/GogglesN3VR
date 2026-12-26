# SPDX-License-Identifier: GPL-3.0-or-later
"""atan2_6x6_itcm.h: the 4 KiB phase table of the radio's FM detector (s2_ap_hook.c).

The hook looks a sample's phase up as g_atan2_6x6[(i & 63) | ((q & 63) << 6)], with i and q as signed
6-bit numbers and the angle in 1/256 of a turn. The table is generated, and its header promises
1.00 LSB RMS; nothing checked that a regenerated or edited table still holds that promise.
"""

from __future__ import annotations

import math
from pathlib import Path
import re

TABLE = Path(__file__).resolve().parents[1] / "device" / "analog-sdr" / "atan2_6x6_itcm.h"


def _table() -> list[int]:
    text = TABLE.read_text(encoding="utf-8")
    m = re.search(r"static const int8_t g_atan2_6x6\[4096\]\s*=\s*\{(.*?)\};", text, re.S)
    assert m, "g_atan2_6x6[4096] not found"
    return [int(v) for v in re.findall(r"-?\d+", m[1])]


def _signed6(v: int) -> int:
    return v - 64 if v >= 32 else v


def test_the_table_is_whole_and_fits_int8() -> None:
    lut = _table()
    assert len(lut) == 4096
    assert all(-128 <= v <= 127 for v in lut)
    assert lut[0] == 0  # i = q = 0


def test_every_entry_is_the_angle_of_its_sample() -> None:
    lut = _table()
    errors = []
    for idx, v in enumerate(lut[1:], 1):
        i, q = _signed6(idx & 63), _signed6(idx >> 6)
        want = math.atan2(q, i) * 128 / math.pi          # 1/256 turn
        errors.append((v - want + 128) % 256 - 128)      # +128 and -128 are the same angle
    rms = math.sqrt(sum(e * e for e in errors) / len(errors))
    assert rms <= 1.0, rms                               # the header's promise
    assert max(abs(e) for e in errors) <= 2.0
    # the four axes, exactly
    assert lut[1] == 0 and lut[1 << 6] == 64 and lut[63 << 6] == -64 and lut[1 + (1 << 6)] == 32
