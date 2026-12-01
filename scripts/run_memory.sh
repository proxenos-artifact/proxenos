#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_memory.sh <latency|bandwidth> -- the server's memory (Table 1): reads from the cores of
# every socket in SOCKET_CORES to every node in MEMORY_NODES (the machine file; socket s's DRAM
# is node s).
#   latency    chase_probe on one core of each socket: dependent loads along a random cycle
#              through 1 GiB of each node
#   bandwidth  mem_bench sequential reads by THREADS_ENV (8) threads of each socket from each
#              node, in 2 MiB pages
# A socket's threads take its cores from the second on and the first last, so that fewer threads
# than cores leave the first core, which may carry other work, alone. scripts/lib/_runner.sh runs
# the arms (REPS_ENV, 3, repetitions in alternating order) into
# $RESULT_ROOT/characterization/<kind>/; scripts/lib/summarize_characterization.py tabulates them.
set -euo pipefail
# shellcheck source=lib/_params.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_params.sh"
# shellcheck source=lib/_runner.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_runner.sh"
[ $# -eq 1 ] || die "usage: $0 <latency|bandwidth>"
load_machine
read -r -a cores_of <<< "$SOCKET_CORES"  # cores_of[s]: socket s's cores

cores() {  # socket [count] -> its first count cores (all without one), second core first
  local -a list
  mapfile -t list < <(expand_cpus "${cores_of[$1]}")
  [ "${2:-0}" -le ${#list[@]} ] || die "socket $1 has ${#list[@]} cores, not $2"
  list=("${list[@]:1}" "${list[0]}")
  printf '%s\n' "${list[@]:0:${2:-${#list[@]}}}" | compress_cpus
}

pairs() {  # every socket and node, one "socket node" per line
  local socket node
  for socket in "${!cores_of[@]}"; do
    for node in $MEMORY_NODES; do
      echo "$socket $node"
    done
  done
}

# Each arm function computes its CPU lists in assignments, where a failure stops the script.
latency_arms() {
  local socket node cpu
  while read -r socket node; do
    cpu=$(cores "$socket" 1)
    echo "socket=$socket node=$node | $BIN_DIR/chase_probe --cpu $cpu --node $node"
  done < <(pairs)
}

bandwidth_arms() {
  local socket node threads cpus
  while read -r socket node; do
    for threads in ${THREADS_ENV:-8}; do
      cpus=$(cores "$socket" "$threads")
      echo "socket=$socket node=$node threads=$threads | $BIN_DIR/mem_bench" \
        "--cpus $cpus --node $node"
    done
  done < <(pairs)
}

case $1 in
  latency | bandwidth) ;;
  *) die "unknown kind $1" ;;
esac
arms_file=$(mktemp)
trap 'rm -f "$arms_file"' EXIT
"$1_arms" > "$arms_file"
run_experiment characterization "$1" "$arms_file"
