#!/usr/bin/env python3
"""The measured figures of the paper, drawn from results/*.csv as SVG in figures/ at their printed
size (240 bp for a column, 504 bp for the text width); make_all.sh converts them to PDF.

  fig-main       Figure 5: throughput against recall on four sockets (main.csv)
  fig-model      Figure 6: throughput against lines per query and against the line model (main.csv)
  fig-prefix     Figure 7: offline prefix replay (prefix.csv, prefix_errors.csv)
  fig-ladder     Figure 8: the read-path ladder on DEEP-100M (ladder.csv)
  fig-readpath   Figure 9: read paths on two remote sockets (readpath.csv)
  fig-prefetch   Figure 10: hardware prefetchers on and off (ladder.csv, prefetchers_off.csv)
  fig-footprint  Figure 11: resident memory of BIGANN-1B (residency.csv)

fig-ladder and fig-readpath check every value they draw against figures/ladder.tex and
figures/readpath.tex, which tables.py writes from the same CSV files. Ratios printed in a figure are
computed here from the plotted values. Usage: plots.py [FIGURE...] (default: all).
"""
import csv
import os
import re
import statistics
import sys
from collections import defaultdict

import matplotlib.pyplot as plt
from matplotlib.font_manager import FontProperties
from matplotlib.lines import Line2D
from matplotlib.patches import Patch
from matplotlib.textpath import TextPath
from matplotlib.ticker import FixedLocator, FuncFormatter, MultipleLocator, NullFormatter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import style  # noqa: E402
from svgdraw import Canvas, text_width as tw  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
DATA = os.path.join(ROOT, "results")
FIGS = os.path.join(ROOT, "figures")
TABLES = FIGS
R = 364e6  # lines per second the expander sustains under 0x0 (median of 114 saturated points)

NAMES = {"deep100M": "DEEP-100M", "bigann100M": "BIGANN-100M", "spacev100M": "SPACEV-100M",
         "bigann1B": "BIGANN-1B", "dino100M": "DINO-100M", "wiki88M": "Wiki-88M"}
PROXENOS = "progressive scatter=0 hint=nta window=2"
LOOKAHEAD = "lookahead hint=nta window=4"
DELEGATED = "delegated workers=8"


def load(name):
    with open(os.path.join(DATA, name)) as f:
        return list(csv.DictReader(line for line in f if not line.startswith("#")))


def series(rows, part, arm, nmin=16):
    pts = sorted((int(r["nprobe"]), r) for r in rows if r["part"] == part and r["arm"] == arm and int(r["nprobe"]) >= nmin)
    return [r for _, r in pts]


def tuned_delegated(rows, ds, k, nmin=16):
    """The delegated arm with its fastest worker count at each nprobe: 8 workers from the main part,
    16 and 31 from deleg-four-<ds>-<k> (same build, same 127 cores); each row gains "workers"."""
    main = f"main-four-{ds}-{k}"
    cands = [(main, "delegated workers=8", "8")] + [(f"deleg-four-{ds}-{k}", f"delegated workers={w}", w) for w in ("16", "31")]
    best = {}
    for part, arm, w in cands:
        for r in series(rows, part, arm, nmin):
            n = int(r["nprobe"])
            if n not in best or float(r["qps"]) > float(best[n]["qps"]):
                best[n] = dict(r, workers=w)
    return [best[n] for n in sorted(best)]


def plain_log(axis, ticks):
    """A log axis with major ticks only, labelled as plain numbers (1, 3, 10, 30)."""
    axis.set_major_locator(FixedLocator(ticks))
    axis.set_major_formatter(FuncFormatter(lambda v, p: f"{v:g}"))
    axis.set_minor_locator(FixedLocator([]))
    axis.set_minor_formatter(NullFormatter())


def text_w(s, size=style.SMALL, weight="normal"):
    """Printed width in bp of a one-line label in Libertine (for margins)."""
    prop = FontProperties(family="Linux Libertine O", weight=weight)
    return TextPath((0, 0), s, size=size, prop=prop).get_extents().width


def bp_axes(fig, W, H, x, top, w, h):
    """Axes x bp from the left edge and top bp from the top edge, w by h bp."""
    return fig.add_axes([x / W, (H - top - h) / H, w / W, h / H])


value_axis_x = style.value_axis_x
tint = style.tint
VARIANT = style.tint(style.VER, 0.60)   # a variant of the split layout that is not Proxenos

# The row figures (fig-ladder, fig-readpath, fig-prefetch) are plain bars with every value printed,
# drawn through svgdraw so that every label is measured and checked. One colour rule: Proxenos
# vermilion, the other rows of the split layout a vermilion tint, everything else grey.
ROW_FILL = {"prox": (style.VER, style.shade(style.VER, 0.25)),
            "split": (style.tint(style.VER, 0.38), VARIANT),
            "base": ("#B4B4B4", "#7A7A7A"),
            "dram": ("#5A5A5A", "#2E2E2E")}


def lighter(kind):
    """The second bar of a pair (the second setting of one row): hollow, with an edge dark enough
    to print, so that the two settings are told by filled or hollow, not by two tints."""
    fill, edge = ROW_FILL[kind]
    return {"prox": ("#FFFFFF", style.shade(style.VER, 0.25)), "split": ("#FFFFFF", style.VER),
            "base": ("#FFFFFF", "#5A5A5A"), "dram": ("#FFFFFF", "#2E2E2E")}[kind]


def value_bar(c, x, y, h, length, colours, text, size=7.5, bold=False):
    """A horizontal bar from x (at least a hairline long) with its value right after it."""
    fill, edge = colours
    length = max(length, 0.7)
    c.rect(x, y, length, h, fill=fill, stroke=edge, sw=0.4)
    return c.text(x + length + 2.0, y + h / 2 + 0.34 * size, text, size=size, bold=bold)


def panel_head(c, x, y, letter, s, anchor="start", size=7.5):
    """'(a) Title' with a bold letter."""
    return c.text(x, y, [(f"({letter})", {"bold": True}), (" " + s, {})], size=size, anchor=anchor)


