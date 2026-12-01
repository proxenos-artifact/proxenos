#!/usr/bin/env python3
"""Turn measured runs into the CSV files of results/ (results/README.md says which file comes from
which runs). Standard library only.

  collect.py runs OUT.csv [--setting 0x0] [--nprobe N,N] [NAME=]PART ...
      PART is a summary directory of scripts/summarize_runs.py (its results.csv) or that file
      itself; NAME (default: the directory's name) goes into the part column. One row per arm and
      nprobe, with medians over the repetitions: recall, qps, queued points per query, the
      expander's lines per query and per queued point (ctr_llc - ctr_dram: L3 misses of the
      cores minus those that DDR5 serves), the share of the expander's peak line rate, the mean
      QPS of the sockets other than the expander's home (socket 1), and latency percentiles.
      --nprobe keeps only the listed probe counts.
  collect.py kinds OUT.csv SETTING=DIR ...
      DIR holds the request-kind runs of scripts/run_kinds.sh: <dataset>-<design>-total.txt and,
      per kind, <dataset>-<design>-<kind>-{a,b}.txt (offcore responses: any response minus L3
      hits, then L3 misses). One row per dataset and design: expander lines per queued point in
      total and by kind of request.
  collect.py prefix OUT.csv DATASET=FILE ...
      FILE is the output of apps/prefix_probe. One row per prefix kind (bit planes, principal
      components), size, k and nprobe: queued points (admitted), those whose low part is read
      (full), those that enter the running top k (useful).
  collect.py prefix-errors OUT.csv DATASET=FILE ...
      The "errors" lines of prefix_probe: the mean absolute and RMS error of the m-plane estimate.
  collect.py perquery OUT.csv RUN ...
      RUN is a run directory of tiered_ivf_bench with --report-per-query 1 (run.txt). Checks the
      per-query records and compares each arm's first repetition with the full-code reference
      (DRAM-only, or Direct where DRAM-only did not run): queries with the same ordered IDs and
      with different hit counts.
  collect.py residency OUT.csv NAME=RUN ...
      RUN/run.txt of tiered_ivf_bench with --report-residency 1. One row per design, buffer, copy
      and memory node: resident bytes after loading, first repetition of each design.
  collect.py memory OUT.csv CHARACTERIZATION.csv
      The latency (1 GiB pointer chase) and 8-thread sequential bandwidth processes of
      scripts/lib/summarize_characterization.py's characterization.csv, by reading socket and node.
  collect.py copy OUT.csv [--drop COL,COL] [--label COL] [VALUE=]SRC.csv ...
      The rows of the SRC files (same columns) with some columns left out, for the experiments
      whose runs summarize themselves (factor encodings, padded records, packing, E1). With
      --label, column COL of each SRC's rows is set to its VALUE.
"""
import argparse
import csv
import glob
import os
import re
import statistics
import sys
from collections import defaultdict

PEAK = 371e6  # the expander's peak line rate (lines per second), from apps/chase_probe
LABELS = ("workers", "scatter", "copy", "hint", "window", "split", "pruning", "second_prefetch", "ex_node")
RUN_COLUMNS = ("part", "setting", "dataset", "sockets", "k", "arm", "design", "nprobe", "reps", "recall", "qps",
               "queued", "lines_per_query", "lines_per_queued", "peak_share", "other_socket_qps", "lat_p50_us",
               "lat_p99_us")


def write(path, rows, columns=None):
    if not rows:
        sys.exit(f"{path}: no rows")
    with open(path, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(columns or rows[0].keys()), lineterminator="\n")
        w.writeheader()
        w.writerows(rows)
    print(f"{path}: {len(rows)} rows")


def named(args):
    """[NAME=]VALUE arguments as (name, value), the name defaulting to VALUE's base name."""
    for a in args:
        name, sep, value = a.partition("=")
        yield (name, value) if sep else (os.path.basename(os.path.normpath(a)), a)


