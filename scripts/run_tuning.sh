#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_tuning.sh -- the baselines' settings and delegation of split records (Sections 5.1 and 5.3):
# four sockets, DEEP-100M and BIGANN-100M, 8, 16 and 64 probes.
#   tune2-four-<dataset>-100  Lookahead with windows 2, 4 and 8 and hints NTA and T0, Delegated
#                             with 8 and 16 workers, DRAM-only and Proxenos, top-100
#   tune3-four-<dataset>-<k>  Delegated with 8, 16, 24 and 31 workers, DRAM-only and Proxenos,
#                             and at top-10 Lookahead with windows 2, 4 and 8 (NTA)
#   dp-four-<dataset>-<k>     split records refined by 16 or 31 home-socket workers
#                             (delegated-progressive) against Proxenos, Delegated and DRAM-only
# ONLY_ENV and DRY_RUN_ENV as in scripts/lib/_batches.sh; the other settings as in scripts/lib/arms.sh.
set -euo pipefail
# shellcheck source=lib/_batches.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_batches.sh"
lookahead="lookahead-2-nta lookahead-4-nta lookahead-8-nta"
for dataset in deep100M bigann100M; do
  batch "tune2-four-$dataset-100" 150 TOPKS_ENV=100 NPROBES_ENV=8,16,64 SET_PREFIX_ENV=tune2 \
    ARMS_ENV="control $lookahead lookahead-2-t0 lookahead-4-t0 lookahead-8-t0 delegated-8 delegated-16 progressive" \
    -- "$here/arms.sh" "$dataset" four
done
for k in 100 10; do
  for dataset in deep100M bigann100M; do
    arms="control delegated-8 delegated-16 delegated-24 delegated-31 progressive"
    [ "$k" != 10 ] || arms="control $lookahead delegated-8 delegated-16 delegated-24 delegated-31 progressive"
    batch "tune3-four-$dataset-$k" 60 TOPKS_ENV="$k" NPROBES_ENV=8,16,64 SET_PREFIX_ENV=tune3 \
      ARMS_ENV="$arms" -- "$here/arms.sh" "$dataset" four
  done
done
for k in 100 10; do
  for dataset in deep100M bigann100M; do
    batch "dp-four-$dataset-$k" 60 TOPKS_ENV="$k" NPROBES_ENV=8,16,64 SET_PREFIX_ENV=dp \
      ARMS_ENV="control delegated-16 delegated-31 delegated-progressive-16 delegated-progressive-31 progressive" \
      -- "$here/arms.sh" "$dataset" four
  done
done
