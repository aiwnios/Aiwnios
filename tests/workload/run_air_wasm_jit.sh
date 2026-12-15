#!/usr/bin/env bash
# Run against one freshly built CMake/Bazel Wasm site with existing HCRT assets.
set -euo pipefail
site=${1:?pass the Wasm site directory}
out=${2:?pass a results directory}
root=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$out"
for mode in mir air; do
  extra=()
  [[ "$mode" != air ]] || extra+=(--air-jit-strict --expect-all-air-jit /AirWasmEntries)
  node "$root/wasm/node_harness.js" --site "$site" --threads 0 "${extra[@]}" \
    --mount "$root/tests/workload/air_wasm_jit.HC:/AirWasmJit.HC" \
    --cmd '#include "/AirWasmJit.HC";' --expect-file '/AirWasmResult:PASS' \
    --wait 3 --timeout 35 >"$out/$mode.log" 2>&1
  grep -F 'VERIFIED /AirWasmResult: PASS' "$out/$mode.log"
done
! grep -F 'air-wasm-jit ' "$out/mir.log"
grep -F "VERIFIED AIR table entries " "$out/air.log"
