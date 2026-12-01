#!/usr/bin/env python3
"""Recompute the paper's headline numbers from results/*.csv and print each next to the value the
paper states (CLAIMS.md lists the claims). Standard library only.

Usage: scripts/claims.py [RESULTS_DIR]   (default: results/ of this repository)
Exits with status 1 if a recomputed value differs from the paper's.
"""
import csv
import math
import pathlib
import statistics
import sys
from collections import defaultdict

RESULTS = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else \
    pathlib.Path(__file__).resolve().parent.parent / "results"
PROXENOS = "progressive scatter=0 hint=nta window=2"
IN_DRAM = "dram-progressive scatter=0 hint=nta window=2"
LOOKAHEAD = "lookahead hint=nta window=4"
DATASETS = ("deep100M", "bigann100M", "spacev100M", "bigann1B")
HOME, CXL = 1, 4  # the expander's home socket and its memory node
failed = []


def load(name):
    with open(RESULTS / name) as f:
        return list(csv.DictReader(f))


def check(claim, value, paper):
    ok = value == paper
    if not ok:
        failed.append(claim)
    print(f"{'ok  ' if ok else 'DIFF'} {claim}: {value} (paper: {paper})")


def span(values, fmt="{:.2f}"):
    return f"{fmt.format(min(values))}-{fmt.format(max(values))}"


def geomean(values):
    return math.exp(sum(math.log(v) for v in values) / len(values))


# Table 1: medians over processes, then ranges over socket-node pairs.
cells = defaultdict(list)
for r in load("memory.csv"):
    socket, node = int(r["socket"]), int(r["node"])
    kind = ("local DDR5" if socket == node else "remote DDR5") if node != CXL else \
        ("local CXL" if socket == HOME else "remote CXL")
    value = float(r["ns"] or r["gbps"])
    cells[(r["test"], kind, socket, node)].append(value)
table = defaultdict(list)
for (test, kind, _, _), values in cells.items():
    table[(test, kind)].append(statistics.median(values))
lat = {k: v for (t, k), v in table.items() if t == "latency"}
bw = {k: v for (t, k), v in table.items() if t == "bandwidth"}
check("Table 1, CXL latency over local DDR5",
      f"{min(lat['local CXL']) / max(lat['local DDR5']):.1f}-"
      f"{max(lat['remote CXL']) / min(lat['local DDR5']):.1f}x", "1.9-3.6x")
check("Table 1, CXL bandwidth under a fifth of local DDR5",
      max(bw["local CXL"] + bw["remote CXL"]) < min(bw["local DDR5"]) / 5, True)

# Section 2.3: remote reads of the expander by access pattern (E1).
top = defaultdict(float)
for r in load("remote_lines.csv"):
    top[r["block"]] = max(top[r["block"]], float(r["transferred_gbps"]))
remote = (top["far1"], top["far2"])
check("Section 2.3, remote sockets reading the expander, highest GB/s of one and of two sockets",
      f"{math.floor(min(remote))}-{math.ceil(max(remote))}", "14-15")
check("Section 2.3, local socket from the expander and remote socket from DDR5, highest GB/s",
      f"{top['home']:.1f}, {top['ddrfar']:.1f}", "23.6, 31.8")

# Figures 1 and 8: lines per queued point and remote throughput on DEEP-100M, top-100, nprobe 64.
ladder = load("ladder.csv")


def ladder_row(part, arm):
    return next(r for r in ladder if r["part"] == part and r["arm"] == arm and r["nprobe"] == "64")


four = "ladder-four-deep100M-100"
check("Figure 8, full-record read paths, lines per queued point on four sockets",
      span([float(ladder_row(four, a)["lines_per_queued"]) for a in
            ("direct", LOOKAHEAD, "delegated workers=8")]), "3.88-9.23")
check("Figure 8, Proxenos (queues of two), lines per queued point on four sockets",
      f"{float(ladder_row('tune-four-deep100M-100', PROXENOS)['lines_per_queued']):.2f}", "1.66")
