#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_prefetchers_off.sh -- the batches of Figure 10 and Section 5.6 with all four hardware
# prefetchers disabled (MSR 0x1A4 = 0xf, through scripts/lib/with_hwpf.sh; needs scripts/lib/hwpf.sh
# installed as root): DRAM-only, Direct, Lookahead, Delegated with 8 workers, Proxenos in DRAM
# (queues of four) and the scattered variant (queues of four, slots over strides of 2^12),
# top-100 (and top-10 on DEEP-100M four), 16 to 128 probes, one untimed pass.
#   pfoff-four-<dataset>-<k>   four sockets
#   pfoff-far-deep100M-100     the two remote sockets, with DRAM-only also on Delegated's 72 cores
# The default-setting bars of Figure 10 come from run_ladder.sh. ONLY_ENV and DRY_RUN_ENV as in
# scripts/lib/_batches.sh; the other settings as in scripts/lib/arms.sh.
set -euo pipefail
# shellcheck source=lib/_batches.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_batches.sh"
arms="control direct lookahead delegated-8 progressive:12:nta:4 dram-progressive:0:nta:4"
common=(TOPKS_ENV=100 NPROBES_ENV=16,32,64,128 WARMUP_ENV=1 SET_PREFIX_ENV=pfoff
  WRAP_ENV="$here/with_hwpf.sh 0xf")
for spec in "deep100M 100" "bigann100M 100" "deep100M 10"; do
  read -r dataset k <<< "$spec"
  batch "pfoff-four-$dataset-$k" 60 "${common[@]}" TOPKS_ENV="$k" ARMS_ENV="$arms" \
    -- "$here/arms.sh" "$dataset" four
done
batch pfoff-far-deep100M-100 60 "${common[@]}" ARMS_ENV="control control-72 ${arms#control }" \
  -- "$here/arms.sh" deep100M far
