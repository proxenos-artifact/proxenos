#!/usr/bin/env python3
"""The expander's lines per queued point by kind of request, from runs of scripts/run_kinds.sh.

Usage: summarize_kinds.py RUN_DIR [RUN_DIR...] [--setting NAME] [--out FILE]

Per dataset and design (the header's labels other than counters=): QPS of the counters=total
process, and per queued point the lines from the expander in total (ctr_llc - ctr_dram) and by
kind (any response minus L3 hits, from the <kind>-a process, minus L3 misses, from the <kind>-b
process). Writes CSV rows setting,dataset,design,qps,total,demand,hwpf_l2,hwpf_l1,swpf to --out
(default stdout); the setting column is --setting (default the run directory's experiment name).
"""

import argparse
import csv
import pathlib
import sys

from runs import RUN, parse_run

KINDS = ("demand", "hwpf_l2", "hwpf_l1", "swpf")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("runs", nargs="+", type=pathlib.Path)
    parser.add_argument("--setting")
    parser.add_argument("--out", type=pathlib.Path)
    args = parser.parse_args()
    lines = {}  # (setting, dataset, design) -> {counters group: result fields}
    for run in args.runs:
        setting = args.setting or run.parent.name
        for header, fields in parse_run(run / "run.txt"):
            if "nprobe" not in fields:
                continue
            labels = {k: v for k, v in header.items() if k not in RUN and k != "counters"}
            design = " ".join(f"{k}={v}" for k, v in labels.items() if k not in ("dataset", "sockets", "k"))
            lines.setdefault((setting, labels["dataset"], design), {})[header["counters"]] = fields
    out = open(args.out, "w", newline="") if args.out else sys.stdout
    writer = csv.writer(out)
    writer.writerow(("setting", "dataset", "design", "qps", "total", *KINDS))
    for (setting, dataset, design), groups in lines.items():
        total = groups.get("total")
        if not total:
            continue
        queued = float(total["queued"])
        cells = []
        for kind in KINDS:
            a, b = groups.get(f"{kind}-a"), groups.get(f"{kind}-b")
            if a and b:
                value = (float(a["ctr_any"]) - float(a["ctr_hit"])) / float(a["queued"])
                value -= float(b["ctr_miss"]) / float(b["queued"])
                cells.append(f"{value:.2f}")
            else:
                cells.append("")
        lines_total = (float(total["ctr_llc"]) - float(total["ctr_dram"])) / queued
        writer.writerow((setting, dataset, design, total["qps"], f"{lines_total:.2f}", *cells))


if __name__ == "__main__":
    main()
