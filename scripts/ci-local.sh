#!/usr/bin/env bash
# Run locally testable CI targets (AIR backend only).
# Covers:
#   x64     - Linux x86_64 (gnu, clang+mold)
#   arm64   - Linux AArch64 (gnu, clang+mold) via qemu-aarch64
#   riscv64 - Linux RISC-V 64 (gnu, clang+mold) via qemu-riscv64
#   win64   - Windows x86_64 MinGW (gnu, clang+lld) via Wine
#   openbsd - OpenBSD 7.8 x86_64 (clang) via QEMU+KVM VM
#   netbsd  - NetBSD 10.1 x86_64 (clang) via QEMU+KVM VM
#   haiku   - Haiku R1/beta6 x86_64 (gcc) via QEMU+KVM VM
#   e2k     - Elbrus e2k AIR backend + live qemu-e2k ELF tests (plus native build on e2k)
#   s390x   - Linux-on-Z (s390x) AIR tests, swapctxS390X.s live under qemu-s390x, and clang s390x compile
#   wasm    - WebAssembly wasm64 (AIR) via Emscripten + Node.js
#   gui     - Xvfb GUI tests for AIR and the JVM desktop (gui-jvm runs only scripts/test-jvm.sh)
#   browser - Real browser WASM tests (Chromium 137+, Firefox 153+) via Playwright
#   mc      - Model checking (TLA+ TLC + C11 concurrency + real-code AIR/c/HolyC MC)
#   orphan  - Orphaned verifiers (real c/mem.c heap ownership, Win32 native API)
#   lint    - clang-tidy static analysis
#
# Usage:
#   scripts/ci-local.sh                    # Run default suites for host arch
#   scripts/ci-local.sh gui-jvm            # Run just the JVM desktop/prompt/JAR suite
#   scripts/ci-local.sh x64 win64          # Run selected suites
#   AIWN_CI_ROOT=/tmp/aiwn-ci scripts/ci-local.sh
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CI_ROOT=${AIWN_CI_ROOT:-/tmp/aiwn-local-ci}
JOBS=${AIWN_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN)}
mkdir -p "$CI_ROOT/logs"

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'
  exit 0
fi

SUITES=("$@")
if [[ "${#SUITES[@]}" -eq 0 ]]; then
  case "$(uname -m)" in
    e2k*|elbrus*) SUITES=(e2k) ;;
    *) SUITES=(x64 arm64 riscv64 win64 openbsd netbsd haiku e2k s390x wasm gui browser mc lint) ;;
  esac
fi

