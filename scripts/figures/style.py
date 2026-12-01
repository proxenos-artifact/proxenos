"""Common style of the plots (matplotlib, saved as SVG; make_all.sh makes the PDFs).

Each plot is drawn at its printed width, 240 bp for a column and 504 bp for the text width, and
included without scaling, so the sizes here are the printed ones: 8 pt for axis titles, 7.5 pt for
everything else. Text is set in Linux Libertine (found through kpsewhich) and stays text in the SVG.
Colour is meaning, the same in every figure: Proxenos vermilion, Delegated a muted blue, Lookahead a
muted green, Direct grey; DRAM-only black and dashed, Proxenos in DRAM dark grey and dotted. Where
bytes live: DDR5 cool grey, the CXL expander warm. Baselines are hollow, so figures read in grey.
"""
import subprocess

import matplotlib

matplotlib.use("svg")
import matplotlib.pyplot as plt  # noqa: E402
from matplotlib import font_manager  # noqa: E402


LABEL = 8.0   # axis titles
SMALL = 7.5   # ticks, legends, panel titles, notes
TINY = 7.5    # the smallest text of a plot

INK = "#1A1A1A"                 # text marks, references
GRID = "#DADADA"                # solid hairlines, value axis only
NOTE = "#555555"                # the one note a panel may carry
MUTED = "#8A8A8A"               # secondary labels (padding, unused, n/a)
VER = "#D55E00"                 # Proxenos
VER_TEXT = "#8A3D00"            # vermilion for text: 7.5:1 on white, dark in grey print
BLUE = "#3F6FA6"                # Delegated: a muted steel blue
GREEN = "#4F9D69"               # Lookahead: a muted green
GREY = "#8A8A8A"                # Direct
SLATE = "#55606E"               # long-code datasets in fig-prefix (the path Proxenos does not stage)
VER_PALE = "#F8E5D6"            # Proxenos's first line, as a fill (the diagrams use it too)
G_DARK, G_MID, G_LIGHT, G_PALE = "#4D4D4D", "#8C8C8C", "#C9C9C9", "#E0E0E0"
DDR5 = "#B4BFCC"                # DDR5: darker in grey print (#BD) than both expander tints (#DA, #EF)
DDR5_EDGE = "#6B7785"           # ... and its edge
CXL_FIRST, CXL_LOW = "#F5D3BB", "#FBEDE2"   # bytes on the expander: first lines, low lines
VARIANT = G_MID                 # ablation variants that belong to no design
BASELINE_LW = 0.9               # baselines and references; Proxenos is drawn at PROXENOS_LW
PROXENOS_LW = 1.6
DASH = (0, (3.0, 2.0))          # DRAM-only
DOT = (0, (1.0, 1.2))           # Proxenos in DRAM


def tint(colour, a):
    """colour at opacity a on white, as an opaque hex colour."""
    rgb = [int(colour[i:i + 2], 16) for i in (1, 3, 5)]
    return "#" + "".join(f"{round(255 - a * (255 - v)):02X}" for v in rgb)


def shade(colour, a):
    """colour darkened towards black by a (0: unchanged), for the edge of a tinted bar."""
    rgb = [int(colour[i:i + 2], 16) for i in (1, 3, 5)]
    return "#" + "".join(f"{round(v * (1 - a)):02X}" for v in rgb)


# design -> (label, colour, marker, linestyle)
DESIGNS = {
    "control": ("DRAM-only", "#000000", None, DASH),
    "dram-progressive": ("Proxenos in DRAM", G_DARK, None, DOT),
    "direct": ("Direct", GREY, "D", "-"),
    "lookahead": ("Lookahead", GREEN, "^", "-"),
    "delegated": ("Delegated", BLUE, "s", "-"),
    "progressive": ("Proxenos", VER, "o", "-"),
}

# Text that names a design: a dark shade of its colour (at least 7:1 on white), so that the name
# also reads in grey print; a name never has to be told from another by its colour.
TEXT = {"direct": "#4D4D4D", "lookahead": shade(GREEN, 0.45), "delegated": shade(BLUE, 0.30), "progressive": VER_TEXT}

# Prefix kinds (fig-prefix): the bit planes Proxenos keeps in its first line take its colour; the
# principal components it does not use are grey and dashed, with hollow markers.
PREFIX = {"planes": ("Bit planes", VER, "-"), "pca": ("PCA", G_MID, (0, (3, 1.5)))}

for _name in ("LinLibertine_R.otf", "LinLibertine_RI.otf", "LinLibertine_RB.otf"):
    font_manager.fontManager.addfont(
        subprocess.run(["kpsewhich", _name], capture_output=True, text=True, check=True).stdout.strip())


