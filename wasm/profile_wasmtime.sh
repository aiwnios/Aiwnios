#!/bin/sh
# External performance profile of the *emitted WASM*, using wasmtime + perf.
# This harness never profiles the native emitter and never uses HolyC Prof():
# it extracts the single AOT bundle from HCRT2.BIN, adds an export for one
# generated function, AOT-compiles it with wasmtime, then executes that one
# function in a minimal wasmtime host while `perf record` samples the process.
#
# Usage: wasm/profile_wasmtime.sh [code-ordinal] [iterations] [output-prefix]
#   ordinal    function ordinal inside the bundle (default 29 = EndianI64,
#              a pure function that is safe to call with zeroed arguments)
#   iterations default 200000000 (large enough for generated code to dominate
#              wasmtime's one-time instantiation/compile cost)
#
# Outputs: <prefix>.cwasm, <prefix>.data, <prefix>.jit.data, <prefix>.report.
set -eu
cd "$(dirname "$0")/.."
ORD=${1:-29}
ITERS=${2:-200000000}
OUT=${3:-/tmp/opencode/perf-wasmtime}
TARGET=${CARGO_TARGET_DIR:-/tmp/opencode/wasmtime-perfhost-target}
export CARGO_TARGET_DIR="$TARGET"
command -v wasmtime >/dev/null || { echo 'wasmtime not installed (pacman -S wasmtime)' >&2; exit 1; }
command -v perf >/dev/null || { echo 'perf not installed' >&2; exit 1; }
[ -s HCRT2.BIN ] || { echo 'HCRT2.BIN missing: bootstrap first' >&2; exit 1; }

FEATURES=memory64=y,threads=y,multi-memory=y,tail-call=y,multi-value=y,reference-types=y,simd=y,exceptions=y,function-references=y,gc=y,relaxed-simd=y,extended-const=y

python3 wasm/extract_bundle.py HCRT2.BIN "$OUT.wasm" "$ORD"
wasmtime compile --wasm "$FEATURES" "$OUT.wasm" -o "$OUT.cwasm"

# Build the host with the pinned lockfile; all crates are already in the local
# cargo registry cache from the worktree's normal build.
cargo +nightly-2026-11-06 build --release --offline \
    --manifest-path wasm/perfhost/Cargo.toml >/dev/null

# -k 1 lets perf inject the JIT symbols emitted by wasmtime's jitdump agent.
mkdir -p "$OUT.jitdir"
(cd "$OUT.jitdir" && perf record -q -k 1 -F 997 -g -o "$OUT.data" -- \
    "$TARGET/release/aiwn-wasm-perfhost" "$OUT.cwasm" "$ITERS")
perf inject -j -i "$OUT.data" -o "$OUT.jit.data"
perf report --stdio --no-children -i "$OUT.jit.data" >"$OUT.report" 2>/dev/null

echo "wasmtime+perf report: $OUT.report"
grep -E '^[ ]*[0-9]+\.[0-9]+%' "$OUT.report" | head -20
echo "generated-WASM samples:"
grep -m5 'wasm\[0\]::function' "$OUT.report" || true
