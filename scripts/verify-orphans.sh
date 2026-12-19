#!/usr/bin/env bash
# Verify Aiwnios harnesses not reached by the ordinary gates:
#   - tests/mc/test_heap_ownership.c
#       Real c/mem.c data heaps under ASan+UBSan AND TSan. TSan is meaningful on
#       x86-64/AArch64/RV64 where c/mem.c's allocator locks are compiler-visible
#       atomics; other targets use inline asm that TSan cannot see.
#   - tests/mc/win32_native_api.c under MinGW + Wine (when available)
#       Real Win64 APIs, not the Linux waitable-object shim.
# AIR-side orphans live in vendor/air/scripts/verify-orphans.sh and its CTest.
#
# Usage:
#   scripts/verify-orphans.sh [--win32-only]
#
# Environment:
#   CC                 Native C compiler (default: clang)
#   AIWN_MINGW_CC      MinGW cross compiler (default: x86_64-w64-mingw32-gcc)
#   AIWN_WINE          Wine binary (default: wine64, then wine)
#   AIWN_REQUIRE_WINE  Set to 1 to fail (not skip) when MinGW/Wine are absent.
#
# --win32-only runs just the MinGW/Wine verifier and requires both tools.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CC="${CC:-clang}"
MINGW_CC="${AIWN_MINGW_CC:-x86_64-w64-mingw32-gcc}"

WIN32_ONLY=0
for arg in "$@"; do
  case "$arg" in
    --win32-only) WIN32_ONLY=1 ;;
    -h|--help)
      sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//'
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

numa_libs() {
  if printf 'int main(void){return 0;}\n' | "$CC" -x c - -lnuma -o "$BUILD_DIR/numa_probe" 2>/dev/null; then
    printf '%s\n' -lnuma
  fi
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
  echo "================================================================"
  echo " Aiwnios orphaned verifiers"
  echo "================================================================"
  run "Heap ownership (real c/mem.c, ASan+UBSan + TSan)" run_heap_ownership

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
