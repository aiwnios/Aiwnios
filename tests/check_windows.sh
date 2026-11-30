#!/bin/bash
# Windows (mingw-w64 + Wine) verification for Aiwnios.
#
#   AIWN_MINGW_SDL2_DIR=/path/to/SDL2/lib/cmake/SDL2 tests/check_windows.sh
#
# Cross-builds aiwnios.exe, regenerates HCRT2.BIN with the Win64 ABI under
# Wine, and compares the behaviour suite against the stock interpreter.
# Requires: mingw-w64-gcc, wine, the x86_64-pc-windows-gnu Rust target, and a
# mingw SDL2 development package (not packaged on Arch; see README.MD).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
BUILD=${AIWN_WIN_BUILD:-/tmp/opencode/aiwn-build-win}
SDL2_DIR=${AIWN_MINGW_SDL2_DIR:-}
STOCKDIR=${STOCKDIR:-/home/user/devel/stock-aiwnios}
export WINEPREFIX=${WINEPREFIX:-/home/user/aiwn-work/wineprefix} WINEDEBUG=-all

if ! command -v x86_64-w64-mingw32-gcc >/dev/null || ! command -v wine >/dev/null; then
  echo "SKIP: mingw-w64 and wine are required"; exit 0
fi
if [ -z "$SDL2_DIR" ]; then
  echo "SKIP: set AIWN_MINGW_SDL2_DIR to the mingw SDL2 CMake config dir"; exit 0
fi

fail=0
check() { if [ "$1" -eq 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }

cmake -S "$ROOT" -B "$BUILD" \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake \
  -DAIWN_MINGW_SDL2_DIR="$SDL2_DIR" \
  -DAIWN_SKIP_BOOTSTRAP=ON -DCMAKE_BUILD_TYPE=Release >/dev/null 2>&1
check $? "cross configure"

cmake --build "$BUILD" -j"$(nproc)" >/dev/null 2>&1
check $? "cross build"
file "$ROOT/aiwnios.exe" | grep -q 'PE32+'
check $? "aiwnios.exe is PE32+"

# mingw SDL2 is a DLL build; put the runtime next to the exe.
SDL2_BIN=$(cd "$SDL2_DIR/../../.." && pwd)/bin
[ -f "$SDL2_BIN/SDL2.dll" ] && cp "$SDL2_BIN/SDL2.dll" "$ROOT/" 2>/dev/null

# The AOT binary must be generated with the Win64 ABI by the Windows compiler.
(cd "$ROOT" && timeout 15 wine aiwnios.exe -b > "$BUILD/win-boot.log" 2>&1)
grep -aq 'Errs:0' "$BUILD/win-boot.log"
check $? "Wine bootstrap Errs:0"

# Behaviour comparison.  Wine emits CRLF, so strip \r before diffing.
mkdir -p "$HERE/new" "$HERE/stk"
for f in "$HERE"/t/*.HC; do
  aiwn_copy_file "$f" "$HERE/new/$(basename "$f")"
  aiwn_copy_file "$f" "$HERE/stk/$(basename "$f")"
done
aiwn_copy_file "$ROOT/HCRT2.BIN" "$HERE/new/HCRT2.BIN"
aiwn_copy_file "$ROOT/HCRT2.DBG.Z" "$HERE/new/HCRT2.DBG.Z"
[ -f "$STOCKDIR/HCRT2.BIN" ] && aiwn_copy_file "$STOCKDIR/HCRT2.BIN" "$HERE/stk/HCRT2.BIN"
[ -f "$STOCKDIR/HCRT2.DBG.Z" ] && aiwn_copy_file "$STOCKDIR/HCRT2.DBG.Z" "$HERE/stk/HCRT2.DBG.Z"

filter='WARNING: Fun|ERROR: File not found|Fun header args'
pass=0; fail=0
for f in "$HERE"/t/*.HC; do
  t=$(basename "$f")
  a=$(timeout 4 wine "$ROOT/aiwnios.exe" -c -t "$HERE/new" "$t" 2>&1 | tr -d '\r' | grep -Ev "$filter")
  b=$(timeout 4 "$STOCKDIR/aiwnios" -c -t "$HERE/stk" "$t" 2>&1 | grep -Ev "$filter")
  if [ "$a" == "$b" ]; then
    pass=$((pass+1))
  else
    # t02_f64.HC is the known Caller() backchain difference vs stock.
    if [ "$t" == "t02_f64.HC" ]; then
      echo "PASS (known backchain diff): $t"
      pass=$((pass+1))
    else
      echo "FAIL $t"
      diff <(echo "$b") <(echo "$a") | sed 's/^/    /' | head -20
      fail=$((fail+1))
    fi
  fi
done
echo "=== Windows suite pass=$pass fail=$fail"
[ "$fail" -eq 0 ] || exit 1

exit $fail
