#!/usr/bin/env bash
# Build (or reuse cached) OpenE2K/qemu-e2k pinned to a verified commit SHA,
# run standalone AIR E2K backend unit tests, and execute real AIR-compiled
# E2K machine-code ELF binaries live under qemu-e2k.
#
# Usage:
#   scripts/test-qemu-e2k.sh [--build-only]
#
# Env:
#   AIWN_CI_ROOT            Base directory for build/cache (default: /tmp/aiwn-local-ci)
#   AIWN_QEMU_E2K_BIN       Override path to qemu-e2k binary (default: $AIWN_CI_ROOT/qemu-e2k/qemu-e2k)
#   AIWN_E2K_AIR_BUILD_DIR  AIR CMake build directory (default: $AIWN_CI_ROOT/e2k-air)
#   AIWN_E2K_AIR_CMAKE_ARGS Extra CMake flags for vendor/air
#   AIWN_BUILD_JOBS         Parallel build jobs
#   CC                      Host C compiler (default: cc)
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CI_ROOT=${AIWN_CI_ROOT:-/tmp/aiwn-local-ci}
JOBS=${AIWN_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN)}

QEMU_E2K_REPO="https://github.com/OpenE2K/qemu-e2k.git"
# Pinned e2k branch HEAD ("target/e2k: move getfzs/getfzd to helpers", 2025-04-19)
QEMU_E2K_SHA="ebc4bbdbe5d74bbf5a59784f697a6df64a9aa299"

QEMU_BIN_DEFAULT="$CI_ROOT/qemu-e2k/qemu-e2k"
QEMU_BIN="${AIWN_QEMU_E2K_BIN:-$QEMU_BIN_DEFAULT}"
QEMU_STAMP="${QEMU_BIN}.sha"
AIR_BDIR="${AIWN_E2K_AIR_BUILD_DIR:-$CI_ROOT/e2k-air}"
AIR_DIR="${AIWN_AIR_DIR:-$ROOT/vendor/air}"
if [[ ! -f "$AIR_DIR/CMakeLists.txt" ]]; then
  common_git=$(git -C "$ROOT" rev-parse --git-common-dir 2>/dev/null || true)
  if [[ -n "$common_git" && -f "$(dirname "$common_git")/vendor/air/CMakeLists.txt" ]]; then
    AIR_DIR="$(cd "$(dirname "$common_git")/vendor/air" && pwd)"
  fi
fi

BUILD_ONLY=0
while (($#)); do
  case "$1" in
    --build-only) BUILD_ONLY=1; shift ;;
    -h|--help) sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "Unknown option: $1" >&2; exit 2 ;;
  esac
done

verify_qemu_bin() {
  local bin=$1
  [[ -x "$bin" ]] || return 1
  "$bin" --version >/dev/null 2>&1
}

