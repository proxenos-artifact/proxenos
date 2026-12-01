#!/usr/bin/env bash
# measure.sh [option...] -- command [argument...] -- runs a measurement under a machine-wide lock:
# waits until the machine is quiet, takes the lock (a directory made with mkdir, with an `owner`
# file), records the machine state and checks the pointer-chase latency (chase_probe) of each
# --calibrate pair before and after the command, and records with pidstat what other work ran
# during it. The report goes to stderr and the --log file.
#
# Options, each defaulting to the environment variable in parentheses (set in the machine file):
#   --lock-dir DIR, --lock-name NAME  (MEASURE_LOCK_DIR, MEASURE_LOCK_NAME) the lock DIR/NAME.measure
#   --other-lock PATH       (MEASURE_OTHER_LOCKS) another account's lock to wait for; repeatable
#   --exp NAME, --minutes N the experiment and its expected duration, written to the lock (required)
#   --calibrate CPU:NODE=NS (MEASURE_CALIBRATE) a probe and its baseline in ns; repeatable
#   --tol PERCENT           (MEASURE_TOL, 5) largest accepted deviation from a baseline
#   --probe PATH            (MEASURE_PROBE, build/bin/chase_probe)
#   --quiet MINUTES         (MEASURE_QUIET, 10) quiet minutes to wait for before the lock: load
#                           below --max-load (4), busy CPUs below --max-busy (2) and below
#                           --max-socket-busy (1) on every socket; 0 skips the wait
#   --wait SECONDS          (MEASURE_WAIT, 0) retry a busy lock this long
#   --log FILE              append the report to FILE; FILE.pidstat, FILE.own and FILE.freq hold
#                           the monitors (pidstat every --monitor-seconds, 60)
#   --cpus LIST             (MEASURE_CPUS) the command's CPUs: other work of --max-other-share
#                           (0.5) of a CPU on one of their cores, or of --max-other (1) CPUs of a
#                           socket, discards the results
#
# Exit status: the command's if it fails; otherwise 0, 4 if a calibration failed, 5 if other work
# disturbed the command, 6 if the monitor did not cover it (discard the results of 4 to 6), 3 if
# the machine never got quiet or the lock stayed busy, 2 for usage, 1 if the log was not written.
# A lock left by a killed run must be removed by hand once its holder is gone.
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
lock_dir=${MEASURE_LOCK_DIR:-}
lock_name=${MEASURE_LOCK_NAME:-}
agent=${MEASURE_AGENT:-rabitq-cxl-${USER:-$(id -un)}}
exp=
minutes=
wait_seconds=${MEASURE_WAIT:-0}
read -r -a pairs <<< "${MEASURE_CALIBRATE:-}"
tol=${MEASURE_TOL:-5}
probe=${MEASURE_PROBE:-$root/build/bin/chase_probe}
quiet_minutes=${MEASURE_QUIET:-10}
max_load=${MEASURE_MAX_LOAD:-4}
max_busy=${MEASURE_MAX_BUSY:-2}
max_socket_busy=${MEASURE_MAX_SOCKET_BUSY:-1}
quiet_hours=${MEASURE_QUIET_HOURS:-48}
read -r -a others <<< "${MEASURE_OTHER_LOCKS:-}"
own_names=${MEASURE_OWN:-}
log=/dev/null
monitor=
monitor_seconds=${MEASURE_MONITOR_SECONDS:-60}
max_other=${MEASURE_MAX_OTHER:-1}
command_cpus=${MEASURE_CPUS:-}
max_other_share=${MEASURE_MAX_OTHER_SHARE:-0.5}

usage() {
  echo "error: $1" >&2
  echo "see the header of scripts/measure.sh for usage" >&2
  exit 2
}