# ---------------------------------------------------------------------------------------------
def fig_main():
    """Figure 5: four-socket QPS against recall@k, one column per dataset with two-line records and
    one row per k. Each panel prints the range over nprobe of Proxenos's QPS over the fastest of
    Direct, Lookahead and Delegated (at its fastest worker count), computed here."""
    rows = load("main.csv")
    datasets = ["deep100M", "bigann100M", "spacev100M", "bigann1B"]
    arms = [("control", "control"), ("dram-progressive", "dram-progressive scatter=0 hint=nta window=2"),
            ("direct", "direct"), ("lookahead", LOOKAHEAD), ("delegated", DELEGATED), ("progressive", PROXENOS)]
    labels = {"delegated": "Delegated (tuned)"}
    W = 504.0
    # The three 100M datasets share each row's y axis (one set of tick labels, panels close
    # together); BIGANN-1B, a tenth of their throughput, keeps its own after a wider gap.
    left, right, hg, hg_1b = 45.0, 5.0, 9.0, 27.0
    legend_h, head, ph, vg, foot = 13.0, 11.0, 64.0, 16.0, 22.0
    pw = (W - left - right - 2 * hg - hg_1b) / 4
    xpos = [left, left + pw + hg, left + 2 * (pw + hg), left + 3 * pw + 2 * hg + hg_1b]
    H = legend_h + head + 2 * ph + vg + foot
    fig = plt.figure(figsize=(W / 72, H / 72))
    ratios = {}
    for row, k in enumerate(("10", "100")):
        top = legend_h + head + row * (ph + vg)
        shared = []                                    # every QPS drawn in the row's three 100M panels
        row_axes = []
        for col, ds in enumerate(datasets):
            ax = bp_axes(fig, W, H, xpos[col], top, pw, ph)
            row_axes.append(ax)
            part = f"main-four-{ds}-{k}"
            qps = {}
            for design, arm in arms:
                pts = tuned_delegated(rows, ds, k) if design == "delegated" else series(rows, part, arm)
                if pts:
                    ax.plot([float(r["recall"]) for r in pts], [float(r["qps"]) / 1e3 for r in pts],
                            **style.line_kw(design))
                    qps[design] = {int(r["nprobe"]): float(r["qps"]) for r in pts}
                    if col < 3:
                        shared += [float(r["qps"]) / 1e3 for r in pts]
            # Proxenos over the fastest of the three CXL baselines at each nprobe, printed in the
            # panel's empty corner (every curve falls to the right).
            per = [q / max(qps[d][n] for d in ("direct", "lookahead", "delegated")) for n, q in qps["progressive"].items()]
            ratios[(ds, k)] = (min(per), max(per))
            ax.text(0.985, 0.965, f"{min(per):.2f}\u2013{max(per):.2f}\u00d7", transform=ax.transAxes, ha="right", va="top",
                    fontsize=style.SMALL, color=style.VER_TEXT)
            ax.set_yscale("log")
            plain_log(ax.yaxis, [1, 3, 10, 30, 100, 300])
            ax.xaxis.set_major_locator(MultipleLocator(0.05))
            ax.xaxis.set_major_formatter(FuncFormatter(lambda v, p: f"{v:.2f}"))
            if row == 0:
                ax.set_title(NAMES[ds], loc="center", fontsize=style.SMALL, pad=3.0, fontweight="bold")
            if col == 0:
                # The row's name, bold, then the axis: logarithmic (the collapsing baselines sit 10-50x
                # below Proxenos).
                ax.set_ylabel("Queries/s\n(thousands, log)", labelpad=1.0, linespacing=1.0)
                fig.text(2.0 / W, 1 - (top + ph / 2) / H, f"top-{k}", rotation=90, ha="left", va="center",
                         fontsize=style.LABEL, fontweight="bold")
            if (ds, k) in (("bigann1B", "10"), ("spacev100M", "10")):
                # The jump of Direct and Lookahead as their remote sockets recover (main.csv's
                # other_socket_qps: SPACEV Direct 3.4K to 9.0K per remote socket between nprobe 64
                # and 96, BIGANN-1B 0.39K to 3.2K).
                left_free = ds == "spacev100M"          # the corner no curve crosses
                ax.text(0.03 if left_free else 0.985, 0.035, "remote sockets recover", transform=ax.transAxes,
                        ha="left" if left_free else "right", va="bottom", fontsize=style.TINY, color=style.NOTE,
                        fontstyle="italic")
        lim = (min(shared) / 1.18, max(shared) * 1.18)
        for col, ax in enumerate(row_axes[:3]):
            ax.set_ylim(*lim)
            if col:
                ax.tick_params(axis="y", labelleft=False)
    lo100 = min(v[0] for (ds, k), v in ratios.items() if k == "100"), max(v[1] for (ds, k), v in ratios.items() if k == "100")
    lo10 = min(v[0] for (ds, k), v in ratios.items() if k == "10"), max(v[1] for (ds, k), v in ratios.items() if k == "10")
    assert (f"{lo100[0]:.2f}", f"{lo100[1]:.2f}") == ("1.23", "2.32"), lo100      # Section 5.2, top-100
    assert (f"{lo10[0]:.2f}", f"{lo10[1]:.2f}") == ("0.99", "1.76"), lo10        # and top-10
    fig.text((left + W - right) / 2 / W, 1.0 / H, "Recall@$k$", ha="center", va="bottom", fontsize=style.LABEL)
    fig.text(left / W, 1.6 / H, "left end of each curve: nprobe 16", ha="left", va="bottom", fontsize=style.SMALL,
             color=style.NOTE, fontstyle="italic")
    fig.text(1 - right / W, 1.6 / H, "\u00d7: Proxenos over the fastest full-record CXL baseline", ha="right",
             va="bottom", fontsize=style.SMALL, color=style.NOTE, fontstyle="italic")
    order = ["progressive", "delegated", "lookahead", "direct", "control", "dram-progressive"]
    handles = [Line2D([], [], **style.line_kw(d, label=labels.get(d, style.DESIGNS[d][0]))) for d in order]
    fig.legend(handles=handles, loc="upper center", ncol=6, bbox_to_anchor=((left + W - right) / 2 / W, 1.0),
               handlelength=2.0, borderaxespad=0.1, columnspacing=1.4)
    style.save(fig, os.path.join(FIGS, "fig-main.svg"))
    return ratios