PASS=()
FAIL=()
FAIL_LOGS=()
run_case() {
  local name=$1
  shift
  local slug=${name//\//-}
  local log="$CI_ROOT/logs/$slug.log"
  printf '\n================ [CI] %s ================\n' "$name"
  if "$@" 2>&1 | tee "$log"; then
    PASS+=("$name")
  else
    echo "FAILED: $name (log: $log)" >&2
    FAIL+=("$name")
    FAIL_LOGS+=("$name -> $log")
  fi
}

diag_qemu_crash() {
  local stage=$1 diag_log=$2 rc=$3
  shift 3
  if ((rc >= 128)); then
    echo "Crash detected (exit $rc); capturing QEMU CPU/asm trace -> $diag_log" >&2
    (cd "$stage" && timeout 45s "$@" 2>&1) | tail -n 120 > "$diag_log" || true
    cat "$diag_log" >&2
  fi
}

ensure_sdl2_stub() {
  local arch=$1 cc=$2
  local dir="$CI_ROOT/sdl2-stub-$arch"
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
  local tc=$1
  local bdir="$CI_ROOT/x64-$tc-AIR"
  if [[ "$tc" == "clang" ]]; then
    CC=clang AIWN_BUILD_JOBS="$JOBS" AIWN_BOOTSTRAP_BACKTRACE=1 \
      "$ROOT/scripts/test-native.sh" --build-dir "$bdir"
  else
    CC=gcc AIWN_BUILD_JOBS="$JOBS" AIWN_BOOTSTRAP_BACKTRACE=1 \
      "$ROOT/scripts/test-native.sh" --build-dir "$bdir"
  fi
}

run_arm64() {
  local tc=$1
  local bdir="$CI_ROOT/arm64-$tc-AIR"
  ensure_sdl2_stub aarch64 aarch64-linux-gnu-gcc
  local extra=()
  if [[ "$tc" == "clang" ]]; then
    extra+=(
      -DCMAKE_C_COMPILER=clang -DCMAKE_ASM_COMPILER=clang
      -DCMAKE_C_COMPILER_TARGET=aarch64-linux-gnu
      -DCMAKE_ASM_COMPILER_TARGET=aarch64-linux-gnu
    )
  fi
  cmake -S "$ROOT" -B "$bdir" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/toolchains/aarch64-linux-gnu.cmake" \
    -DCMAKE_PREFIX_PATH="$CI_ROOT/sdl2-stub-aarch64" \
    -DAIWN_SKIP_BOOTSTRAP=ON -DAIWN_LTO=OFF \
    -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$bdir" "${extra[@]}"
  cmake --build "$bdir" --target aiwnios --parallel "$JOBS"

  local stage="$bdir/stage"
  rm -rf "$stage" && mkdir -p "$stage"
  cp -R "$ROOT/Src" "$ROOT/God" "$ROOT/Doc" "$stage/"
  local qenv=("LD_LIBRARY_PATH=$CI_ROOT/sdl2-stub-aarch64/lib:/usr/aarch64-linux-gnu/lib")
  local rc=0
  (cd "$stage" && timeout 180s env "${qenv[@]}" qemu-aarch64 -L /usr/aarch64-linux-gnu "$bdir/aiwnios" -db) \
    > "$bdir/bootstrap.log" 2>&1 || rc=$?
  if ((rc)); then
    tail -n 40 "$bdir/bootstrap.log" >&2
    diag_qemu_crash "$stage" "$bdir/bootstrap-crash.log" "$rc" \
      env "${qenv[@]}" qemu-aarch64 -d cpu,in_asm,int -L /usr/aarch64-linux-gnu "$bdir/aiwnios" -db
    return 1
  fi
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
  cp "$ROOT/tests/t/t_bounds_check.HC" "$stage/t_bounds_check.HC"
  out=$(cd "$stage" && timeout 40s env "${qenv[@]}" qemu-aarch64 -L /usr/aarch64-linux-gnu "$bdir/aiwnios" -a -dFc -t "$stage" t_bounds_check.HC 2>&1)
  grep -Eq '^CLEAN_OK:5,12345678[[:space:]]*$' <<< "$out" \
    && grep -Eq 'AIWN BOUNDS: heap-buffer-overflow.*width=1.*shadow=0x05' <<< "$out" \
    && grep -Eq 'AIWN BOUNDS: heap-buffer-overflow.*width=4, bad_off=\+2' <<< "$out" \
    && grep -Eq 'AIWN BOUNDS: heap-use-after-free.*shadow=0xfd' <<< "$out" \
    && grep -Eq '^BOUNDS_TEST_DONE[[:space:]]*$' <<< "$out" \
    || { echo "$out" >&2; return 1; }
}

run_riscv64() {
  local tc=$1
  local bdir="$CI_ROOT/riscv64-$tc-AIR"
  ensure_sdl2_stub riscv64 riscv64-linux-gnu-gcc
  local clang_flag=""
  [[ "$tc" == "clang" ]] && clang_flag="ON"
  SDL2_DIR="$CI_ROOT/sdl2-stub-riscv64/lib/cmake/SDL2" \
  QEMU_LD_PREFIX=/usr/riscv64-linux-gnu \
  RV64_GUEST_LIBS="$CI_ROOT/sdl2-stub-riscv64/lib:/usr/riscv64-linux-gnu/lib" \
  AIWN_LTO=OFF AIWN_CLANG="$clang_flag" AIWN_BUILD_JOBS="$JOBS" \
    "$ROOT/scripts/test-riscv64.sh" --build-dir "$bdir"
}

run_win64() {
  local tc=$1
  local bdir="$CI_ROOT/win64-$tc-AIR"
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
    -DAIWN_SKIP_BOOTSTRAP=ON -DAIWN_LTO=OFF \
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
  cp "$ROOT/tests/t/t_bounds_check.HC" "$stage/t_bounds_check.HC"
  out=$(WINEPREFIX="$wprefix" WINEDEBUG=-all SDL_VIDEODRIVER=dummy WINEDLLOVERRIDES="mscoree,mshtml=" \
    timeout 30s "$wine_bin" "$bdir/aiwnios.exe" -a -c -t "$stage" t_bounds_check.HC 2>&1 | tr -d '\r')
  grep -Eq '^CLEAN_OK:5,12345678[[:space:]]*$' <<< "$out" \
    && grep -Eq 'AIWN BOUNDS: heap-buffer-overflow.*width=1.*shadow=0x05' <<< "$out" \
    && grep -Eq 'AIWN BOUNDS: heap-buffer-overflow.*width=4, bad_off=\+2' <<< "$out" \
    && grep -Eq 'AIWN BOUNDS: heap-use-after-free.*shadow=0xfd' <<< "$out" \
    && grep -Eq '^BOUNDS_TEST_DONE[[:space:]]*$' <<< "$out" \
    || { echo "$out" >&2; return 1; }
}

run_wasm() {
  local bdir="$CI_ROOT/wasm-AIR"
  "$ROOT/scripts/build-wasm.sh" "$bdir"
  AIWN_WASM_SITE="$bdir/site" "$ROOT/scripts/test-wasm.sh"
  AIWN_WASM_SITE="$bdir/site" "$ROOT/scripts/test-wasm.sh" jit-dispatch
}

run_e2k() {
  # Validate AIR's E2K backend + live E2K ELF execution via pinned OpenE2K/qemu-e2k
  # on non-E2K hosts; native E2K hosts also run the full CMake runtime build
  # and -db kernel bootstrap via test-native.sh.
  local host_arch
  host_arch=$(uname -m)
  case "$host_arch" in
    e2k*|elbrus*)
      local air_bdir="$CI_ROOT/e2k-air"
      local cmake_args=(
        -S "$ROOT/vendor/air"
        -B "$air_bdir"
        -DCMAKE_BUILD_TYPE=Release
        -DAIR_BUILD_TESTS=ON
        -DAIR_ENABLE_E2K_BACKEND=ON
        -DCMAKE_C_COMPILER="${CC:-lcc}"
      )
      if [[ -n "${AIWN_E2K_AIR_CMAKE_ARGS:-}" ]]; then
        # shellcheck disable=SC2206
        cmake_args+=(${AIWN_E2K_AIR_CMAKE_ARGS})
      fi
      cmake "${cmake_args[@]}"
      cmake --build "$air_bdir" --parallel "$JOBS"
      ctest --test-dir "$air_bdir" --output-on-failure -R 'e2k'
      CC=${CC:-lcc} AIWN_BUILD_SYSTEM=cmake AIWN_BUILD_JOBS="$JOBS" \
        "$ROOT/scripts/test-native.sh" --cmake --build-dir "$CI_ROOT/e2k-native"
      ;;
    *)
      AIWN_CI_ROOT="$CI_ROOT" AIWN_BUILD_JOBS="$JOBS" \
        AIWN_E2K_AIR_BUILD_DIR="$CI_ROOT/e2k-air" \
        "$ROOT/scripts/test-qemu-e2k.sh"
      ;;
  esac
}

