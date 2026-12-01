#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# run_line_check.sh -- the check of the line counts (Section 5.1): chase_probe's pointer chase
# over 1 GiB (six timed rounds) under perf stat, which counts for the process in user mode the
# two events of the benchmarks' --counters: L3 misses (LONGEST_LAT_CACHE.MISS, 0x412e) and
# reads that DDR5 serves (OCR.READS_TO_CORE.L3_MISS, 0x12a with 0x3f3fc04477). Their
# difference estimates the lines that the expander serves: about zero over the home socket's
# DDR5 (HOME_NODE) and about every load over the expander (CXL_NODE). It reads from a core of
# the home socket and from a core of the first socket of FAR_SOCKETS (HOME_CPU_ENV and
# FAR_CPU_ENV; default each socket's second core). One scripts/measure.sh run holds the lock for
# the four probes; the counts go to $RESULT_ROOT/line-check/<start time>/, and a table of them
# (results/line_check.csv's columns) to its summary.csv.
# DRY_RUN_ENV=1 prints the probes instead of running them.
set -euo pipefail
# shellcheck source=lib/_params.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/lib/_params.sh"
load_machine
read -r -a cores_of <<< "${SOCKET_CORES:?the machine file sets no SOCKET_CORES}"
read -r far _ <<< "${FAR_SOCKETS:?the machine file sets no FAR_SOCKETS}"
second() { expand_cpus "${cores_of[$1]}" | sed -n 2p; }
home_cpu=${HOME_CPU_ENV:-$(second "$HOME_NODE")}
far_cpu=${FAR_CPU_ENV:-$(second "$far")}
events="-e cpu/config=0x412e/u -e cpu/config=0x12a,config1=0x3f3fc04477/u"
out=${RESULT_ROOT:?set RESULT_ROOT}/line-check/$(date +%Y%m%d-%H%M%S)

probes() {  # one "labels | command" line per probe
  local cpu node
  for cpu in "$home_cpu" "$far_cpu"; do
    for node in "$HOME_NODE" "$CXL_NODE"; do
      echo "cpu=$cpu node=$node | perf stat -x, -o $out/cpu$cpu-node$node.perf $events --" \
        "$BIN_DIR/chase_probe --cpu $cpu --node $node --mib 1024 --rounds 6"
    done
  done
}

if [ "${DRY_RUN_ENV:-0}" = 1 ]; then
  probes
  exit 0
fi
mkdir -p "$out"
probes > "$out/probes.txt"
inner='while IFS= read -r line; do
  labels=${line%% | *}; command=${line#* | }
  name=$(echo "$labels" | sed "s/cpu=\([0-9]*\) node=\([0-9]*\)/cpu\1-node\2/")
  $command > "'"$out"'/$name.txt" 2> "'"$out"'/$name.err"
done < "'"$out"'/probes.txt"'
"$(dirname -- "${BASH_SOURCE[0]}")/measure.sh" --exp line-check --minutes 5 \
  --cpus "$home_cpu,$far_cpu" --log "$out/measure.log" -- bash -c "$inner"
{
  echo "cpu,node,ns,llc,dram,llc_minus_dram"
  for perf in "$out"/cpu*-node*.perf; do
    name=$(basename "$perf" .perf)
    cpu=${name%%-*}; cpu=${cpu#cpu}; node=${name##*node}
    ns=$(grep -o ' ns=[0-9.]*' "$out/$name.txt" | head -n 1 | cut -d= -f2)
    llc=$(grep 'config=0x412e' "$perf" | cut -d, -f1)
    dram=$(grep 'config=0x12a' "$perf" | cut -d, -f1)
    echo "$cpu,$node,$ns,$llc,$dram,$((llc - dram))"
  done
} > "$out/summary.csv"
cat "$out/summary.csv"
