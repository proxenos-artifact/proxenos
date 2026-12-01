#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_xy.sh -- Proxenos and its FP32-factor variant (Table 4 and the 16 B variant after it,
# Section 5.5): top-100, 16 and 64 probes, three timed passes of 5,000 queries after three
# untimed ones, per-query results and residency reported. The factors come from
# scripts/build_index.sh <dataset> xy.
#   xy-far-<dataset>        the two remote sockets, DEEP-100M and BIGANN-100M: DRAM-only,
#                           Proxenos and the FP32-factor variant
#   xy-four-bigann100M      the same on four sockets
#   xy16-four-bigann100M-b<i>  four sockets, BIGANN-100M, three batches (XY16_BATCHES_ENV): the
#                           same arms and the variant with two factors as scaled 16-bit floats
# ONLY_ENV and DRY_RUN_ENV as in scripts/lib/_batches.sh; the other settings as in scripts/lib/arms.sh.
set -euo pipefail
# shellcheck source=lib/_batches.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_batches.sh"
common=(TOPKS_ENV=100 NPROBES_ENV=16,64 NQ_ENV=5000 ROUNDS_ENV=3
  EXTRA_ENV="--report-residency 1 --report-per-query 1")
for dataset in deep100M bigann100M; do
  batch "xy-far-$dataset" 30 "${common[@]}" SET_PREFIX_ENV=xy ARMS_ENV="control progressive-on xy" \
    -- "$here/arms.sh" "$dataset" far
done
batch xy-four-bigann100M 30 "${common[@]}" SET_PREFIX_ENV=xy ARMS_ENV="control progressive-on xy" \
  -- "$here/arms.sh" bigann100M four
for ((i = 1; i <= ${XY16_BATCHES_ENV:-3}; i++)); do
  batch "xy16-four-bigann100M-b$i" 40 "${common[@]}" SET_PREFIX_ENV=xy16 \
    ARMS_ENV="control progressive-on xy xy16" -- "$here/arms.sh" bigann100M four
done