# --- runs ------------------------------------------------------------------------------------------
def med(rows, key):
    return statistics.median(float(r[key]) for r in rows)


def arm_key(r):
    labels = [f"{label}={r[label]}" for label in LABELS
              if r.get(label) and not (label == "window" and r["design"] in ("control", "direct", "delegated"))]
    return " ".join([r["design"]] + labels)


def runs(out, parts, setting, nprobes=None):
    rows = []
    for part, path in named(parts):
        if os.path.isdir(path):
            path = os.path.join(path, "results.csv")
        groups = defaultdict(list)
        for r in csv.DictReader(open(path)):
            if not nprobes or int(r["nprobe"]) in nprobes:
                groups[(arm_key(r), int(r["nprobe"]))].append(r)
        for (arm, nprobe), rs in sorted(groups.items()):
            r0 = rs[0]
            llc, dram, queued = med(rs, "ctr_llc"), med(rs, "ctr_dram"), med(rs, "queued")
            lines = max(llc - dram, 0.0)
            qps = med(rs, "qps")
            nodes = defaultdict(list)
            for r in rs:
                for item in r["qps_nodes"].split(","):
                    n, v = item.split(":")
                    nodes[n].append(float(v))
            others = [statistics.median(v) for n, v in nodes.items() if n != "1"]
            rows.append(dict(part=part, setting=setting, dataset=r0["dataset"], sockets=r0["sockets"], k=r0["k"],
                             arm=arm, design=r0["design"], nprobe=nprobe, reps=len(rs),
                             recall=f"{med(rs, 'recall'):.4f}", qps=f"{qps:.1f}", queued=f"{queued:.2f}",
                             lines_per_query=f"{lines:.1f}", lines_per_queued=f"{lines / queued if queued else 0:.3f}",
                             peak_share=f"{qps * lines / PEAK:.3f}",
                             other_socket_qps=f"{statistics.mean(others):.1f}" if others else "",
                             lat_p50_us=f"{med(rs, 'lat_p50_us'):.1f}", lat_p99_us=f"{med(rs, 'lat_p99_us'):.1f}"))
    write(out, rows, RUN_COLUMNS)


# --- kinds -----------------------------------------------------------------------------------------
def fields(path):
    if not os.path.exists(path):
        return None
    for line in open(path):
        if line.startswith("nprobe="):
            return dict(t.split("=", 1) for t in line.split())
    return None


def kinds(out, dirs):
    rows = []
    for setting, d in named(dirs):
        for path in sorted(glob.glob(f"{d}/*-total.txt")):
            stem = os.path.basename(path)[:-len("-total.txt")]
            dataset, design = stem.split("-", 1)
            t = fields(path)
            if not t:
                continue
            row = dict(setting=setting, dataset=dataset, design=design, qps=t["qps"],
                       total=f"{(float(t['ctr_llc']) - float(t['ctr_dram'])) / float(t['queued']):.3f}")
            for kind in ("demand", "hwpf_l2", "hwpf_l1", "swpf"):
                a, b = fields(f"{d}/{stem}-{kind}-a.txt"), fields(f"{d}/{stem}-{kind}-b.txt")
                if not (a and b):
                    break
                lines = ((float(a["ctr_any"]) - float(a["ctr_hit"])) / float(a["queued"])
                         - float(b["ctr_miss"]) / float(b["queued"]))
                row[kind] = f"{lines:.3f}"
            else:
                rows.append(row)
    write(out, rows)


