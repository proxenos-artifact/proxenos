#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# link_dataset.sh <dataset> <base> <query> <gt> [<centroids> <assignments> [<index>]]
#
# Puts files that already exist into the layout of scripts/lib/_params.sh without copying them:
# links $DATA_ROOT/<dataset>/base.<ext>, query.<ext> and gt.<ext> to the given files, and, when
# they are given, an existing clustering and index to the names the stages derive for this
# base file (C and B as in scripts/lib/_params.sh, so pass C_ENV or B_ENV if they differ). Links
# are absolute; an existing link is replaced, an existing regular file is not. A base, query or
# ground truth in another format than before replaces the role's links in its other formats, so
# that the stages find one file per role; a regular file in another format stops the script.
set -euo pipefail
# shellcheck source=../lib/_params.sh
source "$(dirname -- "${BASH_SOURCE[0]}")/../lib/_params.sh"
[ $# -eq 4 ] || [ $# -eq 6 ] || [ $# -eq 7 ] ||
  die "usage: $0 <dataset> <base> <query> <gt> [<centroids> <assignments> [<index>]]"
require_root DATA_ROOT
require_root INDEX_ROOT

link() {  # target link
  [ -e "$1" ] || die "no $1"
  [ ! -e "$2" ] || [ -L "$2" ] || die "$2 exists and is not a link"
  mkdir -p "$(dirname -- "$2")"
  ln -sfn "$(realpath -- "$1")" "$2"
  echo "$2 -> $(realpath -- "$1")"
}

# Links the dataset's <role>.<ext> to a file in one of the role's FORMATS (scripts/lib/_params.sh),
# after removing the role's links in its other formats.
link_role() {  # role file
  local ext=${2##*.} other
  [[ " ${FORMATS[$1]} " == *" $ext "* ]] || die "$2: not a $1 format (${FORMATS[$1]})"
  [ -e "$2" ] || die "no $2"
  for other in ${FORMATS[$1]}; do
    if [ "$other" != "$ext" ] && [ -e "$data/$1.$other" ] && [ ! -L "$data/$1.$other" ]; then
      die "$data/$1.$other is not a link; move it away to link $2"
    fi
  done
  for other in ${FORMATS[$1]}; do
    [ "$other" = "$ext" ] || rm -f -- "$data/$1.$other"
  done
  link "$2" "$data/$1.$ext"
}

dataset=$1
data=$DATA_ROOT/$dataset
link_role base "$2"
link_role query "$3"
link_role gt "$4"
derive_params "$dataset"
if [ $# -ge 6 ]; then
  link "$5" "$CENTROIDS"
  link "$6" "$ASSIGNMENTS"
fi
if [ $# -eq 7 ]; then
  link "$7" "$INDEX"
fi
