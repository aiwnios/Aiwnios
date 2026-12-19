#!/usr/bin/env bash
# Verify the harnesses that exist in the tree but are not reached by any gate:
#   - vendor/air/tests/mc/verify_sched_operands.c
#       Real sched.c operand-window collector and growth-failure paths. It is a
#       standalone TU (it includes sched.c itself and must not be linked with
#       another copy); AIR's CMake registers it, AIR's verify-models.sh does not.
#   - tests/mc/test_heap_ownership.c
#       Real c/mem.c data heaps under ASan+UBSan AND TSan. TSan is meaningful on
#       x86-64/AArch64/RV64 where c/mem.c's allocator locks are compiler-visible
#       atomics; on other targets the locked bit ops are inline asm that TSan
#       cannot see.
#   - vendor/air/tests/mc/verify_sort.c with __SIZEOF_INT128__ undefined
#       The portable node-power branch that the normal AIR build never compiles.
#   - tests/mc/win32_native_api.c under MinGW + Wine (when available)
#       Real Win64 APIs, not the Linux waitable-object shim.
#
# Usage:
#   scripts/verify-orphans.sh [--win32-only]
#
# Environment:
#   CC                 Native C compiler (default: clang)
#   AIWN_AIR_DIR       AIR checkout (default: <root>/vendor/air)
#   AIWN_MINGW_CC      MinGW cross compiler (default: x86_64-w64-mingw32-gcc)
#   AIWN_WINE          Wine binary (default: wine64, then wine)
#   AIWN_REQUIRE_WINE  Set to 1 to fail (not skip) when MinGW/Wine are absent.
#
# --win32-only runs just the MinGW/Wine verifier and requires both tools.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CC="${CC:-clang}"
MINGW_CC="${AIWN_MINGW_CC:-x86_64-w64-mingw32-gcc}"
AIR_DIR="${AIWN_AIR_DIR:-$ROOT_DIR/vendor/air}"

WIN32_ONLY=0
for arg in "$@"; do
  case "$arg" in
    --win32-only) WIN32_ONLY=1 ;;
    -h|--help)
      sed -n '2,27p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      echo "Unknown option: $arg" >&2
      exit 2
      ;;
  esac
done

BUILD_DIR="$(mktemp -d "${TMPDIR:-/tmp}/aiwn-orphans.XXXXXX")"
trap 'rm -rf -- "$BUILD_DIR"' EXIT

passed=0
failed=0
skipped=0
step_pass() { echo "  [PASS] $1"; passed=$((passed + 1)); }
step_fail() { echo "  [FAIL] $1" >&2; failed=$((failed + 1)); }
step_skip() { echo "  [SKIP] $1"; skipped=$((skipped + 1)); }

# run <label> <command...>: run one verifier, keep going after a failure so a
# single run reports every broken harness instead of stopping at the first.
run() {
  local label="$1"
  shift
  echo "--- $label"
  set +e
  "$@"
  local rc=$?
  set -e
  if (( rc == 0 )); then step_pass "$label"; else step_fail "$label (rc=$rc)"; fi
}

resolve_air_dir() {
  local air_dir="$AIR_DIR"
  if [[ ! -f "$air_dir/src/sched.c" ]]; then
    local common_dir
    common_dir="$(git -C "$ROOT_DIR" rev-parse --git-common-dir 2>/dev/null || true)"
    if [[ -n "$common_dir" ]]; then
      local candidate
      candidate="$(cd "$ROOT_DIR" && cd "$common_dir/.." && pwd)/vendor/air"
      if [[ -f "$candidate/src/sched.c" ]]; then
        air_dir="$candidate"
      fi
    fi
  fi
  if [[ ! -f "$air_dir/src/sched.c" ]]; then
    echo "[ERROR] $air_dir/src/sched.c not found (run git submodule update --init vendor/air or set AIWN_AIR_DIR)" >&2
    return 1
  fi
  printf '%s\n' "$air_dir"
}

numa_libs() {
  if printf 'int main(void){return 0;}\n' | "$CC" -x c - -lnuma -o "$BUILD_DIR/numa_probe" 2>/dev/null; then
    printf '%s\n' -lnuma
  fi
}

run_sched_operands() {
  local air_dir="$1"
  local src="$air_dir/tests/mc/verify_sched_operands.c"
  if [[ ! -f "$src" ]]; then
    step_skip "AIR scheduler operand verifier (not present at $src)"
    return
  fi
  "$CC" -std=c11 -O1 -g -fno-omit-frame-pointer -Wall -Wextra -Werror \
    -Wno-unused-function -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$air_dir/include" -I"$air_dir/src" \
    "$src" -o "$BUILD_DIR/verify_sched_operands"
  "$BUILD_DIR/verify_sched_operands"
}