ensure_qemu_e2k() {
  if [[ -n "${AIWN_QEMU_E2K_BIN:-}" ]]; then
    if ! verify_qemu_bin "$QEMU_BIN"; then
      echo "FAIL: AIWN_QEMU_E2K_BIN=$QEMU_BIN is missing or not runnable" >&2
      exit 1
    fi
    echo "==> Using caller-provided qemu-e2k: $QEMU_BIN"
    "$QEMU_BIN" --version | head -n 1
    return 0
  fi

  if [[ -f "$QEMU_STAMP" ]] && [[ "$(cat "$QEMU_STAMP" 2>/dev/null || true)" == "$QEMU_E2K_SHA" ]] && verify_qemu_bin "$QEMU_BIN"; then
    echo "==> Reusing cached qemu-e2k ($QEMU_E2K_SHA): $QEMU_BIN"
    "$QEMU_BIN" --version | head -n 1
    return 0
  fi

  for tool in git ninja pkg-config python3; do
    command -v "$tool" >/dev/null 2>&1 || {
      echo "FAIL: missing required tool '$tool' to build OpenE2K/qemu-e2k" >&2
      exit 1
    }
  done

  local work
  work=$(mktemp -d "${TMPDIR:-/tmp}/aiwn-qemu-e2k-build.XXXXXX")
  trap 'rm -rf -- "$work"' RETURN

  local src_dir="$work/src"
  local bld_dir="$work/build"
  mkdir -p "$src_dir" "$bld_dir" "$(dirname "$QEMU_BIN")"

  echo "==> Fetching OpenE2K/qemu-e2k @ $QEMU_E2K_SHA"
  git -C "$src_dir" init -q
  git -C "$src_dir" remote add origin "$QEMU_E2K_REPO"
  git -C "$src_dir" fetch --depth 1 origin "$QEMU_E2K_SHA"
  git -C "$src_dir" checkout -q --detach FETCH_HEAD

  echo "==> Configuring qemu-e2k (e2k-linux-user)"
  (
    cd "$bld_dir"
    "$src_dir/configure" \
      --target-list=e2k-linux-user \
      --disable-docs \
      --disable-werror \
      --disable-system \
      --enable-linux-user \
      --disable-tools \
      --disable-guest-agent \
      --disable-capstone \
      --disable-libdw \
      --disable-fuse \
      --disable-bpf
  )

  echo "==> Building qemu-e2k with $JOBS jobs"
  ninja -C "$bld_dir" -j"$JOBS" qemu-e2k
  cp "$bld_dir/qemu-e2k" "$QEMU_BIN"
  if command -v strip >/dev/null 2>&1; then
    strip "$QEMU_BIN"
  fi
  chmod 0755 "$QEMU_BIN"
  printf '%s\n' "$QEMU_E2K_SHA" > "$QEMU_STAMP"
  echo "==> Built & cached qemu-e2k: $(ls -lh "$QEMU_BIN" | awk '{print $5, $9}')"
  "$QEMU_BIN" --version | head -n 1
}

ensure_qemu_e2k
if ((BUILD_ONLY)); then
  exit 0
fi

echo "==> [e2k 1/3] Building & testing standalone vendor/air E2K backend"
cmake_args=(
  -S "$AIR_DIR"
  -B "$AIR_BDIR"
  -DCMAKE_BUILD_TYPE=Release
  -DAIR_BUILD_TESTS=ON
  -DAIR_ENABLE_E2K_BACKEND=ON
)
case "$(uname -m)" in
  e2k*|elbrus*)
    cmake_args+=(-DCMAKE_C_COMPILER="${CC:-lcc}")
    ;;
esac
if [[ -n "${AIWN_E2K_AIR_CMAKE_ARGS:-}" ]]; then
  # shellcheck disable=SC2206
  cmake_args+=(${AIWN_E2K_AIR_CMAKE_ARGS})
fi
cmake "${cmake_args[@]}"
cmake --build "$AIR_BDIR" --parallel "$JOBS"
ctest --test-dir "$AIR_BDIR" --output-on-failure -R 'e2k'

echo "==> [e2k 2/3] Executing AIR-compiled E2K ELF machine code live under qemu-e2k"
ELF_WORK=$(mktemp -d "${TMPDIR:-/tmp}/aiwn-qemu-e2k-elf.XXXXXX")
trap 'rm -rf -- "$ELF_WORK"' EXIT
HOST_CC=${CC:-cc}
case "$(uname -m)" in
  e2k*|elbrus*) HOST_CC=${CC:-lcc} ;;
esac
"$HOST_CC" -std=gnu11 -O2 -Wall -Wextra \
  -I"$AIR_DIR/include" -I"$AIR_DIR/src" \
  "$ROOT/tests/backend/e2k/run_qemu_e2k_elf.c" \
  "$AIR_BDIR/libair.a" -lm -o "$ELF_WORK/run_qemu_e2k_elf"
"$ELF_WORK/run_qemu_e2k_elf" "$QEMU_BIN" "$ELF_WORK"

echo "==> [e2k 3/3] Running standalone E2K host contract checks"
CC="$HOST_CC" bash "$ROOT/tests/backend/e2k/test_config_defaults.sh"
python3 -B "$ROOT/tests/backend/e2k/test_audit_context.py"

echo "PASS: qemu-e2k + AIR E2K live verification succeeded"
