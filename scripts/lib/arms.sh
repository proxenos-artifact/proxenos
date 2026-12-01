#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# arms.sh <dataset> <four|home|far> -- one batch of search arms on one socket set: four (127
# cores; W workers come from the home socket), home (the home socket's 31 cores) or far (the two
# remote sockets' 64 cores; WORKER_CPUS add the workers). Every arm runs on the same cores and
# counts the expander's lines; scripts/lib/_runner.sh runs each REPS_ENV (3) times in
# alternating order under scripts/measure.sh. The scripts/run_*.sh entry points call it.
#
# Arms (ARMS_ENV; default control dram-progressive direct lookahead delegated-8 progressive):
#   control, control-72, control-nodeN   DRAM-only (records in DRAM_NODE; on far with the 72
#                                        cores of delegated-8; in DDR5 node N)
#   direct                               Direct: records on CXL_NODE, blocking reads
#   lookahead, lookahead-W-H             Lookahead: window W (4), hint H (nta)
#   delegated-W                          Delegated: W home-socket workers read the records
#   wide-read, wide-read-deferred        padded records read like Proxenos, the second line's
#                                        prefetch at admission or after the 1-bit recheck
#   progressive, progressive-on|-off     Proxenos (split records on CXL_NODE), prefix pruning
#   progressive-on-copy0|-off-copy0      the same, each line's fields read separately
#   dram-progressive                     Proxenos in DRAM
#   progressive-prefix-dram              first lines in DRAM_NODE, low lines on CXL_NODE
#   delegated-progressive-W              split records refined by W home-socket workers
#   xy, xy16                             the FP32-factor variant of Table 4, and its 16 B version
#   packed                               low codes packed one after another (--dense-low 1)
#   progressive:S:H:W[:copy0], dram-progressive:S:H:W
#                                        slot scatter S, prefetch hint H, two queues of W
# Settings: PROG_ENV (0:nta:2) the S:H:W of the progressive arms that name none; TOPKS_ENV,
# NPROBES_ENV, NQ_ENV, ROUNDS_ENV, WARMUP_ENV (3) as in scripts/lib/_params.sh; EXTRA_ENV appended
# to every command; LABEL_ENV added labels; WRAP_ENV a command put before every arm's;
# SET_PREFIX_ENV (main) names the run directory $RESULT_ROOT/<dataset>/<SET_PREFIX_ENV>-<set>/.
# DRY_RUN_ENV=1 prints the arms instead of running them.
set -euo pipefail
# shellcheck source=_params.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/_params.sh"
# shellcheck source=_runner.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/_runner.sh"
[ $# -eq 2 ] || die "usage: $0 <dataset> <four|home|far>"
derive_params "$1"
load_machine
if [ "${DRY_RUN_ENV:-0}" != 1 ]; then
  [ -e "$INDEX" ] || die "no $INDEX: run scripts/build_index.sh $1"
  case " ${ARMS_ENV:-progressive} " in
    *progressive* | *" xy"*) [ -e "$PREFIX" ] || die "no $PREFIX: run scripts/build_index.sh $1" ;;
  esac
  case " ${ARMS_ENV:-} " in
    *" xy "* | *" xy16 "*) [ -e "$XY_FACTORS" ] || die "no $XY_FACTORS: run scripts/build_index.sh $1 xy" ;;
  esac
fi
export WARMUP_ENV=${WARMUP_ENV:-3} EX_ALIGN_ENV=${EX_ALIGN_ENV:-auto}
export CHANNEL_NODE_ENV=${CHANNEL_NODE_ENV:-$HOME_NODE}
export DELEGATE_PREFETCH_ENV=${DELEGATE_PREFETCH_ENV:-auto}
counters="--counters ${COUNTERS_ENV:-llc=412e,dram=12a:3f3fc04477}"
IFS=: read -r scatter hint window <<< "${PROG_ENV:-0:nta:2}"

