# Proxenos: Cache-Line-Aware Refinement for Quantized Vector Search on Multi-Socket CXL Servers

This repository holds the code, scripts and measured data of the PVLDB paper of the same name.
Proxenos is the design; the code builds a library called `rabitq_cxl` (CMake project `RaBitQ-CXL`).

## TL;DR

IVF-RaBitQ refines its surviving candidates with long codes that take half of an index's DRAM.
Proxenos keeps these refinement records on a CXL memory expander and reads them one 64-byte
cache line at a time:

- **Split record.** The first line of a record holds the high-order bit planes of every
  coordinate and the 16 bytes of per-vector constants that refinement needs. They give a lower
  bound on the candidate's distance that alone discards most candidates; the second line, with
  the remaining bit planes, is read only for the survivors.
- **Read path.** Each line is read with one 64-byte load after a non-temporal prefetch from a
  queue of two, and the second line is requested only after the first line's test. No
  privileged processor setting is needed.
- **Results** on a four-socket Sapphire Rapids server with one 128 GiB CXL expander:

| Measure | Proxenos |
| --- | --- |
| Expander lines per queued candidate, DEEP-100M | 1.66 (full-record read paths: 3.88–9.23) |
| Top-100 throughput against the fastest of three CXL read paths, four datasets | 1.23–2.32× (1.81× geometric mean) |
| Top-10 throughput, the same comparison | 1.24× geometric mean |
| Top-100 throughput against the same read path with the records in DRAM | 35–99% (88–99% on BIGANN-1B) |
| DDR5 freed on BIGANN-1B | 128 GB of 256 GB |

Proxenos returns the same results with its records on CXL as in DRAM; 99.8% of queries return
the same IDs in the same order as refinement with the full record.

## Quick start

These steps need no CXL hardware.

```sh
scripts/build_all.sh            # build (Release, -march=native) into build/ and run the tests
python3 scripts/claims.py       # recompute the paper's headline numbers from results/
scripts/figures/make_all.sh     # redraw every figure and table into figures/
```

