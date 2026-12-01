#!/usr/bin/env python3
"""Write figures/fig-layout.svg, Figure 2: one DEEP-100M ex-code (D = 96, B = 8) in the
baselines' padded 128-byte record and in Proxenos's bit-plane split, one row of cells per 64-byte
line on one byte scale (3.2 bp per byte), with a byte ruler. (a) The padded record: 84 B of code
and 8 B of factors in a 128-byte slot. (b) Proxenos: the first line holds bit planes 6-3 (4 x 12 B)
and 16 B of factors (src/rabitq_cxl/prefix_codes.hpp, PrefixFactors), the low line bit planes 2-0
and 28 B unused. No measured data. Printed size 240 x 81 bp. Usage: fig_layout.py [OUT]
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from svgdraw import CXL_FIRST, INK, NOTE, VER, VER_PALE, VER_TEXT, Canvas  # noqa: E402

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "figures", "fig-layout.svg")
W, H = 240, 81
CODE, FACTORS, EDGE = "#ECECEC", "#CFCFCF", "#5F5F5F"
D, M = 96, 4                  # DEEP-100M: padded dimension, planes in the first line
PLANE_B = D // 8              # 12 bytes per bit plane
CODE_B = D * 7 // 8           # 84 bytes of ex-code
FAC_PAD, FAC_SPLIT = 8, 16    # factor bytes: the padded record's two floats, the split's first line

c = Canvas(W, H, "fig_layout.py")
X0, PB = 34.0, 3.2            # the lines start at X0; PB points per byte (a line is 204.8 bp)
RH, TY = 11.0, 8.0            # row height, baseline of a cell's name below the row's top


def row(y, name, cells, name_fill="#000000", frame=None, bold=False):
    """One 64-byte line: its name on the left, then cells (bytes, label, fill, label colour, edge)."""
    assert sum(cell[0] for cell in cells) == 64, (name, cells)
    c.text(X0 - 3, y + TY, name, anchor="end", fill=name_fill, bold=bold)
    x = X0
    for nbytes, label, fill, colour, stroke in cells:
        w = nbytes * PB
        c.rect(x, y, w, RH, fill=fill, stroke=stroke, sw=0.4)
        c.fit(c.text(x + w / 2, y + TY, label, anchor="middle", fill=colour), x, w, what=label)
        x += w
    if frame:
        c.rect(X0, y, 64 * PB, RH, stroke=frame, sw=0.7)


def title(y, letter, s):
    c.text(0, y, [(f"({letter})", {"bold": True}), (" " + s, {})], size=8)


# ------------------------------------------------------------------ (a) the padded record
title(6.5, "a", "Baselines: padded 128-byte record")
row(9.0, "line 0", [(64, "ex-code, coordinate by coordinate", CODE, "#000000", EDGE)])
row(21.5, "line 1", [(CODE_B - 64, "ex-code 20 B", CODE, "#000000", EDGE), (FAC_PAD, "factors", FACTORS, "#000000", EDGE),
                     (128 - CODE_B - FAC_PAD, "padding 36 B", "#FFFFFF", NOTE, EDGE)])

# ------------------------------------------------------------------ (b) the bit-plane split
title(42.0, "b", "Proxenos: bit planes, most significant first")
row(45.0, "first line", [(PLANE_B, f"bit {b}", VER_PALE, "#000000", VER) for b in range(6, 6 - M, -1)]
    + [(FAC_SPLIT, "factors 16 B", CXL_FIRST, "#000000", VER)], name_fill=VER_TEXT, frame=VER, bold=True)
row(57.5, "low line", [(PLANE_B, f"bit {b}", CODE, "#000000", EDGE) for b in range(6 - M, -1, -1)]
    + [(64 - (7 - M) * PLANE_B, "unused 28 B", "#FFFFFF", NOTE, EDGE)], name_fill=NOTE)

# ------------------------------------------------------------------ the byte ruler
RY = 57.5 + RH
for b in (0, 12, 24, 36, 48, 64):
    x = X0 + b * PB
    c.line(x, RY + 0.4, x, RY + 2.8, stroke=INK, sw=0.5)
    if b == 64:
        c.text(x + 0.6, RY + 9.5, "64 B", size=7.5, anchor="end")
    else:
        c.text(x, RY + 9.5, str(b), size=7.5, anchor="middle")
c.text(X0 - 3, RY + 9.5, "byte", size=7.5, anchor="end", fill=NOTE)

assert X0 + 64 * PB <= W
assert CODE_B + FAC_PAD == 92 and CODE_B + FAC_PAD <= 128                 # Table 3: 92 B, padded to 128 B
assert M * PLANE_B + 16 <= 64 and (7 - M) * PLANE_B <= 64                 # Equation 4 for D = 96 ...
assert (M + 1) * PLANE_B + 16 > 64                                        # ... and m = 4 is the largest
assert M * PLANE_B + FAC_SPLIT == 64                                     # the first line is full
c.save(OUT)