# ---------------------------------------------------------------------------------------------
def fig_model():
    """Figure 6: (a) four-socket top-100 QPS against the expander's lines per query L on DEEP-100M
    and BIGANN-100M, with the line R / L (R = 364M lines/s); (b) measured QPS against the line
    model min(QPS in DRAM, R / L), whose DRAM reference is DRAM-only for Direct and Lookahead and
    Proxenos in DRAM for Proxenos. A grey band marks 10% of the model; each design's share of
    points inside it is computed here and written, with the median ratio, to
    figures/model_summary.txt."""
    rows = load("main.csv")
    by = defaultdict(dict)
    for r in rows:
        if r["sockets"] != "four" or int(r["nprobe"]) < 16 or r["dataset"] in ("dino100M", "wiki88M"):
            continue
        by[(r["part"], int(r["nprobe"]))][r["arm"]] = r
    pairs = [("direct", "direct", "control"), ("lookahead", LOOKAHEAD, "control"),
             ("progressive", PROXENOS, "dram-progressive scatter=0 hint=nta window=2")]
    pts = []
    for (part, n), arms in by.items():
        for design, arm, ref in pairs:
            if arm in arms and ref in arms:
                lines = float(arms[arm]["lines_per_query"])
                q = float(arms[arm]["qps"])
                pred = min(float(arms[ref]["qps"]), R / lines if lines > 0 else float("inf"))
                pts.append((design, q, pred))
    share = {}
    for design in ("progressive", "direct", "lookahead"):
        ratios = sorted(p / q for d, q, p in pts if d == design)
        share[design] = (ratios, sum(1 for x in ratios if abs(x - 1) <= 0.10) / len(ratios))

    W, H = 240.0, 145.5
    left, gap, right = 27.0, 10.0, 5.0      # one y axis for both panels: queries per second
    pw = (W - left - gap - right) / 2
    title_h, bottom = 11.0, 30.0
    ph = H - title_h - bottom
    fig = plt.figure(figsize=(W / 72, H / 72))
    ax = bp_axes(fig, W, H, left, title_h, pw, ph)
    bx = bp_axes(fig, W, H, left + pw + gap, title_h, pw, ph)

    def marks(design):
        if design == "progressive":
            return dict(linestyle="none", markersize=3.0)
        return dict(linestyle="none", markersize=3.0, markeredgewidth=0.7)

    def name(axis, x, y, design, text=None, **kw):
        axis.text(x, y, text or style.DESIGNS[design][0], color=style.TEXT[design], fontsize=style.SMALL,
                  fontweight="bold" if design == "progressive" else "normal", **kw)

    # (a) QPS against L, with R / L.
    ax_x, ax_y = (4.0, 100.0), (1.2, 220.0)
    grid = [ax_x[0] * (ax_x[1] / ax_x[0]) ** (j / 80) for j in range(81)]
    ax.plot(grid, [R / (g * 1e3) / 1e3 for g in grid], color=style.G_DARK, linewidth=0.6, zorder=1)
    for design in ("direct", "lookahead", "delegated", "progressive"):
        xs, ys = [], []
        for ds in ("deep100M", "bigann100M"):
            pts_a = tuned_delegated(rows, ds, "100") if design == "delegated" else \
                series(rows, f"main-four-{ds}-100", {"direct": "direct", "lookahead": LOOKAHEAD,
                                                     "progressive": PROXENOS}[design])
            xs += [float(r["lines_per_query"]) / 1e3 for r in pts_a]
            ys += [float(r["qps"]) / 1e3 for r in pts_a]
        assert ax_x[0] < min(xs) and max(xs) < ax_x[1] and ax_y[0] < min(ys) and max(ys) < ax_y[1], design
        ax.plot(xs, ys, **style.line_kw(design, **marks(design)))
    # Each cluster's name beside it, on the empty side of the line (above it) or just left of the
    # cloud, clear of the grid lines; the line's name at its upper end.
    name(ax, 13.0, 50.0, "progressive", ha="left", va="center")
    name(ax, 21.0, 27.5, "delegated", ha="left", va="center")
    name(ax, 43.0, 13.5, "direct", ha="left", va="center")
    name(ax, 21.5, 4.6, "lookahead", ha="right", va="center")
    ax.text(5.6, 96.0, "$R/L$ reference", color=style.NOTE, fontsize=style.TINY, ha="left", va="center", fontstyle="italic")
    # Proxenos's points under the line are its largest nprobe values, where its DRAM ceiling
    # binds.
    ax.text(9.6, 12.6, "DRAM\nceiling", color=style.NOTE, fontsize=style.TINY, ha="center", va="top", linespacing=0.95,
            fontstyle="italic")
    ax.set_xlabel("Expander lines per query\n(thousands, log)", linespacing=1.0)
    ax.set_ylabel("Queries/s (thousands, log)")
    style.panel_title(ax, "a", "Against lines per query")
    ax.set_xscale("log")
    ax.set_yscale("log")
    ax.set_xlim(*ax_x)
    ax.set_ylim(*ax_y)
    plain_log(ax.xaxis, [5, 10, 30, 100])
    plain_log(ax.yaxis, [3, 10, 30, 100])

    # (b) measured against predicted, with the identity and the 10% band.
    # The band is |predicted / measured - 1| <= 0.10, the test of the text: measured in [P / 1.1, P / 0.9].
    lo, hi = 1.2, 220.0
    bx.fill_between([lo, hi], [lo / 1.1, hi / 1.1], [lo / 0.9, hi / 0.9], color="#B8B8B8", linewidth=0, zorder=0)
    bx.plot([lo, hi], [lo, hi], color=style.G_DARK, linewidth=0.6, zorder=1)
    for design in ("direct", "lookahead", "progressive"):
        px = [p / 1e3 for d, q, p in pts if d == design]
        py = [q / 1e3 for d, q, p in pts if d == design]
        assert lo < min(px + py) and max(px + py) < hi, design
        bx.plot(px, py, **style.line_kw(design, **marks(design)))
    # Every point lies on or below the identity, so the corner above it is empty: the share of each
    # design's points inside the band, with the design's mark and colour.
    import math
    angle = math.degrees(math.atan2(ph, pw))          # the identity's slope on this panel (equal log ranges)
    bx.text(1.55, 1.55 * 1.32, "\u00b110% band", color=style.NOTE, fontsize=style.TINY, ha="left", va="bottom",
            rotation=angle, rotation_mode="anchor", fontstyle="italic")
    bx.text(0.04, 0.985, "inside the band:", transform=bx.transAxes, fontsize=style.TINY, color=style.NOTE,
            ha="left", va="top")
    for i, design in enumerate(("progressive", "direct", "lookahead")):
        yy = 0.985 - (i + 1) * 0.08
        bx.plot([0.07], [yy - 0.03], transform=bx.transAxes, **style.line_kw(design, **dict(marks(design), label=None)))
        bx.text(0.115, yy, f"{style.DESIGNS[design][0]} {100 * share[design][1]:.0f}%", transform=bx.transAxes,
                color=style.TEXT[design], fontsize=style.TINY, ha="left", va="top",
                fontweight="bold" if design == "progressive" else "normal")
    # Where the points that leave the band lie: runs whose remote sockets collapse (the caption).
    bx.text(0.975, 0.035, "remote sockets\ncollapse", transform=bx.transAxes, fontsize=style.TINY, color=style.NOTE,
            ha="right", va="bottom", linespacing=0.95, fontstyle="italic")
    bx.set_xlabel("Model-implied queries/s\n(thousands, log)", linespacing=1.0)
    bx.tick_params(axis="y", labelleft=False)      # (a)'s axis: measured queries per second
    style.panel_title(bx, "b", "Against the line model")
    bx.set_xscale("log")
    bx.set_yscale("log")
    bx.set_xlim(lo, hi)
    bx.set_ylim(lo, hi)
    plain_log(bx.xaxis, [3, 10, 30, 100])
    plain_log(bx.yaxis, [3, 10, 30, 100])
    for a in (ax, bx):                    # no grid: its lines ran through the names of the clusters
        a.grid(False)
    style.save(fig, os.path.join(FIGS, "fig-model.svg"))
    with open(os.path.join(FIGS, "model_summary.txt"), "w") as f:
        f.write(f"R = {R / 1e6:.0f} M lines/s (median of the arms at >= 90% of the 371 M peak, 0x0); four sockets, "
                f"nprobe 16 and above (to 512 on SPACEV), DEEP, BIGANN, SPACEV, BIGANN-1B, top-10 and top-100\n")
        for design in ("progressive", "direct", "lookahead"):
            ratios, w10 = share[design]
            f.write(f"{design}: {len(ratios)} points, predicted/measured median {statistics.median(ratios):.2f}, "
                    f"within 10%: {100 * w10:.0f}%, largest {ratios[-1]:.2f}\n")