cli_pairs=()
cli_others=()
while [ $# -gt 0 ]; do
  case $1 in
    --) shift; break ;;
    --lock-dir | --lock-name | --other-lock | --agent | --exp | --minutes | --wait | \
      --calibrate | --tol | --probe | --quiet | --max-load | --max-busy | --max-socket-busy | \
      --quiet-hours | --log | --monitor | --monitor-seconds | --max-other | --cpus | \
      --max-other-share)
      [ $# -ge 2 ] || usage "$1 needs a value"
      case $1 in
        --lock-dir) lock_dir=$2 ;;
        --lock-name) lock_name=$2 ;;
        --other-lock) cli_others+=("$2") ;;
        --agent) agent=$2 ;;
        --exp) exp=$2 ;;
        --minutes) minutes=$2 ;;
        --wait) wait_seconds=$2 ;;
        --calibrate) cli_pairs+=("$2") ;;
        --tol) tol=$2 ;;
        --probe) probe=$2 ;;
        --quiet) quiet_minutes=$2 ;;
        --max-load) max_load=$2 ;;
        --max-busy) max_busy=$2 ;;
        --max-socket-busy) max_socket_busy=$2 ;;
        --quiet-hours) quiet_hours=$2 ;;
        --log) log=$2 ;;
        --monitor) monitor=$2 ;;
        --monitor-seconds) monitor_seconds=$2 ;;
        --max-other) max_other=$2 ;;
        --cpus) command_cpus=$2 ;;
        --max-other-share) max_other_share=$2 ;;
      esac
      shift 2 ;;
    *) usage "unknown option $1" ;;
  esac
