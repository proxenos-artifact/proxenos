#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_remote_lines.sh [block...] -- random two-line records read from one memory by access
# pattern (Section 2.3 and the first contribution): remote_lines reads random 128-byte records
# for 2 s per round (one untimed, three timed), with 0 or 500 ns of work between records, and
# counts the lines each record pulls (llc - dram from the expander; dram from DDR5). Blocks
# (default all four):
#   far1    the first socket of FAR_SOCKETS reading the expander, 1 to 32 threads
#   far2    both sockets of FAR_SOCKETS reading the expander, 8, 16 and 32 threads per socket
#   home    the expander's home socket reading it, 1 to 31 threads (its cores after the first)
#   ddrfar  the first socket of FAR_SOCKETS reading DRAM_NODE's DDR5, 1 to 32 threads
# Patterns: one 64-byte load per line (wl) or 8-byte field reads (pc), issued as a blocking chain,
# from a FIFO of two or four records prefetched with PREFETCHNTA or PREFETCHT0, or from a FIFO of
# eight without prefetches. GIB_ENV (16) GiB of records, written once from the home socket's second
# core; DAX_ENV=PATH reads the expander as a device-DAX file instead (mapped read-only, never
# written). One process per configuration (REPS_ENV, 1) under scripts/measure.sh, into
# $RESULT_ROOT/remote-lines/<block>/; scripts/lib/summarize_remote_lines.py tabulates them.
# DRY_RUN_ENV=1 prints the arms instead of running them.
set -euo pipefail
# shellcheck source=lib/_params.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_params.sh"
# shellcheck source=lib/_runner.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_runner.sh"
load_machine
export REPS_ENV=${REPS_ENV:-1}
read -r -a cores_of <<< "${SOCKET_CORES:?the machine file sets no SOCKET_CORES}"
read -r far other _ <<< "${FAR_SOCKETS:?the machine file sets no FAR_SOCKETS}"
first() {  # socket count -> the socket's first count cores
  expand_cpus "${cores_of[$1]}" | head -n "$2" | compress_cpus
}
home_rest() {  # count -> the home socket's cores after its first, that many
  expand_cpus "${cores_of[$HOME_NODE]}" | tail -n +2 | head -n "$1" | compress_cpus
}
declare -A pattern=(
  [wl-chain1]="--issue chain --chains 1 --lines 2 --load-bytes 64"
  [pc-chain1]="--issue chain --chains 1 --lines 2 --load-bytes 8"
  [wl-nta2]="--issue queue --queue 2 --prefetch nta --lines 2 --load-bytes 64"
  [pc-nta4]="--issue queue --queue 4 --prefetch nta --lines 2 --load-bytes 8"
  [wl-t0-2]="--issue queue --queue 2 --prefetch t0 --lines 2 --load-bytes 64"
  [wl-free]="--issue queue --queue 8 --prefetch none --lines 2 --load-bytes 64"
  [pc-free]="--issue queue --queue 8 --prefetch none --lines 2 --load-bytes 8"
)
order="wl-chain1 pc-chain1 wl-nta2 pc-nta4 wl-t0-2 wl-free pc-free"
init=$(home_rest 1)
expander="--node $CXL_NODE"
[ -z "${DAX_ENV:-}" ] || expander="--dax $DAX_ENV"

block_arms() {  # block
  local -a sets=()
  local memory=$expander n cpus name work
  case $1 in
    far1) for n in 1 2 4 8 16 24 32; do sets+=("$(first "$far" "$n")"); done ;;
    far2) for n in 8 16 32; do sets+=("$(first "$far" "$n"),$(first "$other" "$n")"); done ;;
    home) for n in 1 4 8 16 31; do sets+=("$(home_rest "$n")"); done ;;
    ddrfar)
      for n in 1 4 8 16 32; do sets+=("$(first "$far" "$n")"); done
      memory="--node $DRAM_NODE" ;;
    *) die "unknown block $1" ;;
  esac
  for cpus in "${sets[@]}"; do
    for name in $order; do
      for work in 0 500; do
        echo "block=$1 pattern=$name threads=$(expand_cpus "$cpus" | wc -l) work=$work |" \
          "$BIN_DIR/remote_lines $memory --cpus $cpus --gib ${GIB_ENV:-16} --init-cpu $init" \
          "${pattern[$name]} --work-ns $work --seconds 2 --warmup 1 --rounds 3" \
          "--counters llc=412e,dram=12a:3f3fc04477"
      done
    done
  done
}

for block in "${@:-far1 far2 home ddrfar}"; do
  for one in $block; do
    case $one in far1) minutes=30 ;; far2) minutes=15 ;; *) minutes=25 ;; esac
    arms_file=$(mktemp)
    block_arms "$one" > "$arms_file"
    status=0
    MINUTES_ENV=${MINUTES_ENV:-$minutes} run_experiment remote-lines "$one" "$arms_file" || status=$?
    rm -f "$arms_file"
    [ "$status" = 0 ] || exit "$status"
  done
done