# ---------------------------------------------------------------------------------------------
def fig_prefix():
    """Figure 7: (a) the share of queued points whose low part is still read (top-100, nprobe 16)
    against the bytes of the first part, for bit-plane prefixes (one curve per dataset, with a
    dotted floor: the queued points that enter the running top k) and principal-component
    prefixes; (b) the mean error of the m-plane estimate against m."""
    rows = load("prefix.csv")
    errs = load("prefix_errors.csv")
    W = 240.0
    left, aw, gap, right = 27.0, 118.0, 33.0, 3.0
    bw = W - left - aw - gap - right
    title_h, foot = 11.0, 22.0
    H = 143.0
    ph = H - title_h - foot
    fig = plt.figure(figsize=(W / 72, H / 72))
    ax = bp_axes(fig, W, H, left, title_h, aw, ph)
    bx = bp_axes(fig, W, H, left + aw + gap, title_h, bw, ph)
    _, c_planes, d_planes = style.PREFIX["planes"]
    _, c_pca, d_pca = style.PREFIX["pca"]
    # Two tones: the short-code datasets, whose first part Proxenos stages, vermilion; the long-code
    # datasets slate. Each curve's name and floor take its colour.
    tone = {"deep100M": c_planes, "bigann100M": c_planes, "dino100M": style.SLATE, "wiki88M": style.SLATE,
            "dino10M": style.SLATE}
    # names: a dark shade of the curve's tone (at least 7:1 on white), so that they read in grey print
    ink = {ds: style.VER_TEXT if c == c_planes else style.shade(c, 0.25) for ds, c in tone.items()}
    xmax = 1100
    # name of each bit-plane curve: (x, y, horizontal anchor), in data coordinates, clear of the marks
    names = {"deep100M": (70, 4.5, "left", "bottom"), "bigann100M": (70, 33.5, "left", "bottom"),
             "dino100M": (540, 84.0, "center", "bottom"), "wiki88M": (1060, 51.5, "right", "top")}
    for ds in ("deep100M", "bigann100M", "dino100M", "wiki88M"):
        sel = [r for r in rows if r["dataset"] == ds and r["k"] == "100" and r["nprobe"] == "16"]
        dim = int(sel[0]["padded_dim"])
        planes = sorted((int(r["value"]), r) for r in sel if r["kind"] == "planes" and int(r["value"]) > 0)
        x = [m * dim / 8 + 16 for m, _ in planes]
        y = [100 * float(r["full_share"]) for _, r in planes]
        ax.plot(x, y, color=tone[ds], linestyle=d_planes, marker="o", markersize=3.0, markerfacecolor=tone[ds],
                markeredgecolor=tone[ds], linewidth=1.2, zorder=4)
        floor = 100 * float(planes[0][1]["useful"]) / float(planes[0][1]["admitted"])
        assert floor < y[-1]
        # The floor: a dotted line on from the curve's last point (to the axis's end for the long codes).
        short = dim <= 128
        x_end = x[-1] * 1.8 if short else xmax
        ax.plot([x[-1], x_end], [floor, floor], color=tone[ds], linewidth=0.9, linestyle=(0, (1.0, 1.4)), zorder=3)
        if short:
            ax.text(x_end * 1.06, floor, "floor", fontsize=style.TINY, color=style.NOTE, va="center", ha="left",
                    fontstyle="italic")
        nx, ny, ha, va = names[ds]
        ax.text(nx, ny, NAMES[ds], fontsize=style.SMALL, color=ink[ds], va=va, ha=ha)
        if ds == "dino100M":
            # No room beside this curve (the PCA curves end next to it): its name stands over it,
            # with a thin leader down to the curve.
            import math
            i = max(j for j in range(len(x)) if x[j] <= nx)
            t = math.log(nx / x[i]) / math.log(x[i + 1] / x[i])
            ax.plot([nx, nx], [ny - 0.8, y[i] + t * (y[i + 1] - y[i]) + 2.2], color=style.G_MID, linewidth=0.5, zorder=2)
        pca = sorted((int(r["value"]), r) for r in sel if r["kind"] == "pca")
        if pca:
            ax.plot([4 * d + 4 for d, _ in pca], [100 * float(r["full_share"]) for _, r in pca], color=c_pca,
                    marker="s", markersize=2.6, markerfacecolor=c_pca, markeredgecolor=c_pca,
                    markeredgewidth=0.7, linewidth=0.9, linestyle=d_pca, zorder=3)
    # The PCA curves belong to the two short-code datasets: their name, over their start.
    ax.text(68, 103.5, "PCA prefixes (DEEP, BIGANN)", fontsize=style.TINY, color=style.G_DARK,
            va="bottom", ha="left")
    # A first part of up to 64 bytes is one line: the first line's pale vermilion, as in the diagrams.
    ax.axvspan(20, 64, color=style.VER_PALE, alpha=0.75, linewidth=0, zorder=0)
    ax.axvline(64, color=style.VER, linewidth=0.6, linestyle=(0, (2, 1.5)), zorder=1)
    ax.text(55.5, 74, "one line", fontsize=style.TINY, color=style.NOTE, va="center", ha="right", rotation=90,
            rotation_mode="anchor", fontstyle="italic")
    ax.set_xscale("log")
    ax.set_xlim(20, xmax)
    ax.set_ylim(0, 114)
    ax.yaxis.set_major_locator(FixedLocator([0, 25, 50, 75, 100]))
    plain_log(ax.xaxis, [32, 64, 128, 256, 512])
    ax.set_xlabel("Bytes of the first part (log)")
    ax.set_ylabel("% of queued points")
    style.panel_title(ax, "a", "Queued points that read the low part", x=-left / aw + 2.0 / aw)
    for ds, name in (("deep100M", "deep100M"), ("bigann100M", "bigann100M"), ("dino10M", "dino100M")):
        sel = sorted((int(r["planes"]), float(r["own_mean_abs"])) for r in errs if r["dataset"] == ds)
        seen = {}
        for m, e in sel:
            seen.setdefault(m, e)
        ms = sorted(seen)
        # DINO-10M (the errors have no DINO-100M run): hollow triangles, named under its curve.
        kw = dict(marker="^", markerfacecolor="white", markeredgewidth=0.7) if ds == "dino10M" else \
            dict(marker="o", markerfacecolor=tone[ds])
        bx.plot(ms, [100 * seen[m] for m in ms], color=tone[ds], linestyle=d_planes, markersize=3.0,
                markeredgecolor=tone[ds], linewidth=1.2, zorder=3, **kw)
    bx.text(6.25, 2.6, "DEEP-100M,\nBIGANN-100M", fontsize=style.SMALL, ha="right", va="bottom", linespacing=1.0,
            color=style.VER_TEXT)
    bx.text(6.25, 0.0185, "DINO-10M", fontsize=style.SMALL, ha="right", va="bottom",
            color=style.shade(style.SLATE, 0.25))   # under its curve's end
    bx.set_yscale("log")
    bx.set_ylim(0.017, 9)
    bx.set_xlim(0.7, 6.3)
    bx.xaxis.set_major_locator(FixedLocator([1, 2, 3, 4, 5, 6]))
    plain_log(bx.yaxis, [0.01, 0.1, 1])
    bx.set_xlabel("Bit planes")
    bx.set_ylabel("Normalized error (%, log)")
    style.panel_title(bx, "b", "Prefix error", x=-0.42)
    style.save(fig, os.path.join(FIGS, "fig-prefix.svg"))