`build_all.sh` runs `cmake -DRABITQ_CXL_BUILD_APPS=ON -DRABITQ_CXL_BUILD_TESTS=ON`. CMake fetches
[RaBitQ-Library](https://github.com/VectorDB-NTU/RaBitQ-Library) v0.7.0; to build offline, set
`RABITQLIB_DIR_ENV` to a local checkout. Build on the machine that runs the code.

## Requirements

| Component | Needed for | Tested |
| --- | --- | --- |
| Linux x86-64 with NUMA; a C++17 compiler with OpenMP, CMake ≥ 3.20, Git, Python 3 | build, tests, `claims.py` | Ubuntu 24.04, GCC 11.5, CMake 3.28, Python 3.12 |
| A multi-socket server with a CXL Type-3 expander as a CPU-less NUMA node (system RAM) | the experiments | 4 × Xeon Gold 6448H (32 cores each), 504 GiB DDR5 per socket, a 128 GiB Micron expander on socket 1 (node 4) |
| `numactl`, `sysstat`, `perf`, `curl`; `perf_event_open` for the own process | experiments, line counts, downloads | |
| root, once (`scripts/lib/hwpf.sh` writes MSR 0x1A4) | only the prefetcher-off runs of Figure 10 | |
| matplotlib 3.10, fontTools, TeX's Libertine, Inconsolata and Libertinus Math fonts, `rsvg-convert`, `pdffonts` | `make_all.sh` | |

## Reproduce each figure and table

[CLAIMS.md](CLAIMS.md) lists each claim with its data and check, and
[results/README.md](results/README.md) explains every data file.

| Paper | Data (`results/`) | Experiment (`scripts/`) |
| --- | --- | --- |
| Figure 1 | `request_kinds.csv`, `ladder.csv` | `run_kinds.sh main`, `run_ladder.sh` |
| Table 1 | `memory.csv` | `run_memory.sh latency`, `run_memory.sh bandwidth` |
| Figures 2–4 | diagrams | |
| Table 2 | `data/datasets.txt` | `build_index.sh` |
| Table 3, Figures 5 and 6 | `main.csv` | `run_main.sh`, `run_long_records.sh` |
| Figure 7 | `prefix.csv`, `prefix_errors.csv` | `run_prefix_probe.sh` |
| Figure 8 | `ladder.csv` | `run_ladder.sh` |
| Table 4 | `xy.csv`, `factor16.csv` | `run_xy.sh` |
| Figure 9 | `readpath.csv` | `run_readpath.sh` |
| Figure 10 | `ladder.csv`, `prefetchers_off.csv` | `run_ladder.sh`, `run_prefetchers_off.sh` (root) |
| Figure 11 | `residency.csv`, `dram_budget.csv` | `run_dram_budget.sh` |
| Text of §2.3 and §5 | the other files | `run_remote_lines.sh`, `run_line_check.sh`, `run_tuning.sh`, `run_perquery.sh`, `run_packing.sh` |

## Repository map

```
src/rabitq_cxl/   the library: placement on NUMA nodes, the read paths, split records
apps/             tiered_ivf_bench (search), cluster_vectors, build_ivf_index, build_prefix_codes,
                  build_xy_factors (index building), prefix_probe, chase_probe, mem_bench,
                  remote_lines (measurement)
scripts/          the entry points: datasets.sh, build_index.sh, run_*.sh, reproduce_paper.sh,
                  measure.sh, summarize_runs.py, collect.py, claims.py
  lib/            what the entry points share: _params.sh, _runner.sh, arms.sh, the summaries
  data/           downloads and format tools
  figures/        the paper's figures and tables from results/
results/          the measured data (CSV)
figures/          the figures as PDF
tests/            C++ (Catch2), Python and shell tests, run by CTest
data/             datasets.txt
```

`tiered_ivf_bench --modes` names the read paths: `inline` is `DRAM-only` (records in DDR5) or
`Direct` (records on the expander), `lookahead` is `Lookahead`, `delegated` is `Delegated`, and
`progressive` is Proxenos (or `Proxenos in DRAM`). `scripts/lib/arms.sh` lists each design's
options.

## Reproduction pipeline

The experiments need the CXL server; `scripts/reproduce_paper.sh [--dry-run]` runs (or prints)
every step:

1. **Configure.** Export `DATA_ROOT`, `INDEX_ROOT`, `RESULT_ROOT` and `DOWNLOAD_ROOT`, and copy
   `scripts/machine.example.sh` to `local/machine.sh`. It names each socket's cores, the expander's
   node and its home socket's node.
2. **Datasets.** `scripts/datasets.sh all`.
3. **Indexes.** `scripts/build_index.sh <dataset>` (add `xy` on DEEP-100M and BIGANN-100M for
   Table 4): clustering, IVF-RaBitQ index and split records.
4. **Experiments.** The `run_*.sh` of the table above. `DRY_RUN_ENV=1` prints a script's
   commands and `ONLY_ENV=<regex>` selects its batches.
5. **Summaries.** `scripts/summarize_runs.py RUN_DIR...`, then `scripts/collect.py` into
   `results/`.
6. **Figures.** `scripts/figures/make_all.sh`.

Every experiment runs through `scripts/measure.sh`. It waits until the machine is quiet, holds a
machine-wide lock, and checks the pointer-chase latency to DDR5 and to the expander before and
after the command. It also records any other work that ran during the command. `summarize_runs.py`
leaves out runs whose check drifted or that other work disturbed. The designs of a batch take
turns on the same cores, three processes each in alternating order.

## Datasets

| Dataset | Dim. | Base vectors | Record bytes (B = 8) | Split lines |
| --- | --- | --- | --- | --- |
| DEEP-100M | 96 | 100M | 92 | 1 + 1 |
| SPACEV-100M | 100 (padded to 128) | 100M | 120 | 1 + 1 |
| BIGANN-100M | 128 | 100M | 120 | 1 + 1 |
| BIGANN-1B | 128 | 1B | 120 | 1 + 1 |
| Wiki-88M | 768 | 87.6M | 680 | 4 + 8 |
| DINO-100M | 1,024 | 100M | 904 | 5 + 10 |

[data/datasets.txt](data/datasets.txt) gives sources and licenses; DINO-10M, the first 10M
vectors of DINO-100M, serves only Figure 7's prefix errors.

## Notes on the platform

- The expander is system RAM on node 4. The page cache can occupy part of it, so free it before
  a run that places 128 GB there.
- Remote sockets reach the expander through socket 1, and their reads fall from about 15 GB/s
  to 0.7–3.2 GB/s when many requests are in flight (`results/remote_lines.csv`).
- Line counts are estimates: the core's L3 misses minus the lines DDR5 serves
  (`scripts/run_line_check.sh` checks them).

## Citation

```bibtex
@article{proxenos2027,
  title   = {Proxenos: Cache-Line-Aware Refinement for Quantized Vector Search on Multi-Socket {CXL} Servers},
  author  = {Pang, Shangzhi and Wang, Yongfeng and Rao, Yizhuo and Wang, Junyue and Chen, Zhiguang and Lu, Yutong},
  journal = {Proceedings of the VLDB Endowment},
  year    = {2027}
}
```

See also [CITATION.cff](CITATION.cff). License: [Apache 2.0](LICENSE).
