#!/usr/bin/env python3
"""The records and lines per record of remote_lines runs (scripts/run_remote_lines.sh), as CSV.

Usage: summarize_remote_lines.py RUN_DIR [RUN_DIR...] [--out FILE]

One row per process: block, pattern, rep, memory, cpus, threads, issue, depth (chains or queue),
prefetch, load_bytes, work_ns, mrps (million records per second, the median timed round),
req_gbps (the requested lines' bytes per second), cxl_lines_per_rec (llc - dram per record),
dram_lines_per_rec, transferred_gbps (the lines that the memory read served: llc - dram from the
expander, dram from a DDR5 node), chain_ns and round_mrps. Writes --out (default stdout).
"""

import argparse
import csv
import pathlib
import sys

from runs import parse_run

COLUMNS = ("block", "pattern", "rep", "memory", "cpus", "threads", "issue", "depth", "prefetch",
           "load_bytes", "work_ns", "mrps", "req_gbps", "cxl_lines_per_rec", "dram_lines_per_rec",
           "transferred_gbps", "chain_ns", "round_mrps")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("runs", nargs="+", type=pathlib.Path)
    parser.add_argument("--out", type=pathlib.Path)
    args = parser.parse_args()
    out = open(args.out, "w", newline="") if args.out else sys.stdout
    writer = csv.DictWriter(out, fieldnames=COLUMNS)
    writer.writeheader()
    for run in args.runs:
        for header, kv in parse_run(run / "run.txt"):
            if "mrps" not in kv:
                continue
            llc = float(kv.get("llc_per_rec", "nan"))
            dram = float(kv.get("dram_per_rec", "nan"))
            from_dram = kv["memory"].startswith("node") and header["block"] == "ddrfar"
            transferred = dram if from_dram else llc - dram
            mrps = float(kv["mrps"])
            writer.writerow({
                "block": header["block"], "pattern": header["pattern"], "rep": header["rep"],
                "memory": kv["memory"], "cpus": kv["cpus"], "threads": kv["threads"],
                "issue": kv["issue"],
                "depth": kv["chains"] if kv["issue"] == "chain" else kv["queue"],
                "prefetch": kv["prefetch"], "load_bytes": kv["load_bytes"],
                "work_ns": kv["work_ns"], "mrps": kv["mrps"], "req_gbps": kv["req_gbps"],
                "cxl_lines_per_rec": round(llc - dram, 4), "dram_lines_per_rec": dram,
                "transferred_gbps": round(mrps * transferred * 64 / 1e3, 3),
                "chain_ns": kv.get("chain_ns", ""), "round_mrps": kv["round_mrps"],
            })


if __name__ == "__main__":
    main()