socket_cores() {  # socket -> its cores, one a line
  local -a cores_of
  read -r -a cores_of <<< "${SOCKET_CORES:?the machine file sets no SOCKET_CORES}"
  expand_cpus "${cores_of[$1]}"
}
home_rest() { socket_cores "$HOME_NODE" | tail -n +2; }
four_cores() { expand_cpus "$FOUR_CPUS,$WORKER_CPUS" | sort -n; }
workers_of() {  # count -> the home socket's cores after its first, that many
  local -a rest
  mapfile -t rest < <(home_rest)
  [ "$1" -ge 1 ] && [ "$1" -le ${#rest[@]} ] || die "$1 workers: the home socket has ${#rest[@]} cores to spare"
  printf '%s\n' "${rest[@]:0:$1}" | compress_cpus
}
searchers_of() {  # count of workers -> the four-socket cores without them
  four_cores | grep -vFxf <(expand_cpus "$(workers_of "$1")") | compress_cpus
}

case $2 in
  home)
    all=$(home_rest | compress_cpus)
    default="control dram-progressive direct lookahead progressive" ;;
  four)
    all=$(four_cores | compress_cpus)
    default="control dram-progressive direct lookahead delegated-8 progressive" ;;
  far)
    all=$FAR_CPUS
    default="control dram-progressive direct lookahead delegated-8 progressive" ;;
  *) die "unknown socket set $2" ;;
esac

# The options of split records on <first-node> and <low-node> with scatter, hint, queues, copy.
split_records() {  # first-node low-node scatter hint window copy
  echo "--ex-node $DRAM_NODE --prefix $PREFIX --modes progressive --window $5 --window2 $5" \
    "--lookahead-prefetch $4 --line-copy $6 --prefix-scatter $3 --prefix-node $1 --low-node $2"
}

arm() {  # labels command...: one line of the arms file
  echo "$1${LABEL_ENV:+ $LABEL_ENV} | ${WRAP_ENV:+$WRAP_ENV }${*:2} ${EXTRA_ENV:-}"
}

