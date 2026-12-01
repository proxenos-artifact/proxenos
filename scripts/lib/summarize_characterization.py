#!/usr/bin/env python3
"""Summarize the memory runs of scripts/run_memory.sh: characterization.csv and table1.md.

Usage: summarize_characterization.py RUN_DIR [RUN_DIR...] [--out DIR] [--allow-invalid]

Reads each RUN_DIR/run.txt: per process a "## key=value ... rep=R start=T" header and a line of
chase_probe (latency) or mem_bench (bandwidth), which becomes a CSV row carrying the header's
labels. table1.md has a section per access (chase_probe's latency, mem_bench's sequential reads)
and a table per value of their other labels (threads), with a row per socket and a column per
node; a cell reads median [min-max] over processes of each process's ns or gbps (its rounds'
median), each with one decimal from 10 up and two below. Sections end with the THP check: the
lines whose buffer was not wholly on its node (sampled pages off it or, on older lines, on_node
below 1.000) in huge pages (thp below 0.99, or "-", unknown). Writes into --out, by default the
first RUN_DIR.

Runs that scripts/lib/runs.py finds invalid (its problems()), which includes every
line that fails the THP check, get no files: their problems go to stderr and the exit status is
1. --allow-invalid writes every file with .invalid before its extension instead, each starting
with a line that lists the problems.
"""

import argparse
import pathlib
import statistics
from collections import defaultdict

from runs import RUN, check, parse_run, placement, unplaced, write_csv, write_text

FIRST = ("socket", "node", "threads")  # leading CSV labels
SECTIONS = (  # of table1.md: title, unit, measure, mem_bench's access ("-": chase_probe)
    ("Latency", "ns per load", "ns", "-"),
    ("Sequential bandwidth", "GB/s", "gbps", "sequential"),
)
AXES = ("socket", "node")  # the rows and columns of a table1.md table


def labelled_rows(lines):
    """One row per line whose header has labels; "_labels" holds them."""
    rows = []
    for header, fields in lines:
        labels = {k: v for k, v in header.items() if k not in RUN}
        if labels:
            rows.append({**fields, **header, "_labels": labels})
    return rows


def cell(values):
    stats = (statistics.median(values), min(values), max(values))
    median, low, high = (f"{v:.1f}" if v >= 10 else f"{v:.2f}" for v in stats)
    return f"{median} [{low}-{high}]"


def label_text(labels, skip=()):
    return " ".join(f"{k}={v}" for k, v in labels.items() if k not in skip)


def table_text(corner, cells, column):
    """{row name: {column value: [values]}} as a markdown table, columns in numeric order."""
    columns = sorted({c for by_column in cells.values() for c in by_column}, key=int)
    lines = [[corner] + [f"{column} {c}" for c in columns], ["---"] * (len(columns) + 1)]
    for name, by_column in cells.items():
        lines.append([name] + [cell(by_column[c]) if c in by_column else "-" for c in columns])
    return "".join("| " + " | ".join(line) + " |\n" for line in lines) + "\n"


def matrices(rows, measure):
    """{labels other than AXES: {"socket S": {node: [measure]}}}"""
    tables = defaultdict(lambda: defaultdict(lambda: defaultdict(list)))
    for row in rows:
        socket = f"socket {row['socket']}"
        tables[label_text(row["_labels"], AXES)][socket][row["node"]].append(float(row[measure]))
    return tables


def check_text(rows, pages="in huge pages"):
    bad = [row for row in rows if unplaced(row)]
    text = f"THP check: {len(rows)} buffers, {len(bad)} not wholly on their node {pages}\n"
    for row in bad:
        values = label_text({**placement(row), "thp": row.get("thp", "-")})
        text += f"- {label_text(row['_labels'])} rep={row['rep']}: {values}\n"
    return text + "\n"


def section_text(rows, title, unit, measure, access):
    rows = [row for row in rows if "socket" in row and row.get("access", "-") == access]
    if not rows:
        return ""
    text = f"## {title}\n\n{unit}: median [min-max] over processes\n\n"
    text += "".join(table_text(t, cells, "node") for t, cells in matrices(rows, measure).items())
    return text + check_text(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("runs", nargs="+", type=pathlib.Path)
    parser.add_argument("--out", type=pathlib.Path)
    parser.add_argument("--allow-invalid", action="store_true", help="write files marked .invalid")
    args = parser.parse_args()
    invalid = check(args.runs, args.allow_invalid)
    out = args.out or args.runs[0]
    out.mkdir(parents=True, exist_ok=True)
    rows = labelled_rows([line for run in args.runs for line in parse_run(run / "run.txt")])
    write_csv(out / "characterization.csv", rows, FIRST, invalid)
    text = "".join(section_text(rows, *section) for section in SECTIONS)
    write_text(out / "table1.md", text, invalid)
    print(text, end="")


if __name__ == "__main__":
    main()
