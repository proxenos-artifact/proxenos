#!/usr/bin/env python3
"""Write figures/fig-overview.svg, Figure 4: Proxenos on four sockets. (a) Data placement: a
replica of the 1-bit index in each socket's DDR5 and one copy of the refinement records, in a
first-line and a low-line buffer, on the CXL expander (node 4) attached to socket 1. (b) The four
steps of a remote searcher (scan, issue, test prefix, refine) with its two-entry queues and the
line each step prefetches (dashed) or loads (solid). (c) Delegated refinement on Wiki-88M and
DINO-100M: a remote searcher's 16-byte requests to eight workers on socket 1 through an SPSC ring,
8-byte results back. No measured data. Printed size 504 x 121 bp. Usage: fig_overview.py [OUT]
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from svgdraw import (BLUE, CXL_LOW, DDR5, DDR5_EDGE, INK, NOTE, VER, VER_PALE, VER_TEXT, Canvas,  # noqa: E402
                     text_width, tint)

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "figures", "fig-overview.svg")
W, H = 504, 121
ARROW = "#3A3A3A"
LOW_EDGE = tint(VER, 0.55)
c = Canvas(W, H, "fig_overview.py")


def title(x, y, letter, s):
    c.text(x, y, [(f"({letter})", {"bold": True}), (" " + s, {})], size=8)


def box(x, y, w, h, lines, fill="#FFFFFF", stroke=INK, sw=0.5, rx=0, lead=8.6):
    """A box with lines of text centred in it, each a string or (string, options), each checked
    to fit."""
    c.rect(x, y, w, h, fill=fill, stroke=stroke, sw=sw, rx=rx)
    y0 = y + h / 2 - (len(lines) - 1) * lead / 2 + 2.5
    for i, ln in enumerate(lines):
        s, o = (ln, {}) if isinstance(ln, str) else ln
        c.fit(c.text(x + w / 2, y0 + i * lead, s, anchor="middle", **o), x, w, margin=1.5, what=s)


# =============================================================== (a) data placement
title(0, 7, "a", "Data placement")
UW, UG = 46.0, 4.0                       # a socket with its DDR5 node; the gap between two
XA1 = 4 * UW + 3 * UG                    # right edge of (a): 196
DY, DH, SH = 12.0, 21.0, 20.0            # DDR5 boxes: top, height; socket boxes under them
SY = DY + DH
for s in range(4):
    x = s * (UW + UG)
    local = s == 1
    box(x, DY, UW, DH, [f"DDR5 node {s}", "1-bit replica"], fill=DDR5, stroke=DDR5_EDGE)
    box(x, SY, UW, SH, [(f"socket {s}", {"bold": local}), ("local" if local else "remote", {"fill": "#000000" if local else NOTE})],
        sw=0.9 if local else 0.5)
    if s < 3:                            # UPI: a link between neighbours
        c.line(x + UW, SY + SH / 2, x + UW + UG, SY + SH / 2, stroke=INK, sw=0.8)
# CXL: the local socket down to the expander
EY0, EY1 = 71.0, 120.5
xc = (UW + UG) + UW / 2
c.line(xc, SY + SH, xc, EY0, stroke=VER, sw=1.0)
c.text(xc + 3.5, (SY + SH + EY0) / 2 + 2.6, "CXL", fill=VER_TEXT, bold=True)
c.text(2 * (UW + UG), (SY + SH + EY0) / 2 + 2.6, "sockets joined by UPI", fill=NOTE)
c.rect(0, EY0, XA1, EY1 - EY0, fill="#FFFFFF", stroke=INK, sw=0.5)
c.text(4, EY0 + 9.2, [("CXL expander (node 4)", {"bold": True}), (": shared refinement records", {})])
BW = (XA1 - 3 * 4) / 2
box(4, EY0 + 14, BW, 31, [("first lines", {"bold": True, "fill": VER_TEXT}), "high bit planes, factors", "64 B per point"],
    fill=VER_PALE, stroke=VER, sw=0.7)
box(8 + BW, EY0 + 14, BW, 31, [("low lines", {"bold": True}), "low bit planes", "64 B per point"],
    fill=CXL_LOW, stroke=LOW_EDGE)

# =============================================================== (b) staged reads of a remote searcher
XB0, XB1 = 210.0, 504.0
title(XB0, 7, "b", "Staged reads of a remote searcher")
STEP_Y, STEP_H = 14.0, 14.5
MEM_Y, MEM_H = 46.5, 19.0
WB = [44.0, 44.0, 66.0, 52.0]
GB = [14.0, 0.0, 0.0]
GB[1] = GB[2] = (XB1 - XB0 - sum(WB) - GB[0]) / 2
xs = [XB0]
for i in range(3):
    xs.append(xs[-1] + WB[i] + GB[i])
assert abs(xs[3] + WB[3] - XB1) < 0.01
ym = STEP_Y + STEP_H / 2
for i, name in enumerate(("scan", "issue", "test prefix", "refine")):
    c.rect(xs[i], STEP_Y, WB[i], STEP_H, fill="#FFFFFF", stroke=INK, sw=0.5, rx=2.5)
    w = 8.0 + 3.0 + text_width(name, 7.5, bold=True)
    x0 = xs[i] + (WB[i] - w) / 2
    c.badge(x0 + 4.0, ym, i + 1)
    c.fit(c.text(x0 + 11.0, ym + 2.5, name, bold=True), xs[i], WB[i], what=name)
c.arrow([(xs[0] + WB[0] + 0.8, ym), (xs[1] - 0.8, ym)], stroke=ARROW)


def queue(x0, x1, n):
    """The arrow from x0 to x1 with a FIFO of two entries on it, named Q1 or Q2 above."""
    q = 6.0
    xm = (x0 + x1) / 2
    c.line(x0 + 0.8, ym, xm - q, ym, stroke=ARROW, sw=0.6)
    for k in (0, 1):
        c.rect(xm - q + k * q, ym - q / 2, q, q, fill="#FFFFFF", stroke=INK, sw=0.5)
    c.arrow([(xm + q, ym), (x1 - 0.8, ym)], stroke=ARROW)
    w = text_width("Q", 7.5, italic=True) + text_width(str(n), 7)
    c.text(xm - w / 2, ym - q / 2 - 2.6, [("Q", {"italic": True}), (str(n), {"size": 7, "dy": 1.4})])


queue(xs[1] + WB[1], xs[2], 1)
queue(xs[2] + WB[2], xs[3], 2)

# what each step touches
x_scan, x_issue = xs[0] + WB[0] / 2, xs[1] + WB[1] / 2
x_test_up, x_test_down = xs[2] + 15.0, xs[2] + WB[2] - 17.0
x_refine = xs[3] + 18.0
FIRST_X0, FIRST_X1 = xs[1], x_test_up + 16.0
LOW_X0 = x_test_down - 10.0
box(XB0, MEM_Y, WB[0] + 8.0, MEM_H, ["1-bit codes", ("own DDR5", {"fill": "#333333"})], fill=DDR5, stroke=DDR5_EDGE)
box(FIRST_X0, MEM_Y, FIRST_X1 - FIRST_X0, MEM_H, [("first line", {"bold": True, "fill": VER_TEXT}), ("64 B on the expander", {"fill": NOTE})],
    fill=VER_PALE, stroke=VER, sw=0.7)
box(LOW_X0, MEM_Y, XB1 - LOW_X0, MEM_H, [("low line", {"bold": True}), ("64 B on the expander", {"fill": NOTE})],
    fill=CXL_LOW, stroke=LOW_EDGE)
Y0, Y1 = STEP_Y + STEP_H + 0.8, MEM_Y - 0.8
LY = (Y0 + Y1) / 2 + 2.5                 # baseline of a one-line arrow label
c.arrow([(x_scan, Y1), (x_scan, Y0)], stroke=ARROW)                           # scan reads its DDR5
c.arrow([(x_issue, Y0), (x_issue, Y1)], stroke=ARROW, dash="2 1.5")           # issue: prefetch
c.text(x_issue + 3.5, LY, "prefetch")
c.arrow([(x_test_up, Y1), (x_test_up, Y0)], stroke=ARROW)                     # test prefix: load
c.text(x_test_up - 3.5, LY, "load", anchor="end")
c.arrow([(x_test_down, Y0), (x_test_down, Y1)], stroke=ARROW, dash="2 1.5")   # ... and prefetch the low line
c.text(x_test_down + 3.5, LY - 4.1, "prefetch if")
c.text(x_test_down + 3.5, LY + 4.1, "kept")
c.arrow([(x_refine, Y1), (x_refine, Y0)], stroke=ARROW)                       # refine: load
c.text(x_refine + 3.5, LY, "load")
# a settled point leaves at step 3
x_done = xs[2] + WB[2] - 30.0
c.arrow([(x_done, STEP_Y - 0.8), (x_done, STEP_Y - 9.0)], stroke=ARROW)
c.text(x_done + 3.5, STEP_Y - 3.6, "discarded", fill=NOTE)

# =============================================================== (c) delegated refinement on Wiki-88M and DINO-100M
# (12 and 15 lines are the split layout's totals on these datasets; the workers read the full ex-code)
CT = 80.0
title(XB0, CT, "c", "Delegated refinement on Wiki-88M and DINO-100M")
CY, CHB = 86.0, 26.0
WC = [56.0, 50.0, 56.0, 40.0]           # searcher, ring, workers, expander
GC = [54.0, 14.0, 0.0]                  # requests and results; the ring to the workers; CXL
GC[2] = XB1 - XB0 - sum(WC) - GC[0] - GC[1]
assert GC[2] >= text_width("CXL", 7.5, bold=True) + 5.0
xc_ = [XB0]
for i in range(3):
    xc_.append(xc_[-1] + WC[i] + GC[i])
assert abs(xc_[3] + WC[3] - XB1) < 0.01
box(xc_[0], CY, WC[0], CHB, [("searcher", {"bold": True}), ("remote socket 0", {"fill": NOTE})], rx=2.5)
box(xc_[1], CY, WC[1], CHB, ["SPSC ring", ("DRAM node 1", {"fill": "#333333"})], fill=DDR5, stroke=DDR5_EDGE)
box(xc_[2], CY, WC[2], CHB, [("eight workers", {"bold": True}), ("local socket 1", {"fill": NOTE})], fill=tint(BLUE, 0.14),
    stroke=BLUE, sw=0.7, rx=2.5)
box(xc_[3], CY, WC[3], CHB, ["expander", ("node 4", {"fill": NOTE})], fill=CXL_LOW, stroke=LOW_EDGE)
yq, yr = CY + 8.0, CY + CHB - 8.0       # requests one way, results the other
for i in range(2):
    xa, xb = xc_[i] + WC[i], xc_[i + 1]
    c.arrow([(xa + 0.8, yq), (xb - 0.8, yq)], stroke=ARROW)
    c.arrow([(xb - 0.8, yr), (xa + 0.8, yr)], stroke=ARROW)
mid = (xc_[0] + WC[0] + xc_[1]) / 2
c.text(mid, yq - 2.4, "16-byte request", anchor="middle")
c.text(mid, yr + 7.4, "8-byte result", anchor="middle")
xw, xe = xc_[2] + WC[2], xc_[3]
c.line(xw, CY + CHB / 2, xe, CY + CHB / 2, stroke=VER, sw=1.0)
c.text((xw + xe) / 2, CY + CHB / 2 - 2.6, "CXL", anchor="middle", fill=VER_TEXT, bold=True)

c.save(OUT)
