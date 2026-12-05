#!/usr/bin/env bash
# Remove generated build directories and temporary test artifacts.
#
# Usage:
#   scripts/clean.sh
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
rm -rf \
  "$ROOT/build-wasm" \
  "$ROOT/build-native" \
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
echo "Cleaned build and test artifacts."
