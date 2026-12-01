#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# build_info_test.sh -- tests of the build info: every
# program of a build prints the same line with --build-info, whose sources and rabitqlib name
# this tree and the RaBitQ-Library checkout that the build used (the pinned clone or a local
# override) by the hash that scripts/lib/_runner.sh computes; and cmake/BuildInfo.cmake follows a
# change to an overriding checkout and rewrites its output only when the line changes. Prints
# each failed check; exits 1 if any failed.
# Usage: tests/build_info_test.sh <bin-dir> <rabitqlib-dir> <cmake>   (CTest runs it)
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
bin=$1
rabitqlib=$2
cmake=$3
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
failed=0
# shellcheck source=../scripts/lib/_runner.sh
source "$root/scripts/lib/_runner.sh"

fail() {
  echo "FAIL: $*" >&2
  failed=1
}

expect() {  # check expected actual
  [ "$2" = "$3" ] || fail "$1: expected '$2', got '$3'"
}

# The keys, or the value of one key, of a line of key=value pairs.
keys() {  # line
  local pair
  local -a pairs
  read -r -a pairs <<< "$1"
  for pair in "${pairs[@]}"; do
    printf '%s ' "${pair%%=*}"
  done
}

value() {  # key line
  local pair
  local -a pairs
  read -r -a pairs <<< "$2"
  for pair in "${pairs[@]}"; do
    [ "${pair%%=*}" != "$1" ] || echo "${pair#*=}"
  done
}

# Every program prints one line, the same, with every key in order.
lines=$(for program in tiered_ivf_bench chase_probe mem_bench build_ivf_index cluster_vectors; do
  "$bin/$program" --build-info
done | sort -u)
expect "distinct lines" 1 "$(wc -l <<< "$lines")"
expect "keys" "version sources rabitqlib compiler build_type flags native march " "$(keys "$lines")"
expect "sources" "$(sources_hash "$root")" "$(value sources "$lines")"
expect "rabitqlib" "$(sources_hash "$rabitqlib")" "$(value rabitqlib "$lines")"

# The script on an overriding checkout: the hash follows its files, and the output is rewritten
# only when the line changes.
generated=$tmp/build_info.cpp
mkdir -p "$tmp/lib/include"
echo "project(lib)" > "$tmp/lib/CMakeLists.txt"
echo "int f();" > "$tmp/lib/include/f.hpp"
generate() {
  "$cmake" -DOUTPUT="$generated" -DSOURCES="$root" -DRABITQLIB="$tmp/lib" -DVERSION=0 \
    -DCOMPILER=c++ -DCOMPILER_ID=GNU-0 -DBUILD_TYPE= -DFLAGS= -DNATIVE=OFF \
    -P "$root/cmake/BuildInfo.cmake"
}
generate
line="version=0 sources=$(sources_hash "$root") rabitqlib=$(sources_hash "$tmp/lib") compiler=GNU-0"
line+=" build_type=- flags=- native=OFF march=-"
grep -qF "return \"$line\";" "$generated" || fail "generated: $(grep return "$generated")"
touch -d 2000-01-01 "$generated"
generate
expect "date after the same line" 2000-01-01 "$(date -r "$generated" +%F)"
echo "int g();" >> "$tmp/lib/include/f.hpp"
generate
grep -qF "rabitqlib=$(sources_hash "$tmp/lib") " "$generated" ||
  fail "after a change to the checkout: $(grep return "$generated")"
[ "$(date -r "$generated" +%F)" != 2000-01-01 ] || fail "not rewritten after the change"

[ "$failed" = 1 ] || echo "build_info_test: all checks passed"
exit "$failed"
