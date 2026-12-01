#!/usr/bin/env bash
# build_all.sh [BUILD_DIR] -- configures and builds the library, the programs and the tests as
# Release with -march=native (the paper's builds: GCC 11.5, Sapphire Rapids) in BUILD_DIR, by
# default build/, where scripts/lib/_params.sh finds the programs (BIN_DIR=build/bin), then runs the
# tests unless TESTS_ENV=0. A test that the machine cannot run in full (no NUMA node of the
# kind it needs) is reported as skipped.
#   RABITQLIB_DIR_ENV  a local RaBitQ-Library v0.7.0 checkout instead of the pinned clone
#   CMAKE_ARGS_ENV     further cmake arguments; JOBS_ENV (every CPU) parallel build jobs
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
build=${1:-$root/build}
args=(-S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release -DRABITQ_CXL_BUILD_APPS=ON
  -DRABITQ_CXL_BUILD_TESTS=ON)
[ -z "${RABITQLIB_DIR_ENV:-}" ] || args+=("-DFETCHCONTENT_SOURCE_DIR_RABITQLIB=$RABITQLIB_DIR_ENV")
read -r -a extra <<< "${CMAKE_ARGS_ENV:-}"
cmake "${args[@]}" "${extra[@]}"
cmake --build "$build" -j "${JOBS_ENV:-$(nproc)}"
[ "${TESTS_ENV:-1}" = 0 ] || ctest --test-dir "$build" --output-on-failure
