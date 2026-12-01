#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_prefix_probe.sh -- the offline prefix replay (Figure 7, Section 5.5): prefix_probe searches
# 1,000 queries with the rule of the m-plane first line (m = 0 to 6) and counts per query the
# queued points, those that still need the low part, and those that enter the result; it reads
# each point's vector from the base file for the prefix factors. A count, not a timing: it needs
# no quiet machine and no measurement lock.
#   planes  DEEP-100M, BIGANN-100M, Wiki-88M, DINO-100M: top-10 and top-100, 16 and 64 probes;
#           on DEEP-100M and BIGANN-100M also the control that keeps 11, 24 or 54 exact principal-
#           component coordinates (--pca-dims)
#   errors  the m-plane estimate's error against the exact distance (--errors 1): DEEP-100M and
#           BIGANN-100M at top-100 and 16 probes; DINO-10M at top-10 and top-100, 16 to 128 probes
#   dims    DEEP-100M and BIGANN-100M, 300 queries: the control that keeps the full code of the
#           first 54 or 73 rotated coordinates and only the signs of the others (--dims)
# Writes $RESULT_ROOT/<dataset>/prefix-probe/<name>.txt (and .err); an existing file is kept.
# THREADS_ENV (32) threads; DRY_RUN_ENV=1 prints the commands instead.
set -euo pipefail
# shellcheck source=lib/_params.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_params.sh"

probe() {  # dataset name options...
  local dataset=$1 name=$2 out
  shift 2
  derive_params "$dataset"
  local -a command=("$BIN_DIR/prefix_probe" --index "$INDEX" --base "$BASE" --queries "$QUERY"
    --gt "$GT" --threads "${THREADS_ENV:-32}" "$@")
  if [ "${DRY_RUN_ENV:-0}" = 1 ]; then
    echo "dataset=$dataset probe=$name | ${command[*]}"
    return
  fi
  require_root RESULT_ROOT
  out=$RESULT_ROOT/$dataset/prefix-probe/$name
  if [ -s "$out.txt" ]; then
    echo "exists: $out.txt"
    return
  fi
  mkdir -p "${out%/*}"
  "${command[@]}" > "$out.txt.tmp" 2> "$out.err"
  mv "$out.txt.tmp" "$out.txt"
  echo "$out.txt"
}

for dataset in deep100M bigann100M; do
  probe "$dataset" planes --nq 1000 --k 10,100 --nprobe 16,64 --pca-dims 11,24,54
  probe "$dataset" errors --nq 1000 --k 100 --nprobe 16 --errors 1
  probe "$dataset" dims --nq 300 --k 10,100 --nprobe 16,64 --dims 54,73
done
for dataset in wiki88M dino100M; do
  probe "$dataset" planes --nq 1000 --k 10,100 --nprobe 16,64
done
probe dino10M errors --nq 1000 --k 10,100 --nprobe 16,32,64,128 --errors 1
