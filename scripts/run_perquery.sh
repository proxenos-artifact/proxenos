#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_perquery.sh -- result agreement per query (Section 5.2): four sockets, one timed pass and
# no untimed one, every query's hit count and ordered-ID hash (--report-per-query 1).
#   pq-four-<dataset>-<k>        DRAM-only (Direct on BIGANN-1B) against Proxenos, 8 to 256
#                                probes (SPACEV-100M to 512)
#   pq-four-<dataset>-100-off    DRAM-only and Proxenos with prefix pruning on and off, 16 probes
# ONLY_ENV and DRY_RUN_ENV as in scripts/lib/_batches.sh; the other settings as in scripts/lib/arms.sh.
set -euo pipefail
# shellcheck source=lib/_batches.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_batches.sh"
common=(ROUNDS_ENV=1 WARMUP_ENV=0 SET_PREFIX_ENV=pq EXTRA_ENV="--report-per-query 1")
for k in 10 100; do
  for dataset in deep100M bigann100M spacev100M bigann1B; do
    reference=control
    [ "$dataset" != bigann1B ] || reference=direct
    batch "pq-four-$dataset-$k" 40 "${common[@]}" TOPKS_ENV="$k" NPROBES_ENV="$(grid "$dataset")" \
      ARMS_ENV="$reference progressive-on" -- "$here/arms.sh" "$dataset" four
  done
done
for dataset in deep100M bigann100M; do
  batch "pq-four-$dataset-100-off" 40 "${common[@]}" TOPKS_ENV=100 NPROBES_ENV=16 \
    ARMS_ENV="control progressive-on progressive-off" -- "$here/arms.sh" "$dataset" four
done
