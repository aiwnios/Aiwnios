#!/usr/bin/env bash
# Requires the native AIR binary and matching HCRT2.BIN/HCRT2.DBG.Z.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
out=$(realpath -m "${1:?usage: run_holy.sh OUT BENCH_BINARY NATIVE_BUILD_DIR [CPU]}")
gen=$(realpath "${2:?}")
native=$(realpath "${3:?}")
cpu=${4:-}
mkdir -p "$out/inputs"
cp "$native"/{HCRT2.BIN,HCRT2.DBG.Z} "$out/"
cp "$root/tests/bench_sort/holy_sort_bench.HC" "$out/"
for src in Doc God Src; do
    if [[ ! -e "$out/$src" ]]; then ln -s "$root/$src" "$out/"; fi
done
"$gen" --export-holyc "$out/inputs"
pin=()
if [[ -n $cpu ]]; then pin=(taskset -c "$cpu"); fi
cd "$out"
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "${pin[@]}" \
    "$native/aiwnios" -c -t "$out" holy_sort_bench.HC >holy.csv 2>holy.stderr
if [[ $(wc -l <holy.csv) != 1081 ]] || grep -q '^FAIL' holy.csv; then
    tail -n 15 holy.csv >&2
    exit 1
fi