# ---------------------------------------------------------------------------------------------
def fig_prefetch():
    """Figure 10: DEEP-100M, top-100, nprobe 64, with every documented hardware prefetcher at the
    default (MSR 0x1A4 = 0x0, filled bars) and disabled (0xf, hollow bars): (a) four-socket QPS;
    (b) two remote sockets, % of DRAM-only under the same setting."""
    on = load("ladder.csv")
    off = load("prefetchers_off.csv")

    def get(rows, part, arm, n=64):
        sel = [r for r in rows if r["part"] == part and r["arm"] == arm and int(r["nprobe"]) == n]
        assert len(sel) == 1, (part, arm, n)
        return sel[0]
    # Named as the text names it (Section 5.6), with a note that it is not the final Proxenos.
    scattered = "Scattered variant"
    note = {scattered: "earlier Proxenos"}
    four = [("DRAM-only", "control", "control", "base"),
            ("Direct", "direct", "direct", "base"),
            ("Lookahead", LOOKAHEAD, LOOKAHEAD, "base"),
            ("Delegated (8 workers)", DELEGATED, DELEGATED, "base"),
            (scattered, "progressive scatter=12 copy=1 window=4", "progressive scatter=12 window=4", "split")]
    remote = [("Lookahead", LOOKAHEAD, "pfoff-far9-deep100M-100", LOOKAHEAD, "base"),
              (scattered, "progressive scatter=12 copy=1 window=4", "pfoff-far-deep100M-100",
               "progressive scatter=12 window=4", "split")]
    va = [(float(get(on, "ladder-four-deep100M-100", a)["qps"]) / 1e3, float(get(off, "pfoff-four-deep100M-100", b)["qps"]) / 1e3)
          for _, a, b, _ in four]
    c_on = float(get(on, "ladder-far-deep100M-100", "control")["qps"])
    vb = [(100 * float(get(on, "ladder-far-deep100M-100", a)["qps"]) / c_on,
           100 * float(get(off, part, b)["qps"]) / float(get(off, part, "control")["qps"]))
          for _, a, part, b, _ in remote]

    W, H = 240.0, 154.1
    c = Canvas(W, H, "plots.py (fig_prefetch)")
    X0 = 3.0 + max(tw(r[0], 7.5) for r in four + remote) + 4.0
    num_w = tw("34.7", 7.5)
    room = W - X0 - 2.0 - num_w - 1.0
    BAR, PAIR, PITCH = 6.2, 13.2, 15.4          # a bar; a pair of bars; from one row to the next

    # legend: the two settings, each as a grey and a vermilion swatch (the two families of rows)
    entries = ((ROW_FILL, "prefetchers on (default)"), ({k: lighter(k) for k in ROW_FILL}, "off (needs root)"))
    lx = (W - sum(19.0 + tw(label, 7.5) for _, label in entries) - 10.0) / 2
    for fills, label in entries:
        for i, kind in enumerate(("base", "split")):
            c.rect(lx + i * 8.0, 2.2, 7.5, 5.6, fill=fills[kind][0], stroke=fills[kind][1], sw=0.4)
        lx = c.text(lx + 19.0, 7.6, label)[1] + 10.0

    def panel(y, rows, vals, fmt, scale, avoid=None):
        """The rows of one panel; returns its bottom and the extent of every value label. avoid:
        the x of a reference line that no value label may stand on."""
        labels = []
        for (name, *_, kind), (v_on, v_off) in zip(rows, vals):
            if name in note:
                c.text(X0 - 4.0, y + 5.4, name, anchor="end")
                c.text(X0 - 4.0, y + 13.4, note[name], anchor="end", size=7.5, fill=style.NOTE)
            else:
                c.text(X0 - 4.0, y + PAIR / 2 + 2.6, name, anchor="end")
            for top, v, colours in ((y, v_on, ROW_FILL[kind]), (y + PAIR - BAR, v_off, lighter(kind))):
                text = f"{v:{fmt}}"
                end = X0 + v * scale
                if avoid is not None and end + 1.0 < avoid < end + 2.0 + tw(text, 7.5) + 1.5:
                    # the value would stand on the 100% line: inside the bar's end instead
                    c.rect(X0, top, max(v * scale, 0.7), BAR, fill=colours[0], stroke=colours[1], sw=0.4)
                    labels.append((c.text(end - 2.0, top + BAR / 2 + 0.34 * 7.5, text, size=7.5, anchor="end"), top, top + BAR))
                else:
                    labels.append((value_bar(c, X0, top, BAR, v * scale, colours, text), top, top + BAR))
            y += PITCH
        return y - PITCH + PAIR, labels

    ya = 21.0
    panel_head(c, 0, ya - 3.5, "a", "Four sockets: thousand queries/s")
    end_a, _ = panel(ya, four, va, ".1f", room / max(max(v) for v in va))
    yb = end_a + 17.0
    panel_head(c, 0, yb - 3.5, "b", "Two remote sockets: % of DRAM-only, same prefetcher setting")
    scale_b = room / max(max(v) for v in vb)
    x100 = X0 + 100 * scale_b
    end_b, labels = panel(yb, remote, vb, ".0f", scale_b, avoid=x100)
    # DRAM-only = 100%: dashed, over the bars, broken where a value label stands on it.
    cuts = sorted((top - 0.8, bottom + 0.8) for (x0, x1), top, bottom in labels if x0 - 1.0 < x100 < x1 + 1.0)
    y0 = yb - 1.0
    for top, bottom in cuts + [(end_b + 2.0, None)]:
        c.line(x100, y0, x100, top, stroke=style.INK, sw=0.6, dash="3 2")
        y0 = bottom
    c.text(x100, end_b + 9.8, "100% = DRAM-only", size=7.5, anchor="middle", fill=style.NOTE)
    assert end_b + 11.0 <= H, end_b
    c.save(os.path.join(FIGS, "fig-prefetch.svg"))
    return va, vb


# ---------------------------------------------------------------------------------------------
# Helpers of the tables drawn as figures (fig-ladder, fig-readpath).

def tex_cells(name):
    """{row label: [cells]} of a table that tables.py wrote, without \\textbf and \\quad."""
    out = {}
    with open(os.path.join(TABLES, name)) as f:
        for line in f:
            s = line.strip()
            if s.startswith("%") or "&" not in s or not s.endswith("\\\\"):
                continue
            cells = [re.sub(r"\\textbf\{(.*)\}", r"\1", c.strip()).replace("\\quad", "").strip()
                     for c in s[:-2].split("&")]
            out[cells[0]] = cells[1:]
    return out


# ---------------------------------------------------------------------------------------------
# The ladder (figures/ladder.tex) as a figure. Rows as in tables.ladder(): label, design (None: a
# variant), arm ("tune:" = the queue-tuning part, four sockets only), indented in the table.
LADDER = [
    ("Direct", "direct", "direct", False),
    ("Lookahead", "lookahead", LOOKAHEAD, False),
    ("Delegated (8 workers)", "delegated", DELEGATED, False),
    ("Split, read in pieces", None, "progressive scatter=0 copy=0 window=4", False),
    ("+ one load per line", None, "progressive scatter=0 copy=1 window=4", True),
    ("+ queues of two (Proxenos)", "progressive", "tune:progressive scatter=0 hint=nta window=2", True),
    ("Lines scattered (queues of four)", None, "progressive scatter=12 copy=1 window=4", False),
]


