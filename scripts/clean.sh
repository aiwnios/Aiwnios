#!/usr/bin/env bash
# Remove generated build directories and temporary test artifacts.
#
# Usage:
#   scripts/clean.sh [--bazel]
#
# Options:
#   --bazel   Also run `bazel clean` to clear Bazel outputs.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CLEAN_BAZEL=0
if [[ "${1:-}" == "--bazel" ]]; then
  CLEAN_BAZEL=1
fi

rm -rf \
  "$ROOT/build-wasm" \
  "$ROOT/build-native" \
  "$ROOT/build-native-cranelift" \
  "$ROOT/build" \
  "$ROOT/tests/new" \
  "$ROOT/tests/stk" \
  "$ROOT/aiwnios" \
  "$ROOT/aiwnios.js" \
  "$ROOT/aiwnios.wasm" \
  "$ROOT/aiwnios.html" \
  "$ROOT/HCRT2.BIN" \
  "$ROOT/HCRT2.DBG.Z" \
  "$ROOT/Registry.HC.Z"

if ((CLEAN_BAZEL)); then
  # shellcheck source=scripts/_bazel_common.sh
  source "$ROOT/scripts/_bazel_common.sh"
  (cd "$ROOT" && aiwn_bazel clean)
fi
echo "Cleaned build and test artifacts."