arms() {  # dataset socket-set k
  local search labels name w h s copy n pruning workers opts
  search="$(search_command "$3") $counters --home-node $HOME_NODE"
  labels="dataset=$1 sockets=$2 k=$3"
  for name in ${ARMS_ENV:-$default}; do
    case $name in
      control)
        arm "$labels design=control" "$search --cpus $all --ex-node $DRAM_NODE --modes inline" ;;
      control-72)
        [ "$2" = far ] || die "control-72 is for far"
        arm "$labels design=control-72" \
          "$search --cpus $FAR_CPUS,$WORKER_CPUS --ex-node $DRAM_NODE --modes inline" ;;
      control-node[0-9])
        n=${name#control-node}
        arm "$labels design=control ex_node=$n" "$search --cpus $all --ex-node $n --modes inline" ;;
      direct)
        arm "$labels design=direct" "$search --cpus $all --ex-node $CXL_NODE --modes inline" ;;
      lookahead | lookahead-[248]-nta | lookahead-[248]-t0)
        w=4 h=nta
        if [ "$name" != lookahead ]; then
          w=${name#lookahead-}; h=${w#*-}; w=${w%%-*}
        fi
        arm "$labels design=lookahead window=$w hint=$h" "$search --cpus $all" \
          "--ex-node $CXL_NODE --modes lookahead --window $w --lookahead-prefetch $h" ;;
      delegated-[0-9]*)
        [ "$2" != home ] || die "no delegated arm on the home socket"
        n=${name#delegated-}
        if [ "$2" = far ]; then
          workers=$(expand_cpus "$WORKER_CPUS" | wc -l)
          [ "$n" = "$workers" ] || die "far's delegated arm has the $workers WORKER_CPUS"
          arm "$labels design=delegated workers=$n" "$search --cpus $FAR_CPUS" \
            "--ex-node $CXL_NODE --modes delegated --delegate-cpus $WORKER_CPUS"
        else
          workers=$(workers_of "$n")
          s=$(searchers_of "$n")
          arm "$labels design=delegated workers=$n" "$search --cpus $s" \
            "--ex-node $CXL_NODE --modes delegated --delegate-cpus $workers"
        fi ;;
      wide-read | wide-read-deferred)
        if [ "$name" = wide-read ]; then w=0 h=admission; else w=1 h=recheck; fi
        arm "$labels design=wide-read second_prefetch=$h window=2 hint=nta" "$search --cpus $all" \
          "--ex-node $CXL_NODE --modes wide-read --window 2 --window2 2" \
          "--wide-read-defer-second-prefetch $w" ;;
      progressive)
        arm "$labels design=progressive scatter=$scatter hint=$hint window=$window" \
          "$search --cpus $all $(split_records "$CXL_NODE" "$CXL_NODE" "$scatter" "$hint" "$window" 1)" ;;
      progressive-on | progressive-off | progressive-on-copy0 | progressive-off-copy0)
        pruning=${name#progressive-}; pruning=${pruning%-copy0}
        copy=1 n=
        if [[ $name == *-copy0 ]]; then copy=0 n=" copy=0"; fi
        arm "$labels design=progressive pruning=$pruning$n scatter=$scatter hint=$hint window=$window" \
          "$search --cpus $all $(split_records "$CXL_NODE" "$CXL_NODE" "$scatter" "$hint" "$window" "$copy")" \
          "--prefix-pruning $pruning" ;;
      xy | xy16)
        w=raw
        [ "$name" = xy ] || w=half16
        arm "$labels design=$name scatter=$scatter hint=$hint window=$window" \
          "$search --cpus $all $(split_records "$CXL_NODE" "$CXL_NODE" "$scatter" "$hint" "$window" 1)" \
          "--prefix-pruning on --xy-factors $XY_FACTORS --xy-format $w" ;;
      packed)
        arm "$labels design=packed scatter=$scatter hint=$hint window=$window" \
          "$search --cpus $all $(split_records "$CXL_NODE" "$CXL_NODE" "$scatter" "$hint" "$window" 1)" \
          "--prefix-pruning on --dense-low 1" ;;
      dram-progressive)
        arm "$labels design=dram-progressive scatter=$scatter hint=$hint window=$window" \
          "$search --cpus $all $(split_records "$DRAM_NODE" "$DRAM_NODE" "$scatter" "$hint" "$window" 1)" ;;
      progressive-prefix-dram)
        arm "$labels design=progressive-prefix-dram scatter=$scatter hint=$hint window=$window" \
          "$search --cpus $all $(split_records "$DRAM_NODE" "$CXL_NODE" "$scatter" "$hint" "$window" 1)" ;;
      progressive:* | dram-progressive:*)
        IFS=: read -r _ s h w copy <<< "$name"
        [ -n "$w" ] || die "$name: give scatter, hint and queue depth (progressive:S:H:W)"
        case ${copy:-copy1} in copy0) copy=0 ;; copy1) copy=1 ;; *) die "$name: copy0 or nothing" ;; esac
        if [[ $name == dram-* ]]; then
          n=$DRAM_NODE
          [ "$copy" = 1 ] || die "$name: no copy0 in DRAM"
        else
          n=$CXL_NODE
        fi
        arm "$labels design=${name%%:*} scatter=$s hint=$h window=$w copy=$copy" \
          "$search --cpus $all $(split_records "$n" "$n" "$s" "$h" "$w" "$copy")" ;;
      delegated-progressive-[0-9]*)
        [ "$2" = four ] || die "$name is for four"
        n=${name#delegated-progressive-}
        w=
        [ "$n" = "$(home_rest | wc -l)" ] || w=" home_hint=$hint home_window=$window"
        workers=$(workers_of "$n")
        s=$(searchers_of "$n")
        opts=$(split_records "$CXL_NODE" "$CXL_NODE" "$scatter" "$hint" "$window" 1)
        arm "$labels design=delegated-progressive workers=$n scatter=$scatter worker_prefetch=auto delegate_window=16$w" \
          "$search --cpus $s ${opts/--modes progressive/--modes delegated-progressive}" \
          "--delegate-cpus $workers" ;;
      *) die "unknown arm $name" ;;
    esac
  done
}

arms_file=$(mktemp)
trap 'rm -f "$arms_file"' EXIT
for k in ${TOPKS_ENV:-10 100}; do
  arms "$1" "$2" "$k"
done > "$arms_file"
run_experiment "$1" "${SET_PREFIX_ENV:-main}-$2" "$arms_file" "$(dataset_meta)"
