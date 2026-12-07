#!/usr/bin/env bash
# Benchmark native MIR bootstrap (`-db`) with perf stat (or wall-clock fallback).
#
# Usage:
#   scripts/bench-native.sh [--bazel|--cmake] [REPEATS]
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
      sed -n '2,5p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      POS_ARGS+=("$1"); shift ;;
  esac
done

BUILD_SYSTEM=$(aiwn_norm_build_system "$BUILD_SYSTEM")
REPEATS=${POS_ARGS[0]:-3}
BIN="$ROOT/build-native/aiwnios"
if [[ ! -x "$BIN" ]]; then
  "$ROOT/scripts/build-native.sh" "--${BUILD_SYSTEM}"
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