run_heap_ownership() {
  local extra=()
  local numa
  numa="$(numa_libs)"
  if [[ -n "$numa" ]]; then extra+=("$numa"); fi
  local common=(-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -pthread -I"$ROOT_DIR/c")
  local srcs=("$ROOT_DIR/tests/mc/test_heap_ownership.c" "$ROOT_DIR/c/mem.c" "$ROOT_DIR/c/cque.c")

  "$CC" "${common[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all \
    "${srcs[@]}" "${extra[@]}" -o "$BUILD_DIR/heap_ownership_asan"
  "$BUILD_DIR/heap_ownership_asan"

  "$CC" "${common[@]}" -fsanitize=thread -fno-omit-frame-pointer \
    "${srcs[@]}" "${extra[@]}" -o "$BUILD_DIR/heap_ownership_tsan"
  "$BUILD_DIR/heap_ownership_tsan"
}

run_portable_sort() {
  local air_dir="$1"
  local src="$air_dir/tests/mc/verify_sort.c"
  if [[ ! -f "$src" ]]; then
    step_skip "portable AIR sort verifier (not present at $src)"
    return
  fi
  # -U__SIZEOF_INT128__ forces the shipped portable node-power loop; the
  # ordinary AIR build only ever compiles the __int128 fast path.
  "$CC" -std=c11 -O1 -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$air_dir/include" -U__SIZEOF_INT128__ \
    "$src" -o "$BUILD_DIR/verify_sort_portable"
  "$BUILD_DIR/verify_sort_portable"
}

wine_available() {
  command -v "$MINGW_CC" >/dev/null 2>&1 &&
    { command -v "${AIWN_WINE:-wine64}" >/dev/null 2>&1 ||
      command -v "${AIWN_WINE:-wine}" >/dev/null 2>&1 ||
      [[ -x "${AIWN_WINE:-}" ]]; }
}

win32_tool() {
  if command -v "${AIWN_WINE:-wine64}" >/dev/null 2>&1; then
    command -v "${AIWN_WINE:-wine64}"
  else
    command -v "${AIWN_WINE:-wine}"
  fi
}

run_win32_native() {
  local wine prefix log exe
  wine="$(win32_tool)"
  prefix="$BUILD_DIR/wineprefix"
  log="$BUILD_DIR/win32_native.log"
  exe="$BUILD_DIR/win32-native-api.exe"

  "$MINGW_CC" -std=gnu11 -O2 -Wall -Wextra -Werror -I"$ROOT_DIR/c" \
    "$ROOT_DIR/tests/mc/win32_native_api.c" "$ROOT_DIR/c/cque.c" \
    -lntdll -o "$exe"

  mkdir -p "$prefix"
  set +e
  WINEPREFIX="$prefix" WINEDEBUG=-all WINEDLLOVERRIDES='mscoree,mshtml=' \
    timeout 180 "$wine" "$exe" >"$log" 2>&1
  local rc=$?
  WINEPREFIX="$prefix" wineserver -k 2>/dev/null || true
  set -e
  local text
  text="$(tr -d '\r' <"$log")"
  grep -Ev '^(MESA|fixme:|wine:)' <<<"$text" || true
  if (( rc != 0 )); then
    echo "wine exited rc=$rc" >&2
    return "$rc"
  fi
  grep -q 'WIN32_NATIVE_API_PASS' <<<"$text"
}

if (( WIN32_ONLY )); then
  if wine_available; then
    run "Win32 native API (MinGW + Wine)" run_win32_native
  else
    step_fail "Win32 native API requires $MINGW_CC and Wine"
  fi
else
  air_dir="$(resolve_air_dir)"
  echo "================================================================"
  echo " Orphaned verifier gate (AIR=$air_dir)"
  echo "================================================================"

  run "AIR scheduler operand verifier (real sched.c)" run_sched_operands "$air_dir"
  run "Heap ownership (real c/mem.c, ASan+UBSan + TSan)" run_heap_ownership
  run "Portable AIR sort branch (-U__SIZEOF_INT128__)" run_portable_sort "$air_dir"

  if wine_available; then
    run "Win32 native API (MinGW + Wine)" run_win32_native
  elif [[ "${AIWN_REQUIRE_WINE:-0}" == "1" ]]; then
    step_fail "Win32 native API requires $MINGW_CC and Wine (AIWN_REQUIRE_WINE=1)"
  else
    step_skip "Win32 native API (needs $MINGW_CC and Wine)"
  fi
fi

echo ""
echo "[verify-orphans] $passed passed, $failed failed, $skipped skipped."
if (( failed != 0 )); then
  echo "[verify-orphans] FAILED." >&2
  exit 1
fi
echo "[verify-orphans] ALL ORPHANED VERIFIERS PASSED."
