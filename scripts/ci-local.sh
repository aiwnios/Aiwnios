#!/usr/bin/env bash
# Run all locally testable CI targets on an x86_64 Linux host.
# Covers:
#   x64     - Linux x86_64 (gnu, clang+mold) x (MIR, CRANELIFT)
#   arm64   - Linux AArch64 (gnu, clang+mold) x (MIR, CRANELIFT) via qemu-aarch64
#   riscv64 - Linux RISC-V 64 (gnu, clang+mold) x (MIR, CRANELIFT) via qemu-riscv64
#   win64   - Windows x86_64 MinGW (gnu, clang+lld) x (MIR, CRANELIFT) via Wine
#   wasm    - WebAssembly wasm64 (MIR, CRANELIFT) via Emscripten + Node.js
#   gui     - Native Xvfb GUI tests (Talons + Varoom + workloads) on MIR & CRANELIFT
#   browser - Real browser WASM tests (Chromium 137+, Firefox 153+) via Playwright
#   lint    - clang-tidy + cargo clippy
#
# Usage:
#   scripts/ci-local.sh                    # Run all suites
#   scripts/ci-local.sh x64 win64          # Run selected suites
#   AIWN_CI_ROOT=/tmp/aiwn-ci scripts/ci-local.sh
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CI_ROOT=${AIWN_CI_ROOT:-/tmp/aiwn-local-ci}
JOBS=${AIWN_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN)}
mkdir -p "$CI_ROOT"

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'
  exit 0
fi

SUITES=("$@")
if [[ "${#SUITES[@]}" -eq 0 ]]; then
  SUITES=(x64 arm64 riscv64 win64 wasm gui browser lint)
fi

PASS=()
FAIL=()
run_case() {
  local name=$1
  shift
  printf '\n================ [CI] %s ================\n' "$name"
  if "$@"; then
    PASS+=("$name")
  else
    echo "FAILED: $name" >&2
    FAIL+=("$name")
  fi
}

