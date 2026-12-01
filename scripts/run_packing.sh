#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_packing.sh -- Proxenos with its low codes packed one after another (Section 5.7):
# DEEP-100M, top-100, 16 and 64 probes, three timed passes of 5,000 queries after three untimed
# ones, per-query results and residency reported, on four sockets and on the two remote
# sockets: DRAM-only, Proxenos, and Proxenos with packed low codes.
# ONLY_ENV and DRY_RUN_ENV as in scripts/lib/_batches.sh; the other settings as in scripts/lib/arms.sh.
set -euo pipefail
# shellcheck source=lib/_batches.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_batches.sh"
common=(TOPKS_ENV=100 NPROBES_ENV=16,64 NQ_ENV=5000 ROUNDS_ENV=3 SET_PREFIX_ENV=packing
  ARMS_ENV="control progressive-on packed" EXTRA_ENV="--report-residency 1 --report-per-query 1")
for set in four far; do
  batch "packing-$set-deep100M" 45 "${common[@]}" -- "$here/arms.sh" deep100M "$set"
done
