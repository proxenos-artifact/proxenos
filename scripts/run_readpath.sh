#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_readpath.sh -- read paths of padded and split records (Figure 9, Sections 1, 5.1 and 5.5),
# top-100, every process reporting where its buffers reside (--report-residency 1).
#   wide-far-<dataset>-100   the two remote sockets, 16 and 64 probes: DRAM-only; padded records
#                            with both lines prefetched at admission or the second after the
#                            1-bit recheck; split records with pruning off and on, each read with
#                            whole-line loads or field by field (copy0)
#   ctrl-four-<dataset>-<k>  four sockets, 8, 16, 64 and 256 probes: DRAM-only, Lookahead with
#                            windows 2 and 4, padded records, split records with pruning off and on
#   wide-four-<group>-<dataset>  four sockets, Proxenos against padded records with the deferred
#                            second prefetch (and DRAM-only, Proxenos in DRAM, Lookahead): 16 and
#                            64 probes (primary) and 32, 128 and 256 (extended), with per-query results
# ONLY_ENV and DRY_RUN_ENV as in scripts/lib/_batches.sh; the other settings as in scripts/lib/arms.sh.
set -euo pipefail
# shellcheck source=lib/_batches.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_batches.sh"
for dataset in deep100M bigann100M; do
  batch "wide-far-$dataset-100" 60 TOPKS_ENV=100 NPROBES_ENV=16,64 SET_PREFIX_ENV=wide \
    ARMS_ENV="control wide-read wide-read-deferred progressive-off progressive-on progressive-off-copy0 progressive-on-copy0" \
    EXTRA_ENV="--report-residency 1" -- "$here/arms.sh" "$dataset" far
done
for k in 100 10; do
  for dataset in deep100M bigann100M; do
    batch "ctrl-four-$dataset-$k" 60 TOPKS_ENV="$k" NPROBES_ENV=8,16,64,256 SET_PREFIX_ENV=ctrl \
      ARMS_ENV="control lookahead-2-nta lookahead-4-nta wide-read progressive-on progressive-off" \
      EXTRA_ENV="--report-residency 1" -- "$here/arms.sh" "$dataset" four
  done
done
for spec in "primary deep100M 16,64" "primary bigann100M 16,64" "extended deep100M 32,128,256" \
  "extended bigann100M 32,128,256" "primary spacev100M 16,64"; do
  read -r group dataset nprobes <<< "$spec"
  batch "wide-four-$group-$dataset" 45 TOPKS_ENV=100 NPROBES_ENV="$nprobes" SET_PREFIX_ENV=wide \
    ARMS_ENV="control dram-progressive wide-read wide-read-deferred progressive-on lookahead" \
    EXTRA_ENV="--report-residency 1 --report-per-query 1" -- "$here/arms.sh" "$dataset" four
done
