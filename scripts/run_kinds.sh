#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_kinds.sh [main|scattered|off] -- the expander's lines per queued point by kind of request
# (Figure 1(a) and the footnote of Section 5.6): Direct, Lookahead and the split records on the
# expander's home socket (31 cores), DEEP-100M and BIGANN-100M, top-100, 16 probes, 20 timed
# passes of 5,000 queries, one process per arm. Each design runs once with the usual counters
# (llc and dram: the lines the expander served) and, per kind of request, twice more: any
# response and L3 hits, then L3 misses (and any response again); a kind's lines from the
# expander are any response minus L3 hits minus L3 misses. The kinds are demand loads, L2 and
# L1D hardware prefetches and software prefetches (the offcore-response request bits).
#   main       Proxenos (queues of two, slots in position order), prefetchers as they are
#   scattered  the scattered variant (queues of four, slots over strides of 2^12)
#   off        the scattered variant with all four hardware prefetchers disabled
#              (scripts/lib/with_hwpf.sh; needs scripts/lib/hwpf.sh installed as root)
# Runs into $RESULT_ROOT/<dataset>/kinds-<setting>-home/; scripts/lib/summarize_kinds.py tabulates them.
# DRY_RUN_ENV=1 prints the arms instead of running them.
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=lib/_params.sh
source "$here/lib/_params.sh"
# shellcheck source=lib/_runner.sh
source "$here/lib/_runner.sh"
setting=${1:-main}
progressive=progressive wrap=
case $setting in
  main) ;;
  scattered) progressive=progressive:12:nta:4 ;;
  off) progressive=progressive:12:nta:4 wrap="$here/lib/with_hwpf.sh 0xf" ;;
  *) die "usage: $0 [main|scattered|off]" ;;
esac
export REPS_ENV=${REPS_ENV:-1} MINUTES_ENV=${MINUTES_ENV:-40}
groups=("total llc=412e,dram=12a:3f3fc04477")
for kind in demand:0001 hwpf_l2:0010 hwpf_l1:0400 swpf:4000; do
  bits=${kind#*:}
  groups+=("${kind%:*}-a any=12a:1$bits,hit=12b:3f803c$bits")
  groups+=("${kind%:*}-b any=12a:1$bits,miss=12b:3fbfc0$bits")
done
for dataset in deep100M bigann100M; do
  derive_params "$dataset"
  if [ "${DRY_RUN_ENV:-0}" != 1 ]; then
    for file in "$INDEX" "$PREFIX"; do
      [ -e "$file" ] || die "no $file: run scripts/build_index.sh and scripts/build_index.sh"
    done
  fi
  arms_file=$(mktemp)
  for design in direct lookahead "$progressive"; do
    for group in "${groups[@]}"; do
      DRY_RUN_ENV=1 TOPKS_ENV=100 NPROBES_ENV=16 NQ_ENV=5000 ROUNDS_ENV=20 WARMUP_ENV=1 \
        ARMS_ENV="$design" COUNTERS_ENV="${group#* }" LABEL_ENV="counters=${group%% *}" \
        WRAP_ENV="$wrap" "$here/lib/arms.sh" "$dataset" home
    done
  done > "$arms_file"
  status=0
  run_experiment "$dataset" "kinds-$setting-home" "$arms_file" "$(dataset_meta)" || status=$?
  rm -f "$arms_file"
  [ "$status" = 0 ] || exit "$status"
done
