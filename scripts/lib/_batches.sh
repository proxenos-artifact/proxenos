# shellcheck shell=bash
# _batches.sh -- the batches of an entry point (scripts/run_*.sh). Sourced; not executable.
#
# batch NAME MINUTES [VAR=VALUE...] -- COMMAND... runs COMMAND with the variables set, with
# RUN_ENV=NAME-<start time> (the run directory's name) and MINUTES_ENV=MINUTES (the duration
# that scripts/measure.sh announces in its lock). A failing batch stops the entry point.
#   ONLY_ENV    a regular expression: run only the batches whose name matches it
#   DRY_RUN_ENV 1: print "# batch NAME" and the batch's arms instead of running them

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)

batch() {  # name minutes [VAR=VALUE...] -- command...
  local name=$1 minutes=$2
  local -a vars=()
  shift 2
  while [ $# -gt 0 ] && [ "$1" != -- ]; do
    vars+=("$1")
    shift
  done
  [ $# -gt 1 ] || { echo "error: batch $name has no command" >&2; exit 2; }
  shift
  [[ -z ${ONLY_ENV:-} || $name =~ $ONLY_ENV ]] || return 0
  [ "${DRY_RUN_ENV:-0}" != 1 ] || echo "# batch $name"
  env "${vars[@]}" RUN_ENV="$name-$(date +%Y%m%d-%H%M%S)" MINUTES_ENV="$minutes" "$@"
}

# The probe counts of the paper's sweeps, by dataset: 8 to 256, and SPACEV-100M to 512.
GRID=8,16,24,32,48,64,96,128,192,256
grid() {  # dataset
  case $1 in
    spacev100M) echo "$GRID,384,512" ;;
    *) echo "$GRID" ;;
  esac
}