far = "ladder-far-deep100M-100"
dram = float(ladder_row(far, "control")["qps"])
check("Figure 8, Direct and Lookahead on remote sockets against DRAM-only",
      f"{float(ladder_row(far, 'direct')['qps']) / dram:.0%}, "
      f"{float(ladder_row(far, LOOKAHEAD)['qps']) / dram:.0%}", "3%, 5%")

# Figure 7: the first line's bound alone (m = 4 planes) on DEEP-100M, top-100, nprobe 64.
prefix = next(r for r in load("prefix.csv") if r["dataset"] == "deep100M" and r["k"] == "100"
              and r["nprobe"] == "64" and r["kind"] == "planes" and r["value"] == "4")
check("Figure 7, queued points discarded after the first line, DEEP-100M",
      f"{1 - float(prefix['full_share']):.0%}", "87%")

# Figure 5: Proxenos over the fastest CXL baseline (Delegated at its fastest of 8, 16 and 31
# workers) and over Proxenos in DRAM, at every nprobe from 16, on four sockets.
main = load("main.csv")


def series(part, arm):
    return {int(r["nprobe"]): float(r["qps"]) for r in main
            if r["part"] == part and r["arm"] == arm and int(r["nprobe"]) >= 16}


for k in ("100", "10"):
    speedups, in_dram, billion = [], [], []
    for ds in DATASETS:
        part = f"main-four-{ds}-{k}"
        delegated = defaultdict(float)
        for p, arm in [(part, "delegated workers=8")] + \
                [(f"deleg-four-{ds}-{k}", f"delegated workers={w}") for w in (16, 31)]:
            for n, q in series(p, arm).items():
                delegated[n] = max(delegated[n], q)
        direct, lookahead = series(part, "direct"), series(part, LOOKAHEAD)
        ours, dram_ours = series(part, PROXENOS), series(part, IN_DRAM)
        for n, q in ours.items():
            speedups.append(q / max(direct[n], lookahead[n], delegated[n]))
            in_dram.append(q / dram_ours[n])
            if ds == "bigann1B":
                billion.append(q / dram_ours[n])
    if k == "100":
        check("Figure 5, top-100 speedup over the fastest CXL baseline", span(speedups), "1.23-2.32")
        check("Figure 5, top-100 speedup, geometric mean", f"{geomean(speedups):.2f}", "1.81")
        check("Figure 5, top-100 throughput relative to Proxenos in DRAM",
              span(in_dram, "{:.0%}"), "35%-99%")
        check("Figure 5, the same on BIGANN-1B", span(billion, "{:.0%}"), "88%-99%")
        check("Figure 5, operating points per k", len(speedups), 38)
    else:
        check("Figure 5, top-10 speedup, geometric mean", f"{geomean(speedups):.2f}", "1.24")

# Section 5.2: queries with the same ordered IDs as refinement with the full record.
pq = [r for r in load("perquery.csv") if r["arm"].startswith("progressive") and
      not r["part"].endswith("-off")]
same = sum(int(r["same_ids"]) for r in pq) / sum(int(r["nq"]) for r in pq)
check("Section 5.2, queries with the same IDs in the same order", f"{same:.1%}", "99.8%")

# Figure 11: BIGANN-1B's DDR5 with the records in DDR5 and on the expander.
ddr5 = defaultdict(int)
for r in load("residency.csv"):
    if r["run"] == "footprint" and int(r["node"]) != CXL:
        ddr5[r["design"]] += int(r["resident_bytes"])
check("Figure 11, BIGANN-1B DDR5 with the records in DDR5 and on CXL (GB)",
      f"{ddr5['control'] / 1e9:.0f}, {ddr5['progressive'] / 1e9:.0f}", "256, 128")

print(f"\n{len(failed)} of the claims differ" if failed else "\nevery value matches the paper")
sys.exit(1 if failed else 0)