def ladder_values():
    """The ladder's values, rounded as figures/ladder.tex rounds them (lines 0.01, % of DRAM-only 1):
    {label: (lines, {"local"|"four"|"remote": int, None (not run) or "n/a"})}, each checked
    against the table."""
    rows = load("ladder.csv")

    def get(part, arm):
        sel = [r for r in rows if r["part"] == part and r["arm"] == arm and int(r["nprobe"]) == 64]
        return sel[0] if sel else None
    tex = tex_cells("ladder.tex")
    out = {}
    for label, design, arm, _ in LADDER:
        shares, lines = {}, None
        for where, place in (("local", "home"), ("four", "four"), ("remote", "far")):
            if arm.startswith("tune:"):
                part, r = "tune-four-deep100M-100", (get("tune-four-deep100M-100", arm[5:]) if where == "four" else None)
            else:
                part = f"ladder-{place}-deep100M-100"
                r = get(part, arm)
            if r is None:
                shares[where] = "n/a" if design == "delegated" else None
                continue
            ctrl = get(part, "control-72 window=0" if (where == "remote" and design == "delegated") else "control")
            shares[where] = int(f"{100 * float(r['qps']) / float(ctrl['qps']):.0f}")
            if where == "four":
                lines = float(f"{float(r['lines_per_queued']):.2f}")
        cells = [f"{lines:.2f}"] + ["--" if s is None else s if s == "n/a" else str(s) for s in shares.values()]
        assert tex[label] == cells, (label, tex[label], cells)
        out[label] = (lines, shares)
    return out


LADDER_KEY = "+ one load per line"      # the rung the caption is about
# Row names in the figure: the table's, without their parentheses (the caption and the text give
# the worker count and the queue depths), and "Proxenos" for the final rung.
LADDER_NAMES = {"Delegated (8 workers)": "Delegated", "+ queues of two (Proxenos)": "Proxenos",
                "Lines scattered (queues of four)": "Lines scattered"}


def fig_ladder():
    """Figure 8: the read-path ladder (DEEP-100M, top-100, nprobe 64) as two panels of horizontal
    bars that share the rows: (a) expander lines per queued point on four sockets; (b) throughput
    on the two remote sockets as % of DRAM-only. The rows "Split, read in pieces" and "+ one load
    per line" print their values; Proxenos prints its lines and has no bar in (b), where its
    queues of two did not run in this batch."""
    vals = ladder_values()
    # The scattered layout is no rung of the ladder: Figure 10 shows it; ladder_values() still checks it.
    W, H = 240.0, 114.9
    c = Canvas(W, H, "plots.py (fig_ladder)")
    rows = [(LADDER_NAMES.get(label, label), label, design) for label, design, _, _ in LADDER
            if label != "Lines scattered (queues of four)"]
    before, after = "Split, read in pieces", LADDER_KEY
    X0 = 2.0 + max(tw(n, 7.5, bold=d == "progressive") for n, _, d in rows) + 4.0
    gap, right = 11.0, 2.0
    wp = (W - X0 - gap - right) / 2
    xa, xb = X0, X0 + wp + gap
    top, axis_y = 20.0, H - 19.5
    unit = (axis_y - 2.0 - top) / (len(rows) + 0.40)              # one group gap of 0.40 rows
    bar = 0.66 * unit
    ys, y = {}, top
    for i, (_, label, _) in enumerate(rows):
        if i == 3:
            y += 0.40 * unit
        ys[label] = y + (unit - bar) / 2
        y += unit

    # the shaded rung, across the names and both panels
    c.rect(0, ys[after] - (unit - bar) / 2, W, unit, fill="#ECECEC")

    panel_head(c, xa, 7.2, "a", "Lines per queued point")
    c.text(xa, 15.8, "four sockets", size=7.5, fill=style.NOTE)
    panel_head(c, xb, 7.2, "b", "Throughput")
    c.text(xb, 15.8, "two remote sockets", size=7.5, fill=style.NOTE)

    max_lines = max(v[0] for v in vals.values())
    scale_a = wp / 10.0                                            # the axis of (a) ends at 10 lines
    assert max_lines <= 10.0, max_lines
    shown = {after: vals[after][1]["remote"], before: vals[before][1]["remote"]}
    scale_b = (wp - 2.0 - tw(f"{shown[after]}%", 7.5, bold=True) - 0.5) / shown[after]
    x100 = xb + 100 * scale_b

    def fill_of(label, design):
        if design == "progressive" or label == after:
            return ROW_FILL["prox"]
        return ROW_FILL["base"] if design else ROW_FILL["split"]

    cuts = []                                                      # rows whose note stands on the 100% line
    for name, label, design in rows:
        lines, shares = vals[label]
        yy = ys[label]
        c.text(X0 - 4.0, yy + bar / 2 + 0.34 * 7.5, name, anchor="end", bold=design == "progressive")
        colours = fill_of(label, design)
        key = label in (before, after)
        if key or design == "progressive":                         # Proxenos prints its lines too
            value_bar(c, xa, yy, bar, lines * scale_a, colours, f"{lines:.2f}", size=7.5, bold=label == after)
        else:
            c.rect(xa, yy, lines * scale_a, bar, fill=colours[0], stroke=colours[1], sw=0.4)
        v = shares["remote"]
        if not isinstance(v, int):                               # not run on this socket set in this build
            ext = c.text(xb + 3.0, yy + bar / 2 + 0.34 * 7.5, "not run in this batch", size=7.5, fill=style.NOTE,
                         italic=True)
            if ext[0] - 1.0 < x100 < ext[1] + 1.0:
                cuts.append((yy - 0.5, yy + bar + 0.5))
        elif key:
            value_bar(c, xb, yy, bar, v * scale_b, colours, f"{v}%", size=7.5, bold=label == after)
        else:
            c.rect(xb, yy, max(v * scale_b, 0.7), bar, fill=colours[0], stroke=colours[1], sw=0.4)

    # thin axes: the origin of the bars and two or three ticks
    AX = "#4D4D4D"
    for x0, scale, ticks in ((xa, scale_a, (0, 5, 10)), (xb, scale_b, (0, 50, 100))):
        c.line(x0, top - 1.0, x0, axis_y, stroke=AX, sw=0.5)
        c.line(x0, axis_y, x0 + wp, axis_y, stroke=AX, sw=0.5)
        for t in ticks:
            c.line(x0 + t * scale, axis_y, x0 + t * scale, axis_y + 2.0, stroke=AX, sw=0.5)
            c.text(x0 + t * scale, axis_y + 8.8, str(t), size=7.5, anchor="middle")
    # DRAM-only = 100%: dashed, over the bars of (b)
    y0 = top + 0.5
    for a, b in sorted(cuts) + [(axis_y, None)]:
        c.line(x100, y0, x100, a, stroke=style.INK, sw=0.6, dash="3 2")
        y0 = b
    c.text(xb + 50 * scale_b, H - 2.6, "% of DRAM-only", size=7.5, anchor="middle")
    c.text(xa + 5 * scale_a, H - 2.6, "64-byte lines", size=7.5, anchor="middle")
    c.save(os.path.join(FIGS, "fig-ladder.svg"))


