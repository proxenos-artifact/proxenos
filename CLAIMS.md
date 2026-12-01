# Claims and verification

Each claim of the paper, the measured data behind it, and how to check it.

- **Recompute.** `scripts/claims.py` recomputes the numbers marked ✓ from `results/` and compares
  them with the paper (CTest runs it as `claims`). `scripts/figures/make_all.sh` redraws every
  figure and table from the same files, writing the tables and `model_summary.txt` named below
  into `figures/`, and asserts the ranges printed in Figure 5.
- **Measure again.** Run the experiment named in the last column on the CXL server
  ([README](README.md#reproduction-pipeline)).

| # | Claim | Paper | Data | Check | Experiment |
| --- | --- | --- | --- | --- | --- |
| 1 | A CXL read takes 1.9–3.6× the latency of local DDR5, and the expander streams under a fifth of local DDR5's bandwidth | Table 1 | `memory.csv` | ✓ | `run_memory.sh latency`, `bandwidth` |
| 2 | Remote sockets read at most 14–15 GB/s of two-line records from the expander, one socket as much as two; the local socket reaches 23.6 GB/s and a remote socket reading DDR5 31.8 GB/s | §2.3 | `remote_lines.csv` | ✓ | `run_remote_lines.sh` |
| 3 | Remote reads with many requests in flight drop to 0.7–3.2 GB/s; the local socket and remote DDR5 do not drop | §2.3 | `remote_lines.csv` | by inspection (`block`, `pattern`, `transferred_gbps`) | `run_remote_lines.sh` |
| 4 | The line estimate (L3 misses minus DDR5 reads) is within four lines of zero over 141 M loads on DDR5 and within 4% of the loads on CXL | §5.1 | `line_check.csv` | by inspection | `run_line_check.sh` |
| 5 | On DEEP-100M, the full-record read paths transfer 3.88–9.23 lines per queued point and Proxenos 1.66 | §1, Figures 1 and 8 | `ladder.csv`, `request_kinds.csv` | ✓ | `run_ladder.sh`, `run_kinds.sh main` |
| 6 | On the remote sockets, `Direct` and `Lookahead` fall to 3% and 5% of `DRAM-only` | §1, Figure 8 | `ladder.csv` | ✓ | `run_ladder.sh` |
| 7 | The first line's bound alone discards 87% of the queued points on DEEP-100M (top-100, 64 probes) | §1, Figure 7 | `prefix.csv` | ✓ | `run_prefix_probe.sh` |
| 8 | At top-100, Proxenos delivers 1.23–2.32× the throughput of the fastest of the three CXL read paths at each setting, 1.81× in geometric mean, over four datasets and 38 settings; 1.24× at top-10 | §5.2, Figure 5 | `main.csv` | ✓ | `run_main.sh` |
| 9 | With its records on CXL, Proxenos keeps 35–99% of its top-100 throughput in DRAM, 88–99% on BIGANN-1B | §5.2, Figure 5 | `main.csv` | ✓ | `run_main.sh` |
| 10 | 99.8% of queries return the same IDs in the same order as refinement with the full record | §5.2 | `perquery.csv` | ✓ | `run_perquery.sh` |
| 11 | Proxenos returns the same results with its records on CXL as in DRAM, at all 76 settings of Figure 5 | §4, §5.2 | the `checksum` key that `tiered_ivf_bench` prints at each `nprobe` (not kept in `results/`) | equal checksums of `progressive` and `dram-progressive` in a rerun | `run_main.sh` |
| 12 | The throughput that the line model implies lies within 10% of the measurement at 92% of Proxenos's 76 settings (median ratio 1.01), but at 24% of `Direct`'s and 13% of `Lookahead`'s | §5.2, Figure 6 | `main.csv` | `figures/model_summary.txt` | `run_main.sh` |
| 13 | Reading a split record's fields separately pulls 5.30 lines per queued point and reaches 4% of `DRAM-only` on remote sockets; one 64-byte load per line brings this to 1.68 lines and 134% | §5.5, Figure 8 | `ladder.csv` | `figures/ladder.tex` | `run_ladder.sh` |
| 14 | At 128 dimensions, Proxenos reads 11–13% fewer lines per queued point than its FP32-factor variant, and the two prune almost the same points | §5.5, Table 4 | `xy.csv`, `factor16.csv` | `figures/xy.tex` | `run_xy.sh` |
| 15 | On two remote sockets, moving the second prefetch of padded records after the 1-bit recheck raises DEEP-100M throughput at 64 probes from 23% to 79% of `DRAM-only`; pruning lifts split records from 97% to 144% | §5.5, Figure 9 | `readpath.csv` | `figures/readpath.tex` | `run_readpath.sh` |
| 16 | Disabling the hardware prefetchers speeds up the full-record read paths but `Direct` still transfers 5.96 lines per two-line record, and `DRAM-only` loses up to 35% | §5.6, Figure 10 | `ladder.csv`, `prefetchers_off.csv` | Figure 10 | `run_ladder.sh`, `run_prefetchers_off.sh` (root) |
| 17 | On BIGANN-1B, records on CXL free 128 GB of the index's 256 GB of DDR5; with only the first lines in DDR5 (192 GB), Proxenos reaches 98–100% of the top-100 throughput of `Proxenos in DRAM` | §5.7, Figure 11 | `residency.csv`, `dram_budget.csv` | ✓ (DDR5) | `run_dram_budget.sh` |
| 18 | On Wiki-88M and DINO-100M, delegation to eight local workers delivers at least 96% of `DRAM-only` at top-10 and at least 81% at top-100 | §5.3 | `main.csv` (`piece-` and `longdeleg-` parts) | Figure 5's data | `run_long_records.sh` |

The RaBitQ-SSD comparison in Section 5.1 (`ssd.csv`) ran the public RaBitQ-SSD code and is not
reproduced by these scripts.
