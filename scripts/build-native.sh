#!/usr/bin/env bash
# Build the native Aiwnios MIR binary out-of-tree in build-native/.
#
# Usage:
#   scripts/build-native.sh [--bootstrap] [--build-dir DIR]
#
# Options:
#   --bootstrap       Also run `./aiwnios -db` in a clean staging dir to verify
#                     and emit build-native/HCRT2.BIN and HCRT2.DBG.Z.
#   --build-dir DIR   Override the build directory (default: build-native).
#
# Environment:
#   AIWN_BUILD_JOBS   Parallel build jobs (default: nproc).
#   AIWN_BUILD_TYPE   CMake build type (default: Release).
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR="$ROOT/build-native"
DO_BOOTSTRAP=0
JOBS=${AIWN_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN)}
BUILD_TYPE=${AIWN_BUILD_TYPE:-Release}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --bootstrap) DO_BOOTSTRAP=1; shift ;;
    --build-dir) BUILD_DIR="$2"; shift 2 ;;
    -h|--help)
      sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 1
      ;;
  esac
done

mkdir -p "$BUILD_DIR"
BUILD_DIR=$(cd "$BUILD_DIR" && pwd)

cmake -S "$ROOT" -B "$BUILD_DIR" \
  -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
  -DAIWN_BACKEND=MIR \
  -DAIWN_SKIP_BOOTSTRAP=ON \
  -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$BUILD_DIR"

cmake --build "$BUILD_DIR" --target aiwnios --parallel "$JOBS"
echo "Built native binary: $BUILD_DIR/aiwnios"

if [[ "$DO_BOOTSTRAP" -eq 1 ]]; then
  staging=$(mktemp -d "$BUILD_DIR/bootstrap.XXXXXX")
  trap 'rm -rf -- "$staging"' EXIT
  cp -R "$ROOT/Src" "$staging/Src"
  (cd "$staging" && timeout 30s "$BUILD_DIR/aiwnios" -db) > "$BUILD_DIR/bootstrap.log" 2>&1 || {
    tail -n 30 "$BUILD_DIR/bootstrap.log" >&2
    exit 1
  }
  grep '^Errs:0 ' "$BUILD_DIR/bootstrap.log"
  cp "$staging/HCRT2.BIN" "$staging/HCRT2.DBG.Z" "$BUILD_DIR/"
  ls -lh "$BUILD_DIR/aiwnios" "$BUILD_DIR/HCRT2.BIN" "$BUILD_DIR/HCRT2.DBG.Z"
fi
