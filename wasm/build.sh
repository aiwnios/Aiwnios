#!/bin/sh
# Build the native HCRT emitter and the browser runtime in separate directories.
# Usage: wasm/build.sh [build-directory]
set -eu
src=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
mkdir -p "${1:-$src/build-wasm}"
build=$(CDPATH= cd -- "${1:-$src/build-wasm}" && pwd)
site="$build/site"
jobs=${AIWN_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN)}
hcrt_backend=${AIWN_HCRT_BACKEND:-${AIWN_BACKEND:-MIR}}
wasm_backend=${AIWN_WASM_BACKEND:-${AIWN_BACKEND:-MIR}}
command -v emcmake >/dev/null || {
  printf 'Put the Emscripten toolchain on PATH before running %s\n' "$0" >&2
  exit 1
}

cmake -S "$src" -B "$build/hcrt" -DCMAKE_BUILD_TYPE=Release \
  -DAIWN_BACKEND="$hcrt_backend" -DAIWN_WASM_HCRT=ON -DAIWN_SKIP_BOOTSTRAP=ON \
  -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$build/hcrt"
cmake --build "$build/hcrt" --target aiwnios --parallel "$jobs"

staging=$(mktemp -d "$build/bootstrap.XXXXXX")
trap 'rm -rf -- "$staging"' EXIT
cp -R "$src/Src" "$staging/Src"
(cd "$staging" && timeout 20s "$build/hcrt/aiwnios" -db) > "$build/bootstrap.log" 2>&1 || {
  tail -n 25 "$build/bootstrap.log" >&2
  exit 1
}
grep '^Errs:0 ' "$build/bootstrap.log"
test -s "$staging/HCRT2.BIN" && test -s "$staging/HCRT2.DBG.Z"
python3 "$src/wasm/extract_bundle.py" --check-hcrt "$staging/HCRT2.BIN"

runtime_lto=ON
if [ "$wasm_backend" = "CRANELIFT" ] || [ "$wasm_backend" = "cranelift" ]; then
  runtime_lto=OFF
fi
emcmake cmake -S "$src" -B "$build/runtime" -DCMAKE_BUILD_TYPE=Release \
  -DAIWN_BACKEND="$wasm_backend" -DAIWN_LTO="$runtime_lto" \
  -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$site"
cmake --build "$build/runtime" --target aiwnios --parallel "$jobs"

mkdir -p "$site/wasm"
gzip -6 -c "$staging/HCRT2.BIN" > "$site/HCRT2.BIN.gz"
cp "$staging/HCRT2.DBG.Z" "$site/"
python3 "$src/wasm/pack_assets.py" "$src" "$site/assets.pack.gz"
cp "$src/wasm/run.html" "$src/wasm/features_data.js" "$site/wasm/"
rm -f "$site/HCRT2.BIN"
ls -lh "$site/aiwnios.wasm" "$site/aiwnios.js" "$site/HCRT2.BIN.gz" "$site/assets.pack.gz"
printf 'Browser files are in %s\n' "$site"
