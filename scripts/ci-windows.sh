#!/usr/bin/env bash
# Build and run one Windows combination in GitHub CI via MinGW and Wine.
set -euo pipefail

toolchain=${1:?expected gnu or clang}
backend=${2:-AIR}
case "$toolchain/$backend" in
  gnu/AIR|clang/AIR) ;;
  *) echo "Unsupported configuration: $toolchain/$backend" >&2; exit 2 ;;
esac
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
build_dir="build-win64-$toolchain-$backend"
export WINEPREFIX="${RUNNER_TEMP:-${TMPDIR:-/tmp}}/aiwn-wine-$toolchain-$backend"
stage=$(mktemp -d)
trap 'wineserver -k 2>/dev/null || true; rm -rf -- "$stage" "$WINEPREFIX"' EXIT

mkdir -p "$build_dir"
if [ -n "${AIWN_PREBUILT_BIN:-}" ]; then
  cp -L "$AIWN_PREBUILT_BIN" "$build_dir/aiwnios.exe"
else
  extra_cmake=()
  if [ "$toolchain" = "clang" ]; then
    extra_cmake+=(-DAIWN_CLANG=ON)
  fi
  cmake -S . -B "$build_dir" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake \
    -DAIWN_MINGW_SDL2_DIR=/tmp/sdl2-mingw/x86_64-w64-mingw32/lib/cmake/SDL2 \
    -DAIWN_BACKEND="$backend" -DAIWN_SKIP_BOOTSTRAP=ON -DAIWN_LTO=OFF \
    -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$PWD/${build_dir}" "${extra_cmake[@]}"
  cmake --build "$build_dir" --target aiwnios --parallel "$(nproc)"
fi
test -s "$build_dir/aiwnios.exe"

WINE=$(command -v wine64 || command -v wine || echo /usr/lib/wine/wine64)
test -x "$WINE"
if [ -f /tmp/sdl2-mingw/x86_64-w64-mingw32/bin/SDL2.dll ]; then
  cp /tmp/sdl2-mingw/x86_64-w64-mingw32/bin/SDL2.dll "$build_dir/"
fi
export SDL_VIDEODRIVER=dummy WINEDLLOVERRIDES="mscoree,mshtml="
cp -R "$root/Src" "$root/God" "$root/Doc" "$stage/"
(cd "$stage" && timeout 60s "$WINE" "$root/${build_dir}/aiwnios.exe" -db) > "$build_dir/bootstrap.log" 2>&1 || {
  tail -n 40 "$build_dir/bootstrap.log" >&2
  exit 1
}
if ! tr -d '\r' < "$build_dir/bootstrap.log" | grep -E '^Errs:0 '; then
  tail -n 40 "$build_dir/bootstrap.log" >&2
  exit 1
fi

cat > "$stage/smoke.HC" <<'EOF'
I64 Add(I64 a, I64 b) { return a + b; }
"SMOKE_OK:%d\n", Add(20, 22);
ExitAiwnios;
EOF
out=$(timeout 20s "$WINE" "$root/${build_dir}/aiwnios.exe" -c -t "$stage" smoke.HC 2>&1 | tr -d '\r')
grep -Eq '^SMOKE_OK:42[[:space:]]*$' <<< "$out" || { echo "$out" >&2; exit 1; }

cp "$root/tests/t/t_mp_threads.HC" "$stage/t_mp_threads.HC"
cat > "$stage/run_mp.HC" <<'EOF'
#include "t_mp_threads.HC";
ExitAiwnios;
EOF
out=$(timeout 30s "$WINE" "$root/${build_dir}/aiwnios.exe" -c -t "$stage" run_mp.HC 2>&1 | tr -d '\r')
grep -Eq '^MP_THREADS_PASS([[:space:]]|$)' <<< "$out" || { echo "$out" >&2; exit 1; }

cp "$root/tests/t/t_bounds_check.HC" "$stage/t_bounds_check.HC"
out=$(timeout 30s "$WINE" "$root/${build_dir}/aiwnios.exe" -a -c -t "$stage" t_bounds_check.HC 2>&1 | tr -d '\r')
grep -Eq '^CLEAN_OK:5,12345678[[:space:]]*$' <<< "$out" \
  && grep -Eq 'AIWN BOUNDS: heap-buffer-overflow.*width=1.*shadow=0x05' <<< "$out" \
  && grep -Eq 'AIWN BOUNDS: heap-buffer-overflow.*width=4, bad_off=\+2' <<< "$out" \
  && grep -Eq 'AIWN BOUNDS: heap-use-after-free.*shadow=0xfd' <<< "$out" \
  && grep -Eq '^BOUNDS_TEST_DONE[[:space:]]*$' <<< "$out" \
  || { echo "$out" >&2; exit 1; }
python3 -B "$root/tests/check_dbg_info.py" \
  --dbg "$stage/HCRT2.DBG.Z" --bin "$stage/HCRT2.BIN" \
  --exe "$root/${build_dir}/aiwnios.exe" --root "$root" --timeout 60 \
  --runner "$WINE"
echo "WINDOWS MINGW $toolchain / $backend TESTS PASSED"