ensure_sdl2_stub() {
  local arch=$1 cc=$2 dir="$CI_ROOT/sdl2-stub-$arch"
  if [[ -f "$dir/lib/libSDL2.so" && -f "$dir/lib/cmake/SDL2/SDL2Config.cmake" ]]; then
    return 0
  fi
  mkdir -p "$dir/lib/cmake/SDL2" "$dir/include/SDL2"
  ln -sfn /usr/include/SDL2/* "$dir/include/SDL2/"
  python3 - "$ROOT" "$dir" "$cc" <<'PY'
import os, re, subprocess, sys
root, out, cc = sys.argv[1], sys.argv[2], sys.argv[3]
syms = set()
for r, _, files in os.walk(os.path.join(root, "c")):
    for fn in files:
        if fn.endswith((".c", ".h", ".inc")):
            syms.update(re.findall(r"\bSDL_[A-Za-z0-9_]+\b", open(os.path.join(r, fn)).read()))
fn_syms = sorted(s for s in syms if not s.isupper())
stub = os.path.join(out, "stub.c")
with open(stub, "w") as f:
    for s in fn_syms:
        f.write(f"long {s}(void) {{ return 0; }}\n")
subprocess.check_call([cc, "-shared", "-fPIC", "-o", os.path.join(out, "lib/libSDL2.so"), stub])
PY
  cat > "$dir/lib/cmake/SDL2/SDL2Config.cmake" <<EOF
set(SDL2_FOUND TRUE)
set(SDL2_INCLUDE_DIRS "$dir/include;$dir/include/SDL2")
add_library(SDL2::SDL2 SHARED IMPORTED)
set_target_properties(SDL2::SDL2 PROPERTIES
  IMPORTED_LOCATION "$dir/lib/libSDL2.so"
  INTERFACE_INCLUDE_DIRECTORIES "$dir/include;$dir/include/SDL2")
EOF
}

run_x64() {
  local tc=$1 be=$2
  local bdir="$CI_ROOT/x64-$tc-$be"
  if [[ "$tc" == "clang" ]]; then
    CC=clang CXX=clang++ AIWN_BUILD_JOBS="$JOBS" \
      "$ROOT/scripts/test-native.sh" --backend "$be" --build-dir "$bdir"
  else
    CC=gcc CXX=g++ AIWN_BUILD_JOBS="$JOBS" \
      "$ROOT/scripts/test-native.sh" --backend "$be" --build-dir "$bdir"
  fi
}

run_arm64() {
  local tc=$1 be=$2
  local bdir="$CI_ROOT/arm64-$tc-$be"
  ensure_sdl2_stub aarch64 aarch64-linux-gnu-gcc
  local extra=()
  if [[ "$tc" == "clang" ]]; then
    extra+=(
      -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_ASM_COMPILER=clang
      -DCMAKE_C_COMPILER_TARGET=aarch64-linux-gnu
      -DCMAKE_CXX_COMPILER_TARGET=aarch64-linux-gnu
      -DCMAKE_ASM_COMPILER_TARGET=aarch64-linux-gnu
    )
  fi
  cmake -S "$ROOT" -B "$bdir" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/toolchains/aarch64-linux-gnu.cmake" \
    -DCMAKE_PREFIX_PATH="$CI_ROOT/sdl2-stub-aarch64" \
    -DAIWN_BACKEND="$be" -DAIWN_SKIP_BOOTSTRAP=ON -DAIWN_LTO=OFF \
    -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$bdir" "${extra[@]}"
  cmake --build "$bdir" --target aiwnios --parallel "$JOBS"

  local stage="$bdir/stage"
  rm -rf "$stage" && mkdir -p "$stage"
  cp -R "$ROOT/Src" "$ROOT/God" "$ROOT/Doc" "$stage/"
  local qenv=("LD_LIBRARY_PATH=$CI_ROOT/sdl2-stub-aarch64/lib:/usr/aarch64-linux-gnu/lib")
  (cd "$stage" && timeout 180s env "${qenv[@]}" qemu-aarch64 -L /usr/aarch64-linux-gnu "$bdir/aiwnios" -db) \
    > "$bdir/bootstrap.log" 2>&1 || { tail -n 30 "$bdir/bootstrap.log" >&2; return 1; }
  grep '^Errs:0 ' "$bdir/bootstrap.log"
  cat > "$stage/smoke.HC" <<'EOF'
I64 Add(I64 a, I64 b) { return a + b; }
"SMOKE_OK:%d\n", Add(20, 22);
ExitAiwnios;
EOF
  cp "$ROOT/tests/t/t_mp_threads.HC" "$stage/t_mp_threads.HC"
  printf '#include "t_mp_threads.HC";\nExitAiwnios;\n' > "$stage/run_mp.HC"
  local out
  out=$(cd "$stage" && timeout 20s env "${qenv[@]}" qemu-aarch64 -L /usr/aarch64-linux-gnu "$bdir/aiwnios" -dFc -t "$stage" smoke.HC 2>&1)
  grep -Eq '^SMOKE_OK:42[[:space:]]*$' <<< "$out" || { echo "$out" >&2; return 1; }
  out=$(cd "$stage" && timeout 40s env "${qenv[@]}" qemu-aarch64 -L /usr/aarch64-linux-gnu "$bdir/aiwnios" -dFc -t "$stage" run_mp.HC 2>&1)
  grep -Eq '^MP_THREADS_PASS([[:space:]]|$)' <<< "$out" || { echo "$out" >&2; return 1; }
}

run_riscv64() {
  local tc=$1 be=$2
  local bdir="$CI_ROOT/riscv64-$tc-$be"
  ensure_sdl2_stub riscv64 riscv64-linux-gnu-gcc
  local clang_flag=""
  [[ "$tc" == "clang" ]] && clang_flag="ON"
  SDL2_DIR="$CI_ROOT/sdl2-stub-riscv64/lib/cmake/SDL2" \
  QEMU_LD_PREFIX=/usr/riscv64-linux-gnu \
  RV64_GUEST_LIBS="$CI_ROOT/sdl2-stub-riscv64/lib:/usr/riscv64-linux-gnu/lib" \
  AIWN_LTO=OFF AIWN_CLANG="$clang_flag" AIWN_BUILD_JOBS="$JOBS" \
    "$ROOT/scripts/test-riscv64.sh" --backend "$be" --build-dir "$bdir"
}

run_win64() {
  local tc=$1 be=$2
  local bdir="$CI_ROOT/win64-$tc-$be"
  local sdl_dir=${AIWN_MINGW_SDL2_DIR:-/tmp/sdl2-mingw/x86_64-w64-mingw32/lib/cmake/SDL2}
  if [[ ! -d "$sdl_dir" ]]; then
    mkdir -p /tmp/sdl2-mingw
    curl -fsSL https://github.com/libsdl-org/SDL/releases/download/release-2.30.11/SDL2-devel-2.30.11-mingw.tar.gz \
      | tar -xz -C /tmp/sdl2-mingw --strip-components=1
  fi
  local extra=()
  [[ "$tc" == "clang" ]] && extra+=(-DAIWN_CLANG=ON)
  cmake -S "$ROOT" -B "$bdir" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/toolchains/mingw-w64-x86_64.cmake" \
    -DAIWN_MINGW_SDL2_DIR="$sdl_dir" \
    -DAIWN_BACKEND="$be" -DAIWN_SKIP_BOOTSTRAP=ON -DAIWN_LTO=OFF \
    -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$bdir" "${extra[@]}"
  cmake --build "$bdir" --target aiwnios --parallel "$JOBS"
  local dll="/tmp/sdl2-mingw/x86_64-w64-mingw32/bin/SDL2.dll"
  [[ -f "$dll" ]] && cp "$dll" "$bdir/"

  local wine_bin
  wine_bin=$(command -v wine64 || command -v wine || echo /usr/lib/wine/wine64)
  local wprefix="$CI_ROOT/wineprefix"
  mkdir -p "$wprefix"
  local stage="$bdir/stage"
  rm -rf "$stage" && mkdir -p "$stage"
  cp -R "$ROOT/Src" "$ROOT/God" "$ROOT/Doc" "$stage/"
  (cd "$stage" && WINEPREFIX="$wprefix" WINEDEBUG=-all SDL_VIDEODRIVER=dummy WINEDLLOVERRIDES="mscoree,mshtml=" \
    timeout 60s "$wine_bin" "$bdir/aiwnios.exe" -db) > "$bdir/bootstrap.log" 2>&1 || {
    tail -n 30 "$bdir/bootstrap.log" >&2; return 1;
  }
  tr -d '\r' < "$bdir/bootstrap.log" | grep -E '^Errs:0 '
  cat > "$stage/smoke.HC" <<'EOF'
I64 Add(I64 a, I64 b) { return a + b; }
"SMOKE_OK:%d\n", Add(20, 22);
ExitAiwnios;
EOF
  cp "$ROOT/tests/t/t_mp_threads.HC" "$stage/t_mp_threads.HC"
  printf '#include "t_mp_threads.HC";\nExitAiwnios;\n' > "$stage/run_mp.HC"
  local out
  out=$(WINEPREFIX="$wprefix" WINEDEBUG=-all SDL_VIDEODRIVER=dummy WINEDLLOVERRIDES="mscoree,mshtml=" \
    timeout 20s "$wine_bin" "$bdir/aiwnios.exe" -c -t "$stage" smoke.HC 2>&1 | tr -d '\r')
  grep -Eq '^SMOKE_OK:42[[:space:]]*$' <<< "$out" || { echo "$out" >&2; return 1; }
  out=$(WINEPREFIX="$wprefix" WINEDEBUG=-all SDL_VIDEODRIVER=dummy WINEDLLOVERRIDES="mscoree,mshtml=" \
    timeout 30s "$wine_bin" "$bdir/aiwnios.exe" -c -t "$stage" run_mp.HC 2>&1 | tr -d '\r')
  grep -Eq '^MP_THREADS_PASS([[:space:]]|$)' <<< "$out" || { echo "$out" >&2; return 1; }
}

run_wasm() {
  local be=$1
  local bdir="$CI_ROOT/wasm-$be"
  AIWN_BACKEND="$be" "$ROOT/scripts/build-wasm.sh" "$bdir"
  AIWN_WASM_SITE="$bdir/site" "$ROOT/scripts/test-wasm.sh"
  AIWN_WASM_SITE="$bdir/site" "$ROOT/scripts/test-wasm.sh" jit-dispatch
}

run_gui() {
  local be=$1
  local bdir="$CI_ROOT/x64-gnu-$be"
  if [[ ! -x "$bdir/aiwnios" || ! -f "$bdir/HCRT2.BIN" ]]; then
    run_x64 gnu "$be"
  fi
  local disp="${DISPLAY:-:99}"
  if [[ -n "${DISPLAY:-}" ]]; then
    DISPLAY="$disp" PYTHONDONTWRITEBYTECODE=1 python3 "$ROOT/tests/gui/talons_headless.py" \
      --video x11 --boot "$bdir" --assets "$ROOT" -- "$bdir/aiwnios"
  else
    PYTHONDONTWRITEBYTECODE=1 xvfb-run -a -s "-screen 0 1280x1024x24" \
      python3 "$ROOT/tests/gui/talons_headless.py" \
      --video x11 --boot "$bdir" --assets "$ROOT" -- "$bdir/aiwnios"
  fi
  local wl_out="$CI_ROOT/gui-workloads-$be"
  rm -rf "$wl_out"
  python3 -B "$ROOT/tests/workload/run.py" --boot "$bdir" --out "$wl_out" -- "$bdir/aiwnios"
}

run_browser() {
  local browser=$1
  local site="${AIWN_WASM_SITE:-$CI_ROOT/wasm-MIR/site}"
  if [[ ! -f "$site/aiwnios.wasm" && -f "$ROOT/build-wasm/site/aiwnios.wasm" ]]; then
    site="$ROOT/build-wasm/site"
  fi
  if [[ ! -f "$site/aiwnios.wasm" ]]; then
    run_wasm MIR
    site="$CI_ROOT/wasm-MIR/site"
  fi
  local port=8118
  local out="$CI_ROOT/browser-$browser"
  rm -rf "$out"
  local extra=()
  if [[ "$browser" == "chromium" ]]; then
    [[ -x /usr/sbin/chromium ]] && extra+=(--executable /usr/sbin/chromium)
    extra+=(--case boot --case standard --case recolored --case varoom --case disk)
  elif [[ "$browser" == "firefox" ]]; then
    extra=(--timeout 60000 --case boot --case standard --case recolored --case varoom)
  fi
  AIWN_WASM_SITE="$site" "$ROOT/scripts/serve-wasm.sh" "$port" >"$CI_ROOT/serve-wasm.log" 2>&1 &
  local srv_pid=$!
  local rc=0
  sleep 1
  python3 -B "$ROOT/tests/workload/run_browser.py" \
    --url "http://127.0.0.1:$port/wasm/run.html" \
    --browser "$browser" "${extra[@]}" --out "$out" || rc=$?
  kill "$srv_pid" 2>/dev/null || true
  wait "$srv_pid" 2>/dev/null || true
  return "$rc"
}

for suite in "${SUITES[@]}"; do
  case "$suite" in
    x64)
      for tc in gnu clang; do
        for be in MIR CRANELIFT; do
          run_case "x64/$tc/$be" run_x64 "$tc" "$be"
        done
      done
      ;;
    arm64)
      for tc in gnu clang; do
        for be in MIR CRANELIFT; do
          run_case "arm64/$tc/$be" run_arm64 "$tc" "$be"
        done
      done
      ;;
    riscv64)
      for tc in gnu clang; do
        for be in MIR CRANELIFT; do
          run_case "riscv64/$tc/$be" run_riscv64 "$tc" "$be"
        done
      done
      ;;
    win64)
      for tc in gnu clang; do
        for be in MIR CRANELIFT; do
          run_case "win64/$tc/$be" run_win64 "$tc" "$be"
        done
      done
      ;;
    wasm)
      for be in MIR CRANELIFT; do
        run_case "wasm/$be" run_wasm "$be"
      done
      ;;
    gui)
      for be in MIR CRANELIFT; do
        run_case "gui/$be" run_gui "$be"
      done
      ;;
    browser)
      for br in chromium firefox; do
        run_case "browser/$br" run_browser "$br"
      done
      ;;
    lint)
      run_case "lint" "$ROOT/scripts/lint.sh" --all
      ;;
    *)
      echo "Unknown suite: $suite (valid: x64 arm64 riscv64 win64 wasm gui browser lint)" >&2
      exit 2
      ;;
  esac
done

printf '\n================ LOCAL CI SUMMARY ================\n'
printf 'PASSED (%d): %s\n' "${#PASS[@]}" "${PASS[*]:-none}"
if [[ "${#FAIL[@]}" -gt 0 ]]; then
  printf 'FAILED (%d): %s\n' "${#FAIL[@]}" "${FAIL[*]}" >&2
  exit 1
fi
echo "ALL LOCAL CI SUITES PASSED"
