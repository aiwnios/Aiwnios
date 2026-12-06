#!/usr/bin/env bash
# Serve the built WebAssembly site with COOP/COEP and js-profiling headers.
#
# Usage:
#   scripts/serve-wasm.sh [PORT] [SITE_DIR]
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  sed -n '2,5p' "$0" | sed 's/^# \{0,1\}//'
  exit 0
fi

PORT=${1:-8114}
SITE=${2:-${AIWN_WASM_SITE:-$ROOT/build-wasm/site}}

if [[ ! -f "$SITE/aiwnios.wasm" ]]; then
  echo "Missing $SITE/aiwnios.wasm — run scripts/build-wasm.sh first." >&2
  exit 1
fi

echo "Serving $SITE on http://127.0.0.1:$PORT/wasm/run.html (COOP/COEP isolated)"
exec python3 "$ROOT/wasm/serve.py" "$PORT" "$SITE" isolated
