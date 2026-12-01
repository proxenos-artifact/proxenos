#!/usr/bin/env python3
"""Write figures/fig-bounds.svg, Figure 3: the three outcomes of a candidate under Proxenos's two
tests on one axis of estimated squared distance. Each row is a schematic candidate: the 1-bit
estimate with its margin (a thin interval whose left end is the lower bound l_p), the first-line
estimate with its narrower margin (a thick vermilion bar from l'_p), and the running cutoff d_k
(dashed). The rows are l_p >= d_k (no CXL line), l_p < d_k <= l'_p (one line) and l'_p < d_k
(both lines). Positions are schematic; the asserts check their order. Usage: fig_bounds.py [OUT]
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from svgdraw import DDR5_EDGE, INK, NOTE, VER, VER_TEXT, Canvas  # noqa: E402

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "figures", "fig-bounds.svg")
W, H = 240, 98
c = Canvas(W, H, "fig_bounds.py")

XL, XR = 80.0, 204.0          # the distance axis
DK = 140.0                    # d_k
RIGHT = 223.0                 # centre of the "lines read" column
ROWS = [34.0, 56.0, 78.0]     # the rows' axes
LANE = 2.8                    # the 1-bit interval sits LANE above a row's axis, the first-line bar LANE below


def ell(x, y, prime=False, fill=INK):
    """The label l_p (or l'_p) centred under x."""
    runs = [("ℓ", {"italic": True}), ("′" if prime else "", {}), ("p", {"italic": True, "size": 6.0, "dy": 1.6})]
    runs = [r for r in runs if r[0]]
    c.text(x, y, runs, anchor="middle", fill=fill)


def one_bit(y, lo, hi):
    """The 1-bit estimate (hollow dot) and its margin, a thin capped interval."""
    c.line(lo, y, hi, y, stroke=DDR5_EDGE, sw=0.9)
    for x in (lo, hi):
        c.line(x, y - 2.6, x, y + 2.6, stroke=DDR5_EDGE, sw=0.9)
    c.circle((lo + hi) / 2, y, 1.9, fill="#FFFFFF", stroke=DDR5_EDGE, sw=0.9)


def first_line(y, lo, hi):
    """The first-line estimate and its narrower margin, a thick vermilion bar."""
    c.rect(lo, y - 2.2, hi - lo, 4.4, fill=VER, stroke=VER, sw=0.4)



# ---- d_k and the header
c.line(DK, 14.0, DK, 89.0, stroke=INK, sw=0.6, dash="2,1.6")
c.text(DK, 10.0, [("d", {"italic": True}), ("k", {"italic": True, "size": 6.0, "dy": 1.6}),
                  (", the ", {}), ("k", {"italic": True}), ("-th smallest distance so far", {})], anchor="middle")
c.text(RIGHT, 22.0, "CXL lines", anchor="middle", fill=INK)

# ---- row 1: skipped by the 1-bit scan (l_p >= d_k)
y = ROWS[0]
c.text(0, y - 1.0, "skipped by", fill=INK)
c.text(0, y + 7.5, "the 1-bit scan", fill=INK)
r1 = (153.0, 196.0)
one_bit(y, *r1)
ell(r1[0], y - 4.6)
c.text(RIGHT, y + 2.6, "0", size=8, anchor="middle", bold=True)

# ---- row 2: discarded by the first line (l_p < d_k <= l'_p)
y = ROWS[1]
c.text(0, y - 1.0, "discarded by", fill=VER_TEXT)
c.text(0, y + 7.5, "the first line", fill=VER_TEXT)
r2, f2 = (92.0, 174.0), (150.0, 169.0)
one_bit(y - LANE, *r2)
first_line(y + LANE, *f2)
ell(r2[0], y - LANE - 4.6)
ell(f2[0], y + LANE + 9.0, prime=True, fill=VER_TEXT)
# the two marks, named once, each on its own lane right of the grey interval
c.text(r2[1] + 4.0, y - LANE + 1.0, "1-bit", fill=INK)
c.text(r2[1] + 4.0, y + LANE + 4.4, "first line", fill=VER_TEXT)
c.text(RIGHT, y + 2.6, "1", size=8, anchor="middle", bold=True, fill=VER_TEXT)

# ---- row 3: refined with both lines (l'_p < d_k)
y = ROWS[2]
c.text(0, y - 1.0, "refined with", fill=INK)
c.text(0, y + 7.5, "both lines", fill=INK)
r3, f3 = (86.0, 156.0), (124.0, 150.0)
one_bit(y - LANE, *r3)
first_line(y + LANE, *f3)
ell(r3[0], y - LANE - 4.6)
ell(f3[0], y + LANE + 9.0, prime=True, fill=VER_TEXT)
c.text(RIGHT, y + 2.6, "2", size=8, anchor="middle", bold=True)

# ---- the axis
c.arrow([(XL, 93.0), (XR, 93.0)], stroke=NOTE, sw=0.5, head=2.8)
c.text(XL - 3.0, 95.5, "distance", anchor="end", fill=NOTE)

# the three cases of the text, in order
assert r1[0] >= DK                                   # the scan skips p
assert r2[0] < DK <= f2[0] and r2[0] < f2[0] and f2[1] < r2[1]     # the first line discards p
assert r3[0] < f3[0] < DK < f3[1] < r3[1]            # both lines are read (the bar straddles d_k)
c.save(OUT)
