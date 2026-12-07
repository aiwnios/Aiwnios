#!/usr/bin/env bash
# Serve the built WebAssembly site with COOP/COEP and js-profiling headers.
# Defaults to Bazel's bazel-bin/wasm_site (pass --cmake for build-wasm/site).
#
# Usage:
#   scripts/serve-wasm.sh [--bazel|--cmake] [PORT] [SITE_DIR]
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
# shellcheck source=scripts/_bazel_common.sh
source "$ROOT/scripts/_bazel_common.sh"

BUILD_SYSTEM=${AIWN_BUILD_SYSTEM:-bazel}
POS_ARGS=()
while [[ $# -gt 0 ]]; do
  case "$1" in
    --bazel) BUILD_SYSTEM=bazel; shift ;;
    --cmake) BUILD_SYSTEM=cmake; shift ;;
    -h|--help)
      sed -n '2,6p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      POS_ARGS+=("$1"); shift ;;
  esac
done

BUILD_SYSTEM=$(aiwn_norm_build_system "$BUILD_SYSTEM")
PORT=${POS_ARGS[0]:-8114}
if [[ -n "${POS_ARGS[1]:-}" ]]; then
  SITE="${POS_ARGS[1]}"
elif [[ -n "${AIWN_WASM_SITE:-}" ]]; then
  SITE="$AIWN_WASM_SITE"
elif [[ "$BUILD_SYSTEM" == "bazel" && -f "$ROOT/bazel-bin/wasm_site/aiwnios.wasm" ]]; then
  SITE="$ROOT/bazel-bin/wasm_site"
elif [[ "$BUILD_SYSTEM" == "cmake" ]]; then
  SITE="$ROOT/build-wasm/site"
else
  SITE="$ROOT/build-wasm/site"
fi

if [[ ! -f "$SITE/aiwnios.wasm" ]]; then
  echo "Missing $SITE/aiwnios.wasm — run scripts/build-wasm.sh first." >&2
  exit 1
fi

echo "Serving $SITE on http://127.0.0.1:$PORT/wasm/run.html (COOP/COEP isolated)"
exec python3 "$ROOT/wasm/serve.py" "$PORT" "$SITE" isolated