done
[ ${#cli_pairs[@]} -eq 0 ] || pairs=("${cli_pairs[@]}")
[ ${#cli_others[@]} -eq 0 ] || others=("${cli_others[@]}")

[ $# -gt 0 ] || usage "no command after --"
[ -n "$lock_dir" ] && [ -n "$lock_name" ] || usage "--lock-dir and --lock-name are required"
[ -n "$exp" ] && [ -n "$minutes" ] || usage "--exp and --minutes are required"
[[ $minutes =~ ^[0-9]+$ ]] || usage "--minutes must be a whole number"
[[ $wait_seconds =~ ^[0-9]+$ ]] || usage "--wait must be a whole number"
[[ $tol =~ ^[0-9]+(\.[0-9]+)?$ ]] || usage "--tol must be a number"
for value in "$quiet_minutes" "$quiet_hours"; do
  [[ $value =~ ^[0-9]+$ ]] || usage "--quiet and --quiet-hours must be whole numbers"
done
for value in "$max_load" "$max_busy" "$max_socket_busy" "$max_other" "$max_other_share"; do
  [[ $value =~ ^[0-9]+(\.[0-9]+)?$ ]] || usage \
    "--max-load, --max-busy, --max-socket-busy, --max-other and --max-other-share must be numbers"
done
[[ $command_cpus =~ ^([0-9]+(-[0-9]+)?(,[0-9]+(-[0-9]+)?)*)?$ ]] ||
  usage "invalid --cpus list: $command_cpus"
[[ $monitor_seconds =~ ^[1-9][0-9]*$ ]] || usage "--monitor-seconds must be a positive number"
if [ -z "$monitor" ] && [ "$log" != /dev/null ]; then
  monitor=$log.pidstat
fi
[ ${#pairs[@]} -gt 0 ] || usage "at least one --calibrate pair is required"
for pair in "${pairs[@]}"; do
  if ! [[ $pair =~ ^[0-9]+:[0-9]+=[0-9]+(\.[0-9]+)?$ ]] ||
    ! awk -v b="${pair#*=}" 'BEGIN { exit !(b > 0) }'; then
    usage "invalid calibration pair: $pair"
  fi
done
[ -x "$probe" ] || usage "probe not found: $probe (build the apps)"
[ -d "$lock_dir" ] || usage "lock directory not found: $lock_dir"

lock=$lock_dir/$lock_name.measure
holding=0

# The log is the run's record and must take the report; the copy on stderr may fail.
report() {
  local text
  text=$(cat)
  printf '%s\n' "$text" >> "$log"
  printf '%s\n' "$text" >&2 || true
}
say() { echo "measure: $*" | report; }
read_file() { cat "$1" 2>/dev/null || echo -; }
owner_field() { sed -n "s/^$1=//p" "$lock/owner" 2>/dev/null | head -n 1; }

write_owner() {
  echo "agent=$agent"
  echo "exp=$exp"
  echo "host=$(hostname)"
  echo "pid=$$"
  echo "holder_pid=$$"
  echo "start=$(date -Is)"
  echo "start_epoch=$(date +%s)"
  echo "minutes=$minutes"
  echo "hosts=$lock_name"
}

take_lock() {
  mkdir "$lock" 2>/dev/null || return 1
  if ! write_owner > "$lock/owner.tmp" || ! mv "$lock/owner.tmp" "$lock/owner"; then
    rm -f "$lock/owner.tmp"
    rmdir "$lock"
    say "error: could not write $lock/owner"
    exit 1
  fi
  holding=1
}

# Removes the lock if it still names this process; returns 1 if it does not.
drop_lock() {
  holding=0
  [ "$(owner_field holder_pid)" = "$$" ] && [ "$(owner_field host)" = "$(hostname)" ] ||
    return 1
  rm -f "$lock/owner"
  rmdir "$lock"
}

release_lock() {
  [ "$holding" = 1 ] || return 0
  if drop_lock; then
    say "lock released"
  else
    say "warning: $lock no longer names this process; left alone"
  fi
}

# Prints the first --other-lock that exists; returns 1 if none does.
other_held() {
  local path
  for path in "${others[@]}"; do
    if [ -e "$path" ]; then
      echo "$path"
      return 0
    fi
  done
  return 1
}

# Takes the lock, then looks at the other locks and lets go of it again if one exists, so that
# two accounts that respect each other's locks never both measure.
acquire() {
  local deadline=$(($(date +%s) + wait_seconds)) busy
  while :; do
    if busy=$(other_held); then
      busy="$busy exists"
    elif take_lock; then
      busy=$(other_held) || break
      drop_lock || true
      busy="$busy exists"
    else
      busy="held by $(owner_field agent) (exp=$(owner_field exp), host=$(owner_field host),"
      busy+=" since $(owner_field start), ~$(owner_field minutes) min)"
    fi
    if [ "$(date +%s)" -ge "$deadline" ]; then
      say "lock $lock busy: $busy"
      exit 3
    fi
    say "waiting for $lock: $busy"
    sleep 30
  done
  say "lock $lock taken as $agent (exp=$exp, ~$minutes min)"
}

snapshot() {
  local phase=$1 pair cpu node
  local -A cpus=() nodes=()
  for pair in "${pairs[@]}"; do
    cpus[${pair%%:*}]=1
    node=${pair#*:}
    nodes[${node%%=*}]=1
  done
  {
    echo "measure: machine state $phase, $(date -Is)"
    echo "host $(hostname), kernel $(uname -r)"
    echo "thp enabled: $(read_file /sys/kernel/mm/transparent_hugepage/enabled)"
    echo "thp defrag: $(read_file /sys/kernel/mm/transparent_hugepage/defrag)"
    echo "numa_balancing $(read_file /proc/sys/kernel/numa_balancing)," \
      "demotion_enabled $(read_file /sys/kernel/mm/numa/demotion_enabled)," \
      "no_turbo $(read_file /sys/devices/system/cpu/intel_pstate/no_turbo)"
    for cpu in "${!cpus[@]}"; do
      local freq=/sys/devices/system/cpu/cpu$cpu/cpufreq
      echo "cpu $cpu: $(read_file "$freq/scaling_driver") $(read_file "$freq/scaling_governor")," \
        "max $(read_file "$freq/cpuinfo_max_freq") kHz"
    done
    for node in "${!nodes[@]}"; do
      grep -E 'MemFree|FilePages' "/sys/devices/system/node/node$node/meminfo" || true
    done
    uptime
    echo "busiest processes (pcpu: average over each process's lifetime):"
    ps -eo user,pid,psr,pcpu,etime,comm --sort=-pcpu | head -n 11 || true
  } 2>&1 | report
}

# "cpu socket core" for every CPU, from MEASURE_TOPOLOGY (a file of such lines, for tests) or
# sysfs; the awk programs below take it as -v sockets.
if [ -n "${MEASURE_TOPOLOGY:-}" ]; then
  sockets=$(cat "$MEASURE_TOPOLOGY")
else
  sockets=$(grep -H . /sys/devices/system/cpu/cpu[0-9]*/topology/{physical_package_id,core_id} \
    2> /dev/null | awk -F: '
      {
        split($1, part, "/"); cpu = substr(part[6], 4)
        if (part[8] == "physical_package_id") package[cpu] = $2; else core[cpu] = $2
      }
      END { for (cpu in package) print cpu, package[cpu], core[cpu] }') || true
fi
# shellcheck disable=SC2016  # awk code, prepended to the programs that use socket[cpu]
socket_map='BEGIN {
  for (socket_i = split(sockets, socket_line, "\n"); socket_i > 0; socket_i--) {
    split(socket_line[socket_i], socket_field, " ")
    socket[socket_field[1]] = socket_field[2]
    core[socket_field[1]] = socket_field[2] ":" socket_field[3]
  }
}'

cpu_times() { grep '^cpu[0-9]' /proc/stat; }

# "cpu socket share" per CPU: the share of the time between two cpu_times snapshots that it
# was busy (user to steal, without idle and iowait).
busy_shares() {  # before after
  awk -v sockets="$sockets" "$socket_map"'
    $1 == "--" { after = 1; next }
    {
      cpu = substr($1, 4); total = 0
      for (i = 2; i <= 9; i++) total += $i
      idle = $5 + $6
      if (!after) { total0[cpu] = total; idle0[cpu] = idle; next }
      if (total > total0[cpu])
        printf "%s %s %.4f\n", cpu, socket[cpu], 1 - (idle - idle0[cpu]) / (total - total0[cpu])
    }' <<< "$1"$'\n'"--"$'\n'"$2"
}

# CPUs' worth of busy time over the next 60 seconds, on the machine and on its busiest socket.
busy_cpus() {
  local before
  before=$(cpu_times)
  sleep 60
  busy_shares "$before" "$(cpu_times)" | awk '
    { total += $3; on[$2] += $3 }
    END { for (s in on) if (on[s] > most) most = on[s]; printf "%.2f %.2f\n", total, most }'
}

# Returns once the machine has been quiet for quiet_minutes consecutive minutes; exits 3 after
# quiet_hours. Runs before the lock is taken, so that waiting never holds it.
wait_quiet() {
  local deadline quiet=0 checks=0 load busy socket_busy held state
  [ "$quiet_minutes" -gt 0 ] || return 0
  deadline=$(($(date +%s) + quiet_hours * 3600))
  say "waiting for $quiet_minutes quiet minutes (load below $max_load, below $max_busy busy" \
    "CPUs, below $max_socket_busy on every socket${others[*]:+, none of the other locks})"
  while [ "$quiet" -lt "$quiet_minutes" ]; do
    if [ "$(date +%s)" -gt "$deadline" ]; then
      say "the machine was not quiet within $quiet_hours hours"
      exit 3
    fi
    read -r busy socket_busy <<< "$(busy_cpus)"
    read -r load _ < /proc/loadavg
    state="load $load, $busy busy CPUs, $socket_busy on the busiest socket"
    if held=$(other_held); then
      quiet=0
      state+=", $held exists"
    elif awk -v l="$load" -v c="$busy" -v s="$socket_busy" -v ml="$max_load" -v mc="$max_busy" \
      -v ms="$max_socket_busy" 'BEGIN { exit !(l < ml && c < mc && s < ms) }'; then
      quiet=$((quiet + 1))
    else
      quiet=0
    fi
    checks=$((checks + 1))
    if [ $((checks % 30)) -eq 0 ]; then
      say "still waiting: $state"
    fi
  done
  say "quiet: $state"
}

# "cpu kHz" for every CPU with a frequency in sysfs (scaling_cur_freq).
cpu_khz() {
  grep -H . /sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_cur_freq 2> /dev/null |
    sed 's|^/sys/devices/system/cpu/cpu\([0-9]*\)/.*:\([0-9]*\)$|\1 \2|' || true
}

# Every monitor interval until stopped, one line: the time, then for each socket s the CPUs
# busy at least half of the interval and their mean frequency, s<s>=<cpus>@<MHz> (- for none).
freq_monitor() {
  local before after
  trap 'kill "$!" 2> /dev/null; exit 0' TERM
  before=$(cpu_times)
  while :; do
    sleep "$monitor_seconds" &
    wait "$!"
    after=$(cpu_times)
    busy_shares "$before" "$after" | awk -v at="$(date +%T)" -v khz="$(cpu_khz)" '
      BEGIN {
        for (i = split(khz, line, "\n"); i > 0; i--) { split(line[i], f, " "); freq[f[1]] = f[2] }
      }
      {
        seen[$2] = 1
        if ($3 < 0.5) next
        busy[$2]++
        if ($1 in freq) { timed[$2]++; sum[$2] += freq[$1] }
      }
      END {
        printf "%s", at
        for (s = 0; s in seen; s++) {
          mhz = timed[s] ? sprintf("%.0f", sum[s] / timed[s] / 1000) : "-"
          printf " s%d=%d@%s", s, busy[s], mhz
        }
        print ""
      }'
    before=$after
  done
}

# Per socket, the mean frequency of its busy CPUs over the command, from the frequency monitor.
freq_summary() {
  awk '
    {
      for (i = 2; i <= NF; i++) {
        split($i, f, /[=@]/); s = substr(f[1], 2); seen[s] = 1; busy[s] += f[2]
        if (f[3] != "-") { timed[s] += f[2]; sum[s] += f[2] * f[3] }
      }
    }
    END {
      for (s = 0; s in seen; s++) {
        printf "%ssocket %d ", (s ? ", " : ""), s
        if (timed[s]) printf "%.0f MHz over %d CPU-intervals", sum[s] / timed[s], timed[s]
        else if (busy[s]) printf "%d busy CPU-intervals, no frequency", busy[s]
        else printf "no busy CPU"
      }
      if (!(0 in seen)) printf "no samples"
      print ""
    }' "$monitor.freq"
}

# Every 2 seconds until stopped, the process ids of this script's tree: its own work.
own_monitor() {
  trap 'kill "$!" 2> /dev/null; exit 0' TERM
  while :; do
    ps -e -o pid= -o ppid= | awk -v root=$$ '
      { parent[$1] = $2 }
      END {
        mine[root] = 1
        do {
          grown = 0
          for (p in parent) if (!(p in mine) && (parent[p] in mine)) mine[p] = grown = 1
        } while (grown)
        for (p in mine) print p
      }'
    sleep 2 &
    wait "$!"
  done
}

# What other work did during the command (scripts/lib/other_work.awk prints the fields).
other_work() {
  sort -u "$monitor.own" -o "$monitor.own" 2> /dev/null || true
  awk -f "$root/scripts/lib/other_work.awk" -v topology="$sockets" -v own="$monitor.own" \
    -v names="$own_names" -v used="$command_cpus" "$monitor"
}

# Probes every pair; returns 1 if any deviates from its baseline by more than tol percent.
calibrate() {
  local phase=$1 failed=0 pair cpu node baseline line ns deviation verdict
  for pair in "${pairs[@]}"; do
    cpu=${pair%%:*}
    node=${pair#*:}
    node=${node%%=*}
    baseline=${pair#*=}
    if ! line=$("$probe" --cpu "$cpu" --node "$node" 2>&1); then
      say "calibration $phase cpu=$cpu node=$node: probe failed: $line"
      failed=1
      continue
    fi
    echo "$line" | report
    ns=$(sed -n 's/.* ns=\([0-9.]*\).*/\1/p' <<< "$line")
    deviation=$(awk -v m="${ns:-0}" -v b="$baseline" 'BEGIN { printf "%+.1f", (m - b) / b * 100 }')
    verdict=ok
    if ! awk -v d="$deviation" -v t="$tol" 'BEGIN { exit !(d <= t && d >= -t) }'; then
      verdict=FAIL
      failed=1
    fi
    say "calibration $phase cpu=$cpu node=$node ns=${ns:--} baseline=$baseline" \
      "deviation=$deviation% tol=$tol% $verdict"
  done
  return "$failed"
}

monitor_pids=()
pidstat_pid=
stop_monitor() {
  local pid
  for pid in "${monitor_pids[@]}"; do
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
  done
  monitor_pids=()
}
trap 'stop_monitor; release_lock' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

wait_quiet
acquire
snapshot before
if ! calibrate before; then
  say "calibration before failed; the command did not run"
  exit 4
fi
if [ -n "$monitor" ]; then
  : > "$monitor.own"
  own_monitor >> "$monitor.own" 2> /dev/null &
  monitor_pids+=($!)
  S_TIME_FORMAT=ISO LC_ALL=C pidstat -u -t "$monitor_seconds" > "$monitor" 2>&1 &
  pidstat_pid=$!
  monitor_pids+=("$pidstat_pid")
  freq_monitor > "$monitor.freq" 2>&1 &
  monitor_pids+=($!)
  sleep 1
  if ! kill -0 "$pidstat_pid" 2> /dev/null; then
    say "the monitor did not start ($(head -c 200 "$monitor" | tr '\n' ' '));" \
      "the command did not run"
    exit 6
  fi
fi
say "running: $*"
status=0
started=$(date +%s)
"$@" || status=$?
seconds=$(($(date +%s) - started))
say "command exited with status $status"
unmonitored=
if [ -n "$monitor" ] && ! kill -0 "$pidstat_pid" 2> /dev/null; then
  unmonitored="the monitor exited during the command"
fi
stop_monitor
disturbed=
if [ -n "$monitor" ]; then
  read -r samples max mean most socket at share name on when <<< "$(other_work)"
  if [ "$seconds" -lt "$monitor_seconds" ]; then
    say "the command took ${seconds} s, less than one monitor interval: other work not sampled"
  elif [ -z "$unmonitored" ] &&
    { [ "$samples" = - ] || [ "$samples" -lt $((seconds / monitor_seconds - 1)) ]; }; then
    unmonitored="the monitor sampled ${samples/-/0} of the command's"
    unmonitored+=" $((seconds / monitor_seconds)) intervals"
  fi
  if [ "$samples" != - ]; then
    where="one socket"
    [ -z "$command_cpus" ] || where="one socket's cores of the command"
    say "other work during the command: max $max CPUs, mean $mean CPUs over $samples" \
      "intervals of $monitor_seconds s; at most $most CPUs of $where (socket $socket, $at)"
    if [ "$share" != - ]; then
      say "on the command's cores, at most $share of a CPU for one process ($name on CPU $on," \
        "$when)"
    fi
    if awk -v m="$most" -v t="$max_other" 'BEGIN { exit !(m >= t) }'; then
      disturbed="other work used $most CPUs of socket $socket at $at (--max-other $max_other)"
    elif [ "$share" != - ] &&
      awk -v s="$share" -v t="$max_other_share" 'BEGIN { exit !(s >= t) }'; then
      disturbed="$name used $share of CPU $on, a core of the command, at $when"
      disturbed+=" (--max-other-share $max_other_share)"
    fi
  fi
  say "frequency of the busy CPUs during the command: $(freq_summary)"
fi
snapshot after
calibrated=0
calibrate after || calibrated=$?
if [ "$status" -ne 0 ]; then
  exit "$status"
fi
if [ "$calibrated" -ne 0 ]; then
  say "calibration after failed: discard the results"
  exit 4
fi
if [ -n "$unmonitored" ]; then
  say "$unmonitored: the run is unverified"
  exit 6
fi
if [ -n "$disturbed" ]; then
  say "$disturbed: discard the results"
  exit 5
fi
