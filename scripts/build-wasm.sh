#!/usr/bin/env bash
# Build the WebAssembly HCRT image, slim Emscripten runtime, and gzipped assets.
#
# Usage:
#   scripts/build-wasm.sh [BUILD_DIR]
#
# Output (default: build-wasm/site/):
#   aiwnios.wasm      Slim Emscripten C/C++ runtime (~1.7 MB)
#   aiwnios.js        Emscripten JS loader (~300 KB)
#   HCRT2.BIN.gz      Gzipped single-bundle WASM HCRT kernel (~3.8 MB)
#   HCRT2.DBG.Z       Debug symbol table
#   assets.pack.gz    Gzipped runtime filesystem archive (Src, Doc, Demo, Community, God)
#   wasm/run.html     Browser entry page
#
# Environment:
#   AIWN_BUILD_JOBS    Parallel build jobs (default: nproc).
#   AIWN_BACKEND       Default backend for both HCRT and runtime: MIR (default) or CRANELIFT.
#   AIWN_HCRT_BACKEND  Override backend for AOT HCRT2.BIN emission (MIR or CRANELIFT).
#   AIWN_WASM_BACKEND  Override backend for in-browser JIT aiwnios.wasm (MIR or CRANELIFT).
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'
  exit 0
fi

# Auto-load Arch/Linux Emscripten environment if emcmake is not yet on PATH.
if ! command -v emcmake >/dev/null 2>&1; then
  if [[ -f /etc/profile.d/emscripten.sh ]]; then
    # shellcheck disable=SC1091
    source /etc/profile.d/emscripten.sh
  fi
fi

exec "$ROOT/wasm/build.sh" "$@"
