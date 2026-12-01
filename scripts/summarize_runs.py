#!/usr/bin/env python3
"""Summarize experiment runs: results.csv and tables.md.

Usage: summarize_runs.py RUN_DIR [RUN_DIR...] [--out DIR] [--allow-invalid]

Reads each RUN_DIR/run.txt written by scripts/lib/_runner.sh: a "## key=value ... rep=R start=T"
header before each process's bench lines. Every result line becomes a CSV row carrying the
header's labels. The tables group rows by their labels other than rep and start, one table
per dataset, sockets and k, one row per remaining label set and one column per nprobe: the
median over repetitions of each process's median QPS, its range, and the percentage of the
`control` design where the table has one. They end with p50 / p99 latency at nprobe 64 and
two checks: every arm returned the same checksum per dataset, k, nprobe and query count, and
every buffer of every index line lies wholly on its nodes. Writes into --out, by default the
first RUN_DIR.

Runs that scripts/lib/runs.py finds invalid (its problems()) get no files:
their problems go to stderr and the exit status is 1. --allow-invalid writes results.invalid.csv
and tables.invalid.md instead, each starting with a line that lists the problems; a column whose
arms differ in recall is then headed "recall mixed".
"""

import argparse
import pathlib
import statistics
import sys
from collections import defaultdict

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent / "lib"))
from runs import RUN, check, parse_run, placement, unplaced, write_csv, write_text

FIRST = ("dataset", "sockets", "k", "design")  # label columns that lead the CSV
TABLE = ("dataset", "sockets", "k")  # one table per value of these labels


def result_rows(lines):
    """One row per result line; "_labels" holds its header's labels."""
    rows = []
    for header, fields in lines:
        if "nprobe" in fields:
            labels = {k: v for k, v in header.items() if k not in RUN}
            rows.append({**fields, **header, "_labels": labels})
    return rows


def group(rows):
    """{table labels: {arm labels: {nprobe: [rows]}}}"""
    tables = defaultdict(lambda: defaultdict(lambda: defaultdict(list)))
    for row in rows:
        table = tuple(row["_labels"].get(k, "-") for k in TABLE)
        arm = tuple(sorted((k, v) for k, v in row["_labels"].items() if k not in TABLE))
        tables[table][arm][int(row["nprobe"])].append(row)
    return tables


def median_qps(runs):
    return statistics.median(float(r["qps"]) for r in runs)


def cell(runs, control):
    qps = [float(r["qps"]) for r in runs]
    median = statistics.median(qps)
    text = f"{median / 1e3:.1f} [{min(qps) / 1e3:.1f}-{max(qps) / 1e3:.1f}]"
    if control:
        text += f" {100 * median / median_qps(control):.0f}%"
    return text


def arm_name(arm):
    return " ".join(f"{k}={v}" for k, v in arm) or "-"


def latency_line(arms):
    parts = []
    for arm, by_nprobe in arms.items():
        if 64 in by_nprobe:
            runs = by_nprobe[64]
            p50 = statistics.median(float(r["lat_p50_us"]) for r in runs)
            p99 = statistics.median(float(r["lat_p99_us"]) for r in runs)
            parts.append(f"{arm_name(arm)} {p50:.0f}/{p99:.0f}")
    return "p50/p99 latency at nprobe 64 (us): " + ", ".join(parts) + "\n\n" if parts else "\n"


def recall_heading(arms, nprobe):
    """The arms' recall at nprobe, or "mixed" where they differ (only with --allow-invalid)."""
    recalls = {r["recall"] for by_n in arms.values() for r in by_n.get(nprobe, ())}
    return recalls.pop() if len(recalls) == 1 else "mixed"


def table_text(table, arms):
    nprobes = sorted({n for by_nprobe in arms.values() for n in by_nprobe})
    control = next((by_n for arm, by_n in arms.items() if ("design", "control") in arm), {})
    lines = ["## " + ", ".join(f"{k}={v}" for k, v in zip(TABLE, table)), ""]
    lines.append("QPS (thousands): median [min-max] over repetitions, % of control")
    lines.append("")
    heads = [f"nprobe {n} (recall {recall_heading(arms, n)})" for n in nprobes]
    lines.append("| arm | " + " | ".join(heads) + " |")
    lines.append("| --- |" + " --- |" * len(nprobes))
    for arm, by_n in arms.items():
        cells = [cell(by_n[n], control.get(n)) if n in by_n else "-" for n in nprobes]
        lines.append(f"| {arm_name(arm)} | " + " | ".join(cells) + " |")
    return "\n".join(lines) + "\n\n" + latency_line(arms)


def checksum_text(rows):
    sums = defaultdict(set)
    for row in rows:
        sums[(row["_labels"].get("dataset"), row["k"], row["nprobe"], row["nq"])].add(
            row["checksum"]
        )
    bad = sorted(key for key, values in sums.items() if len(values) > 1)
    text = f"Checksums: {len(sums)} (dataset, k, nprobe, nq) groups, {len(bad)} disagree\n"
    return text + "".join(f"- disagree: {key}\n" for key in bad)


def placement_text(lines):
    """Index-line buffers not wholly on their nodes ("-": left to the memory policy)."""
    checked, bad = 0, []
    for header, fields in lines:
        checked += len(placement(fields))
        bad += [f"- {arm_name(header.items())}: {k}={v}\n" for k, v in unplaced(fields).items()]
    return (
        f"Placement: {checked} buffers checked, {len(bad)} not wholly on their nodes\n"
        + "".join(bad)
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("runs", nargs="+", type=pathlib.Path)
    parser.add_argument("--out", type=pathlib.Path)
    parser.add_argument("--allow-invalid", action="store_true", help="write files marked .invalid")
    args = parser.parse_args()
    invalid = check(args.runs, args.allow_invalid)
    out = args.out or args.runs[0]
    out.mkdir(parents=True, exist_ok=True)
    lines = [line for run in args.runs for line in parse_run(run / "run.txt")]
    rows = result_rows(lines)
    write_csv(out / "results.csv", rows, FIRST, invalid)
    text = "".join(table_text(t, arms) for t, arms in sorted(group(rows).items()))
    text += checksum_text(rows) + placement_text(lines)
    write_text(out / "tables.md", text, invalid)
    print(text, end="")


if __name__ == "__main__":
    main()
