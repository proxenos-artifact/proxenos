# Measured results

The paper's figures, tables and text numbers come from these files, measured on the server of
Table 1. `scripts/figures/make_all.sh` draws the figures and tables from them, and
`scripts/claims.py` checks the headline numbers. `scripts/collect.py` builds each file from the
runs of its script (in `scripts/`).

| File | In the paper | Script (batches) |
|---|---|---|
| `memory.csv` | Table 1 | `run_memory.sh` |
| `line_check.csv` | §5.1, the check of the line counts | `run_line_check.sh` |
| `remote_lines.csv` | §2.3, remote reads by access pattern | `run_remote_lines.sh` |
| `request_kinds.csv` | Figure 1(a); §5.6 | `run_kinds.sh` |
| `main.csv` | Figures 5 and 6; Table 3; §2.3; §5.2–5.4 (`main-`, `deleg-`, `piece-` and `longdeleg-` parts) | `run_main.sh`, `run_long_records.sh` |
| `tuning.csv` | §5.1–5.3: Lookahead settings (`baseline-`), Delegated workers (`workers-`), split records delegated (`splitdeleg-`) | `run_tuning.sh` |
| `perquery.csv` | §5.2, result agreement | `run_perquery.sh` |
| `ladder.csv` | Figures 1(b), 8 and 10; §5.3, §5.5 (`ladder-`, `tune-`, `sockets-` parts) | `run_ladder.sh` |
| `readpath.csv` | Figure 9 (`wide-far-` parts); §5.2, §5.5 (`pruning-four-` parts: pruning on and off, padded records, Lookahead) | `run_readpath.sh` |
| `padded.csv` | §5.2, padded records on four sockets | `run_readpath.sh` (`wide-four-*`) |
| `prefix.csv`, `prefix_errors.csv` | Figure 7; §5.5 | `run_prefix_probe.sh` |
| `xy.csv`, `factor16.csv` | Table 4 and the 16 B variant after it | `run_xy.sh` |
| `prefetchers_off.csv` | Figure 10; §5.6 | `run_prefetchers_off.sh` (root) |
| `residency.csv`, `dram_budget.csv` | Figure 11; §5.7 | `run_dram_budget.sh` |
| `packing.csv` | §5.7, packed low codes | `run_packing.sh` |
| `ssd.csv` | §5.1, RaBitQ-SSD with our clusters | the public RaBitQ-SSD code |

Six part names differ from the batch names of the scripts: `baseline` is `tune2`, `workers`
`tune3`, `splitdeleg` `dp`, `longdeleg` `lt`, `sockets` `q2` and `pruning` `ctrl`
(`collect.py`'s `NAME=DIR` arguments set a part's name).

## Search runs

`main`, `tuning`, `ladder`, `readpath`, `prefetchers_off` and `dram_budget` have one row per arm
and `nprobe`, with medians over the processes (`reps`, usually three):

| Column | Meaning |
|---|---|
| `part` | the batch, `<kind>-<socket set>-<dataset>-<k>`; its arms ran in turn on the same cores |
| `setting` | hardware prefetchers: `0x0` all on (the default), `0xf` all four off (MSR 0x1A4) |
| `sockets` | `four` (127 cores), `home` (31 cores of socket 1, the local socket), `far` (64 cores of remote sockets 0 and 2) |
| `arm`, `design` | the read path and its settings: `control` is DRAM-only, `dram-progressive` Proxenos in DRAM, `direct`, `lookahead` and `delegated` the full-record CXL read paths, `progressive` Proxenos (`scatter=0 hint=nta window=2`), `wide-read` padded records read like Proxenos |
| `recall`, `qps` | recall@k and queries per second |
| `queued` | queued points per query |
| `lines_per_query`, `lines_per_queued` | estimated expander lines: L3 misses minus the lines DDR5 serves |
| `peak_share` | `qps × lines_per_query` over the expander's peak of 371M lines/s |
| `other_socket_qps` | mean QPS of each socket other than socket 1 |
| `lat_p50_us`, `lat_p99_us` | per-query latency under full load |

For example: `scripts/collect.py runs results/main.csv RUNS/summary/main-four-*`.

## Other files

- `memory.csv`: per process, `latency` (`ns`, one core, a 1 GiB pointer chase) or `bandwidth`
  (`gbps`, eight threads, sequential) from `socket` to `node` (4 is the expander).
- `line_check.csv`: chase_probe under `perf stat` from CPU 36 (socket 1) and CPU 4 (socket 0) over
  node 1 and node 4: ns per load, the two counters and their difference.
- `remote_lines.csv`: random 128-byte records; `block` (readers and memory), the access pattern,
  `work_ns`, million records per second (`mrps`), GB/s moved and lines per record.
- `request_kinds.csv`: lines per queued point on the local socket by request type (`demand`,
  `swpf`, `hwpf_l2`, `hwpf_l1`).
- `perquery.csv`: per arm, the queries whose ordered IDs equal the full-record reference
  (`same_ids`) and the change in true neighbours found where they differ.
- `prefix.csv`: queued points whose low part is read (`full_share`) for `value` bit planes or PCA
  dimensions; `prefix_errors.csv`: the error of the m-plane distance estimate.
- `xy.csv`, `factor16.csv`: Proxenos (`compact`) against the FP32-factor variant (`xy`) and its
  16 B version (`xy16`), per process or as medians and ranges.
- `padded.csv`: medians and ranges over processes of QPS and lines per queued point.
- `residency.csv`: resident bytes per design, buffer and memory node after loading.
- `packing.csv`: Proxenos with low codes aligned (`aligned`) or packed (`dense`).
- `ssd.csv`: recall and QPS of RaBitQ-SSD on one NVMe drive, DRAM-only and Lookahead on the
  same 31 cores.

A few text numbers come from the run logs only: the QPS spread across processes (§5.1) and the
54-coordinate prefix (§5.5).
