#!/bin/sh
# Perf profile of the NATIVE HCRT emitter/bootstrap (the C/MIR code that Part 2
# refactors).  Usage: wasm/profile_native.sh [output-prefix]
set -eu
cd "$(dirname "$0")/.."
OUT=${1:-/tmp/opencode/perf-native}
command -v perf >/dev/null || { echo 'perf not installed' >&2; exit 1; }
[ -x build-wasm-hcrt/aiwnios ] || rm -f aiwnios
cmake --build build-wasm-hcrt -j"$(nproc)" --target aiwnios >/dev/null
# perf_event_paranoid >= 2 blocks user-space CPU events; -1..1 are fine.
perf record -q -F 997 -g -o "$OUT.data" -- ./aiwnios -db > "$OUT.log" 2>&1
echo "recorded: $OUT.data"
perf report --stdio --no-children -i "$OUT.data" 2>/dev/null | head -60 > "$OUT.report"
cat "$OUT.report"
