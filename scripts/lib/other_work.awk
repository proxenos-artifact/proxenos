# other_work.awk -- what other work did during a measured command, from `pidstat -u -t` output
# (scripts/measure.sh's monitor; S_TIME_FORMAT=ISO, LC_ALL=C).
#
# Variables (-v):
#   topology  "cpu socket core" lines, one per CPU (core numbers within a socket)
#   own       file of process ids that are the measurement's own (measure.sh's process tree)
#   names     extended regex of process names that are own too ("" for none)
#   used      the command's CPUs as a list, such as 0-31,64-95 ("" for none)
#
# Other work is every thread whose process is neither own nor a kernel thread (kworker,
# ksoftirqd and the like, which mostly serve the command). Each thread's CPU time counts on the
# CPU pidstat gives for it, the CPU it last ran on in the interval, so a thread that migrated is
# counted where it ended. A core is a CPU and its hyperthread siblings.
#
# Prints one line, "-" without monitor samples, else:
#   samples max mean most socket time share name cpu time
# samples: monitor intervals; max and mean: CPUs of other work on the machine per interval;
# most, socket, time: the most CPUs of other work on one socket's cores of `used` (all cores
# without `used`) in one interval; share, name, cpu, time: the largest share of a CPU one
# process of other work used on one core of `used` in one interval ("- - - -" if none).
BEGIN {
  kernel = "^(kworker/|ksoftirqd/|rcu_|migration/|cpuhp/|irq/|idle_inject/|watchdog|" \
    "kthreadd|kswapd|kcompactd|khugepaged|ksmd)"
  for (i = split(topology, line, "\n"); i > 0; i--) {
    if (split(line[i], f, " ") == 3) { socket[f[1]] = f[2]; core[f[1]] = f[2] ":" f[3] }
  }
  while (own != "" && (getline pid < own) > 0) mine_pid[pid] = 1
  for (i = split(used, range, ","); i > 0; i--) {
    n = split(range[i], bound, "-")
    for (c = bound[1] + 0; c <= bound[n] + 0; c++) mine_core[core[c]] = 1
  }
}

$1 !~ /^[0-9][0-9]:[0-9][0-9]:[0-9][0-9]$/ || NF < 11 { next }
$2 == "UID" { samples++; next }
$3 != "-" && $4 == "-" { tgid = $3; name = $11; next }  # a process; its threads follow
$4 ~ /^[0-9]+$/ {
  if ($3 != "-") {  # a thread row of its own: "(process)__thread" or the process's name
    tgid = $3; name = $11
    if (match(name, /^\([^)]*\)__/)) name = substr(name, 2, RLENGTH - 4)
  }
  if ((tgid in mine_pid) || name ~ kernel || (names != "" && name ~ names)) next
  cpus = $9 / 100
  total[$1] += cpus
  if (used == "" || (core[$10] in mine_core)) on[$1 SUBSEP socket[$10]] += cpus
  if (core[$10] in mine_core) {
    key = $1 SUBSEP tgid SUBSEP core[$10]
    pressed[key] += cpus
    if (pressed[key] > share) { share = pressed[key]; who = name " " $10 " " $1 }
  }
}

END {
  if (samples == 0) { print "-"; exit }
  for (t in total) { sum += total[t]; if (total[t] > max) max = total[t] }
  most = 0; where = "- -"
  for (k in on) if (on[k] > most) { most = on[k]; split(k, w, SUBSEP); where = w[2] " " w[1] }
  printf "%d %.2f %.2f %.2f %s ", samples, max, sum / samples, most, where
  if (share > 0) printf "%.2f %s\n", share, who; else print "- - - -"
}