run_s390x() {
  # Always run the fast host s390x AIR / swapctx / HolyC asm+disasm checks first.
  AIWN_BUILD_JOBS="$JOBS" AIWN_S390X_BUILD_DIR="$CI_ROOT/s390x" \
    "$ROOT/tests/check_s390x.sh"

  # 1. Preferred: real linux/s390x Debian Bookworm container build + -db bootstrap + tests.
  if command -v docker >/dev/null 2>&1 &&
     docker run --rm --platform linux/s390x s390x/debian:bookworm-slim uname -m 2>/dev/null | grep -qx 's390x'; then
    echo "==> [s390x] Running native linux/s390x container build, -db bootstrap & tests"
    local apt_cache="$CI_ROOT/s390x-apt" ccache_dir="$CI_ROOT/s390x-ccache"
    mkdir -p "$apt_cache" "$ccache_dir"
    docker run --rm --platform linux/s390x \
      -v "$ROOT:/work" \
      -v "$apt_cache:/var/cache/apt/archives" \
      -v "$ccache_dir:/ccache" \
      -w /work \
      s390x/debian:bookworm-slim bash -euo pipefail -c '
        export DEBIAN_FRONTEND=noninteractive
        rm -f /etc/apt/apt.conf.d/docker-clean
        apt-get update
        apt-get install -y --no-install-recommends \
          build-essential ccache cmake ninja-build libsdl2-dev libnuma-dev python3 ca-certificates
        export CCACHE_DIR=/ccache SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
        cmake -S /work -B /tmp/build-s390x -G Ninja \
          -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER_LAUNCHER=ccache \
          -DAIWN_LTO=OFF -DBUILD_HCRT=ON -DAIWN_RUNTIME_OUTPUT_DIRECTORY=/tmp/build-s390x
        cmake --build /tmp/build-s390x --parallel "$(nproc)"
        stage=/tmp/s390x-stage
        rm -rf "$stage" && mkdir -p "$stage/Tmp"
        ln -s /work/Src /work/Doc /work/God /work/Demo "$stage/"
        mv /work/HCRT2.BIN /work/HCRT2.DBG.Z "$stage/"
        rm -f /work/Registry.HC.Z /work/Src/STAGE1.HC
        printf "I64 Add(I64 a, I64 b) { return a + b; }\n\"SMOKE_OK:%%d\\n\", Add(20, 22);\nExitAiwnios;\n" > "$stage/smoke.HC"
        out=$(cd "$stage" && timeout 60s /tmp/build-s390x/aiwnios -dFc -t "$stage" smoke.HC 2>&1)
        grep -Eq "^SMOKE_OK:42[[:space:]]*$" <<< "$out" || { printf "%s\n" "$out" >&2; exit 1; }
        cp /work/tests/t/t_math_f64.HC /work/tests/t/t_tco.HC /work/tests/t/t_mp_threads.HC "$stage/"
        printf "#include \"t_mp_threads.HC\";\nExitAiwnios;\n" > "$stage/run_mp.HC"
        out=$(cd "$stage" && timeout 120s /tmp/build-s390x/aiwnios -dFc -t "$stage" t_math_f64.HC 2>&1)
        grep -Eq "^MATH_F64_PASS[[:space:]]*$" <<< "$out" || { printf "%s\n" "$out" >&2; exit 1; }
        out=$(cd "$stage" && timeout 120s /tmp/build-s390x/aiwnios -dFc -t "$stage" t_tco.HC 2>&1)
        grep -Eq "^TCO_PASS " <<< "$out" || { printf "%s\n" "$out" >&2; exit 1; }
        out=$(cd "$stage" && timeout 120s /tmp/build-s390x/aiwnios -dFc -t "$stage" run_mp.HC 2>&1)
        grep -Eq "^MP_THREADS_PASS([[:space:]]|$)" <<< "$out" || { printf "%s\n" "$out" >&2; exit 1; }
        python3 /work/tests/check_dbg_info.py --dbg "$stage/HCRT2.DBG.Z" --bin "$stage/HCRT2.BIN" \
          --exe /tmp/build-s390x/aiwnios --root "$stage"
        for fix in \
          /work/tests/compat/tinkwanios/Bitfield.HC \
          /work/tests/compat/BitfieldEdges.HC \
          /work/tests/compat/tinkwanios/FirstSize.HC \
          /work/tests/compat/FirstSizeEdge.HC \
          /work/tests/compat/tinkwanios/CompilerFix.HC \
          /work/tests/compat/tinkwanios/RmParTest.HC; do
          bash /work/tests/compat/run-tinkwanios.sh /tmp/build-s390x/aiwnios "$stage" "$fix"
        done
      '
    return $?
  fi

  # 2. Fallback: local /tmp/s390x-rootfs + /tmp/s390x-sdl2 cross-compile + qemu-s390x -db flow.
  local sysroot=${AIWN_S390X_SYSROOT:-/tmp/s390x-rootfs}
  local sdl_dir=${AIWN_S390X_SDL2_DIR:-/tmp/s390x-sdl2/lib/cmake/SDL2}
  local qemu_bin=""
  if [[ -x /usr/sbin/qemu-s390x ]]; then qemu_bin=/usr/sbin/qemu-s390x
  elif command -v qemu-s390x >/dev/null 2>&1; then qemu_bin=$(command -v qemu-s390x)
  fi
  if [[ -d "$sysroot/lib" && -d "$sdl_dir" && -n "$qemu_bin" ]] &&
     command -v clang >/dev/null 2>&1 && command -v ld.lld >/dev/null 2>&1; then
    echo "==> [s390x] Docker/binfmt unavailable; running local sysroot cross-build + qemu-s390x -db"
    local bdir="$CI_ROOT/s390x-cross"
    local stage="$bdir/stage"
    local air_opt=()
    [[ -n "${AIWN_AIR_DIR:-}" ]] && air_opt+=(-DAIWN_AIR_DIR="$AIWN_AIR_DIR")
    cmake -S "$ROOT" -B "$bdir" -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=s390x \
      -DCMAKE_C_COMPILER=clang -DCMAKE_C_COMPILER_TARGET=s390x-linux-gnu \
      -DCMAKE_ASM_COMPILER=clang -DCMAKE_ASM_COMPILER_TARGET=s390x-linux-gnu \
      -DCMAKE_SYSROOT="$sysroot" \
      -DCMAKE_C_FLAGS="-march=z10" \
      -DCMAKE_ASM_FLAGS="-march=z10" \
      -DCMAKE_EXE_LINKER_FLAGS="-fuse-ld=lld" \
      -DSDL2_DIR="$sdl_dir" \
      -DAIWN_LTO=OFF -DAIWN_SKIP_BOOTSTRAP=ON \
      -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$bdir" \
      "${air_opt[@]}"
    cmake --build "$bdir" --target aiwnios --parallel "$JOBS"
    rm -rf "$stage" && mkdir -p "$stage/Tmp"
    ln -s "$ROOT/Src" "$ROOT/Doc" "$ROOT/God" "$ROOT/Demo" "$stage/"
    (cd "$stage" && timeout 120s "$qemu_bin" -L "$sysroot" "$bdir/aiwnios" -db -t "$stage") > "$bdir/bootstrap.log" 2>&1 || {
      tail -n 30 "$bdir/bootstrap.log" >&2; return 1
    }
    grep -Eq '^Errs:0 ' "$bdir/bootstrap.log"
    printf 'I64 Add(I64 a, I64 b) { return a + b; }\n"SMOKE_OK:%%d\\n", Add(20, 22);\nExitAiwnios;\n' > "$stage/smoke.HC"
    local out
    out=$(cd "$stage" && timeout 60s "$qemu_bin" -L "$sysroot" "$bdir/aiwnios" -dFc -t "$stage" smoke.HC 2>&1)
    grep -Eq '^SMOKE_OK:42[[:space:]]*$' <<< "$out" || { printf '%s\n' "$out" >&2; return 1; }
    cp "$ROOT/tests/t/t_math_f64.HC" "$ROOT/tests/t/t_tco.HC" "$ROOT/tests/t/t_mp_threads.HC" "$stage/"
    printf '#include "t_mp_threads.HC";\nExitAiwnios;\n' > "$stage/run_mp.HC"
    out=$(cd "$stage" && timeout 90s "$qemu_bin" -L "$sysroot" "$bdir/aiwnios" -dFc -t "$stage" t_math_f64.HC 2>&1)
    grep -Eq '^MATH_F64_PASS[[:space:]]*$' <<< "$out" || { printf '%s\n' "$out" >&2; return 1; }
    out=$(cd "$stage" && timeout 90s "$qemu_bin" -L "$sysroot" "$bdir/aiwnios" -dFc -t "$stage" t_tco.HC 2>&1)
    grep -Eq '^TCO_PASS ' <<< "$out" || { printf '%s\n' "$out" >&2; return 1; }
    out=$(cd "$stage" && timeout 120s "$qemu_bin" -L "$sysroot" "$bdir/aiwnios" -dFc -t "$stage" run_mp.HC 2>&1)
    grep -Eq '^MP_THREADS_PASS([[:space:]]|$)' <<< "$out" || { printf '%s\n' "$out" >&2; return 1; }
    python3 "$ROOT/tests/check_dbg_info.py" --dbg "$stage/HCRT2.DBG.Z" --bin "$stage/HCRT2.BIN" \
      --exe "$bdir/aiwnios" --root "$stage" --runner "$qemu_bin" -L "$sysroot"
    cat > "$stage/aiwnios-qemu.sh" <<WRAP
#!/usr/bin/env bash
exec "$qemu_bin" -L "$sysroot" "$bdir/aiwnios" "\$@"
WRAP
    chmod +x "$stage/aiwnios-qemu.sh"
    for fix in \
      "$ROOT/tests/compat/tinkwanios/Bitfield.HC" \
      "$ROOT/tests/compat/BitfieldEdges.HC" \
      "$ROOT/tests/compat/tinkwanios/FirstSize.HC" \
      "$ROOT/tests/compat/FirstSizeEdge.HC" \
      "$ROOT/tests/compat/tinkwanios/CompilerFix.HC" \
      "$ROOT/tests/compat/tinkwanios/RmParTest.HC"; do
      bash "$ROOT/tests/compat/run-tinkwanios.sh" "$stage/aiwnios-qemu.sh" "$stage" "$fix"
    done
    return 0
  fi

  echo "==> [s390x] Note: neither docker linux/s390x nor $sysroot found; host checks passed."
}

