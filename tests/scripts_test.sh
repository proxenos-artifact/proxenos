#!/usr/bin/env bash
# scripts_test.sh -- tests of the dataset layout, the runner and the stage scripts that need no
# programs or datasets. Checked:
# - scripts/data/link_dataset.sh replaces a role's links in another format, and scripts/lib/_params.sh
#   refuses two formats of one role;
# - the runner records every run's outcome in status.txt, and the build info of the programs
#   it finds in BIN_DIR, whichever build they come from;
# - scripts/lib/arms.sh places each arm's searchers and workers on the socket set's cores, gives each
#   arm its options and refuses arms that do not fit; no entry point gives workers searchers'
#   CPUs, and ONLY_ENV picks batches;
# - scripts/measure.sh runs its command when stderr cannot be written but stops when its log
#   cannot, respects another lock and discards a run that other work disturbed.
# Prints each failed check; exits 1 if any failed.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
failed=0

fail() {
  echo "FAIL: $*" >&2
  failed=1
}

expand_list() {  # CPU list -> one CPU per line, sorted as text (for comm)
  local part
  for part in ${1//,/ }; do
    seq "${part%-*}" "${part#*-}"
  done | sort
}

expect() {  # check expected actual
  [ "$2" = "$3" ] || fail "$1: expected '$2', got '$3'"
}

# BASE QUERY GT (relative to DATA_ROOT) and N of derive_params <dataset>, as a stage sees them.
derived() {  # dataset
  # shellcheck disable=SC2016  # the inner shell expands its own arguments
  bash -c 'set -euo pipefail; source "$1/scripts/lib/_params.sh"; derive_params "$2"
    echo "${BASE#"$DATA_ROOT"/} ${QUERY#"$DATA_ROOT"/} ${GT#"$DATA_ROOT"/} $N"' _ "$root" "$1"
}

# run_experiment as a stage script calls it, into the run directory <run>.
experiment() {  # run arms-file
  # shellcheck disable=SC2016  # the inner shell expands its own arguments
  RUN_ENV=$1 bash -c 'set -euo pipefail; source "$1/scripts/lib/_params.sh"
    source "$1/scripts/lib/_runner.sh"; run_experiment subject test "$2"' _ "$root" "$2"
}

export DATA_ROOT=$tmp/data INDEX_ROOT=$tmp/index RESULT_ROOT=$tmp/results MACHINE=$tmp/machine.sh
export BIN_DIR=$tmp/bin
files=$tmp/files
mkdir -p "$files" "$BIN_DIR"
printf '\x01\x00\x00\x00\x00\x00\x80\x3f' > "$files/old.fvecs"          # 1 row, dimension 1
printf '\x02\x00\x00\x00\x01\x00\x00\x00\x07\x09' > "$files/new.u8bin"  # 2 rows, dimension 1
printf '\x03\x00\x00\x00\x01\x00\x00\x00\xff\x80\x01' > "$files/new.i8bin"  # -1, -128, 1
for file in query.fvecs query.u8bin query.i8bin query.bvecs gt.ivecs gt.ibin; do
  cp "$files/old.fvecs" "$files/$file"
done
cat > "$MACHINE" << 'EOF'
FAR_CPUS=0-15
FOUR_CPUS=0-31,48-63
WORKER_CPUS=32-47
HOME_NODE=1
CXL_NODE=4
DRAM_NODE=1
MEMBIND=0-3
EOF

# A dataset linked as .fvecs, then as .u8bin, .u8bin queries and .ibin ground truth.
"$root/scripts/data/link_dataset.sh" ds "$files/old.fvecs" "$files/query.fvecs" "$files/gt.ivecs" \
  > /dev/null
expect "first formats" "ds/base.fvecs ds/query.fvecs ds/gt.ivecs 1" "$(derived ds)"
"$root/scripts/data/link_dataset.sh" ds "$files/new.u8bin" "$files/query.u8bin" "$files/gt.ibin" \
  > /dev/null
expect "new formats" "ds/base.u8bin ds/query.u8bin ds/gt.ibin 2" "$(derived ds)"
links=("$DATA_ROOT"/ds/*)
expect "links after the change" "base.u8bin gt.ibin query.u8bin" "${links[*]##*/}"

# SPACEV's signed bytes (.i8bin) are a format of FORMATS like the others.
"$root/scripts/data/link_dataset.sh" signed "$files/new.i8bin" "$files/query.i8bin" "$files/gt.ibin" \
  > /dev/null
expect "signed bytes" "signed/base.i8bin signed/query.i8bin signed/gt.ibin 3" "$(derived signed)"

# A regular file in another format is the user's: linking stops and keeps it.
mkdir -p "$DATA_ROOT/kept"
cp "$files/old.fvecs" "$DATA_ROOT/kept/base.fvecs"
if out=$("$root/scripts/data/link_dataset.sh" kept "$files/new.u8bin" "$files/query.u8bin" \
  "$files/gt.ibin" 2>&1); then
  fail "linking beside a regular base.fvecs succeeded"
fi
[[ $out == *"kept/base.fvecs is not a link"* ]] || fail "regular file conflict: $out"
[ -f "$DATA_ROOT/kept/base.fvecs" ] && [ ! -L "$DATA_ROOT/kept/base.fvecs" ] ||
  fail "the regular base.fvecs is gone"

# Two formats of one role are ambiguous.
mkdir -p "$DATA_ROOT/two"
for file in base.fvecs base.u8bin query.fvecs gt.ivecs; do
  cp "$files/old.fvecs" "$DATA_ROOT/two/$file"
done
if out=$(derived two 2>&1); then
  fail "derive_params chose between base.fvecs and base.u8bin: $out"
fi
[[ $out == *"more than one base file"* ]] || fail "two base formats: $out"

# A file in no format of its role is refused before any link changes.
if out=$("$root/scripts/data/link_dataset.sh" fmt "$files/old.fvecs" "$files/query.bvecs" \
  "$files/gt.ivecs" 2>&1); then
  fail "linking a .bvecs query succeeded"
fi
[[ $out == *"not a query format"* ]] || fail "unknown query format: $out"

# run_experiment writes status.txt, "running" while the arms run, and returns the status.
export MEASURE_ENV=0 REPS_ENV=2
runs=$RESULT_ROOT/subject/test
printf 'arm=a | cat %s\narm=b | true\n' "$runs/ok/status.txt" > "$tmp/ok.txt"
experiment ok "$tmp/ok.txt" > /dev/null || fail "a passing run failed"
expect "status of a passing run" "outcome=ok exit=0 reps=2 expected=4 recorded=4" \
  "$(cat "$runs/ok/status.txt")"
grep -q '^outcome=running exit=- reps=2 expected=4 recorded=0$' "$runs/ok/run.txt" ||
  fail "status.txt during the run: $(grep outcome "$runs/ok/run.txt")"
printf 'arm=a | true\narm=b | false\n' > "$tmp/failing.txt"
if experiment failing "$tmp/failing.txt" > /dev/null; then
  fail "a failing run returned 0"
fi
expect "status of a failing run" "outcome=failed exit=1 reps=2 expected=4 recorded=2" \
  "$(cat "$runs/failing/status.txt")"

# meta.txt holds the hash of the tree's build inputs on the commit line and, per program in
# BIN_DIR, its hash and the build info it prints; a program older than --build-info has none.
printf '#!/bin/sh\necho version=0.1.0 sources=0123456789abcdef march=-\n' > "$BIN_DIR/built"
printf '#!/bin/sh\nexit 2\n' > "$BIN_DIR/older"
chmod +x "$BIN_DIR/built" "$BIN_DIR/older"
printf 'arm=a | true\n' > "$tmp/built.txt"
experiment built "$tmp/built.txt" > /dev/null || fail "the run with programs failed"
# shellcheck disable=SC2016  # the inner shell expands its own arguments
tree=$(bash -c 'source "$1/scripts/lib/_runner.sh"; sources_hash "$1"' _ "$root")
meta=$(cat "$runs/built/meta.txt")
[[ $tree =~ ^[0-9a-f]{16}$ ]] || fail "the tree's sources: $tree"
grep -q "^commit=.* sources=$tree\$" <<< "$meta" || fail "commit line: $(grep commit <<< "$meta")"
grep -q "^program built=[0-9a-f]\{16\} version=0.1.0 sources=0123456789abcdef march=- \
path=$BIN_DIR/built\$" <<< "$meta" || fail "build info: $(grep built <<< "$meta")"
grep -q "^program older=[0-9a-f]\{16\} path=$BIN_DIR/older\$" <<< "$meta" ||
  fail "older: $(grep older <<< "$meta")"
# R7: a program that an arm runs from elsewhere is recorded with its path, and asked for build
# info only if it is one of ours by name; another program is never run with --build-info.
mkdir "$tmp/elsewhere"
printf '#!/bin/sh\necho version=0.1.0 sources=fedcba9876543210 march=-\n' \
  > "$tmp/elsewhere/mem_bench"
# shellcheck disable=SC2016  # the stub expands its own arguments
printf '#!/bin/sh\n[ "$1" != --build-info ] || touch "$0.asked"\n' > "$tmp/elsewhere/tool"
chmod +x "$tmp/elsewhere/mem_bench" "$tmp/elsewhere/tool"
printf 'arm=a | %s --x\narm=b | %s --y\n' "$tmp/elsewhere/mem_bench" "$tmp/elsewhere/tool" \
  > "$tmp/elsewhere.txt"
experiment elsewhere "$tmp/elsewhere.txt" > /dev/null || fail "the run with outside programs failed"
meta=$(cat "$runs/elsewhere/meta.txt")
grep -q "^program mem_bench=[0-9a-f]\{16\} version=0.1.0 sources=fedcba9876543210 march=- \
path=$tmp/elsewhere/mem_bench\$" <<< "$meta" || fail "outside mem_bench: $(grep mem <<< "$meta")"
grep -q "^program tool=[0-9a-f]\{16\} path=$tmp/elsewhere/tool\$" <<< "$meta" ||
  fail "outside tool: $(grep tool <<< "$meta")"
[ ! -e "$tmp/elsewhere/tool.asked" ] || fail "an outside program was run with --build-info"

# scripts/lib/arms.sh on a machine of four 8-core sockets, the expander's home socket 1 (CPUs 8-15),
# four of whose cores (9-12) serve the delegated arm's workers, CPU 8 left out.
mkdir -p "$DATA_ROOT/ab" "$INDEX_ROOT/ab"
for file in base.fvecs query.fvecs gt.ivecs; do
  cp "$files/old.fvecs" "$DATA_ROOT/ab/$file"
done
cat > "$tmp/arms-machine.sh" << 'EOF2'
FAR_CPUS=0-7,16-23
FOUR_CPUS=0-7,13-31
WORKER_CPUS=9-12
HOME_NODE=1
CXL_NODE=4
DRAM_NODE=1
MEMBIND=0-3
SOCKET_CORES="0-7 8-15 16-23 24-31"
FAR_SOCKETS="0 2"
MEMORY_NODES="0 1 2 3 4"
EOF2
arms_of() {  # socket-set arms [VAR=VALUE...] -> the dry run's arms
  local set=$1 names=$2
  shift 2
  env MACHINE="$tmp/arms-machine.sh" DRY_RUN_ENV=1 TOPKS_ENV=10 ARMS_ENV="$names" "$@" \
    "$root/scripts/lib/arms.sh" ab "$set"
}
arm_of() {  # socket-set arm-name [VAR=VALUE...] -> that arm's command
  arms_of "$@" | sed 's/^.* | //'
}
[[ $(arm_of four control) == *" --cpus 0-7,9-31 --ex-node 1 --modes inline "* ]] ||
  fail "four's control: $(arm_of four control)"
[[ $(arm_of home control) == *" --cpus 9-15 --ex-node 1 --modes inline "* ]] ||
  fail "home's control: $(arm_of home control)"
[[ $(arm_of four delegated-7) == *" --cpus 0-7,16-31 --ex-node 4 --modes delegated --delegate-cpus 9-15 "* ]] ||
  fail "four's delegated-7: $(arm_of four delegated-7)"
[[ $(arm_of far delegated-4) == *" --cpus 0-7,16-23 --ex-node 4 --modes delegated --delegate-cpus 9-12 "* ]] ||
  fail "far's delegated-4: $(arm_of far delegated-4)"
for refused in "far delegated-8" "home delegated-4" "four delegated-8" "four control-72" \
  "four dram-progressive:0:nta:4:copy0" "four progressive:0:nta" "four unknown"; do
  # shellcheck disable=SC2086  # the set and the arm
  if out=$(arm_of $refused 2>&1); then
    fail "arms.sh took $refused: $out"
  fi
done
# The arms' options: Proxenos's queues of two by default, and per arm its own setting.
line=$(arm_of four progressive)
[[ $line == *" --ex-node 1 --prefix $INDEX_ROOT/ab/ivf_C4096_B8.prefix --modes progressive --window 2 --window2 2 --lookahead-prefetch nta --line-copy 1 --prefix-scatter 0 --prefix-node 4 --low-node 4 "* ]] ||
  fail "progressive: $line"
line=$(arm_of four progressive:12:t0:4:copy0)
[[ $line == *" --window 4 --window2 4 --lookahead-prefetch t0 --line-copy 0 --prefix-scatter 12 --prefix-node 4 --low-node 4 "* ]] ||
  fail "progressive:12:t0:4:copy0: $line"
[[ $(arm_of four progressive-prefix-dram) == *" --prefix-node 1 --low-node 4 "* ]] ||
  fail "progressive-prefix-dram: $(arm_of four progressive-prefix-dram)"
[[ $(arm_of four progressive-off-copy0) == *" --line-copy 0 "*" --prefix-pruning off "* ]] ||
  fail "progressive-off-copy0: $(arm_of four progressive-off-copy0)"
[[ $(arm_of four wide-read-deferred) == *" --modes wide-read --window 2 --window2 2 --wide-read-defer-second-prefetch 1 "* ]] ||
  fail "wide-read-deferred: $(arm_of four wide-read-deferred)"
[[ $(arm_of four xy16) == *" --prefix-pruning on --xy-factors $INDEX_ROOT/ab/ivf_C4096_B8.xyf --xy-format half16 "* ]] ||
  fail "xy16: $(arm_of four xy16)"
line=$(arm_of four delegated-progressive-4)
[[ $line == *" --cpus 0-7,13-31 "*" --modes delegated-progressive "*" --delegate-cpus 9-12 "* ]] ||
  fail "delegated-progressive-4: $line"
# The settings every arm shares: three untimed passes, the expander's line counters, and what
# EXTRA_ENV, LABEL_ENV and WRAP_ENV add.
line=$(arms_of four control EXTRA_ENV="--report-residency 1" LABEL_ENV=kind=x WRAP_ENV=/w)
[[ $line == "dataset=ab sockets=four k=10 design=control kind=x | /w numactl --membind=0-3 "* ]] ||
  fail "labels and wrapper: $line"
[[ $line == *" --warmup 3 --ex-align auto --channel-node 1 --delegate-prefetch auto --counters llc=412e,dram=12a:3f3fc04477 "*" --report-residency 1" ]] ||
  fail "shared settings: $line"
# A measured run needs the index and, for split records, their file.
for names in control progressive; do
  if out=$(MACHINE="$tmp/arms-machine.sh" ARMS_ENV=$names MEASURE_ENV=0 \
    "$root/scripts/lib/arms.sh" ab four 2>&1); then
    fail "arms.sh ran $names without its files: $out"
  fi
done
: > "$INDEX_ROOT/ab/ivf_C4096_B8.index"
if out=$(MACHINE="$tmp/arms-machine.sh" ARMS_ENV=progressive MEASURE_ENV=0 \
  "$root/scripts/lib/arms.sh" ab four 2>&1); then
  fail "arms.sh ran progressive without split records: $out"
fi
[[ $out == *"run scripts/build_index.sh ab"* ]] || fail "missing split records: $out"
# In no arm of any entry point do the workers share CPUs with the searchers (on the example
# machine), and ONLY_ENV picks batches by name.
for dataset in deep100M bigann100M spacev100M bigann1B dino100M dino10M wiki88M; do
  mkdir -p "$DATA_ROOT/$dataset"
  for file in base.fvecs query.fvecs gt.ivecs; do
    cp "$files/old.fvecs" "$DATA_ROOT/$dataset/$file"
  done
done
example=$tmp/example-machine.sh
cp "$root/scripts/machine.example.sh" "$example"
for entry in run_main run_long_records run_tuning run_ladder run_readpath run_perquery \
  run_prefetchers_off run_dram_budget run_xy; do
  while read -r line; do
    [[ $line == *" --delegate-cpus "* ]] || continue
    searchers=${line#* --cpus }
    workers=${line#* --delegate-cpus }
    shared=$(comm -12 <(expand_list "${searchers%% *}") <(expand_list "${workers%% *}"))
    [ -z "$shared" ] || fail "$entry: workers on searchers' CPUs (${shared//$'\n'/ }): $line"
  done < <(MACHINE=$example DRY_RUN_ENV=1 "$root/scripts/$entry.sh")
done
batches=$(MACHINE=$example DRY_RUN_ENV=1 ONLY_ENV='^main-four-deep100M-(10|100)$' \
  "$root/scripts/run_main.sh" | grep '^# batch' | paste -sd' ')
expect "batches by ONLY_ENV" "# batch main-four-deep100M-100 # batch main-four-deep100M-10" "$batches"

# measure.sh: a report that stderr cannot take, as when a shared file system fails a write (here
# /dev/full), leaves the measurement running; a log that cannot take it stops the run before
# its command. Another lock that exists keeps the command from running (status 3). The lock is
# always released.
probe=$tmp/probe
printf '#!/bin/sh\necho probe cpu=0 node=0 ns=100.0 thp=1.000\n' > "$probe"
chmod +x "$probe"
mkdir -p "$tmp/locks"
measure() {  # log option... -- command...
  local log=$1
  shift
  "$root/scripts/measure.sh" --lock-dir "$tmp/locks" --lock-name test --exp test --minutes 1 \
    --quiet 0 --calibrate 0:0=100 --probe "$probe" --log "$log" "$@"
}
status=0
measure "$tmp/measure.log" -- touch "$tmp/ran" 2> /dev/full || status=$?
expect "measure.sh's status with stderr full" 0 "$status"
[ -e "$tmp/ran" ] || fail "measure.sh did not run its command with stderr full"
grep -q "command exited with status 0" "$tmp/measure.log" ||
  fail "measure.log with stderr full: $(cat "$tmp/measure.log")"
status=0
measure /dev/full -- touch "$tmp/ran-without-log" 2> /dev/null || status=$?
[ "$status" != 0 ] || fail "measure.sh went on although its log was full"
[ ! -e "$tmp/ran-without-log" ] || fail "measure.sh ran its command without a log"
mkdir "$tmp/other.measure"
status=0
measure "$tmp/other.log" --other-lock "$tmp/other.measure" -- touch "$tmp/ran-other" \
  2> /dev/null || status=$?
expect "measure.sh's status with another lock held" 3 "$status"
[ ! -e "$tmp/ran-other" ] || fail "measure.sh ran its command while another lock existed"
grep -q "busy: $tmp/other.measure exists" "$tmp/other.log" ||
  fail "other.log: $(cat "$tmp/other.log")"
rmdir "$tmp/other.measure"
# Other work, from fixture pidstat output (scripts/lib/other_work.awk): CPU 4 is CPU 0's hyperthread
# sibling, and the command uses CPU 0. A foreign worker thread on CPU 0 whose process leader runs
# elsewhere, a thread on the sibling and a foreign process that only shares a program's name
# count; the command's own process tree and kernel threads do not.
printf '0 0 0\n1 0 1\n2 1 0\n3 1 1\n4 0 0\n' > "$tmp/topology"
echo 100 > "$tmp/own"
row() {  # time tgid tid %cpu cpu command
  echo "$1 1000 $2 $3 $4 0.00 0.00 0.00 $4 $5 $6"
}
{
  echo "00:00:01 UID TGID TID %usr %system %guest %wait %CPU CPU Command"
  row 00:00:01 1234 - 30.00 2 other_task
  row 00:00:01 - 1234 0.00 2 "|__other_task"
  row 00:00:01 - 1235 30.00 0 "|__other_task"
  row 00:00:01 777 - 50.00 3 mem_bench
  row 00:00:01 - 777 50.00 3 "|__mem_bench"
  row 00:00:01 55 - 40.00 0 kworker/0:1
  row 00:00:01 - 55 40.00 0 "|__kworker/0:1"
  row 00:00:01 100 - 99.00 0 tiered_ivf_benc
  row 00:00:01 - 101 99.00 0 "|__tiered_ivf_benc"
  row 00:00:01 888 - 25.00 4 sibling_task
  row 00:00:01 - 888 25.00 4 "|__sibling_task"
} > "$tmp/pidstat"
other() {  # names used -> other_work.awk's line
  awk -f "$root/scripts/lib/other_work.awk" -v topology="$(cat "$tmp/topology")" -v own="$tmp/own" \
    -v names="$1" -v used="$2" "$tmp/pidstat"
}
expect "other work on core 0" "1 1.05 1.05 0.55 0 00:00:01 0.30 other_task 0 00:00:01" \
  "$(other "" 0)"
expect "other work without the namesake" "1 0.55 0.55 0.55 0 00:00:01 0.30 other_task 0 00:00:01" \
  "$(other "^mem_bench$" 0)"
expect "other work without --cpus" "1 1.05 1.05 0.55 0 00:00:01 - - - -" "$(other "" "")"
expect "no samples" "-" "$(awk -f "$root/scripts/lib/other_work.awk" /dev/null)"

# measure.sh's monitor, with a pidstat stub (STUB_MODE): fail exits at once, die after its
# first sample; foreign reports a thread of another process at 90% of CPU 0, own the same load
# in this script's process tree. Every interval of the stub is 1 s.
mkdir -p "$tmp/stub"
cat > "$tmp/stub/pidstat" << 'EOF2'
#!/bin/bash
[ "$STUB_MODE" != fail ] || { echo "simulated pidstat startup failure"; exit 1; }
echo "Linux stub"
while :; do
  sleep 1
  t=$(date +%T)
  echo "$t UID TGID TID %usr %system %guest %wait %CPU CPU Command"
  case $STUB_MODE in
    foreign) echo "$t 1000 1 - 90.00 0.00 0.00 0.00 90.00 0 init"
             echo "$t 1000 - 1 90.00 0.00 0.00 0.00 90.00 0 |__init" ;;
    own) echo "$t 1000 $PPID - 90.00 0.00 0.00 0.00 90.00 0 bash"
         echo "$t 1000 - $PPID 90.00 0.00 0.00 0.00 90.00 0 |__bash" ;;
  esac
  [ "$STUB_MODE" != die ] || exit 0
done
EOF2
chmod +x "$tmp/stub/pidstat"
stubbed() {  # mode log option... -- command...: measure with the stub, topology and 1 s intervals
  local mode=$1 log=$2
  shift 2
  STUB_MODE=$mode PATH="$tmp/stub:$PATH" MEASURE_TOPOLOGY="$tmp/topology" \
    measure "$log" --monitor-seconds 1 --cpus 0 "$@" 2> /dev/null
}
status=0
stubbed fail "$tmp/fail.log" -- touch "$tmp/ran-fail" || status=$?
expect "measure.sh's status when the monitor fails to start" 6 "$status"
[ ! -e "$tmp/ran-fail" ] || fail "measure.sh ran its command without a monitor"
status=0
stubbed die "$tmp/die.log" -- sleep 3 || status=$?
expect "measure.sh's status when the monitor exits early" 6 "$status"
grep -q "the run is unverified" "$tmp/die.log" || fail "die.log: $(cat "$tmp/die.log")"
status=0
stubbed foreign "$tmp/foreign.log" -- sleep 3 || status=$?
expect "measure.sh's status with another process on the command's core" 5 "$status"
grep -q "init used 0.90 of CPU 0, a core of the command" "$tmp/foreign.log" ||
  fail "foreign.log: $(cat "$tmp/foreign.log")"
grep -q "^measure: frequency of the busy CPUs during the command: " "$tmp/foreign.log" ||
  fail "foreign.log has no frequencies: $(cat "$tmp/foreign.log")"
status=0
stubbed own "$tmp/own.log" -- sleep 3 || status=$?
expect "measure.sh's status with only its own work" 0 "$status"
status=0
STUB_MODE=own PATH="$tmp/stub:$PATH" MEASURE_TOPOLOGY="$tmp/topology" \
  measure "$tmp/short.log" --monitor-seconds 5 -- true 2> /dev/null || status=$?
expect "measure.sh's status with a command shorter than an interval" 0 "$status"
grep -q "less than one monitor interval" "$tmp/short.log" ||
  fail "short.log: $(cat "$tmp/short.log")"
status=0
measure "$tmp/usage.log" --monitor-seconds 0 -- true 2> /dev/null || status=$?
expect "measure.sh's status with --monitor-seconds 0" 2 "$status"
locks=("$tmp/locks"/*)
[ ! -e "${locks[0]}" ] || fail "measure.sh left its lock: ${locks[*]}"

[ "$failed" = 1 ] || echo "scripts_test: all checks passed"
exit "$failed"
