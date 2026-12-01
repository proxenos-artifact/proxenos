#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_main.sh -- the main comparison (Figures 5 and 6, Table 3, Sections 5.2 and 5.4): on all four
# sockets (127 cores), DEEP-100M, BIGANN-100M, SPACEV-100M and BIGANN-1B, top-100 and top-10,
# 8 to 256 probes (SPACEV-100M to 512), three processes per arm.
#   main-four-<dataset>-<k>   DRAM-only, Proxenos in DRAM, Direct, Lookahead, Delegated with 8
#                             workers and Proxenos in one batch
#   deleg-four-<dataset>-<k>  Delegated with 31 workers, and with 16 at top-10, in a batch of
#                             their own; the paper keeps the fastest Delegated at every point
# DRAM-only on BIGANN-1B needs 128 GB free on DRAM_NODE. ONLY_ENV and DRY_RUN_ENV as in
# scripts/lib/_batches.sh; the other settings as in scripts/lib/arms.sh.
set -euo pipefail
# shellcheck source=lib/_batches.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_batches.sh"
for k in 100 10; do
  for dataset in deep100M bigann100M spacev100M bigann1B; do
    minutes=120
    [ "$dataset" != bigann1B ] || minutes=180
    batch "main-four-$dataset-$k" "$minutes" TOPKS_ENV="$k" NPROBES_ENV="$(grid "$dataset")" \
      SET_PREFIX_ENV=main ARMS_ENV="control dram-progressive direct lookahead delegated-8 progressive" \
      -- "$here/arms.sh" "$dataset" four
    delegated=delegated-31
    [ "$k" != 10 ] || delegated="delegated-16 delegated-31"
    [ "$dataset" = bigann1B ] || minutes=60
    batch "deleg-four-$dataset-$k" "$minutes" TOPKS_ENV="$k" NPROBES_ENV="$(grid "$dataset")" \
      SET_PREFIX_ENV=deleg ARMS_ENV="$delegated" -- "$here/arms.sh" "$dataset" four
  done
done