# ---------------------------------------------------------------------------------------------
# The read paths (figures/readpath.tex) as a figure. Rows as in tables.readpath(): label, the label
# broken over two lines for the figure, arm, Proxenos.
READPATH = [
    ("Padded, both lines at admission", "Padded, both lines\nat admission",
     "wide-read hint=nta window=2 second_prefetch=admission", False),
    ("Padded, second line after recheck", "Padded, second line\nafter recheck",
     "wide-read hint=nta window=2 second_prefetch=recheck", False),
    ("Split, no pruning, read in pieces", "Split, no pruning,\nread in pieces",
     "progressive scatter=0 copy=0 hint=nta window=2 pruning=off", False),
    ("Split, no pruning, one load per line", "Split, no pruning,\none load per line",
     "progressive scatter=0 hint=nta window=2 pruning=off", False),
    ("+ prefix pruning (Proxenos)", "+ prefix pruning\n(Proxenos)",
     "progressive scatter=0 hint=nta window=2 pruning=on", True),
]
READPATH_SETS = [("deep100M", "DEEP"), ("bigann100M", "BIGANN")]


def readpath_values():
    """The read paths' values, rounded as figures/readpath.tex rounds them (% of DRAM-only 1, lines
    0.1): {label: {(dataset, nprobe): (share, lines)}}, each checked against the table."""
    rows = load("readpath.csv")

    def get(part, arm, n):
        sel = [r for r in rows if r["part"] == part and r["arm"] == arm and int(r["nprobe"]) == n]
        return sel[0] if sel else None
    tex = tex_cells("readpath.tex")
    out = {}
    for label, _, arm, _ in READPATH:
        vals, share_cells, line_cells = {}, [], []
        for ds, _ in READPATH_SETS:
            for n in (16, 64):
                r, c = get(f"wide-far-{ds}-100", arm, n), get(f"wide-far-{ds}-100", "control", n)
                s = int(f"{100 * float(r['qps']) / float(c['qps']):.0f}")
                ln = float(f"{float(r['lines_per_queued']):.1f}")
                vals[(ds, n)] = (s, ln)
                share_cells.append(str(s))
                line_cells.append(f"{ln:.1f}")
        assert tex[label] == share_cells + line_cells, (label, tex[label], share_cells + line_cells)
        out[label] = vals
    return out


def fig_readpath():
    """Figure 9: read paths on the two remote sockets (64 cores) at top-100, x expander lines per
    queued point, y throughput as % of DRAM-only of the same run. Each path is four points
    (DEEP-100M and BIGANN-100M at nprobe 16 and 64); its DEEP-100M point at nprobe 64 is larger,
    black-edged, and joined to the path's name. Squares are padded records, circles the split
    layout; hollow, tinted and full fills tell the variants apart in grey print."""
    vals = readpath_values()
    W, H = 240.0, 131.2
    left, right, top, bottom = 27.0, 4.0, 4.0, 22.0
    fig = plt.figure(figsize=(W / 72, H / 72))
    ax = bp_axes(fig, W, H, left, top, W - left - right, H - top - bottom)
    # A path is told by shape and fill, so that the clusters also separate in grey print: squares
    # for padded records, circles for the split layout; hollow for the first variant of each, then
    # a tint, then the full colour. Names are in a dark ink of their family.
    grey_d, ink_g = "#6F6F6F", "#333333"
    paths = {  # marker, fill, edge of the small points, colour of the name, (x, y) where the name starts
        "Padded, both lines at admission": ("s", "#FFFFFF", grey_d, ink_g, (4.15, 38.0)),
        "Padded, second line after recheck": ("s", grey_d, "#3A3A3A", ink_g, (4.15, 67.0)),
        "Split, no pruning, read in pieces": ("o", "#FFFFFF", style.VER, style.VER_TEXT, (4.75, 17.0)),
        "Split, no pruning, one load per line": ("o", tint(style.VER, 0.45), style.shade(style.VER, 0.25), style.VER_TEXT,
                                                 (4.15, 90.0)),
        "+ prefix pruning (Proxenos)": ("o", style.VER, style.shade(style.VER, 0.30), style.VER_TEXT, (4.15, 124.0)),
    }
    small = {"s": 3.3, "o": 3.8}                          # a square looks larger than a circle of its size
    large = {"s": 4.7, "o": 5.3}
    focus = ("deep100M", 64)
    for label, _, _, prox in READPATH:
        marker, fill, edge, ink, (tx, ty) = paths[label]
        pts = vals[label]
        for key, (share, lines) in pts.items():
            if key != focus:
                ax.plot([lines], [share], linestyle="none", marker=marker, markersize=small[marker], markerfacecolor=fill,
                        markeredgecolor=edge, markeredgewidth=0.7, zorder=4, clip_on=False)
        fs, fl = pts[focus]
        ax.plot([fl], [fs], linestyle="none", marker=marker, markersize=large[marker], markerfacecolor=fill,
                markeredgecolor="black", markeredgewidth=1.0, zorder=6, clip_on=False)
        if fl > tx:                                      # the name stands over this cluster: a short leader up
            ax.plot([fl, fl], [fs + 5.0, ty - 6.0], color="#6F6F6F", linewidth=0.45, zorder=3)
        else:                                            # the name stands right of the cluster
            ax.plot([fl + 0.17, tx - 0.1], [fs, ty], color="#6F6F6F", linewidth=0.45, zorder=3)
        text = rf"$\mathbf{{{fs}\%}}$  {label}"
        end = left + tx * (W - left - right) / 10.5 + text_w(f"{fs}%", style.SMALL, "bold") + \
            text_w(f"  {label}", style.SMALL, "bold" if prox else "normal")
        assert end <= W - 1.0, (label, round(end, 1))
        ax.text(tx, ty, text, color=ink, fontsize=style.SMALL, ha="left", va="center",
                fontweight="bold" if prox else "normal")
    style.dram_line(ax, "y", 100)
    ax.text(10.45, 101.5, "DRAM-only", fontsize=style.SMALL, color=style.NOTE, ha="right", va="bottom")
    # key: what the mark with the black edge and the three small marks of a path are, each line
    # with a circle and a square (the two shapes); both lines start at one x
    unit = (W - left - right) / 10.5                      # bp per line on the x axis
    # the key's marks in a neutral light grey that no path uses (white would read as "hollow")
    KEY_FILL = "#CFCFCF"
    key = (("DEEP-100M, 64 probes (labeled)", 149.5, large, dict(markeredgecolor="black", markeredgewidth=1.0)),
           ("also at 16 probes and on BIGANN-100M", 138.5, small, dict(markeredgecolor=grey_d, markeredgewidth=0.7)))
    kx = 10.45 - max(text_w(t, style.SMALL) for t, *_ in key) / unit
    for t, ky, size, edge in key:
        for marker, dx in (("o", 0.62), ("s", 0.27)):
            ax.plot([kx - dx], [ky], linestyle="none", marker=marker, markersize=size[marker], markerfacecolor=KEY_FILL,
                    clip_on=False, **edge)
        ax.text(kx, ky, t, fontsize=style.SMALL, ha="left", va="center")
    ax.set_xlim(0, 10.5)
    ax.set_ylim(0, 157)
    ax.xaxis.set_major_locator(FixedLocator([0, 2, 4, 6, 8, 10]))
    ax.yaxis.set_major_locator(FixedLocator([0, 50, 100, 150]))
    ax.set_xlabel("Expander lines per queued point", labelpad=2.0)
    ax.set_ylabel("Throughput, % of DRAM-only", labelpad=2.0)
    style.save(fig, os.path.join(FIGS, "fig-readpath.svg"))


