#!/usr/bin/env bash
# Use a clean out-of-tree directory. Upstream headers are not vendored.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
out=$(realpath -m "${1:?usage: run.sh OUT_DIR PDQSORT_GIT FLUXSORT_GIT [CPU]}")
pdq=$(realpath "${2:?}")
flux=$(realpath "${3:?}")
cpu=${4:-}
mkdir -p "$out"
check() {
    test "$(git -C "$1" rev-parse HEAD)" = "$2"
    test -z "$(git -C "$1" status --porcelain --untracked-files=no)"
}
check "$pdq" b1ef26a55cdb60d236a5cb199c4234c704f46726
check "$flux" 93aac374c1bec5265efd3b8a593a0c2246473ea3
cc=${CC:-gcc}
cxx=${CXX:-g++}
flags=(-O3 -march=native)
cd "$root"
"$cc" "${flags[@]}" -fno-strict-aliasing -std=gnu11 -I"$flux/src" \
    -c tests/bench_sort/flux_adapter.c -o "$out/flux.o"
for variant in time count; do
    counts=()
    if [[ $variant == count ]]; then counts=(-DSORT_COUNT); fi
    "$cxx" "${flags[@]}" -std=c++20 "${counts[@]}" -I. -I"$pdq" \
        tests/bench_sort/sort_bench.cc "$out/flux.o" -o "$out/$variant"
done
pin=()
if [[ -n $cpu ]]; then pin=(taskset -c "$cpu"); fi
"${pin[@]}" "$out/time" >"$out/time.csv"
"${pin[@]}" "$out/count" >"$out/count.csv"
if [[ ${SORT_PMU:-0} == 1 ]]; then "${pin[@]}" "$out/time" --pmu >"$out/pmu.csv"; fi
