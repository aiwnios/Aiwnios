#!/usr/bin/env bash
# Verify native bootstrap, arithmetic JIT and multicore behavior using Bazel (default) or CMake (--cmake).
#
# Usage:
#   scripts/test-native.sh [--bazel|--cmake] [--backend AIR] [--build-dir DIR] [--talons | --talons-self-test] [--workloads] [--tinkwanios]
# --talons adds a dummy-driver game regression; --workloads adds Xvfb pixel checks; --tinkwanios runs the Xvfb Tinkwanios UI & game suite.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
# shellcheck source=scripts/_bazel_common.sh
source "$ROOT/scripts/_bazel_common.sh"

BUILD_HOST="$(uname -s)"
BUILD_ARCH="$(uname -m)"
IS_E2K=0
case "${BUILD_HOST}" in *BSD*|Haiku*) AIWN_BUILD_SYSTEM=cmake;; esac
case "$BUILD_ARCH" in
  e2k*|elbrus*)
    IS_E2K=1
    AIWN_BUILD_SYSTEM=${AIWN_BUILD_SYSTEM:-cmake}
    ;;
esac
BUILD_SYSTEM=${AIWN_BUILD_SYSTEM:-bazel}
BACKEND=${AIWN_BACKEND:-AIR}
BUILD_DIR=""
DO_HCRT_LTO=${AIWN_HCRT_LLVM_LTO:-auto}
DO_PGO=0
TALONS=0
TALONS_ARGS=()
WORKLOADS=0
TINKWANIOS=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --bazel) case "${BUILD_HOST}" in *BSD*|Haiku*) echo "${BUILD_HOST} does not support Bazel; use --cmake." >&2; exit 1;; *) BUILD_SYSTEM=bazel;; esac; shift ;;
    --cmake) BUILD_SYSTEM=cmake; shift ;;
    --backend) BACKEND="${2:?--backend requires AIR}"; shift 2 ;;
    --build-dir) BUILD_DIR="${2:?--build-dir requires a directory}"; shift 2 ;;
    --hcrt-lto) DO_HCRT_LTO=1; shift ;;
    --no-hcrt-lto) DO_HCRT_LTO=0; shift ;;
    --pgo) DO_PGO=1; shift ;;
    --talons) TALONS=1; shift ;;
    --talons-self-test) TALONS=1; TALONS_ARGS=(--self-test); shift ;;
    --workloads) WORKLOADS=1; shift ;;
    --tinkwanios) TINKWANIOS=1; shift ;;
    -h|--help)
      sed -n '2,6p' "$0" | sed 's/^# \{0,1\}//'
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
    ;;
esac
BACKEND=$(printf '%s' "$BACKEND" | tr '[:lower:]' '[:upper:]')
if [[ "$BACKEND" != "AIR" ]]; then
  echo "Invalid backend: $BACKEND (expected AIR)" >&2
  exit 1
fi
if [[ -z "$BUILD_DIR" ]]; then
  BUILD_DIR="$ROOT/build-native"
fi

run_isolated_talons() {
  local boot_dir=$1 bin=$2 screen="-screen 0 1280x1024x24"
  if ((IS_E2K)); then
    screen="-screen 0 640x480x24 -noreset -extension GLX"
  fi
  if [[ "${AIWN_HEADED:-0}" == "1" && -n "${DISPLAY:-}" ]]; then
    PYTHONDONTWRITEBYTECODE=1 SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
      python3 -B "$ROOT/tests/gui/talons_headless.py" \
      --video x11 --xvfb-ready --boot "$boot_dir" ${TALONS_ARGS[@]+"${TALONS_ARGS[@]}"} -- "$bin"
  elif command -v xvfb-run >/dev/null 2>&1 && command -v xauth >/dev/null 2>&1; then
    PYTHONDONTWRITEBYTECODE=1 env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
      SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
      xvfb-run -a -s "$screen" \
      python3 -B "$ROOT/tests/gui/talons_headless.py" \
      --video x11 --xvfb-ready --boot "$boot_dir" ${TALONS_ARGS[@]+"${TALONS_ARGS[@]}"} -- "$bin"
  else
    PYTHONDONTWRITEBYTECODE=1 env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
      SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
      python3 -B "$ROOT/tests/gui/talons_headless.py" \
      --video dummy --boot "$boot_dir" ${TALONS_ARGS[@]+"${TALONS_ARGS[@]}"} -- "$bin"
  fi
}