# ---------------------------------------------------------------------------------------------
def footprint_gb():
    """Resident GB of BIGANN-1B after loading (residency.csv), rounded to 0.01 GB: the four per-socket
    replicas of the scan data (centroids, 1-bit codes and factors, IDs) and one of them, the
    refinement records of DRAM-only, and the first-line and low-line buffers of the split layout
    with the first lines in DDR5 (run dram_budget, design progressive-prefix-dram)."""
    rows = load("residency.csv")

    def gb(run, design, buffers, copy=None):
        return round(sum(int(r["resident_bytes"]) for r in rows if r["run"] == run and r["dataset"] == "bigann1B"
                         and r["design"] == design and r["buffer"] in buffers
                         and (copy is None or r["copy"] == copy)) / 1e9, 2)
    scan = ("centroids", "batches", "ids")
    out = dict(replicas=gb("footprint", "progressive", scan), replica=gb("footprint", "progressive", scan, "0"),
               records=gb("footprint", "control", ("ex_code",)),
               first=gb("dram_budget", "progressive-prefix-dram", ("prefix",)),
               low=gb("dram_budget", "progressive-prefix-dram", ("low",)))
    assert out["replicas"] == gb("footprint", "control", scan) and out["first"] + out["low"] == out["records"], out
    assert gb("footprint", "progressive", ("prefix",)) == out["first"] and gb("footprint", "progressive", ("low",)) == out["low"]
    return out


def fig_footprint():
    """Figure 11: resident GB of BIGANN-1B, one stacked bar per placement: DRAM-only (records in
    DDR5), the first lines in DDR5 and the low lines on the expander, and Proxenos (both on the
    expander). DDR5 is cool grey, the expander warm."""
    gb = footprint_gb()
    REPLICAS_GB, REPLICA_GB, EXCODES_GB, HALF_GB = gb["replicas"], gb["replica"], gb["records"], gb["first"]
    assert gb["low"] == HALF_GB
    W = 240.0
    ddr5_dram, ddr5_first, ddr5_prox = REPLICAS_GB + EXCODES_GB, REPLICAS_GB + HALF_GB, REPLICAS_GB
    names = ("DRAM-only", "DDR5 first lines", "Proxenos")
    totals = [f"{ddr5_dram:.0f} GB DDR5", f"{ddr5_first:.0f} GB DDR5", f"{ddr5_prox:.0f} GB DDR5"]
    left = 2.0 + max(text_w(names[0]), text_w(names[1]), text_w(names[2], weight="bold"),
                     *(text_w(t, style.TINY) for t in totals)) + 3.5
    right = 8.0
    legend_h, bar_bp, gap_bp, foot = 12.0, 17.0, 3.5, 20.0
    unit = bar_bp + gap_bp
    lo_y, hi_y = -0.5 - 3.0 / unit, len(names) - 0.5 + 3.0 / unit
    ph = (hi_y - lo_y) * unit
    H = legend_h + ph + foot
    fig = plt.figure(figsize=(W / 72, H / 72))
    ax = bp_axes(fig, W, H, left, legend_h, W - left - right, ph)
    ddr5 = style.bar_kw(style.DDR5, edge=style.DDR5_EDGE)
    first = style.bar_kw(style.VER_PALE, edge=style.VER)
    low = style.bar_kw(style.CXL_LOW, edge=tint(style.VER, 0.55))
    rows = [("DRAM-only", [(REPLICAS_GB, ddr5, "per-socket replicas", f"4 × {REPLICA_GB:.0f}"),
                           (EXCODES_GB, ddr5, "refinement records", f"{EXCODES_GB:.0f}")]),
            ("DDR5 first lines", [(REPLICAS_GB, ddr5, "per-socket replicas", f"4 × {REPLICA_GB:.0f}"),
                                  (HALF_GB, ddr5, "first lines", f"{HALF_GB:.0f}"),
                                  (HALF_GB, low, "low lines", f"{HALF_GB:.0f}")]),
            ("Proxenos", [(REPLICAS_GB, ddr5, "per-socket replicas", f"4 × {REPLICA_GB:.0f}"),
                          (HALF_GB, first, "first lines", f"{HALF_GB:.0f}"),
                          (HALF_GB, low, "low lines", f"{HALF_GB:.0f}")])]
    height = bar_bp / unit
    for y, (name, segs) in enumerate(rows):
        x = 0.0
        for v, kw, label, value in segs:
            ax.barh(y, v, left=x, height=height, **kw)
            ax.text(x + v / 2, y, f"{label}\n{value}", ha="center", va="center", fontsize=style.SMALL,
                    linespacing=1.0, zorder=5)
            x += v
    assert all(abs(sum(v for v, *_ in r[1]) - sum(v for v, *_ in rows[0][1])) < 1e-9 for r in rows)
    ax.set_yticks([])
    for y, (name, total) in enumerate(zip(names, totals)):
        ax.annotate(name, xy=(0, y), xytext=(-3.5, 3.6), textcoords="offset points", ha="right", va="center",
                    fontsize=style.SMALL, fontweight="bold" if name == "Proxenos" else "normal", annotation_clip=False)
        ax.annotate(total, xy=(0, y), xytext=(-3.5, -4.4), textcoords="offset points", ha="right", va="center",
                    fontsize=style.TINY, color=style.NOTE, annotation_clip=False)
    ax.set_ylim(hi_y, lo_y)
    ax.set_xlim(0, REPLICAS_GB + EXCODES_GB + 2.0)
    ax.xaxis.set_major_locator(FixedLocator([0, 64, 128, 192, 256]))
    value_axis_x(ax)
    ax.set_xlabel("Resident GB of BIGANN-1B", labelpad=2.0)
    handles = [Patch(**ddr5), Patch(**first)]
    fig.legend(handles, ["DDR5", "CXL expander (node 4)"], loc="upper center", ncol=2,
               bbox_to_anchor=((left + W - right) / 2 / W, 1.0), handlelength=1.4, borderaxespad=0.1,
               columnspacing=1.4)
    style.save(fig, os.path.join(FIGS, "fig-footprint.svg"))


FIGURES = {"main": fig_main, "model": fig_model, "prefix": fig_prefix, "ladder": fig_ladder,
           "readpath": fig_readpath, "prefetch": fig_prefetch, "footprint": fig_footprint}

if __name__ == "__main__":
    style.setup()
    for name in sys.argv[1:] or FIGURES:
        FIGURES[name]()
        print(f"fig-{name}.svg")
