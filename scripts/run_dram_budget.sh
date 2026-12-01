#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_dram_budget.sh -- resident memory and the DRAM budget (Figure 11, Section 5.7): four
# sockets, every process reporting where its buffers reside (--report-residency 1).
#   resid-four-bigann1B-100   DRAM-only with the records in DDR5 node 2 against Proxenos with
#                             all records on CXL, top-100, 8 and 16 probes (needs 128 GB free on
#                             node 2)
#   budget-four-<dataset>-<k> DRAM-only, Proxenos in DRAM, Proxenos on CXL and Proxenos with
#                             only its first lines in DRAM_NODE, DEEP-100M and BIGANN-1B,
#                             top-100 and top-10, 8 to 256 probes
# ONLY_ENV and DRY_RUN_ENV as in scripts/lib/_batches.sh; the other settings as in scripts/lib/arms.sh.
set -euo pipefail
# shellcheck source=lib/_batches.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_batches.sh"
batch resid-four-bigann1B-100 60 TOPKS_ENV=100 NPROBES_ENV=8,16 SET_PREFIX_ENV=resid \
  ARMS_ENV="control-node2 progressive-on" EXTRA_ENV="--report-residency 1" \
  -- "$here/arms.sh" bigann1B four
for k in 100 10; do
  for dataset in bigann1B deep100M; do
    minutes=90
    [ "$dataset" != bigann1B ] || minutes=120
    batch "budget-four-$dataset-$k" "$minutes" TOPKS_ENV="$k" NPROBES_ENV=8,16,32,64,128,256 \
      SET_PREFIX_ENV=budget ARMS_ENV="control dram-progressive progressive progressive-prefix-dram" \
      EXTRA_ENV="--report-residency 1" -- "$here/arms.sh" "$dataset" four
  done
done
