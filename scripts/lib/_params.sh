# shellcheck shell=bash source-path=SCRIPTDIR
# shellcheck disable=SC2034  # the variables are set for the scripts that source this file
# _params.sh -- the one place that names datasets, indexes, programs and the machine; sourced.
#   DATA_ROOT    <dataset>/base.<ext>, query.<ext> (fvecs, fbin, u8bin or i8bin), gt.<ext> (ivecs
#                or ibin); scripts/data/link_dataset.sh links existing files into this layout
#   INDEX_ROOT   <dataset>/clustering/C<C>.* and ivf_C<C>_B<B>.index
#   PREFIX_ROOT  <dataset>/ivf_C<C>_B<B>.prefix and .xyf, the split records (default INDEX_ROOT)
#   RESULT_ROOT  experiment runs, <subject>/<experiment>/<run>/
#   BIN_DIR      the programs (build/bin); MACHINE the machine file (local/machine.sh, see
#                scripts/machine.example.sh)
# derive_params <dataset> sets BASE, QUERY, GT, N (from the base file), C (4096 up to 10M vectors,
# 16384 up to 100M, 65536 beyond; C_ENV), B (8; B_ENV), SAMPLE (256 vectors per cluster;
# SAMPLE_ENV) and the paths CENTROIDS, ASSIGNMENTS, INDEX, PREFIX and XY_FACTORS. C and B are in
# the file names, so an override must be repeated in every stage.

repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
BIN_DIR=${BIN_DIR:-$repo_root/build/bin}
MACHINE=${MACHINE:-$repo_root/local/machine.sh}

die() {
  echo "error: $*" >&2
  exit 1
}

require_root() {  # name
  [ -n "${!1:-}" ] || die "set $1 (see scripts/lib/_params.sh)"
}

# The formats of a dataset directory's files, by role.
declare -A FORMATS=([base]="fvecs fbin u8bin i8bin" [query]="fvecs fbin u8bin i8bin"
  [gt]="ivecs ibin")

# The file <dir>/<role>.<ext> in the role's one format that exists; none or several stop the
# script, so that a format change cannot leave the old file in use.
find_file() {  # dir role
  local ext
  local -a found=()
  for ext in ${FORMATS[$2]}; do
    [ ! -e "$1/$2.$ext" ] || found+=("$1/$2.$ext")
  done
  [ ${#found[@]} -gt 0 ] || die "no $1/$2.{${FORMATS[$2]// /,}}"
  [ ${#found[@]} -eq 1 ] || die "more than one $2 file, keep one: ${found[*]}"
  echo "${found[0]}"
}

# Rows of a vector file: .fvecs rows are an int32 dimension and that many 4-byte values; .fbin,
# .u8bin and .i8bin start with uint32 rows and columns.
count_vectors() {  # file
  case $1 in
    *.fvecs)
      local dim
      dim=$(od -An -t d4 -N 4 "$1" | tr -d ' ')
      echo $(($(stat -L -c %s "$1") / (4 + 4 * dim))) ;;
    *) od -An -t u4 -N 4 "$1" | tr -d ' ' ;;
  esac
}

derive_params() {  # dataset
  require_root DATA_ROOT
  require_root INDEX_ROOT
  local data=$DATA_ROOT/$1 index_dir=$INDEX_ROOT/$1
  BASE=$(find_file "$data" base)
  QUERY=$(find_file "$data" query)
  GT=$(find_file "$data" gt)
  N=$(count_vectors "$BASE")
  if [ "$N" -le 10000000 ]; then
    C=4096
  elif [ "$N" -le 100000000 ]; then
    C=16384
  else
    C=65536
  fi
  C=${C_ENV:-$C}
  B=${B_ENV:-8}
  SAMPLE=${SAMPLE_ENV:-$((256 * C < N ? 256 * C : N))}
  CENTROIDS=$index_dir/clustering/C$C.centroids.fvecs
  ASSIGNMENTS=$index_dir/clustering/C$C.assignments.ivecs
  INDEX=$index_dir/ivf_C${C}_B$B.index
  PREFIX=${PREFIX_ROOT:-$INDEX_ROOT}/$1/ivf_C${C}_B$B.prefix
  XY_FACTORS=${PREFIX%.prefix}.xyf
}

expand_cpus() {  # list -> one CPU per line, in the list's order
  local part
  for part in ${1//,/ }; do
    seq "${part%-*}" "${part#*-}"
  done
}

compress_cpus() {  # CPUs on stdin, one per line -> a list of their consecutive runs
  awk 'NR == 1 { a = b = $1; next }
       $1 == b + 1 { b = $1; next }
       { printf "%s%s,", a, (a == b ? "" : "-" b); a = b = $1 }
       END { printf "%s%s\n", a, (a == b ? "" : "-" b) }'
}

# Sources the machine file; its variables are listed in scripts/machine.example.sh.
load_machine() {
  [ -f "$MACHINE" ] || die "no machine file $MACHINE (copy scripts/machine.example.sh there)"
  # shellcheck source=machine.example.sh
  . "$MACHINE"
}

# The tiered_ivf_bench command of a top-k arm, before the arm's own options, for the dataset
# of derive_params and the machine of load_machine: hot data and IDs local to every node,
# MEMBIND as the process memory policy, NPROBES_ENV (16,32,64,128) swept over NQ_ENV queries
# (10000; 5000 for k=100) in ROUNDS_ENV rounds (5; 3 for k=100) after WARMUP_ENV (1) untimed
# rounds, the
# extended codes in slots aligned to EX_ALIGN_ENV bytes (0: packed as in the file; auto: by code
# size), a RefineService's channels on node CHANNEL_NODE_ENV (-1: the process memory policy), and
# its workers prefetching with DELEGATE_PREFETCH_ENV (t0, nta or auto).
search_command() {  # k
  local nq rounds
  nq=${NQ_ENV:-$([ "$1" -ge 100 ] && echo 5000 || echo 10000)}
  rounds=${ROUNDS_ENV:-$([ "$1" -ge 100 ] && echo 3 || echo 5)}
  echo "numactl --membind=$MEMBIND $BIN_DIR/tiered_ivf_bench --index $INDEX --queries $QUERY" \
    "--gt $GT --hot-node local --id-node local --nprobe ${NPROBES_ENV:-16,32,64,128}" \
    "--k $1 --nq $nq --rounds $rounds --warmup ${WARMUP_ENV:-1} --ex-align ${EX_ALIGN_ENV:-0}" \
    "--channel-node ${CHANNEL_NODE_ENV:--1} --delegate-prefetch ${DELEGATE_PREFETCH_ENV:-t0}"
}

# The dataset's line for meta.txt.
dataset_meta() {
  echo "index=$INDEX query=$QUERY gt=$GT N=$N C=$C B=$B"
}
