#!/usr/bin/env bash
# Benchmark native MIR bootstrap (`-db`) with perf stat (or wall-clock fallback).
#
# Usage:
#   scripts/bench-native.sh [REPEATS]
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  sed -n '2,5p' "$0" | sed 's/^# \{0,1\}//'
  exit 0
fi

REPEATS=${1:-3}
BIN="$ROOT/build-native/aiwnios"
if [[ ! -x "$BIN" ]]; then
  "$ROOT/scripts/build-native.sh"
fi

staging=$(mktemp -d)
trap 'rm -rf -- "$staging"' EXIT
cp -R "$ROOT/Src" "$staging/Src"

cd "$staging"
if command -v perf >/dev/null 2>&1; then
  perf stat -r "$REPEATS" "$BIN" -db >/dev/null
else
  for i in $(seq 1 "$REPEATS"); do
    printf 'Run %d/%d: ' "$i" "$REPEATS"
    /usr/bin/time -f '%es elapsed (%U user, %S sys)' "$BIN" -db >/dev/null 2>&1
  done
fi
