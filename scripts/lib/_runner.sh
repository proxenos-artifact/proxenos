# shellcheck shell=bash source-path=SCRIPTDIR
# _runner.sh -- runs a list of experiment arms, one process per arm and repetition; sourced after
# scripts/lib/_params.sh.
#
# An arm is one line: key=value labels, "|", then the arm's command, for example
#   socket=0 node=4 | /path/to/bin/chase_probe --cpu 1 --node 4
# run_experiment <subject> <experiment> <arms-file> [<meta line>...] runs every arm REPS_ENV (3)
# times, in the file's order and then in reverse, alternately, into a new directory
# $RESULT_ROOT/<subject>/<experiment>/<RUN_ENV, default the start time>/:
#   run.txt     per process a header "## <labels> rep=<r> start=<time>" and the program's lines
#   meta.txt    the commit and build-input hash, the programs' hashes and build info, the machine
#               file, every *_ENV setting and the meta lines
#   status.txt  the outcome
# With MEASURE_ENV=1 (the default) the run goes through scripts/measure.sh (MINUTES_ENV, 120,
# announced in the lock). A failing process stops the run. DRY_RUN_ENV=1 prints the arms.

# The outcome of a run by its exit status, as scripts/measure.sh's header defines them; any other
# nonzero status is "failed".
declare -A OUTCOMES=([0]=ok [3]=not-run [4]=calibration [5]=disturbed [6]=unmonitored)

run_arm() {  # labels rep command...
  echo "## $1 rep=$2 start=$(date +%T)"
  "${@:3}"
}

run_arms() {  # arms-file repetitions
  local rep line labels
  local -a arms command
  for ((rep = 1; rep <= $2; rep++)); do
    echo "###### repetition $rep $(date -Is)"
    uptime
    if ((rep % 2 == 0)); then
      mapfile -t arms < <(tac "$1")
    else
      mapfile -t arms < "$1"
    fi
    for line in "${arms[@]}"; do
      labels=${line%%|*}
      read -r -a command <<< "${line#*|}"
      run_arm "${labels% }" "$rep" "${command[@]}"
    done
  done
}

# The first 16 hex digits of the SHA-256 of what sha256sum prints for the build inputs under
# <dir>, CMakeLists.txt and every file in cmake, include, src and apps, in byte order of their
# paths: the sources of the build info (cmake/BuildInfo.cmake).
sources_hash() {  # dir
  local entry
  local -a entries=(CMakeLists.txt)
  for entry in cmake include src apps; do
    [ ! -e "$1/$entry" ] || entries+=("$entry")
  done
  (cd "$1" && find "${entries[@]}" -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) |
    sha256sum | cut -c1-16
}

# The executable files that the arms of <arms-file> name by absolute path, one per line.
arm_executables() {  # arms-file
  local word
  cut -d'|' -f2- "$1" | tr -s '[:blank:]' '\n' | while read -r word; do
    if [[ $word == /* ]] && [ -f "$word" ] && [ -x "$word" ]; then
      echo "$word"
    fi
  done | sort -u
}

# Per program in BIN_DIR and per executable that the arms of <arms-file> name by its path, so
# that a program run from elsewhere is recorded too: the first 16 hex digits of its SHA-256, its
# build info (none from programs built before --build-info existed) and its path. Only programs
# in BIN_DIR, and ours by name elsewhere, are asked for build info: another program could take
# the option for something else.
program_lines() {  # arms-file
  local program info bin=${BIN_DIR%/}
  local ours=' tiered_ivf_bench mem_bench chase_probe cluster_vectors build_ivf_index '
  { printf '%s\n' "$bin"/*; arm_executables "$1"; } | sort -u | while read -r program; do
    [ -f "$program" ] && [ -x "$program" ] || continue
    info=
    if [ "${program%/*}" = "$bin" ] || [[ $ours == *" ${program##*/} "* ]]; then
      info=$("$program" --build-info 2> /dev/null) || info=
    fi
    echo "program ${program##*/}=$(sha256sum "$program" | cut -c1-16)${info:+ $info} path=$program"
  done
}

write_meta() {  # arms-file subject experiment [line...]
  # shellcheck disable=SC2154  # repo_root comes from scripts/lib/_params.sh
  local root=$repo_root
  echo "subject=$2 experiment=$3 start=$(date -Is) host=$(hostname)"
  echo "commit=$(git -C "$root" describe --always --dirty) sources=$(sources_hash "$root")"
  program_lines "$1"
  echo "machine file $MACHINE:"
  grep -E '^(export )?[A-Z_]+=' "$MACHINE" | sed 's/[[:space:]]*#.*//' || true
  env | grep -E '^[A-Z_]+_ENV=' | sort || true
  printf '%s\n' "${@:4}"
}

# status.txt: the outcome (running until the run ends), the exit status, the repetitions and
# the processes expected, every arm in every repetition, and recorded in run.txt.
write_status() {  # run outcome exit-status repetitions
  local arms recorded=0
  arms=$(wc -l < "$1/arms.txt")
  [ ! -e "$1/run.txt" ] || recorded=$(grep -c '^## ' "$1/run.txt" || true)
  echo "outcome=$2 exit=$3 reps=$4 expected=$((arms * $4)) recorded=$recorded" > "$1/status.txt"
}

# The CPUs the arms of <arms-file> pin threads to (--cpus, --delegate-cpus, --cpu), as one
# comma-separated list.
arm_cpus() {  # arms-file
  { grep -o -E -- '--(cpus|delegate-cpus|cpu) [0-9,-]+' "$1" || true; } | cut -d' ' -f2 |
    sort -u | paste -sd, -
}

# Runs the arms of <run>/arms.txt into its run.txt in a shell of their own, which stops at a
# failing process, under scripts/measure.sh unless MEASURE_ENV=0, which watches the arms' CPUs.
measure_arms() {  # run subject/experiment repetitions
  # shellcheck disable=SC2016  # the inner shell expands its own arguments
  local -a command=(bash -c 'set -euo pipefail; run_arms "$1" "$2" > "$3"' _ "$1/arms.txt" "$3"
    "$1/run.txt")
  if [ "${MEASURE_ENV:-1}" != 0 ]; then
    command=("$repo_root/scripts/measure.sh" --exp "$2" --minutes "${MINUTES_ENV:-120}"
      --log "$1/measure.log" --cpus "$(arm_cpus "$1/arms.txt")" -- "${command[@]}")
  fi
  export -f run_arms run_arm
  "${command[@]}"
}

# Runs the arms of <arms-file> for <subject>, REPS_ENV (3) times, and records the meta lines and
# the outcome; returns the run's exit status. DRY_RUN_ENV=1 only prints the arms.
run_experiment() {  # subject experiment arms-file [meta line...]
  if [ "${DRY_RUN_ENV:-0}" = 1 ]; then
    cat "$3"
    return 0
  fi
  require_root RESULT_ROOT
  local run=$RESULT_ROOT/$1/$2/${RUN_ENV:-$(date +%Y%m%d-%H%M%S)} reps=${REPS_ENV:-3} status=0
  mkdir -p "${run%/*}"
  mkdir "$run" 2>/dev/null || die "$run exists; a run never overwrites another (set RUN_ENV)"
  cat "$3" > "$run/arms.txt"  # cp would keep a mktemp file's mode 0600
  write_meta "$run/arms.txt" "$1" "$2" "${@:4}" > "$run/meta.txt"
  write_status "$run" running - "$reps"
  measure_arms "$run" "$1/$2" "$reps" || status=$?
  write_status "$run" "${OUTCOMES[$status]:-failed}" "$status" "$reps"
  echo "$run"
  return "$status"
}
