#!/usr/bin/env python3
"""Write figures/fig-problems.svg, Figure 1: the two problems of a direct CXL extension.

(a) Expander lines per queued point on the local socket (DEEP-100M, top-100, nprobe 16, default
    prefetchers), on one scale with the stored two-line record: Direct and Proxenos split by kind of
    request (requested by the program, L2 and L1D hardware prefetches), from results/request_kinds.csv.
(b) Throughput of each socket set searching alone at nprobe 64 (DEEP-100M, top-100) as % of
    DRAM-only on the same cores, from results/ladder.csv: Direct from the ladder batches, Proxenos
    (queues of two) from the sockets-* batches, the median over their three tries.

Printed size 240 x 124 bp (one column). Usage: fig_problems.py [OUT]
"""
import csv
import os
import statistics
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from svgdraw import GREY, INK, MUTED, NOTE, VER, Canvas, shade, text_width, tint  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
RESULTS = os.path.join(HERE, "..", "..", "results")
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "..", "..", "figures", "fig-problems.svg")
W, H = 240.0, 124.0
X0 = 38.0                         # the strips and bars start here; the row names end 3 bp before


def load(name):
    with open(os.path.join(RESULTS, name)) as f:
        return list(csv.DictReader(f))


def kinds():
    rows = {}
    for r in load("request_kinds.csv"):
        if r["setting"] == "0x0" and r["dataset"] == "deep100M":
            rows[r["design"]] = {k: float(r[k]) for k in ("total", "demand", "hwpf_l2", "hwpf_l1", "swpf")}
    return rows


def share(rows, part, arm, n=64):
    """% of DRAM-only on the same cores, rounded to an integer."""
    qps = {r["arm"]: float(r["qps"]) for r in rows if r["part"] == part and int(r["nprobe"]) == n}
    return int(f"{100 * qps[arm] / qps['control']:.0f}")


def throughput():
    """{design: {"local"|"remote": % of DRAM-only}} at nprobe 64 on DEEP-100M, top-100."""
    ladder = sets = load("ladder.csv")
    prox = "progressive scatter=0 hint=nta window=2"
    return {"direct": {"local": share(ladder, "ladder-home-deep100M-100", "direct"),
                       "remote": share(ladder, "ladder-far-deep100M-100", "direct")},
            "progressive": {w: int(statistics.median(share(sets, f"sockets-{s}-deep100M-100-try{i}", prox)
                                                     for i in (1, 2, 3)))
                            for w, s in (("local", "home"), ("remote", "far"))}}


THROUGHPUT = throughput()
k = kinds()
c = Canvas(W, H, "fig_problems.py")


def title(y, letter, s):
    c.text(0, y, [(f"({letter})", {"bold": True}), (" " + s, {})], size=8)


def row_name(y, s, bold=False, fill="#000000"):
    c.text(X0 - 3, y, s, anchor="end", bold=bold, fill=fill)


# ------------------------------------------------------------------ (a) lines per queued point
title(7.0, "a", "Expander lines per queued point (local socket, nprobe 16)")
total_w = text_width("8.37", 7.5, bold=True)
LINE = (W - X0 - 3.0 - total_w - 1.0) / k["direct"]["total"]     # bp per 64-byte line
REC_Y, REC_H = 10.5, 8.5
NAMES_Y = 28.0
ROW_H = 11.0
ROWS = {"direct": 30.5, "progressive": 44.5}

# The stored record, on the same scale: a hollow bar of two lines.
row_name(REC_Y + 6.6, "Stored", fill=NOTE)
c.rect(X0, REC_Y, 2 * LINE, REC_H, fill="#FFFFFF", stroke=NOTE, sw=0.5)
c.text(X0 + 2 * LINE + 3, REC_Y + 6.6, [("2", {"bold": True}), (" lines: one padded record", {"fill": NOTE})])