# --- prefix_probe ----------------------------------------------------------------------------------
def prefix(out, files, errors):
    rows = []
    for name, path in named(files):
        dim = None
        for line in open(path):
            m = re.match(r"index=.* dim=(\d+) .*padded_dim=(\d+)", line)
            if m:
                dim = int(m.group(2))
            f = dict(t.split("=", 1) for t in line.split() if "=" in t)
            if not errors and line.startswith("k="):
                kind = "planes" if "planes" in f else "pca" if "pca" in f else None
                if kind:
                    rows.append(dict(dataset=name, padded_dim=dim, k=f["k"], nprobe=f["nprobe"], kind=kind,
                                     value=f[kind], admitted=f["admitted"], full=f["full"], useful=f["useful"],
                                     full_share=f["full_share"], recall=f["recall"]))
            if errors and line.startswith("errors "):
                rows.append(dict(dataset=name, padded_dim=dim, planes=f["planes"], own_mean_abs=f["own_mean_abs"],
                                 own_rms=f["own_rms"], reused_mean_abs=f["reused_mean_abs"]))
    write(out, rows)


# --- per-query results -----------------------------------------------------------------------------
PAIR = re.compile(r"(\w+)=(\S+)")
REFERENCE = ("control", "direct")


def read_run(path):
    out = defaultdict(lambda: {"agg": {}, "q": defaultdict(dict), "nq": None})
    problems, header = [], None
    with open(os.path.join(path, "run.txt")) as f:
        for line in f:
            if line.startswith("## "):
                header = dict(PAIR.findall(line))
                continue
            if header is None or "=" not in line:
                continue
            fs = dict(PAIR.findall(line))
            arm = header["design"] + ("-" + header["pruning"] if "pruning" in header else "")
            slot = out[(arm, header["rep"])]
            if "query" in fs and "query_nprobe" in fs:
                n, q = int(fs["query_nprobe"]), int(fs["query"])
                if q in slot["q"][n]:
                    problems.append(f"{path}: query {q} twice at nprobe {n}")
                slot["q"][n][q] = (int(fs["hits"]), fs["id_hash"])
            elif "nprobe" in fs and "recall" in fs:
                slot["agg"][int(fs["nprobe"])] = fs["recall"]
                slot["nq"] = int(fs["nq"])
    return header, out, problems


def perquery(out, run_dirs):
    rows, problems = [], []
    for part, run in named(run_dirs):
        header, arms, found = read_run(run)
        problems += found
        k = int(header["k"])
        names = sorted({a for a, _ in arms})
        ref = next(a for a in names if a in REFERENCE)
        reps = sorted({r for _, r in arms})
        for (arm, rep), slot in arms.items():
            for n, recall in slot["agg"].items():
                got = slot["q"].get(n, {})
                if sorted(got) != list(range(slot["nq"])):
                    problems.append(f"{part} {arm} rep {rep} nprobe {n}: {len(got)} of {slot['nq']} queries")
                    continue
                hits = [h for h, _ in got.values()]
                if min(hits) < 0 or max(hits) > k:
                    problems.append(f"{part} {arm} rep {rep} nprobe {n}: hits outside 0..{k}")
                if f"{sum(hits) / (slot['nq'] * k):.4f}" != recall:
                    problems.append(f"{part} {arm} rep {rep} nprobe {n}: hits disagree with recall={recall}")
        for arm in names:  # the same IDs in every repetition
            for n, first in arms[(arm, reps[0])]["q"].items():
                for rep in reps[1:]:
                    other = arms[(arm, rep)]["q"].get(n, {})
                    if any(other.get(q, (None, None))[1] != v[1] for q, v in first.items()):
                        problems.append(f"{part} {arm} nprobe {n}: IDs differ between repetitions")
        base = arms[(ref, reps[0])]["q"]
        for arm in names:
            if arm == ref:
                continue
            for n in sorted(arms[(arm, reps[0])]["q"]):
                mine, theirs = arms[(arm, reps[0])]["q"][n], base[n]
                diffs = [mine[q][0] - theirs[q][0] for q in theirs]
                rows.append(dict(
                    part=part, dataset=header["dataset"], k=k, nprobe=n, arm=arm, reference=ref, nq=len(theirs),
                    same_ids=sum(1 for q in theirs if mine[q][1] == theirs[q][1]),
                    hits_differ=sum(1 for d in diffs if d != 0), fewer=sum(1 for d in diffs if d < 0),
                    more=sum(1 for d in diffs if d > 0), hit_sum_diff=sum(diffs), min_diff=min(diffs),
                    max_diff=max(diffs), recall=arms[(arm, reps[0])]["agg"][n],
                    reference_recall=arms[(ref, reps[0])]["agg"][n]))
    for p in problems:
        print("problem:", p, file=sys.stderr)
    write(out, rows)
    return 1 if problems else 0