run_isolated_workloads() {
  local boot_dir=$1 out_dir=$2
  shift 2
  if [[ "${AIWN_HEADED:-0}" == "1" && -n "${DISPLAY:-}" ]]; then
    SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
      python3 -B "$ROOT/tests/workload/run.py" --xvfb-ready --boot "$boot_dir" \
      --out "$out_dir" "$@"
  elif command -v xvfb-run >/dev/null 2>&1 && command -v xauth >/dev/null 2>&1; then
    env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
      SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
      xvfb-run -a -s "-screen 0 640x480x24 -noreset -extension GLX" \
      python3 -B "$ROOT/tests/workload/run.py" --xvfb-ready --boot "$boot_dir" \
      --out "$out_dir" "$@"
  else
    echo "GUI workloads require xvfb-run and xauth (or AIWN_HEADED=1 with DISPLAY)." >&2
    return 1
  fi
}

if [[ "$BUILD_SYSTEM" == "bazel" ]]; then
  BAZEL_FLAGS=(--compilation_mode=opt)
  if [[ "${CC:-}" == *clang* ]]; then
    BAZEL_FLAGS=(--config=clang --config=release)
  fi
  if [[ "$DO_HCRT_LTO" == "1" ]]; then
    BAZEL_FLAGS+=(--//bazel:hcrt_llvm_lto=true)
  elif [[ "$DO_HCRT_LTO" == "0" ]]; then
    BAZEL_FLAGS+=(--//bazel:hcrt_llvm_lto=false)
  fi
  if [[ -n "${AIWN_BAZEL_ARGS:-}" ]]; then
    # shellcheck disable=SC2206
    BAZEL_FLAGS+=(${AIWN_BAZEL_ARGS})
  fi

  TEST_TARGETS=(
    //tests:native_smoke_test
    //tests:native_mp_threads_test
    //tests:native_math_f64_test
    //tests:native_cpu_affinity_test
    //tests:native_bounds_check_test
    //tests:native_dbg_info_test
    //tests:native_air_matrix_test
    //tests:native_tier_sched_test
    //tests:native_abi_regva_test
    //tests:native_tco_test
    //tests:native_ternary_stmtexpr_test
    //tests:native_fat32_write_test
    //tests:native_host_drives_test
    //tests:native_sockets_v2_test
    //tests:native_dolnet_crypto_test
    //tests:native_dolnet_e2e_test
    //tests:native_dolnet_fuzz_parsers_test
    //tests:native_dolnet_fuzz_net_test
    //tests:native_talons_dummy_test
    //tests:tinkwanios_tests
    //tests:asm_sf_arg_warn_test
  )
  if [[ "${AIWN_SKIP_XVFB:-0}" != "1" ]] \
    && command -v xvfb-run >/dev/null 2>&1 && command -v xauth >/dev/null 2>&1 \
    && (command -v import >/dev/null 2>&1 || command -v magick >/dev/null 2>&1); then
    TEST_TARGETS+=(//tests:native_gui_game_xvfb_test)
  fi
  (cd "$ROOT" && aiwn_bazel test "${BAZEL_FLAGS[@]}" "${TEST_TARGETS[@]}")

  if ((TALONS || WORKLOADS || TINKWANIOS)); then
    "$ROOT/scripts/build-native.sh" --bazel --backend "$BACKEND" --bootstrap --build-dir "$BUILD_DIR"
    BIN="$BUILD_DIR/aiwnios"
    if ((TALONS)); then
      run_isolated_talons "$BUILD_DIR" "$BIN"
    fi
    if ((WORKLOADS)); then
      workload_out=$(mktemp -d "$BUILD_DIR/workloads.XXXXXX")
      echo "Workload results: $workload_out"
      run_isolated_workloads "$BUILD_DIR" "$workload_out" -- "$BIN"
    fi
    if ((WORKLOADS || TINKWANIOS)); then
      tink_out=$(mktemp -d "$BUILD_DIR/tinkwanios-suite.XXXXXX")
      echo "Tinkwanios UI suite results: $tink_out"
      env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
        python3 -B "$ROOT/tests/gui/test_tinkwanios_suite.py" --boot "$BUILD_DIR" \
        --suite ci --out "$tink_out" -- "$BIN"
    fi
  fi
  echo "NATIVE TESTS PASSED via Bazel ($BACKEND)"
  exit 0
fi

# ---- CMake path (--cmake) ----
export AIWN_HCRT_LLVM_LTO="$DO_HCRT_LTO"
PGO_FLAG=()
if ((DO_PGO)); then PGO_FLAG=(--pgo); fi
"$ROOT/scripts/build-native.sh" --cmake --backend "$BACKEND" --bootstrap "${PGO_FLAG[@]}" --build-dir "$BUILD_DIR"

BIN="$BUILD_DIR/aiwnios"
if [[ -x "$BUILD_DIR/aiwnios.app/Contents/MacOS/aiwnios" ]]; then
  BIN="$BUILD_DIR/aiwnios.app/Contents/MacOS/aiwnios"
fi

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

# Run a quick JIT arithmetic smoke test in a temp directory using the freshly built HCRT2.BIN.
smoke=$(mktemp -d)
trap 'rm -rf -- "$smoke"' EXIT
cp "$BUILD_DIR/HCRT2.BIN" "$BUILD_DIR/HCRT2.DBG.Z" "$smoke/"
# UserStartUp and DocTermNew also look for Doc/Start.DD and Doc/EdPullDown.DD.
ln -s "$ROOT/Src" "$ROOT/God" "$ROOT/Doc" "$ROOT/DolNet" "$ROOT/Community" "$smoke/"
cat > "$smoke/smoke.HC" <<'EOF'
I64 Add(I64 a, I64 b) { return a + b; }
"SMOKE_OK:%d\n", Add(20, 22);
ExitAiwnios;
EOF
run_gate() {
  local name=$1 seconds=$2 marker=$3 file=$4 out status=0
  out=$(run_with_timeout "$seconds" "$BIN" -c -t "$smoke" "$file" 2>&1) || status=$?
  if ((status)) || ! grep -Eq "$marker" <<< "$out"; then
    printf '%s failed (exit %d):\n%s\n' "$name" "$status" "$out" >&2
    return 1
  fi
  grep -E "$marker" <<< "$out"
}
run_gate "Native JIT arithmetic ($BACKEND)" 15s '^SMOKE_OK:42[[:space:]]*$' smoke.HC

# Run the multithreading, atomics, spinlock, and deadlock-freedom regression test.
cp "$ROOT/tests/t/t_mp_threads.HC" "$smoke/t_mp_threads.HC"
cat > "$smoke/run_mp.HC" <<'EOF'
#include "t_mp_threads.HC";
ExitAiwnios;
EOF
run_gate "Native multicore ($BACKEND)" 30s '^MP_THREADS_PASS([[:space:]]|$)' run_mp.HC

# Run the F64 C-import, indirect-call, and AOT/JIT math regression test.
cp "$ROOT/tests/t/t_math_f64.HC" "$smoke/t_math_f64.HC"
cat > "$smoke/run_math_f64.HC" <<'EOF'
#include "t_math_f64.HC";
ExitAiwnios;
EOF
run_gate "Native math F64 ($BACKEND)" 30s '^MATH_F64_PASS([[:space:]]|$)' run_math_f64.HC

# Run ternary (?:), Elvis, and statement-expression ({...}) regression test.
cp "$ROOT/tests/t/t_ternary_stmtexpr.HC" "$smoke/t_ternary_stmtexpr.HC"
printf '#include "t_ternary_stmtexpr.HC";\nExitAiwnios;\n' > "$smoke/run_ternary.HC"
run_gate "Native Ternary/Elvis/StmtExpr ($BACKEND)" 30s '^TERNARY_STMTEXPR_ALL_PASS([[:space:]]|$)' run_ternary.HC

# Run FAT32 write (#33) and host-drive mount (#27) regression tests.
cp "$ROOT/tests/t/t_fat32_write.HC" "$smoke/t_fat32_write.HC"
printf '#include "t_fat32_write.HC";\nExitAiwnios;\n' > "$smoke/run_fat32_write.HC"
run_gate "Native FAT32 Write ($BACKEND)" 30s '^FAT32_WRITE_ALL_PASS([[:space:]]|$)' run_fat32_write.HC

mkdir -p "$smoke/_u" "$smoke/_m"
printf 'from_u_host' > "$smoke/_u/hello_u.txt"
printf 'from_m_host' > "$smoke/_m/hello_m.txt"
cp "$ROOT/tests/t/t_host_drives.HC" "$smoke/t_host_drives.HC"
printf '#include "t_host_drives.HC";\nExitAiwnios;\n' > "$smoke/run_host_drives.HC"
hd_out=$(run_with_timeout 30s "$BIN" -c -t "$smoke" -U "$smoke/_u" -m "M=$smoke/_m" run_host_drives.HC 2>&1)
grep -Eq '^HOST_DRIVES_ALL_PASS([[:space:]]|$)' <<< "$hd_out"
grep -qx 'written_u' "$smoke/_u/out_u.txt" && grep -qx 'written_m' "$smoke/_m/out_m.txt"
printf '%s\n' "$hd_out" | grep -E '^HOST_DRIVES_ALL_PASS'

# Run Sockets API v2 and DolNet crypto/reflection/multi-protocol regression tests.
cp "$ROOT/tests/t/t_sockets_v2.HC" "$smoke/t_sockets_v2.HC"
cat > "$smoke/run_sockets_v2.HC" <<'EOF'
#include "t_sockets_v2.HC";
ExitAiwnios;
EOF
run_gate "Native Sockets API v2 ($BACKEND)" 30s '^SOCKETS_V2_ALL_PASS([[:space:]]|$)' run_sockets_v2.HC

cp "$ROOT/tests/t/t_dolnet_crypto.HC" "$smoke/t_dolnet_crypto.HC"
cat > "$smoke/run_dolnet_crypto.HC" <<'EOF'
#include "t_dolnet_crypto.HC";
ExitAiwnios;
EOF
run_gate "Native DolNet Crypto/JSON/PNG ($BACKEND)" 30s '^DOLNET_CRYPTO_ALL_PASS([[:space:]]|$)' run_dolnet_crypto.HC

if command -v python3 >/dev/null 2>&1; then
  run_with_timeout 45s python3 -B "$ROOT/tests/test_dolnet_e2e.py" "$BIN" "$smoke"
fi

# Run DolNet/HolyCGI/HolyIRC parser & live network fuzzers under -a ASan.
cp "$ROOT/tests/fuzz/fuzz_dolnet_parsers.HC" "$smoke/fuzz_dolnet_parsers.HC"
cat > "$smoke/run_fuzz_parsers.HC" <<'EOF'
#include "fuzz_dolnet_parsers.HC";
ExitAiwnios;
EOF
fp_out=$(run_with_timeout 60s "$BIN" -a -c -t "$smoke" run_fuzz_parsers.HC 2>&1) || {
  printf '%s\n' "$fp_out" >&2
  exit 1
}
if grep -q 'AIWN BOUNDS' <<< "$fp_out" || ! grep -Eq '^FUZZ_DOLNET_PARSERS_PASS([[:space:]]|$)' <<< "$fp_out"; then
  printf 'DolNet parser fuzz (%s) failed:\n%s\n' "$BACKEND" "$fp_out" >&2
  exit 1
fi
grep -E '^FUZZ_DOLNET_PARSERS_PASS' <<< "$fp_out"

if command -v python3 >/dev/null 2>&1; then
  run_with_timeout 90s python3 -B "$ROOT/tests/fuzz/fuzz_dolnet_net.py" "$BIN" "$smoke" --iters 100
fi

# Reuse the same fixtures and output oracles as the Bazel CI jobs.
for fixture in "$ROOT"/tests/compat/tinkwanios/{Bitfield,CompilerFix,FirstSize,RmParTest}.HC \
               "$ROOT"/tests/compat/{FirstSizeEdge,BitfieldEdges}.HC; do
  run_with_timeout 30s bash "$ROOT/tests/compat/run-tinkwanios.sh" "$BIN" "$smoke" "$fixture"
done

# Run the native `-a` relocatable shadow-memory bounds-checker regression test.
cp "$ROOT/tests/t/t_bounds_check.HC" "$smoke/t_bounds_check.HC"
bc_status=0
bc_out=$(run_with_timeout 30s "$BIN" -a -c -t "$smoke" t_bounds_check.HC 2>&1) || bc_status=$?
if ((bc_status)) \
  || ! grep -Eq '^CLEAN_OK:5,12345678[[:space:]]*$' <<< "$bc_out" \
  || ! grep -Eq 'AIWN BOUNDS: heap-buffer-overflow.*width=1.*shadow=0x05' <<< "$bc_out" \
  || ! grep -Eq 'AIWN BOUNDS: heap-buffer-overflow.*width=4, bad_off=\+2' <<< "$bc_out" \
  || ! grep -Eq 'AIWN BOUNDS: heap-use-after-free.*shadow=0xfd' <<< "$bc_out" \
  || ! grep -Eq '^BOUNDS_TEST_DONE[[:space:]]*$' <<< "$bc_out"; then
  printf 'Native bounds check (%s) failed (exit %d):\n%s\n' "$BACKEND" "$bc_status" "$bc_out" >&2
  if [[ "${AIWN_BOOTSTRAP_BACKTRACE:-0}" == "1" ]] && command -v lldb >/dev/null 2>&1; then
    echo "=== Re-running bounds check under lldb ===" >&2
    run_with_timeout 30s lldb --batch \
      -o "run -a -c -t $smoke t_bounds_check.HC" \
      -o "bt all" \
      -o "register read" \
      -o "disassemble --pc" \
      -- "$BIN" 2>&1 | tee "$BUILD_DIR/bootstrap-lldb.log" >&2 || true
  fi
  exit 1
fi
echo "BOUNDS_CHECK_PASS ($BACKEND)"
python3 -B "$ROOT/tests/check_dbg_info.py" \
  --dbg "$BUILD_DIR/HCRT2.DBG.Z" --bin "$BUILD_DIR/HCRT2.BIN" \
  --exe "$BIN" --root "$ROOT"
python3 -B "$ROOT/tests/backend/test_abi_and_regva.py" "$BIN" "$BUILD_DIR"
if ((IS_E2K)); then
  CC=${CC:-lcc} "$ROOT/tests/backend/e2k/test_aot_text.sh" "$BUILD_DIR/HCRT2.BIN"
  CC=${CC:-lcc} "$ROOT/tests/backend/e2k/test_host.sh" "$BUILD_DIR"
  python3 -B "$ROOT/tests/backend/e2k/check_frontend.py" "$BIN" \
    --hcrt "$BUILD_DIR/HCRT2.BIN"
  python3 -B "$ROOT/tests/backend/e2k/check_uf.py" "$BIN" \
    --hcrt "$BUILD_DIR/HCRT2.BIN"
  python3 -B "$ROOT/tests/backend/e2k/check_bounds.py" "$BIN" \
    --hcrt "$BUILD_DIR/HCRT2.BIN"
  python3 -B "$ROOT/tests/compat/tinkwanios/desktop/run.py" \
    --binary "$BIN" --boot "$BUILD_DIR"
  CC=${CC:-lcc} AIWN_TEST_BINARY="$BIN" AIWN_TEST_BOOT="$BUILD_DIR" \
    "$ROOT/tests/backend/e2k/test_uring.sh" --require
fi
if ((TALONS)); then
  run_isolated_talons "$BUILD_DIR" "$BIN"
fi
if ((WORKLOADS)); then
  workload_out=$(mktemp -d "$BUILD_DIR/workloads.XXXXXX")
  echo "Workload results: $workload_out"
  run_isolated_workloads "$BUILD_DIR" "$workload_out" -- "$BIN"
  if ((IS_E2K)); then
    trace_bin=$(command -v strace) || {
      echo "e2k X11 validation requires native strace with syscall IDs (-n)." >&2
      exit 1
    }
    # Put the second raster run in its own folder so it cannot overwrite
    # the untraced pixels or result.
    run_isolated_workloads "$BUILD_DIR" "$workload_out/traced" --case raster -- \
      "$trace_bin" -f -n -o "$workload_out/raster.strace" "$BIN"
    python3 -B "$ROOT/tests/backend/e2k/audit_context.py" \
      --strace "$workload_out/raster.strace" "$BIN"
  fi
fi
if ((WORKLOADS || TINKWANIOS)); then
  tink_out=$(mktemp -d "$BUILD_DIR/tinkwanios-suite.XXXXXX")
  echo "Tinkwanios UI suite results: $tink_out"
  env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
    python3 -B "$ROOT/tests/gui/test_tinkwanios_suite.py" --boot "$BUILD_DIR" \
    --suite ci --out "$tink_out" -- "$BIN"
fi
echo "NATIVE TESTS PASSED via CMake ($BACKEND)"