def strip(design, colour, y):
    """One design's bar: three segments by kind of request (the colour, 50% and 22% of it), the
    total after it."""
    r = k[design]
    code = r["swpf"] + r["demand"]
    segs = [(code, colour), (r["hwpf_l2"], tint(colour, 0.50)), (r["total"] - code - r["hwpf_l2"], tint(colour, 0.22))]
    assert abs(segs[2][0] - r["hwpf_l1"]) < 0.02, (design, segs[2][0], r["hwpf_l1"])   # the unclassified rest
    x, bounds = X0, []
    for v, fill in segs:
        c.rect(x, y, v * LINE, ROW_H, fill=fill)
        bounds.append((x, x + v * LINE))
        x += v * LINE
    c.rect(X0, y, r["total"] * LINE, ROW_H, stroke=shade(colour, 0.25), sw=0.5)
    ext = c.text(x + 3, y + 8.0, f"{r['total']:.2f}", bold=True)
    return bounds, r, ext


row_name(ROWS["direct"] + 8.0, "Direct")
bounds, r, _ = strip("direct", GREY, ROWS["direct"])
# Direct's segments, named over its bar: by code from the bar's start, L2 centred on its segment,
# L1D ending with the bar.
assert r["swpf"] == 0                                    # Direct issues no software prefetch
c.text(bounds[0][0], NAMES_Y, [("demand ", {"fill": NOTE}), (f"{r['demand']:.2f}", {})])
c.text(sum(bounds[1]) / 2, NAMES_Y, [("L2 hardware prefetch ", {"fill": NOTE}), (f"{r['hwpf_l2']:.2f}", {})],
       anchor="middle")
c.text(bounds[2][1], NAMES_Y, [("L1D ", {"fill": NOTE}), (f"{r['hwpf_l1']:.2f}", {})], anchor="end")
row_name(ROWS["progressive"] + 8.0, "Proxenos", bold=True)
_, r, ext = strip("progressive", VER, ROWS["progressive"])
# Proxenos's segments are too short to name over the bar: its parts follow its total.
c.text(ext[1] + 4.0, ROWS["progressive"] + 8.0,
       [(f"{r['swpf'] + r['demand']:.2f}", {}), (" software + ", {"fill": NOTE}),
        (f"{r['hwpf_l2'] + r['hwpf_l1']:.2f}", {}), (" hardware prefetch", {"fill": NOTE})], size=7.5)

# ------------------------------------------------------------------ (b) each socket set alone
TB = 65.5
title(TB, "b", "Throughput of each socket set alone (nprobe 64)")
# Every bar is followed by its value and the name of its socket set, in dark ink on white (no
# white text inside a bar: it breaks up on a halftone in grey print). The longest row sets the scale.
LABELS = (("local", "local socket"), ("remote", "two remote sockets"))
value_w = text_width("126%", 7.5, bold=True)
PCT = (W - X0 - 2.5 - value_w - 3.5 - text_width("two remote sockets", 7.5) - 0.5) / THROUGHPUT["progressive"]["remote"]
BAR_H, PITCH, GROUP = 9.2, 10.6, 3.0
y = TB + 4.0
x100 = X0 + 100 * PCT
first_y = y
cuts = []
for design, name, colour in (("direct", "Direct", GREY), ("progressive", "Proxenos", VER)):
    c.text(X0 - 3, y + PITCH + 2.0, name, anchor="end", bold=design == "progressive")
    for where, label in LABELS:
        v = THROUGHPUT[design][where]
        w = v * PCT
        c.rect(X0, y, w, BAR_H, fill=colour, stroke=shade(colour, 0.25), sw=0.5)   # one colour per design
        ext = c.text(X0 + w + 2.5, y + 7.1, f"{v}%", bold=True)
        lx = ext[1] + 3.5
        if lx - 2.0 < x100 < lx + text_width(label, 7.5) + 2.0:  # the name stands on the 100% line:
            cuts.append((y - 0.5, y + BAR_H + 0.5))              # the line is broken there
        c.text(lx, y + 7.1, label, fill=NOTE)
        y += PITCH
    y += GROUP
last_y = y - GROUP - PITCH + BAR_H
# DRAM-only = 100%: dashed, over the bars, named under it.
y0 = first_y - 1.5
for a, b in sorted(cuts) + [(last_y + 1.5, None)]:
    if a - y0 > 2.0:                                             # no stub over a first row that is cut
        c.line(x100, y0, x100, a, stroke=INK, sw=0.6, dash="3 2")
    y0 = b
c.text(W - 0.5, last_y + 8.8, "100% = DRAM-only: blocking reads in DDR5, same cores", anchor="end", fill=NOTE)

assert last_y + 10.0 <= H and MUTED, last_y
c.save(OUT)
