#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# build_index.sh <dataset> [index|xy] -- the index of a dataset, in three stages, each skipped when
# its output exists (delete it to rebuild):
#   1. cluster_vectors: C centroids (RaBitQ-Library's k-means on SAMPLE vectors) and the exact
#      assignment of every vector, $INDEX_ROOT/<dataset>/clustering/C<C>.*
#   2. build_ivf_index: the IVF-RaBitQ index with B bits per dimension, INDEX
#   3. build_prefix_codes: Proxenos's split records, PREFIX. Records of at most 128 dimensions get
#      one line per part; longer ones split after PREFIX_BITS_ENV (2) bit planes.
# `index` stops after stage 2; `xy` also writes the FP32 factors of the Table 4 variant
# (build_xy_factors, XY_FACTORS). C, B, SAMPLE and the paths come from scripts/lib/_params.sh;
# THREADS (every CPU) sets the threads. Each stage writes a log beside its output.
set -euo pipefail
# shellcheck source=lib/_params.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_params.sh"
[ $# -eq 1 ] || { [ $# -eq 2 ] && [[ $2 == index || $2 == xy ]]; } ||
  die "usage: $0 <dataset> [index|xy]"
derive_params "$1"
threads=${THREADS:-$(nproc)}

stage() {  # output log command...: runs the command into output.tmp unless output exists
  local output=$1 log=$2
  shift 2
  if [ -e "$output" ]; then
    echo "exists: $output"
    return 0
  fi
  mkdir -p "$(dirname -- "$output")"
  {
    date -Is
    git -C "$repo_root" log --oneline -1
    /usr/bin/time -f "$(basename "$1") wall=%e s maxrss=%M KB" "$@"
    date -Is
  } 2>&1 | tee "$log"
}

dimensions() {  # vector file -> its dimensions
  case $1 in
    *.fvecs) od -An -t d4 -N 4 "$1" | tr -d ' ' ;;
    *) od -An -t u4 -j 4 -N 4 "$1" | tr -d ' ' ;;
  esac
}

if [ ! -e "$CENTROIDS" ] || [ ! -e "$ASSIGNMENTS" ]; then
  stage "$CENTROIDS" "${CENTROIDS%.centroids.fvecs}.log" "$BIN_DIR/cluster_vectors" "$BASE" 0 \
    "$C" "$SAMPLE" "$CENTROIDS.tmp" "$ASSIGNMENTS.tmp" "$threads"
  mv "$CENTROIDS.tmp" "$CENTROIDS"
  mv "$ASSIGNMENTS.tmp" "$ASSIGNMENTS"
fi
if [ ! -e "$INDEX" ]; then
  stage "$INDEX" "${INDEX%.index}.log" "$BIN_DIR/build_ivf_index" "$BASE" "$CENTROIDS" \
    "$ASSIGNMENTS" "$B" "$INDEX.tmp" "$threads"
  mv "$INDEX.tmp" "$INDEX"
fi
[ "${2:-}" != index ] || exit 0
if [ ! -e "$PREFIX" ]; then
  bits=${PREFIX_BITS_ENV:-}
  if [ -z "$bits" ] && [ "$(dimensions "$BASE")" -gt 128 ]; then
    bits=2
  fi
  stage "$PREFIX" "$PREFIX.log" "$BIN_DIR/build_prefix_codes" --index "$INDEX" --base "$BASE" \
    --out "$PREFIX.tmp" ${bits:+--prefix-bits "$bits"} --threads "$threads"
  mv "$PREFIX.tmp" "$PREFIX"
fi
if [ "${2:-}" = xy ] && [ ! -e "$XY_FACTORS" ]; then
  stage "$XY_FACTORS" "$XY_FACTORS.log" "$BIN_DIR/build_xy_factors" "$INDEX" "$BASE" \
    "$XY_FACTORS.tmp" "$threads"
  mv "$XY_FACTORS.tmp" "$XY_FACTORS"
fi
