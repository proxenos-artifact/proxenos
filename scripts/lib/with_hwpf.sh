#!/usr/bin/env bash
# with_hwpf.sh MASK COMMAND... -- runs COMMAND with the hardware prefetchers of MASK disabled on
# every CPU and restores them afterwards, also when COMMAND fails. The switch is scripts/lib/hwpf.sh,
# installed as root and allowed through sudo (its header); HWPF_ENV names the command (default
# "sudo -n /usr/local/sbin/hwpf"). scripts/lib/arms.sh puts this script before an arm's command
# (WRAP_ENV), so that the register changes only inside the measurement lock. MASK 0xf disables
# all four documented prefetchers.
set -euo pipefail
[ $# -ge 2 ] || { echo "usage: $0 MASK COMMAND..." >&2; exit 2; }
mask=$1
shift
read -r -a hwpf <<< "${HWPF_ENV:-sudo -n /usr/local/sbin/hwpf}"
"${hwpf[@]}" off "$mask"
trap '"${hwpf[@]}" restore' EXIT
"${hwpf[@]}" status >&2
"$@"
