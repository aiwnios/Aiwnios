#!/usr/bin/env bash
# Build the native Aiwnios binary using Bazel (default) or CMake (--cmake).
#
# Usage:
#   scripts/build-native.sh [--bazel|--cmake] [--backend AIR|CRANELIFT] [--bootstrap] [--build-dir DIR]
#
# Options:
#   --bazel           Use Bazel (default, pinned in .bazelversion).
#   --cmake           Use CMake out-of-tree in build-native/.
#   --backend NAME    Code generator backend: AIR (default) or CRANELIFT.
#   --bootstrap       Also bootstrap HCRT2.BIN and HCRT2.DBG.Z into <build-dir>.
#   --build-dir DIR   Override the output/build directory (default: build-native).
#
# Environment:
#   AIWN_BUILD_SYSTEM Default build system: bazel (default) or cmake.
#   AIWN_BACKEND      Default backend when --backend is not passed (default: AIR).
#   AIWN_BUILD_JOBS   Parallel build jobs (CMake; default: nproc).
#   AIWN_BUILD_TYPE   CMake build type (default: Release).
#   AIWN_CMAKE_ARGS   Extra arguments forwarded to cmake configure.
#   AIWN_BAZEL_ARGS   Extra arguments forwarded to bazel build.
#   AIWN_BOOTSTRAP_BACKTRACE  On a CMake bootstrap abort, retry under LLDB/GDB.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
# shellcheck source=scripts/_bazel_common.sh
source "$ROOT/scripts/_bazel_common.sh"

BUILD_HOST="$(uname -s)"
BUILD_ARCH="$(uname -m)"
case "${BUILD_HOST}" in *BSD*) AIWN_BUILD_SYSTEM=cmake;; esac
case "$BUILD_ARCH" in
  e2k*|elbrus*)
    AIWN_BUILD_SYSTEM=${AIWN_BUILD_SYSTEM:-cmake}
    ;;
esac
BUILD_SYSTEM=${AIWN_BUILD_SYSTEM:-bazel}
BACKEND=${AIWN_BACKEND:-AIR}
BUILD_DIR=""
DO_BOOTSTRAP=0
JOBS=${AIWN_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}
BUILD_TYPE=${AIWN_BUILD_TYPE:-Release}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --bazel) case "${BUILD_HOST}" in *BSD*) echo "BSDs don't have bazeilisk" >&2; exit 1;; *) BUILD_SYSTEM=bazel;; esac; shift ;;
    --cmake) BUILD_SYSTEM=cmake; shift ;;
    --backend) BACKEND="${2:?--backend requires AIR or CRANELIFT}"; shift 2 ;;
    --bootstrap) DO_BOOTSTRAP=1; shift ;;
    --build-dir) BUILD_DIR="$2"; shift 2 ;;
    -h|--help)
      sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 1
      ;;
  esac
done

BUILD_SYSTEM=$(aiwn_norm_build_system "$BUILD_SYSTEM")
case "$BUILD_ARCH" in
  e2k*|elbrus*)
    if [[ "$BUILD_SYSTEM" != cmake ]]; then
      echo "Native Elbrus uses the CMake AIR build; Bazel is not supported on e2k." >&2
      exit 1
    fi
    export CC=${CC:-lcc} CXX=${CXX:-l++}
    ;;
esac
BACKEND=$(printf '%s' "$BACKEND" | tr '[:lower:]' '[:upper:]')
if [[ "$BACKEND" != "AIR" && "$BACKEND" != "CRANELIFT" ]]; then
  echo "Invalid backend: $BACKEND (expected AIR or CRANELIFT)" >&2
  exit 1
fi
if [[ -z "$BUILD_DIR" ]]; then
  if [[ "$BACKEND" == "AIR" ]]; then
    BUILD_DIR="$ROOT/build-native"
  else
    BUILD_DIR="$ROOT/build-native-cranelift"
  fi
fi

mkdir -p "$BUILD_DIR"
BUILD_DIR=$(cd "$BUILD_DIR" && pwd)

if [[ "$BUILD_SYSTEM" == "bazel" ]]; then
  BAZEL_FLAGS=(--compilation_mode=opt)
  if [[ "$BACKEND" == "CRANELIFT" ]]; then
    BAZEL_FLAGS+=(--//bazel:backend=cranelift)
  fi
  if [[ "${CC:-}" == *clang* ]]; then
    BAZEL_FLAGS=(--config=clang --config=release)
    if [[ "$BACKEND" == "CRANELIFT" ]]; then
      BAZEL_FLAGS+=(--//bazel:backend=cranelift)
    fi
  fi
  if [[ -n "${AIWN_BAZEL_ARGS:-}" ]]; then
    # shellcheck disable=SC2206
    BAZEL_FLAGS+=(${AIWN_BAZEL_ARGS})
  fi

  TARGETS=(//:aiwnios)
  if [[ "$DO_BOOTSTRAP" -eq 1 ]]; then
    TARGETS+=(//:hcrt)
  fi

  (cd "$ROOT" && aiwn_bazel build "${BAZEL_FLAGS[@]}" "${TARGETS[@]}")
  cp -fL "$ROOT/bazel-bin/aiwnios" "$BUILD_DIR/aiwnios"
  chmod +x "$BUILD_DIR/aiwnios"
  echo "Built native binary via Bazel ($BACKEND): $BUILD_DIR/aiwnios"
  if [[ "$DO_BOOTSTRAP" -eq 1 ]]; then
    cp -fL "$ROOT/bazel-bin/HCRT2.BIN" "$ROOT/bazel-bin/HCRT2.DBG.Z" "$BUILD_DIR/"
    ls -lh "$BUILD_DIR/aiwnios" "$BUILD_DIR/HCRT2.BIN" "$BUILD_DIR/HCRT2.DBG.Z"
  fi
  exit 0
fi

# ---- CMake path (--cmake) ----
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
echo "Built native binary via CMake ($BACKEND): $BIN"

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