run_gui() {
  local mode=$1
  if [[ "$mode" == JVM ]]; then
    # Live JVM prompt, GUI workloads and games against the standalone JAR;
    # the projected HcrtKernel_* bodies must link DefineLstLoad from KDefine.HC.
    AIWN_TEST_OUT="$CI_ROOT" "$ROOT/scripts/test-jvm.sh"
    return $?
  fi
  local bdir="$CI_ROOT/x64-gnu-AIR"
  if [[ ! -x "$bdir/aiwnios" || ! -f "$bdir/HCRT2.BIN" ]]; then
    run_x64 gnu
  fi
  if [[ ! -x "$bdir/aiwnios" || ! -f "$bdir/HCRT2.BIN" ]]; then
    "$ROOT/scripts/build-native.sh" --bazel --bootstrap --build-dir "$bdir"
  fi
  local wl_out="$CI_ROOT/gui-workloads-AIR"
  rm -rf "$wl_out"
  if [[ "${AIWN_HEADED:-0}" == "1" && -n "${DISPLAY:-}" ]]; then
    PYTHONDONTWRITEBYTECODE=1 SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
      python3 -B "$ROOT/tests/gui/talons_headless.py" \
      --video x11 --xvfb-ready --boot "$bdir" --assets "$ROOT" -- "$bdir/aiwnios"
    SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
      python3 -B "$ROOT/tests/workload/run.py" --xvfb-ready \
      --boot "$bdir" --out "$wl_out" -- "$bdir/aiwnios"
  else
    PYTHONDONTWRITEBYTECODE=1 env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
      SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
      xvfb-run -a -s "-screen 0 1280x1024x24" \
      python3 -B "$ROOT/tests/gui/talons_headless.py" \
      --video x11 --xvfb-ready --boot "$bdir" --assets "$ROOT" -- "$bdir/aiwnios"
    env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
      SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
      xvfb-run -a -s "-screen 0 640x480x24 -noreset -extension GLX" \
      python3 -B "$ROOT/tests/workload/run.py" --xvfb-ready \
      --boot "$bdir" --out "$wl_out" -- "$bdir/aiwnios"
  fi
  local tink_out="$CI_ROOT/gui-tinkwanios-AIR"
  rm -rf "$tink_out"
  env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
    python3 -B "$ROOT/tests/gui/test_tinkwanios_suite.py" --boot "$bdir" \
    --suite ci --out "$tink_out" -- "$bdir/aiwnios"
}

