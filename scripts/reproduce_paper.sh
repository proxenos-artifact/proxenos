#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# reproduce_paper.sh [--dry-run] [stage...] -- the paper's pipeline, stage by stage (default: all
# but privileged): datasets, indexes, memory, remote, main, tuning, ablation, recall, kinds,
# footprint, privileged (needs scripts/lib/hwpf.sh installed as root), summarize. Each stage runs
# the scripts the README's figure and table map names. The environment of scripts/lib/_params.sh
# applies, plus DOWNLOAD_ROOT for the datasets. --dry-run prints the commands.
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
dry=0
if [ "${1:-}" = --dry-run ]; then
  dry=1
  shift
fi
stages=("$@")
[ ${#stages[@]} -gt 0 ] || stages=(datasets indexes memory remote main tuning ablation
  recall kinds footprint summarize)

step() {  # command...: run it, or print it with --dry-run
  if [ "$dry" = 1 ]; then echo "$*"; else "$@"; fi
}

summarize() {  # every run directory under RESULT_ROOT
  local status run experiment
  for status in "${RESULT_ROOT:?set RESULT_ROOT}"/*/*/*/status.txt; do
    [ -e "$status" ] || continue
    run=${status%/status.txt}
    experiment=$(basename -- "$(dirname -- "$run")")
    case $experiment in
      latency | bandwidth) step python3 "$here/lib/summarize_characterization.py" "$run" ;;
      far1 | far2 | home | ddrfar)
        step python3 "$here/lib/summarize_remote_lines.py" "$run" --out "$run/remote_lines.csv" ;;
      kinds-*) step python3 "$here/lib/summarize_kinds.py" "$run" --out "$run/kinds.csv" ;;
      *) step python3 "$here/summarize_runs.py" "$run" || echo "not summarized (invalid): $run" ;;
    esac
  done
}

for stage in "${stages[@]}"; do
  echo "## stage $stage"
  case $stage in
    datasets) step "$here/datasets.sh" all ;;
    indexes)
      for dataset in deep100M bigann100M; do
        step "$here/build_index.sh" "$dataset" xy
      done
      for dataset in spacev100M bigann1B dino100M wiki88M; do
        step "$here/build_index.sh" "$dataset"
      done
      step "$here/build_index.sh" dino10M index ;;
    memory)
      step "$here/run_memory.sh" latency
      step "$here/run_memory.sh" bandwidth
      step "$here/run_line_check.sh" ;;
    remote) step "$here/run_remote_lines.sh" ;;
    main)
      step "$here/run_main.sh"
      step "$here/run_long_records.sh" ;;
    tuning) step "$here/run_tuning.sh" ;;
    ablation)
      step "$here/run_ladder.sh"
      step "$here/run_readpath.sh"
      step "$here/run_xy.sh"
      step "$here/run_prefix_probe.sh" ;;
    recall) step "$here/run_perquery.sh" ;;
    kinds) step "$here/run_kinds.sh" main ;;
    footprint)
      step "$here/run_dram_budget.sh"
      step "$here/run_packing.sh" ;;
    privileged)
      step "$here/run_prefetchers_off.sh"
      step "$here/run_kinds.sh" scattered
      step "$here/run_kinds.sh" off ;;
    summarize) summarize ;;
    *) echo "error: unknown stage $stage" >&2; exit 2 ;;
  esac
done
