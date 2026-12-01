#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_long_records.sh -- longer records (Figure 5's Wiki-88M and DINO-100M columns, Section 5.3):
# four sockets, top-100 and top-10, 8 to 256 probes (Wiki-88M to 512), records of several lines
# per part with the lines of a part in planes of their own (--prefix-split-lines 1).
#   piece-four-<dataset>-<k>-<arm>  one batch per arm: DRAM-only, Proxenos in DRAM, Direct,
#                                   Lookahead, Delegated with 8 workers, Proxenos
#   lt-four-<dataset>-<k>           DRAM-only and Delegated with 8, 16 and 31 workers in one batch
# ONLY_ENV and DRY_RUN_ENV as in scripts/lib/_batches.sh; the other settings as in scripts/lib/arms.sh.
set -euo pipefail
# shellcheck source=lib/_batches.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_batches.sh"
for k in 100 10; do
  for dataset in dino100M wiki88M; do
    nprobes=8,16,32,64,128,256
    [ "$dataset" != wiki88M ] || nprobes+=,512
    for arm in control dram-progressive direct lookahead delegated-8 progressive; do
      batch "piece-four-$dataset-$k-$arm" 40 TOPKS_ENV="$k" NPROBES_ENV="$nprobes" \
        SET_PREFIX_ENV=main ARMS_ENV="$arm" EXTRA_ENV="--prefix-split-lines 1" \
        -- "$here/arms.sh" "$dataset" four
    done
    batch "lt-four-$dataset-$k" 60 TOPKS_ENV="$k" NPROBES_ENV="$nprobes" SET_PREFIX_ENV=lt \
      ARMS_ENV="control delegated-8 delegated-16 delegated-31" EXTRA_ENV="--prefix-split-lines 1" \
      -- "$here/arms.sh" "$dataset" four
  done
done
