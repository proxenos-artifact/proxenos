#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_ladder.sh -- the design steps and Proxenos's settings (Figure 8, Figure 1(b), Section 5.5),
# DEEP-100M and BIGANN-100M, top-100.
#   ladder-<set>-<dataset>-100  on the home socket (31 cores), four sockets (127) and the two
#       remote sockets (64; 72 with Delegated's workers): DRAM-only, Direct, Lookahead,
#       Delegated with 8 workers (not on home), and the split records with queues of four and
#       PREFETCHNTA, step by step: each line's fields read separately (copy0), one 64-byte load
#       a line, and slots scattered over strides of 2^12 (the scattered variant), which is also
#       run in DRAM; 16 to 128 probes, one untimed pass
#   tune-four-<dataset>-100     queue depth (2, 4, 8), prefetch hint (NTA, T0) and slot scatter
#       (0, 2^12, 2^16, 2^20) of the split records on four sockets; 16 to 128 probes
#   q2-<set>-deep100M-100       DRAM-only and Proxenos (queues of two) on the home socket alone
#       and on the two remote sockets alone, 8 to 128 probes
# ONLY_ENV and DRY_RUN_ENV as in scripts/lib/_batches.sh; the other settings as in scripts/lib/arms.sh.
set -euo pipefail
# shellcheck source=lib/_batches.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_batches.sh"
baselines="dram-progressive:12:nta:4 direct lookahead"
steps="progressive:0:nta:4:copy0 progressive:0:nta:4 progressive:12:nta:4"
for set in four home far; do
  case $set in
    four) arms="control $baselines delegated-8 $steps" minutes=60 ;;
    home) arms="control $baselines $steps" minutes=45 ;;
    far) arms="control control-72 $baselines delegated-8 $steps" minutes=60 ;;
  esac
  for dataset in deep100M bigann100M; do
    batch "ladder-$set-$dataset-100" "$minutes" TOPKS_ENV=100 NPROBES_ENV=16,32,64,128 \
      WARMUP_ENV=1 SET_PREFIX_ENV=ladder ARMS_ENV="$arms" -- "$here/arms.sh" "$dataset" "$set"
  done
done
for dataset in deep100M bigann100M; do
  batch "tune-four-$dataset-100" 60 TOPKS_ENV=100 NPROBES_ENV=16,32,64,128 WARMUP_ENV=1 \
    SET_PREFIX_ENV=tune ARMS_ENV="control dram-progressive:0:nta:4 delegated-8 progressive:0:nta:4
    progressive:12:nta:4 progressive:16:nta:4 progressive:20:nta:4 progressive:0:t0:4
    progressive:12:t0:4 progressive:0:nta:2 progressive:0:nta:8" -- "$here/arms.sh" "$dataset" four
done
for set in home far; do
  batch "q2-$set-deep100M-100" 60 TOPKS_ENV=100 NPROBES_ENV=8,16,32,64,128 SET_PREFIX_ENV=q2 \
    ARMS_ENV="control progressive" -- "$here/arms.sh" deep100M "$set"
done