run_browser() {
  local browser=$1
  local site="${AIWN_WASM_SITE:-$CI_ROOT/wasm-AIR/site}"
  if [[ ! -f "$site/aiwnios.wasm" && -f "$ROOT/build-wasm/site/aiwnios.wasm" ]]; then
    site="$ROOT/build-wasm/site"
  fi
  if [[ ! -f "$site/aiwnios.wasm" ]]; then
    run_wasm
    site="$CI_ROOT/wasm-AIR/site"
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

run_bsd_vm() {
  local os=$1
  local img_dir="$CI_ROOT/bsd-images"
  local bdir="$CI_ROOT/$os-clang-AIR"
  mkdir -p "$img_dir" "$bdir"
  local base_url img_name key_name port net_dev cpu_extra prep_cmd run_env
  if [[ "$os" == "openbsd" ]]; then
    base_url="https://github.com/anyvm-org/openbsd-builder/releases/download/v2.1.1"
    img_name="openbsd-8.0"
    key_name="openbsd-8.0-host.id_rsa"
    port=2224
    net_dev="virtio-net-pci"
    cpu_extra=""
    prep_cmd="export PATH=/usr/local/bin:\$PATH && pkg_add -I cmake sdl2 bash python%3 && (command -v python3 >/dev/null 2>&1 || { py=\$(ls /usr/local/bin/python3.[0-9]* 2>/dev/null | grep -E '/python3\\.[0-9]+\$' | head -n 1); [ -n \"\$py\" ] && ln -sf \"\$py\" /usr/local/bin/python3; })"
    run_env="export PATH=/usr/local/bin:\$PATH CC=clang CXX=clang++ AIWN_OBSD_FAULT=1 AIWN_TIER_TRACE=1"
  else
    base_url="https://github.com/anyvm-org/netbsd-builder/releases/download/v2.2.9"
    img_name="netbsd-10.1"
    key_name="netbsd-10.1-host.id_rsa"
    port=2225
    net_dev="e1000"
    cpu_extra=",-avx512f,-avx512dq,-avx512ifma,-avx512cd,-avx512bw,-avx512vl,-avx512vbmi,-avx512vbmi2,-avx512vnni,-avx512bitalg,-avx512-vpopcntdq,-avx512-bf16,-avx512-fp16,-avx512-vp2intersect"
    prep_cmd="export PATH=/usr/pkg/bin:/usr/pkg/sbin:\$PATH && (test -f /usr/X11R7/lib/libX11.so.7 || (ftp -o /tmp/xbase.tar.xz https://archive.netbsd.org/pub/NetBSD-archive/NetBSD-10.1/amd64/binary/sets/xbase.tar.xz && tar -C / -xJpf /tmp/xbase.tar.xz && rm -f /tmp/xbase.tar.xz)) && (command -v pkgin >/dev/null || PKG_PATH=https://cdn.netbsd.org/pub/pkgsrc/packages/NetBSD/x86_64/10.1/All pkg_add pkgin) && pkgin -y install clang lld cmake SDL2 bash python312 && ln -sf /usr/pkg/bin/python3.12 /usr/pkg/bin/python3"
    run_env="export PATH=/usr/pkg/bin:/usr/pkg/sbin:\$PATH CC=clang"
  fi
  local qcow="$img_dir/$img_name.qcow2"
  local key="$img_dir/$key_name"
  local prep_stamp="$img_dir/$img_name.prepared"
  if [[ ! -f "$qcow" ]]; then
    echo "Downloading $img_name.qcow2.zst ..."
    curl -fsSL "$base_url/$img_name.qcow2.zst" -o "$qcow.zst"
    zstd -d --rm "$qcow.zst" -o "$qcow"
  fi
  if [[ ! -f "$key" ]]; then
    curl -fsSL "$base_url/$key_name" -o "$key"
    chmod 600 "$key"
  fi
  local accel="tcg"
  local cpu_arg="max"
  if [[ -r /dev/kvm && -w /dev/kvm ]]; then
    accel="kvm"
    cpu_arg="host,kvm=on${cpu_extra}"
  fi
  local ssh_opts=(-i "$key" -p "$port" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o ConnectTimeout=5 -o BatchMode=yes)
  qemu-system-x86_64 \
    -name "$os" -m 4096 -smp 4 \
    -machine "pc,accel=$accel" -cpu "$cpu_arg" \
    -netdev "user,id=net0,net=192.168.122.0/24,host=192.168.122.1,dhcpstart=192.168.122.254,ipv6=off,hostfwd=tcp:127.0.0.1:${port}-192.168.122.254:22" \
    -device "$net_dev,netdev=net0" \
    -drive "file=$qcow,format=qcow2,if=virtio" \
    -display none -serial "file:$bdir/serial.log" &
  local qpid=$!
  cleanup_vm() {
    if kill -0 "$qpid" 2>/dev/null; then
      ssh "${ssh_opts[@]}" root@127.0.0.1 "poweroff || shutdown -p now" >/dev/null 2>&1 || true
      for _ in $(seq 1 15); do
        kill -0 "$qpid" 2>/dev/null || break
        sleep 1
      done
      kill "$qpid" 2>/dev/null || true
      wait "$qpid" 2>/dev/null || true
    fi
  }
  local ready=0
  for _ in $(seq 1 60); do
    if ssh "${ssh_opts[@]}" root@127.0.0.1 true >/dev/null 2>&1; then
      ready=1
      break
    fi
    sleep 2
  done
  if (( ! ready )); then
    echo "$os VM failed to become SSH-ready; serial tail:" >&2
    tail -n 40 "$bdir/serial.log" >&2 || true
    cleanup_vm
    return 1
  fi
  local rc=0
  if [[ ! -f "$prep_stamp" ]]; then
    ssh "${ssh_opts[@]}" root@127.0.0.1 "$prep_cmd" && touch "$prep_stamp" || rc=$?
  fi
  if (( rc == 0 )); then
    ssh "${ssh_opts[@]}" root@127.0.0.1 "rm -rf /tmp/aiwnios && mkdir -p /tmp/aiwnios"
    tar -C "$ROOT" --exclude='./.git' --exclude='./build-*' -cf - . \
      | ssh "${ssh_opts[@]}" root@127.0.0.1 "tar -C /tmp/aiwnios -xf -"
    ssh "${ssh_opts[@]}" root@127.0.0.1 \
      "cd /tmp/aiwnios && $run_env && bash ./scripts/test-native.sh --talons" || rc=$?
  fi
  cleanup_vm
  return "$rc"
}

run_haiku_vm() {
  local img_dir="$CI_ROOT/haiku-images"
  local bdir="$CI_ROOT/haiku-gcc-AIR"
  mkdir -p "$img_dir" "$bdir"
  local base_url="https://github.com/anyvm-org/haiku-builder/releases/download/v2.0.3"
  local img_name="haiku-r1beta6"
  local key_name="haiku-r1beta6-host.id_rsa"
  local port=2226
  local qcow="$img_dir/$img_name.qcow2"
  local key="$img_dir/$key_name"
  local prep_stamp="$img_dir/$img_name.prepared"
  if [[ ! -f "$qcow" ]]; then
    echo "Downloading $img_name.qcow2.zst ..."
    curl -fsSL "$base_url/$img_name.qcow2.zst" -o "$qcow.zst"
    zstd -d --rm "$qcow.zst" -o "$qcow"
  fi
  if [[ ! -f "$key" ]]; then
    curl -fsSL "$base_url/$key_name" -o "$key"
    chmod 600 "$key"
  fi
  local accel="tcg"
  local cpu_arg="max"
  local extra_qemu=()
  if [[ -r /dev/kvm && -w /dev/kvm ]]; then
    accel="kvm"
    cpu_arg="host,kvm=on,l3-cache=on,+hypervisor,migratable=no,+invtsc,pmu=off"
    extra_qemu+=(-global kvm-pit.lost_tick_policy=delay)
  fi
  local ssh_opts=(-i "$key" -p "$port" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o ConnectTimeout=5 -o BatchMode=yes)
  qemu-system-x86_64 \
    -name haiku -m 4096 -smp 4 \
    -rtc base=utc,clock=host,driftfix=slew \
    -machine "pc,accel=$accel,hpet=off,smm=off,graphics=on,vmport=off,usb=on" \
    -cpu "$cpu_arg" "${extra_qemu[@]}" \
    -object rng-builtin,id=rng0 -device virtio-rng-pci,rng=rng0,max-bytes=1024,period=1000 \
    -netdev "user,id=net0,net=192.168.122.0/24,host=192.168.122.1,dhcpstart=192.168.122.254,ipv6=off,hostfwd=tcp:127.0.0.1:${port}-192.168.122.254:22" \
    -device e1000,netdev=net0 \
    -drive "file=$qcow,format=qcow2,if=ide,discard=unmap,detect-zeroes=unmap" \
    -vga std -display none -serial "file:$bdir/serial.log" &
  local qpid=$!
  cleanup_haiku_vm() {
    if kill -0 "$qpid" 2>/dev/null; then
      ssh "${ssh_opts[@]}" user@127.0.0.1 "shutdown -q" >/dev/null 2>&1 || true
      for _ in $(seq 1 20); do
        kill -0 "$qpid" 2>/dev/null || break
        sleep 1
      done
      kill "$qpid" 2>/dev/null || true
      wait "$qpid" 2>/dev/null || true
    fi
  }
  local ready=0
  for _ in $(seq 1 90); do
    if ssh "${ssh_opts[@]}" user@127.0.0.1 true >/dev/null 2>&1; then
      ready=1
      break
    fi
    sleep 2
  done
  if (( ! ready )); then
    echo "haiku VM failed to become SSH-ready; serial tail:" >&2
    tail -n 40 "$bdir/serial.log" >&2 || true
    cleanup_haiku_vm
    return 1
  fi
  local rc=0
  local prep_cmd="pkgman install -y cmd:cmake cmd:make cmd:gcc cmd:python3 gcc_syslibs_devel libsdl2_devel"
  if [[ ! -f "$prep_stamp" ]]; then
    ssh "${ssh_opts[@]}" user@127.0.0.1 "$prep_cmd" && touch "$prep_stamp" || rc=$?
  fi
  if (( rc == 0 )); then
    ssh "${ssh_opts[@]}" user@127.0.0.1 "rm -rf /boot/home/aiwnios && mkdir -p /boot/home/aiwnios"
    tar -C "$ROOT" --exclude='./.git' --exclude='./build-*' --exclude='./bazel-*' -cf - . \
      | ssh "${ssh_opts[@]}" user@127.0.0.1 "tar -m -C /boot/home/aiwnios -xf -"
    # Install the optional low2g driver so ASLR cannot block JIT RX placement below 2 GiB.
    ssh "${ssh_opts[@]}" user@127.0.0.1 \
      "cd /boot/home/aiwnios/ports/haiku/low2g_driver && \
       ./build.sh /tmp/aiwn_low2g && \
       mkdir -p /boot/home/config/non-packaged/add-ons/kernel/drivers/bin \
         /boot/home/config/non-packaged/add-ons/kernel/drivers/dev/misc && \
       cp /tmp/aiwn_low2g /boot/home/config/non-packaged/add-ons/kernel/drivers/bin/ && \
       ln -sf ../../bin/aiwn_low2g \
         /boot/home/config/non-packaged/add-ons/kernel/drivers/dev/misc/aiwn_low2g && \
       for _ in 1 2 3 4 5 6 7 8 9 10; do \
         test -e /dev/misc/aiwn_low2g && break; \
         sleep 1; \
       done && \
       test -e /dev/misc/aiwn_low2g" || rc=$?
  fi
  if (( rc == 0 )); then
    ssh "${ssh_opts[@]}" user@127.0.0.1 \
      "cd /boot/home/aiwnios && CC=gcc AIWN_CMAKE_ARGS='-DAIWN_LTO=OFF' bash ./scripts/test-native.sh --cmake --talons" || rc=$?
  fi
  cleanup_haiku_vm
  return "$rc"
}

for suite in "${SUITES[@]}"; do
  case "$suite" in
    x64)
      for tc in gnu clang; do
        run_case "x64/$tc/AIR" run_x64 "$tc"
      done
      ;;
    arm64)
      for tc in gnu clang; do
        run_case "arm64/$tc/AIR" run_arm64 "$tc"
      done
      ;;
    riscv64)
      for tc in gnu clang; do
        run_case "riscv64/$tc/AIR" run_riscv64 "$tc"
      done
      ;;
    win64)
      for tc in gnu clang; do
        run_case "win64/$tc/AIR" run_win64 "$tc"
      done
      ;;
    openbsd)
      run_case "openbsd/clang/AIR" run_bsd_vm openbsd
      ;;
    netbsd)
      run_case "netbsd/clang/AIR" run_bsd_vm netbsd
      ;;
    haiku)
      run_case "haiku/gcc/AIR" run_haiku_vm
      ;;
    e2k|qemu-e2k)
      run_case "e2k/AIR" run_e2k
      ;;
    s390x)
      run_case "s390x/AIR" run_s390x
      ;;
    wasm)
      run_case "wasm/AIR" run_wasm
      ;;
    gui-jvm)
      run_case "gui/JVM" run_gui JVM
      ;;
    gui)
      for mode in AIR JVM; do
        run_case "gui/$mode" run_gui "$mode"
      done
      ;;
    browser)
      for br in chromium firefox; do
        run_case "browser/$br" run_browser "$br"
      done
      ;;
    orphan)
      run_case "orphan" "$ROOT/scripts/verify-orphans.sh" ;;
    mc)
      run_mc() {
        local jar="${TLA2TOOLS_JAR:-$CI_ROOT/tla2tools.jar}"
        mkdir -p "$(dirname "$jar")" "$CI_ROOT/mc-tools"
        if [[ ! -f "$jar" ]]; then
          echo "[ci-local/mc] Downloading tla2tools.jar to $jar ..."
          curl -fsSL https://github.com/tlaplus/tlaplus/releases/latest/download/tla2tools.jar -o "$jar"
        fi
        AIWN_MC_SKIP_TLC=1 TLA2TOOLS_JAR="$jar" AIWN_MC_CACHE="$CI_ROOT/mc-tools" "$ROOT/scripts/test-mc.sh"
        TLA2TOOLS_JAR="$jar" AIWN_MC_CACHE="$CI_ROOT/mc-tools" "$ROOT/scripts/verify-models.sh"
      }
      run_case "mc" run_mc
      ;;
    lint)
      run_case "lint" "$ROOT/scripts/lint.sh" --all
      ;;
    *)
      echo "Unknown suite: $suite (valid: x64 arm64 riscv64 win64 openbsd netbsd haiku e2k s390x wasm gui gui-jvm browser mc lint)" >&2
      exit 2
      ;;
  esac
done

printf '\n================ LOCAL CI SUMMARY ================\n'
printf 'PASSED (%d): %s\n' "${#PASS[@]}" "${PASS[*]:-none}"
if [[ "${#FAIL[@]}" -gt 0 ]]; then
  printf 'FAILED (%d): %s\n' "${#FAIL[@]}" "${FAIL[*]}" >&2
  for fl in "${FAIL_LOGS[@]}"; do
    printf '  %s\n' "$fl" >&2
  done
  exit 1
fi
echo "ALL LOCAL CI SUITES PASSED"
