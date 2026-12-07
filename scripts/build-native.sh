#!/usr/bin/env bash
# Build the native Aiwnios binary out-of-tree in build-native/.
#
# Usage:
#   scripts/build-native.sh [--backend MIR|CRANELIFT] [--bootstrap] [--build-dir DIR]
#
# Options:
#   --backend NAME    Code generator backend: MIR (default) or CRANELIFT.
#   --bootstrap       Also run `./aiwnios -db` in a clean staging dir to verify
#                     and emit <build-dir>/HCRT2.BIN and HCRT2.DBG.Z.
#   --build-dir DIR   Override the build directory (default: build-native).
#
# Environment:
#   AIWN_BACKEND      Default backend when --backend is not passed (default: MIR).
#   AIWN_BUILD_JOBS   Parallel build jobs (default: nproc).
#   AIWN_BUILD_TYPE   CMake build type (default: Release).
#   AIWN_CMAKE_ARGS   Extra arguments forwarded to cmake configure.
#   AIWN_BOOTSTRAP_BACKTRACE  On an abort, retry under LLDB and log the backtrace.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BACKEND=${AIWN_BACKEND:-MIR}
BUILD_DIR=""
DO_BOOTSTRAP=0
JOBS=${AIWN_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}
BUILD_TYPE=${AIWN_BUILD_TYPE:-Release}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --backend) BACKEND="${2:?--backend requires MIR or CRANELIFT}"; shift 2 ;;
    --bootstrap) DO_BOOTSTRAP=1; shift ;;
    --build-dir) BUILD_DIR="$2"; shift 2 ;;
    -h|--help)
      sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 1
      ;;
  esac
done

BACKEND=$(printf '%s' "$BACKEND" | tr '[:lower:]' '[:upper:]')
if [[ "$BACKEND" != "MIR" && "$BACKEND" != "CRANELIFT" ]]; then
  echo "Invalid backend: $BACKEND (expected MIR or CRANELIFT)" >&2
  exit 1
fi
if [[ -z "$BUILD_DIR" ]]; then
  if [[ "$BACKEND" == "MIR" ]]; then
    BUILD_DIR="$ROOT/build-native"
  else
    BUILD_DIR="$ROOT/build-native-cranelift"
  fi
fi

mkdir -p "$BUILD_DIR"
BUILD_DIR=$(cd "$BUILD_DIR" && pwd)

EXTRA_ARGS=()
if [[ -n "${AIWN_CMAKE_ARGS:-}" ]]; then
  # shellcheck disable=SC2206
  EXTRA_ARGS=(${AIWN_CMAKE_ARGS})
fi

cmake -S "$ROOT" -B "$BUILD_DIR" \
  -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
  -DAIWN_BACKEND="$BACKEND" \
  -DAIWN_SKIP_BOOTSTRAP=ON \
  -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$BUILD_DIR" \
  "${EXTRA_ARGS[@]}"

cmake --build "$BUILD_DIR" --target aiwnios --parallel "$JOBS"
BIN="$BUILD_DIR/aiwnios"
if [[ -x "$BUILD_DIR/aiwnios.app/Contents/MacOS/aiwnios" ]]; then
  BIN="$BUILD_DIR/aiwnios.app/Contents/MacOS/aiwnios"
fi
echo "Built native binary ($BACKEND): $BIN"

TIMEOUT_BIN=$(command -v timeout || command -v gtimeout || true)
run_with_timeout() {
  local secs=$1
  shift
  if [[ -n "$TIMEOUT_BIN" ]]; then
    "$TIMEOUT_BIN" "$secs" "$@"
  else
    "$@"
  fi
}

if [[ "$DO_BOOTSTRAP" -eq 1 ]]; then
  staging=$(mktemp -d "$BUILD_DIR/bootstrap.XXXXXX")
  trap 'rm -rf -- "$staging"' EXIT
  cp -R "$ROOT/Src" "$staging/Src"
  status=0
  (cd "$staging" && run_with_timeout 60s "$BIN" -db) > "$BUILD_DIR/bootstrap.log" 2>&1 || status=$?
  if ((status != 0)); then
    tail -n 30 "$BUILD_DIR/bootstrap.log" >&2
    if [[ "${AIWN_BOOTSTRAP_BACKTRACE:-0}" == 1 && ("$status" == 134 || "$status" == 139 || "$status" == 132 || "$status" == 135) ]]; then
      debug_stage=$(mktemp -d "$BUILD_DIR/bootstrap-debug.XXXXXX")
      trap 'rm -rf -- "$staging" "$debug_stage"' EXIT
      cp -R "$ROOT/Src" "$debug_stage/Src"
      if command -v lldb >/dev/null; then
        (cd "$debug_stage" && run_with_timeout 90s lldb --batch \
          -o 'settings set target.disable-aslr false' -o run \
          -k 'thread backtrace all' \
          -k 'frame select 5' -k 'register read' -k 'disassemble -s $pc-96 -e $pc+32' \
          -k 'frame select 6' -k 'register read' -k 'disassemble -s $pc-236 -e $pc+32' \
          -- "$BIN" -db) > "$BUILD_DIR/bootstrap-lldb.log" 2>&1 || true
        tail -n 100 "$BUILD_DIR/bootstrap-lldb.log" >&2
      elif command -v gdb >/dev/null; then
        (cd "$debug_stage" && run_with_timeout 90s gdb -batch \
          -ex 'run -db' -ex 'thread apply all bt 20' -ex 'info registers' -ex 'x/24i $pc-48' \
          --args "$BIN") > "$BUILD_DIR/bootstrap-gdb.log" 2>&1 || true
        tail -n 100 "$BUILD_DIR/bootstrap-gdb.log" >&2
      fi
    fi
    exit "$status"
  fi
  grep '^Errs:0 ' "$BUILD_DIR/bootstrap.log"
  cp "$staging/HCRT2.BIN" "$staging/HCRT2.DBG.Z" "$BUILD_DIR/"
  ls -lh "$BIN" "$BUILD_DIR/HCRT2.BIN" "$BUILD_DIR/HCRT2.DBG.Z"
fi
