#!/usr/bin/env bash
# Build the WebAssembly HCRT image, slim Emscripten runtime, and gzipped assets
# using Bazel (default) or CMake (--cmake).
#
# Usage:
#   scripts/build-wasm.sh [--bazel|--cmake] [--dev|--release] [BUILD_DIR]
#
# Options:
#   --bazel            Use Bazel (default, pinned in .bazelversion).
#   --cmake            Use CMake + Emscripten via wasm/build.sh.
#   --dev              Bazel only: use --config=wasm-dev (no LTO, fast iteration).
#   --release          Bazel only: use --config=wasm-release (full LTO, default).
#
# Output:
#   Bazel: bazel-bin/wasm_site/ (also copied to BUILD_DIR/site if BUILD_DIR is given)
#   CMake: build-wasm/site/ (or BUILD_DIR/site)
#
# Environment:
#   AIWN_BUILD_SYSTEM  Default build system: bazel (default) or cmake.
#   AIWN_BAZEL_ARGS    Extra arguments forwarded to bazel build.
#   AIWN_BUILD_JOBS    Parallel build jobs (CMake; default: nproc).
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
# shellcheck source=scripts/_bazel_common.sh
source "$ROOT/scripts/_bazel_common.sh"

BUILD_HOST="$(uname -s)"
case "${BUILD_HOST}" in *BSD*) AIWN_BUILD_SYSTEM=cmake;; esac
BUILD_SYSTEM=${AIWN_BUILD_SYSTEM:-bazel}
WASM_PROFILE="wasm-release"
POS_ARGS=()

while [[ $# -gt 0 ]]; do
  case "$1" in
    --bazel) case "${BUILD_HOST}" in *BSD*) echo "BSDs don't have bazeilisk" >&2; exit 1;; *) BUILD_SYSTEM=bazel;; esac; shift ;;
    --cmake) BUILD_SYSTEM=cmake; shift ;;
    --dev) WASM_PROFILE="wasm-dev"; shift ;;
    --release) WASM_PROFILE="wasm-release"; shift ;;
    -h|--help)
      sed -n '2,21p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      POS_ARGS+=("$1"); shift ;;
  esac
done

BUILD_SYSTEM=$(aiwn_norm_build_system "$BUILD_SYSTEM")

if [[ "$BUILD_SYSTEM" == "bazel" ]]; then
  BAZEL_FLAGS=("--config=${WASM_PROFILE}")
  if [[ -n "${AIWN_BAZEL_ARGS:-}" ]]; then
    # shellcheck disable=SC2206
    BAZEL_FLAGS+=(${AIWN_BAZEL_ARGS})
  fi
  (cd "$ROOT" && aiwn_bazel build "${BAZEL_FLAGS[@]}" //:wasm_site)
  if [[ ${#POS_ARGS[@]} -gt 0 ]]; then
    DEST="${POS_ARGS[0]}/site"
    mkdir -p "$DEST"
    cp -RfL "$ROOT/bazel-bin/wasm_site/." "$DEST/"
    echo "Built WASM site via Bazel ($WASM_PROFILE): $DEST"
  else
    echo "Built WASM site via Bazel ($WASM_PROFILE): $ROOT/bazel-bin/wasm_site"
  fi
  exit 0
fi

# ---- CMake path (--cmake) ----
# Auto-load Arch/Linux Emscripten environment if emcmake is not yet on PATH.
if ! command -v emcmake >/dev/null 2>&1; then
  if [[ -f /etc/profile.d/emscripten.sh ]]; then
    # shellcheck disable=SC1091
    source /etc/profile.d/emscripten.sh
  fi
fi

exec "$ROOT/wasm/build.sh" "${POS_ARGS[@]}"