def setup():
    plt.rcParams.update({
        "font.family": "Linux Libertine O",
        "font.size": LABEL,
        "axes.titlesize": SMALL,
        "axes.labelsize": LABEL,
        "xtick.labelsize": SMALL,
        "ytick.labelsize": SMALL,
        "legend.fontsize": SMALL,
        "mathtext.fontset": "custom",
        "mathtext.rm": "Linux Libertine O",
        "mathtext.it": "Linux Libertine O:italic",
        "mathtext.bf": "Linux Libertine O:bold",
        "mathtext.cal": "Linux Libertine O:italic",
        "mathtext.sf": "Linux Libertine O",
        "text.color": "black",
        "axes.labelcolor": "black",
        "axes.edgecolor": "#4D4D4D",
        "xtick.color": "#4D4D4D",
        "ytick.color": "#4D4D4D",
        "xtick.labelcolor": "black",
        "ytick.labelcolor": "black",
        "axes.linewidth": 0.5,
        "xtick.major.width": 0.5,
        "ytick.major.width": 0.5,
        "xtick.major.size": 2.5,
        "ytick.major.size": 2.5,
        "xtick.minor.visible": False,
        "ytick.minor.visible": False,
        "xtick.major.pad": 2.0,
        "ytick.major.pad": 2.0,
        "axes.labelpad": 2.0,
        "axes.titlepad": 3.0,
        "lines.linewidth": 1.0,
        "lines.markersize": 3.2,
        "lines.markeredgewidth": 0.7,
        "patch.linewidth": 0.5,
        "hatch.linewidth": 0.5,
        "hatch.color": INK,
        "legend.frameon": False,
        "legend.handlelength": 1.6,
        "legend.handletextpad": 0.4,
        "legend.columnspacing": 1.0,
        "legend.labelspacing": 0.25,
        "legend.borderaxespad": 0.2,
        "svg.fonttype": "none",
        "svg.hashsalt": "rabitq-cxl",
        "axes.spines.top": False,
        "axes.spines.right": False,
        "axes.grid": True,
        "axes.grid.axis": "y",
        "axes.axisbelow": True,
        "grid.color": GRID,
        "grid.alpha": 1.0,
        "grid.linewidth": 0.3,
        "grid.linestyle": "-",
        "path.simplify": False,
    })


def line_kw(design, **extra):
    """Line and marker of a design: Proxenos solid, filled and heavier; the others hollow, thinner;
    the references (DRAM-only, Proxenos in DRAM) without markers."""
    label, colour, marker, dash = DESIGNS[design]
    kw = dict(color=colour, marker=marker, linestyle=dash, label=label, clip_on=False)
    if design == "progressive":
        kw.update(linewidth=PROXENOS_LW, markersize=3.6, markerfacecolor=colour, markeredgecolor=colour,
                  markeredgewidth=0.7, zorder=5)
    elif marker is None:
        kw.update(linewidth=BASELINE_LW, zorder=4)
    else:
        kw.update(linewidth=BASELINE_LW, markersize=3.2, markerfacecolor="white", markeredgecolor=colour,
                  markeredgewidth=0.8, zorder=3)
    kw.update(extra)
    return kw


def bar_kw(fill, hatch=None, edge=None, **extra):
    """A bar: its fill and a thin edge in its own hue (edge: the hue; default a darker fill)."""
    kw = dict(facecolor=fill, edgecolor=edge or shade(fill, 0.35), linewidth=0.5, hatch=hatch, zorder=3)
    kw.update(extra)
    return kw


def dram_line(ax, axis="x", value=100):
    """DRAM-only (100% or its own value): black dashed, drawn over the bars."""
    (ax.axvline if axis == "x" else ax.axhline)(value, color="black", linestyle=DASH, linewidth=0.7, zorder=4)


def panel_title(ax, letter, text, x=0.0, y=1.0, pad=3.0):
    """'(a) Short title' over the left edge of an axes (or x, in axes fractions): the letter bold."""
    from matplotlib.transforms import ScaledTranslation
    shift = ScaledTranslation(0, pad / 72, ax.figure.dpi_scale_trans)
    return ax.text(x, y, rf"$\mathbf{{({letter})}}$ {text}", transform=ax.transAxes + shift, ha="left",
                   va="bottom", fontsize=SMALL)


def value_axis_x(ax):
    """Horizontal marks: the grid runs along x, the value axis, only; no left spine or tick marks,
    the row names stand for the axis."""
    ax.grid(True, axis="x")
    ax.grid(False, axis="y")
    ax.spines["left"].set_visible(False)
    ax.tick_params(axis="y", length=0, pad=3)


def save(fig, path):
    fig.savefig(path, format="svg", metadata={"Date": None})
    plt.close(fig)