# --- residency -------------------------------------------------------------------------------------
def residency(out, run_dirs):
    rows = []
    for name, run in named(run_dirs):
        seen, design = set(), None
        for line in open(os.path.join(run, "run.txt"), errors="replace"):
            if line.startswith("## "):
                header = dict(PAIR.findall(line))
                design = header["design"] if header["design"] not in seen else None
                continue
            m = re.match(r"resident phase=loaded buffer=(\w+) copy=(\d+) .*node_bytes=(\S+)", line)
            if m and design and m.group(1) != "total":
                for item in m.group(3).split(","):
                    if item != "none":
                        node, size = item.split(":")
                        rows.append(dict(run=name, dataset=header["dataset"], design=design, buffer=m.group(1),
                                         copy=m.group(2), node=node, resident_bytes=size))
            if m and design and m.group(1) == "total":
                seen.add(design)
                design = None
    write(out, rows)


# --- memory characterization -----------------------------------------------------------------------
def memory(out, path):
    rows = []
    for r in csv.DictReader(open(path)):
        if r["access"] == "" and r["mib"] == "1024":
            rows.append(dict(test="latency", socket=r["socket"], node=r["node"], rep=r["rep"], ns=r["ns"], gbps=""))
        elif r["access"] == "sequential" and r["threads"] == "8":
            rows.append(dict(test="bandwidth", socket=r["socket"], node=r["node"], rep=r["rep"], ns="", gbps=r["gbps"]))
    write(out, rows)


def copy(out, sources, drop, label):
    rows, columns = [], None
    for src in sources:
        value, sep, path = src.partition("=") if label else ("", "", src)
        with open(path if sep else src) as f:
            reader = csv.DictReader(line for line in f if not line.startswith("#"))
            columns = columns or [c for c in reader.fieldnames if c not in drop]
            for r in reader:
                if sep:
                    r[label] = value
                rows.append({c: r[c] for c in columns})
    write(out, rows, columns)


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("runs")
    s.add_argument("out")
    s.add_argument("--setting", default="0x0")
    s.add_argument("--nprobe", default="")
    s.add_argument("parts", nargs="+")
    for name in ("kinds", "prefix", "prefix-errors", "perquery", "residency"):
        s = sub.add_parser(name)
        s.add_argument("out")
        s.add_argument("inputs", nargs="+")
    s = sub.add_parser("memory")
    s.add_argument("out")
    s.add_argument("characterization")
    s = sub.add_parser("copy")
    s.add_argument("out")
    s.add_argument("sources", nargs="+")
    s.add_argument("--drop", default="")
    s.add_argument("--label", default="")
    a = p.parse_args()
    if a.cmd == "runs":
        runs(a.out, a.parts, a.setting, {int(n) for n in a.nprobe.split(",") if n})
    elif a.cmd == "kinds":
        kinds(a.out, a.inputs)
    elif a.cmd in ("prefix", "prefix-errors"):
        prefix(a.out, a.inputs, a.cmd == "prefix-errors")
    elif a.cmd == "perquery":
        return perquery(a.out, a.inputs)
    elif a.cmd == "residency":
        residency(a.out, a.inputs)
    elif a.cmd == "memory":
        memory(a.out, a.characterization)
    else:
        copy(a.out, a.sources, set(filter(None, a.drop.split(","))), a.label)
    return 0


if __name__ == "__main__":
    sys.exit(main())
