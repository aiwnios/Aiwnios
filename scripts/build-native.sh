#!/usr/bin/env bash
# Build the native Aiwnios binary using Bazel (default) or CMake (--cmake).
#
# Usage:
#   scripts/build-native.sh [--bazel|--cmake] [--backend AIR] [--bootstrap] [--hcrt-lto|--no-hcrt-lto] [--pgo] [--glibc-toolchain DIR] [--build-dir DIR]
#
# Options:
#   --bazel           Use Bazel (default, pinned in .bazelversion).
#   --cmake           Use CMake out-of-tree in build-native/.
#   --backend NAME    Code generator backend (AIR only).
#   --bootstrap       Also bootstrap HCRT2.BIN and HCRT2.DBG.Z into <build-dir>.
#   --hcrt-lto        Full-LTO HCRT2.BIN via AIR LLVM IR + clang -flto + ld.lld (default with Clang).
#   --no-hcrt-lto     Disable HCRT2.BIN LLVM LTO even when building with Clang.
#   --pgo             Run 3-phase Profile-Guided Optimization (instrument -> train -> rebuild HCRT2.BIN).
#   --glibc-toolchain DIR  Explicit real glibc toolchain/sysroot prefix (required on musl/Alpine hosts).
#   --build-dir DIR   Override the output/build directory (default: build-native).
#
# Environment:
#   AIWN_BUILD_SYSTEM Default build system: bazel (default) or cmake.
#   AIWN_BACKEND      Default backend when --backend is not passed (AIR).
#   AIWN_GLIBC_TOOLCHAIN  Path to a real glibc toolchain/sysroot (for musl/Alpine hosts).
#   AIWN_HCRT_LLVM_LTO  1 to enable, 0 to disable, auto (default) to enable on Clang/LLVM builds.
#   AIWN_PGO          Set to 1 to enable 3-phase PGO HCRT2.BIN generation (same as --pgo).
#   AIWN_PGO_PROFILE  Path for the merged PGO profile (default: <build-dir>/hcrt.pgo).
#   AIWN_PGO_GUI      Set to 0 to skip Xvfb GUI/game training workloads (default: 1).
#   AIWN_HEADED       Set to 1 to allow GUI training on an existing DISPLAY (default: 0, always Xvfb).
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
case "${BUILD_HOST}" in *BSD*|Haiku*) AIWN_BUILD_SYSTEM=cmake;; esac
case "$BUILD_ARCH" in
  e2k*|elbrus*)
    AIWN_BUILD_SYSTEM=${AIWN_BUILD_SYSTEM:-cmake}
    ;;
esac
BUILD_SYSTEM=${AIWN_BUILD_SYSTEM:-bazel}
BACKEND=${AIWN_BACKEND:-AIR}
BUILD_DIR=""
DO_BOOTSTRAP=0
DO_PGO=${AIWN_PGO:-0}
DO_HCRT_LTO=${AIWN_HCRT_LLVM_LTO:-auto}
GLIBC_TOOLCHAIN=${AIWN_GLIBC_TOOLCHAIN:-}
GLIBC_CMAKE_ARGS=()
JOBS=${AIWN_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}
BUILD_TYPE=${AIWN_BUILD_TYPE:-Release}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --bazel) case "${BUILD_HOST}" in *BSD*|Haiku*) echo "${BUILD_HOST} does not support Bazel; use --cmake." >&2; exit 1;; *) BUILD_SYSTEM=bazel;; esac; shift ;;
    --cmake) BUILD_SYSTEM=cmake; shift ;;
    --backend) BACKEND="${2:?--backend requires AIR}"; shift 2 ;;
    --bootstrap) DO_BOOTSTRAP=1; shift ;;
    --hcrt-lto) DO_HCRT_LTO=1; DO_BOOTSTRAP=1; shift ;;
    --no-hcrt-lto) DO_HCRT_LTO=0; shift ;;
    --pgo) DO_PGO=1; DO_BOOTSTRAP=1; shift ;;
    --glibc-toolchain) GLIBC_TOOLCHAIN="${2:?--glibc-toolchain requires a directory}"; shift 2 ;;
    --build-dir) BUILD_DIR="$2"; shift 2 ;;
    -h|--help)
      sed -n '2,26p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 1
      ;;
  esac
done

BUILD_SYSTEM=$(aiwn_norm_build_system "$BUILD_SYSTEM")

# Linux requires real GNU libc (glibc). Reject musl hosts/toolchains outright
# and wire an explicit glibc toolchain/sysroot when building from musl hosts.
if [[ "$BUILD_HOST" == "Linux" ]]; then
  aiwn_cc_is_glibc() {
    local cc_bin="$1"
    local mach
    mach=$("$cc_bin" -dumpmachine 2>/dev/null || true)
    [[ "$mach" != *musl* ]] || return 1
    printf '#include <features.h>\n' | "$cc_bin" -dM -E - 2>/dev/null | grep -q '^#define __GLIBC__ '
  }
  aiwn_host_is_musl() {
    if ldd --version 2>&1 | grep -qi 'musl'; then return 0; fi
    if [[ -f /etc/alpine-release ]]; then return 0; fi
    local probe_cc="${CC:-$(command -v cc || command -v gcc || command -v clang || true)}"
    if [[ -n "$probe_cc" ]] && ! aiwn_cc_is_glibc "$probe_cc"; then return 0; fi
    return 1
  }
  if [[ -z "$GLIBC_TOOLCHAIN" ]] && aiwn_host_is_musl; then
    for cand in /opt/glibc-toolchain /opt/*-glibc* "$HOME"/.local/glibc-toolchain; do
      if [[ -d "$cand/bin" ]]; then
        GLIBC_TOOLCHAIN="$cand"
        break
      fi
    done
  fi
  if [[ -n "$GLIBC_TOOLCHAIN" ]]; then
    GLIBC_TOOLCHAIN=$(cd "$GLIBC_TOOLCHAIN" 2>/dev/null && pwd || true)
    if [[ -z "$GLIBC_TOOLCHAIN" || ! -d "$GLIBC_TOOLCHAIN" ]]; then
      echo "ERROR: --glibc-toolchain directory not found." >&2
      exit 1
    fi
    glibc_cc=""
    for cand in "$GLIBC_TOOLCHAIN"/bin/*-linux-gnu-gcc "$GLIBC_TOOLCHAIN"/bin/gcc "$GLIBC_TOOLCHAIN"/usr/bin/gcc; do
      if [[ -x "$cand" ]]; then glibc_cc="$cand"; break; fi
    done
    if [[ -z "$glibc_cc" ]] || ! aiwn_cc_is_glibc "$glibc_cc"; then
      echo "ERROR: $GLIBC_TOOLCHAIN does not contain a working glibc C compiler." >&2
      exit 1
    fi
    glibc_sysroot=""
    for cand in "$GLIBC_TOOLCHAIN"/*-linux-gnu/sysroot "$GLIBC_TOOLCHAIN"/sysroot; do
      if [[ -d "$cand/usr/include" ]]; then glibc_sysroot="$cand"; break; fi
    done
    glibc_ld=""
    if [[ -n "$glibc_sysroot" ]]; then
      glibc_ld=$(find "$glibc_sysroot" -maxdepth 3 \( -name 'ld-linux*.so.*' -o -name 'ld64.so.*' \) 2>/dev/null | head -n 1 || true)
    fi
    export CC="$glibc_cc"
    export PATH="$GLIBC_TOOLCHAIN/bin:$PATH"
    GLIBC_CMAKE_ARGS+=("-DCMAKE_C_COMPILER=$glibc_cc")
    [[ -z "$glibc_sysroot" ]] || GLIBC_CMAKE_ARGS+=("-DAIWN_GLIBC_SYSROOT=$glibc_sysroot")
    [[ -z "$glibc_ld" ]] || GLIBC_CMAKE_ARGS+=("-DAIWN_GLIBC_DYNAMIC_LINKER=$glibc_ld")
    BUILD_SYSTEM=cmake
    echo "[glibc] Using explicit glibc toolchain: $glibc_cc (sysroot=${glibc_sysroot:-builtin}, ld=${glibc_ld:-default})"
  elif aiwn_host_is_musl; then
    cat >&2 <<'EOF'
ERROR: musl libc is NOT supported by Aiwnios.
musl is not ABI- or behavior-compatible with glibc (TLS, signal stacks, pthreads,
dynamic linker, allocator), and runtime shims such as gcompat are NOT supported.

On Alpine or other musl Linux hosts, install a real glibc toolchain/sysroot (or
build inside a glibc container/chroot/distrobox):
  1. Download a standalone glibc toolchain (e.g. Bootlin <arch>-glibc-stable from
     https://toolchains.bootlin.com/) and extract it to /opt/glibc-toolchain.
  2. Re-run with explicit glibc wiring:
       ./scripts/build-native.sh --cmake --glibc-toolchain /opt/glibc-toolchain
EOF
    exit 1
  fi
fi

case "$BUILD_ARCH" in
  e2k*|elbrus*)
    if [[ "$BUILD_SYSTEM" != cmake ]]; then
      echo "Native Elbrus uses the CMake AIR build; Bazel is not supported on e2k." >&2
      exit 1
    fi
    export CC=${CC:-lcc}
    ;;
esac
BACKEND=$(printf '%s' "$BACKEND" | tr '[:lower:]' '[:upper:]')
if [[ "$BACKEND" != "AIR" ]]; then
  echo "Invalid backend: $BACKEND (expected AIR)" >&2
  exit 1
fi
if [[ "$DO_PGO" == "1" ]]; then
  DO_BOOTSTRAP=1
fi
if [[ -z "$BUILD_DIR" ]]; then
  BUILD_DIR="$ROOT/build-native"
fi

mkdir -p "$BUILD_DIR"
BUILD_DIR=$(cd "$BUILD_DIR" && pwd)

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

run_pgo_pipeline() {
  local bin="$1"
  local profile="${AIWN_PGO_PROFILE:-$BUILD_DIR/hcrt.pgo}"
  local pgo_gui="${AIWN_PGO_GUI:-1}"
  local pgo_stage
  pgo_stage=$(mktemp -d "$BUILD_DIR/pgo.XXXXXX")
  trap 'rm -rf -- "$pgo_stage"' RETURN

  rm -f "$profile"
  mkdir -p "$pgo_stage/inst" "$pgo_stage/final"
  cp -R "$ROOT/Src" "$pgo_stage/inst/Src"
  cp -R "$ROOT/Src" "$pgo_stage/final/Src"
  for d in God Doc Demo Community; do
    if [[ -d "$ROOT/$d" ]]; then
      ln -s "$ROOT/$d" "$pgo_stage/inst/$d"
    fi
  done

  echo "[AIWN_PGO] Phase 1/3: Building instrumented HCRT2.BIN..."
  (cd "$pgo_stage/inst" && run_with_timeout 90s \
    env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
    AIWN_PGO_INSTRUMENT=1 AIWN_PGO_TRACE=1 \
    "$bin" -db) > "$BUILD_DIR/pgo-phase1.log" 2>&1
  grep '^Errs:0 ' "$BUILD_DIR/pgo-phase1.log"
  grep '\[AIWN_PGO\]' "$BUILD_DIR/pgo-phase1.log" || true

  echo "[AIWN_PGO] Phase 2/3: Collecting profile across compiler, kernels & Xvfb GUI..."
  cp "$ROOT/scripts/pgo/PgoTrainModule.HC" "$pgo_stage/inst/"
  cat > "$pgo_stage/inst/pgo_train.HC" <<'HCEOF'
U0 PgoTrainKernels()
{
  I64 i, x = 12345, y = 67890, z = -4321;
  I64 mat[16];
  MemSet(mat, 0, sizeof(mat));
  mat[0] = 65536; mat[1] = 1024; mat[2] = -512;  mat[3] = 256;
  mat[4] = -1024; mat[5] = 65536; mat[6] = 2048; mat[7] = -128;
  mat[8] = 512;   mat[9] = -2048; mat[10] = 65536; mat[11] = 512;
  mat[15] = 65536;
  for (i = 0; i < 200000; i++) {
    Mat4x4MulXYZ(mat, &x, &y, &z);
    x = (x & 0xFFFF) - 32768;
    y = (y & 0xFFFF) - 32768;
    z = (z & 0xFFFF) - 32768;
  }

  CDC *dc = DCNew(320, 240);
  DCFill(dc, BLACK);
  for (i = 0; i < 40; i++) {
    I64 r;
    for (r = 0; r < 120; r++) {
      dc->color = (i + r) & 15;
      GrHLine(dc, r, 319 - r, r);
      GrVLine(dc, r, r, 239 - r);
    }
    dc->color = (i & 15) + 1;
    GrRect(dc, 10 + (i & 31), 10 + (i & 15), 80, 60);
    GrLine(dc, 0, 0, 319, 239);
    GrLine(dc, 319, 0, 0, 239);
  }
  DCDel(dc);

  CDoc *doc = DocNew;
  for (i = 0; i < 2000; i++)
    DocPrint(doc, "PGO_LINE_%d %X %s\n", i, i * 2654435761, "aiwnios");
  U8 *saved = DocSave(doc);
  Free(saved);
  DocDel(doc);

  for (i = 0; i < 20000; i++) {
    HashFind("Mat4x4MulXYZ", Fs->hash_table, HTT_FUN);
    HashFind("GrHLine", Fs->hash_table, HTT_FUN);
    HashFind("HashFind", Fs->hash_table, HTT_FUN);
  }
}
PgoTrainKernels;
// A Cmp error is returned, not necessarily reflected in the process status.
I64 errs = Cmp("PgoTrainModule.HC", NULL, "PgoTrainModule.BIN");
if (errs) {
  "PGO_TRAIN_ERROR: Cmp returned %d\n", errs;
  ExitAiwnios(10);
}
if (!Load("PgoTrainModule.BIN")) {
  "PGO_TRAIN_ERROR: could not load training module\n";
  ExitAiwnios(11);
}
CHashExport *sym = HashFind("PgoTrainSum", Fs->hash_table, HTT_EXPORT_SYS_SYM);
if (!sym || !sym->val) {
  "PGO_TRAIN_ERROR: missing PgoTrainSum export\n";
  ExitAiwnios(12);
}
I64 (*sum)(I64);
sum = sym->val;
I64 result = (*sum)(100);
if (result != 4950) {
  "PGO_TRAIN_ERROR: PgoTrainSum(100) returned %d, expected 4950\n", result;
  ExitAiwnios(13);
}
"PGO_TRAIN_OK:4950\n";
ExitAiwnios(0);
HCEOF
  # Partial training can still flush a profile and exit successfully.
  # Require proof that the compiled module actually ran to completion.
  if ! run_with_timeout 90s env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
    AIWN_PGO_GEN="$profile" AIWN_PGO_TRACE=1 \
    "$bin" -c -t "$pgo_stage/inst" pgo_train.HC \
    > "$BUILD_DIR/pgo-train-cli.log" 2>&1 ||
    ! grep -Fxq 'PGO_TRAIN_OK:4950' "$BUILD_DIR/pgo-train-cli.log" ||
    [[ ! -s "$profile" ]]; then
    echo "[AIWN_PGO] Headless training failed; see $BUILD_DIR/pgo-train-cli.log" >&2
    tail -n 25 "$BUILD_DIR/pgo-train-cli.log" >&2
    return 1
  fi
  grep '\[AIWN_PGO\]' "$BUILD_DIR/pgo-train-cli.log" || true

  if [[ "$pgo_gui" == "1" ]] && command -v python3 >/dev/null 2>&1; then
    if [[ "${AIWN_HEADED:-0}" == "1" && -n "${DISPLAY:-}" ]]; then
      echo "[AIWN_PGO]   Training headed GUI (AIWN_HEADED=1): Talons..."
      AIWN_PGO_GEN="$profile" AIWN_PGO_TRACE=1 PYTHONDONTWRITEBYTECODE=1 \
        SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
        python3 -B "$ROOT/tests/gui/talons_headless.py" \
        --video x11 --xvfb-ready --boot "$pgo_stage/inst" --out "$pgo_stage/talons_out" -- "$bin" \
        > "$BUILD_DIR/pgo-train-talons.log" 2>&1
      grep '\[AIWN_PGO\]' "$BUILD_DIR/pgo-train-talons.log" || true

      echo "[AIWN_PGO]   Training headed GUI (AIWN_HEADED=1): workloads..."
      mkdir -p "$pgo_stage/workloads_out"
      AIWN_PGO_GEN="$profile" AIWN_PGO_TRACE=1 PYTHONDONTWRITEBYTECODE=1 \
        SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
        python3 -B "$ROOT/tests/workload/run.py" --xvfb-ready \
        --boot "$pgo_stage/inst" --out "$pgo_stage/workloads_out" -- "$bin" \
        > "$BUILD_DIR/pgo-train-workloads.log" 2>&1
      grep '\[AIWN_PGO\]' "$BUILD_DIR/pgo-train-workloads.log" || true
    elif command -v xvfb-run >/dev/null 2>&1 && command -v xauth >/dev/null 2>&1; then
      echo "[AIWN_PGO]   Training headless Xvfb GUI: Talons..."
      AIWN_PGO_GEN="$profile" AIWN_PGO_TRACE=1 PYTHONDONTWRITEBYTECODE=1 \
        env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
        SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
        xvfb-run -n 99 -a -s "-screen 0 1280x1024x24" \
        python3 -B "$ROOT/tests/gui/talons_headless.py" \
        --video x11 --xvfb-ready --boot "$pgo_stage/inst" --out "$pgo_stage/talons_out" -- "$bin" \
        > "$BUILD_DIR/pgo-train-talons.log" 2>&1
      grep '\[AIWN_PGO\]' "$BUILD_DIR/pgo-train-talons.log" || true

      mkdir -p "$pgo_stage/workloads_out"
      if command -v import >/dev/null 2>&1 || command -v magick >/dev/null 2>&1; then
        echo "[AIWN_PGO]   Training headless Xvfb GUI: raster/sprite/editor/varoom/collision/utilities..."
        AIWN_PGO_GEN="$profile" AIWN_PGO_TRACE=1 PYTHONDONTWRITEBYTECODE=1 \
          env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
          SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
          xvfb-run -n 120 -a -s "-screen 0 640x480x24 -noreset -extension GLX" \
          python3 -B "$ROOT/tests/workload/run.py" --xvfb-ready \
          --boot "$pgo_stage/inst" --out "$pgo_stage/workloads_out" -- "$bin" \
          > "$BUILD_DIR/pgo-train-workloads.log" 2>&1
      else
        echo "[AIWN_PGO]   Training headless dummy workloads (ImageMagick absent): utilities..."
        AIWN_PGO_GEN="$profile" AIWN_PGO_TRACE=1 PYTHONDONTWRITEBYTECODE=1 \
          env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
          SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
          python3 -B "$ROOT/tests/workload/run.py" --case utilities \
          --boot "$pgo_stage/inst" --out "$pgo_stage/workloads_out" -- "$bin" \
          > "$BUILD_DIR/pgo-train-workloads.log" 2>&1
      fi
      grep '\[AIWN_PGO\]' "$BUILD_DIR/pgo-train-workloads.log" || true
    else
      echo "[AIWN_PGO]   Training dummy-driver GUI (no xvfb-run): Talons + utilities..."
      AIWN_PGO_GEN="$profile" AIWN_PGO_TRACE=1 PYTHONDONTWRITEBYTECODE=1 \
        env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
        SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
        python3 -B "$ROOT/tests/gui/talons_headless.py" \
        --video dummy --boot "$pgo_stage/inst" --out "$pgo_stage/talons_out" -- "$bin" \
        > "$BUILD_DIR/pgo-train-talons.log" 2>&1
      grep '\[AIWN_PGO\]' "$BUILD_DIR/pgo-train-talons.log" || true

      mkdir -p "$pgo_stage/workloads_out"
      AIWN_PGO_GEN="$profile" AIWN_PGO_TRACE=1 PYTHONDONTWRITEBYTECODE=1 \
        env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
        SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
        python3 -B "$ROOT/tests/workload/run.py" --case utilities \
        --boot "$pgo_stage/inst" --out "$pgo_stage/workloads_out" -- "$bin" \
        > "$BUILD_DIR/pgo-train-workloads.log" 2>&1
      grep '\[AIWN_PGO\]' "$BUILD_DIR/pgo-train-workloads.log" || true
    fi
  fi

  echo "[AIWN_PGO] Phase 3/3: Regenerating PGO-optimized HCRT2.BIN from $profile..."
  (cd "$pgo_stage/final" && run_with_timeout 90s \
    env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
    AIWN_PGO_USE="$profile" AIWN_PGO_TRACE=1 \
    "$bin" -db) > "$BUILD_DIR/pgo-phase3.log" 2>&1
  grep '^Errs:0 ' "$BUILD_DIR/pgo-phase3.log"
  grep '\[AIWN_PGO\]' "$BUILD_DIR/pgo-phase3.log" || true
  cp -f "$pgo_stage/final/HCRT2.BIN" "$pgo_stage/final/HCRT2.DBG.Z" "$BUILD_DIR/"
  ls -lh "$bin" "$BUILD_DIR/HCRT2.BIN" "$BUILD_DIR/HCRT2.DBG.Z" "$profile"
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
    read -r -a _aiwn_bazel_extra <<< "${AIWN_BAZEL_ARGS}"
    BAZEL_FLAGS+=("${_aiwn_bazel_extra[@]}")
  fi

  TARGETS=(//:aiwnios)
  if [[ "$DO_BOOTSTRAP" -eq 1 && "$DO_PGO" != "1" ]]; then
    TARGETS+=(//:hcrt)
  fi

  (cd "$ROOT" && aiwn_bazel build "${BAZEL_FLAGS[@]}" "${TARGETS[@]}")
  cp -fL "$ROOT/bazel-bin/aiwnios" "$BUILD_DIR/aiwnios"
  chmod +x "$BUILD_DIR/aiwnios"
  echo "Built native binary via Bazel ($BACKEND): $BUILD_DIR/aiwnios"
  if [[ "$DO_PGO" == "1" ]]; then
    run_pgo_pipeline "$BUILD_DIR/aiwnios"
  elif [[ "$DO_BOOTSTRAP" -eq 1 ]]; then
    cp -fL "$ROOT/bazel-bin/HCRT2.BIN" "$ROOT/bazel-bin/HCRT2.DBG.Z" "$BUILD_DIR/"
    ls -lh "$BUILD_DIR/aiwnios" "$BUILD_DIR/HCRT2.BIN" "$BUILD_DIR/HCRT2.DBG.Z"
  fi
  exit 0
fi

# ---- CMake path (--cmake) ----
EXTRA_ARGS=()
if [[ -n "${AIWN_CMAKE_ARGS:-}" ]]; then
  read -r -a EXTRA_ARGS <<< "${AIWN_CMAKE_ARGS}"
fi

cmake -S "$ROOT" -B "$BUILD_DIR" \
  -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
  -DAIWN_BACKEND="$BACKEND" \
  -DAIWN_SKIP_BOOTSTRAP=ON \
  -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$BUILD_DIR" \
  ${GLIBC_CMAKE_ARGS[@]+"${GLIBC_CMAKE_ARGS[@]}"} \
  "${EXTRA_ARGS[@]}"

cmake --build "$BUILD_DIR" --target aiwnios --parallel "$JOBS"
BIN="$BUILD_DIR/aiwnios"
if [[ -x "$BUILD_DIR/aiwnios.app/Contents/MacOS/aiwnios" ]]; then
  BIN="$BUILD_DIR/aiwnios.app/Contents/MacOS/aiwnios"
fi
echo "Built native binary via CMake ($BACKEND): $BIN"

if [[ "$DO_PGO" == "1" ]]; then
  run_pgo_pipeline "$BIN"
elif [[ "$DO_BOOTSTRAP" -eq 1 ]]; then
  staging=$(mktemp -d "$BUILD_DIR/bootstrap.XXXXXX")
  trap 'rm -rf -- "$staging"' EXIT
  cp -R "$ROOT/Src" "$staging/Src"
  use_hcrt_lto=0
  if [[ "$DO_HCRT_LTO" == "1" ]]; then
    use_hcrt_lto=1
  elif [[ "$DO_HCRT_LTO" == "auto" && "${CC:-}" == *clang* && "$BUILD_HOST" != "Darwin" ]] \
    && command -v ld.lld >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1; then
    case "$BUILD_ARCH" in e2k*|elbrus*) ;; *) use_hcrt_lto=1 ;; esac
  fi
  status=0
  lto_env=()
  if ((use_hcrt_lto)); then
    mkdir -p "$staging/lto"
    lto_env=(AIWN_HCRT_LLVM_LTO_DIR="$staging/lto")
  fi
  (cd "$staging" && run_with_timeout 60s \
    env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
    ${lto_env[@]+"${lto_env[@]}"} \
    "$BIN" -db) > "$BUILD_DIR/bootstrap.log" 2>&1 || status=$?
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
  if ((use_hcrt_lto)); then
    lto_dir="$staging/lto"
    lto_clang="${CC:-clang}"
    case "$lto_clang" in *clang*) ;; *) lto_clang=clang ;; esac
    arch_flags=()
    case "$BUILD_ARCH" in
      x86_64|amd64) arch_flags=(-march=native -mno-red-zone) ;;
      aarch64|arm64) arch_flags=(-march=native -ffixed-x28) ;;
    esac
    target_flags=()
    lto_triple_arch="$BUILD_ARCH"
    case "$lto_triple_arch" in amd64) lto_triple_arch=x86_64 ;; arm64) lto_triple_arch=aarch64 ;; esac
    case "$BUILD_HOST" in MINGW*|MSYS*|CYGWIN*|OpenBSD) target_flags=(--target="${lto_triple_arch}-unknown-linux-gnu") ;; esac
    python3 "$ROOT/tools/hcrt_patch_table.py" split "$staging/HCRT2.BIN" "$lto_dir/hdr_prefix.bin" "$lto_dir/base_code.bin"
    "$lto_clang" "${target_flags[@]}" -O3 -fPIC -fno-plt "${arch_flags[@]}" \
      -fno-stack-protector -fno-exceptions -fno-asynchronous-unwind-tables -Wno-override-module \
      -c "$lto_dir/hcrt_lto.ll" -o "$lto_dir/hcrt_lto_code.o"
    printf '.section .hcrt.hdr.prefix,"a",@progbits\n.incbin "%s/hdr_prefix.bin"\n.section .hcrt.base,"ax",@progbits\n.incbin "%s/base_code.bin"\n' "$lto_dir" "$lto_dir" \
      | "$lto_clang" "${target_flags[@]}" -x assembler -c - -o "$lto_dir/hcrt_base.o"
    printf '.section .hcrt.patch,"a",@progbits\n.byte 0\n' \
      | "$lto_clang" "${target_flags[@]}" -x assembler -c - -o "$lto_dir/dummy_patch.o"
    "$lto_clang" "${target_flags[@]}" -fuse-ld=lld -nostdlib -Wl,--build-id=none \
      "-Wl,-T,$ROOT/cmake/hcrt_bin.ld" -Wl,--export-dynamic -Wl,--no-pie -Wl,-O3 \
      "$lto_dir/hcrt_base.o" "$lto_dir/hcrt_lto_code.o" "$lto_dir/dummy_patch.o" \
      -o "$lto_dir/hcrt_pass1.elf"
    python3 "$ROOT/tools/hcrt_patch_table.py" rewrite "$staging/HCRT2.BIN" "$lto_dir/hcrt_lto_syms.txt" "$lto_dir/hcrt_pass1.elf" "$lto_dir/hcrt_patch.bin"
    printf '.section .hcrt.patch,"a",@progbits\n.incbin "%s/hcrt_patch.bin"\n' "$lto_dir" \
      | "$lto_clang" "${target_flags[@]}" -x assembler -c - -o "$lto_dir/hcrt_patch.o"
    "$lto_clang" "${target_flags[@]}" -fuse-ld=lld -nostdlib -Wl,--build-id=none \
      "-Wl,-T,$ROOT/cmake/hcrt_bin.ld" -Wl,--export-dynamic -Wl,--oformat=binary -Wl,--no-pie -Wl,-O3 \
      "$lto_dir/hcrt_base.o" "$lto_dir/hcrt_lto_code.o" "$lto_dir/hcrt_patch.o" \
      -o "$staging/HCRT2.BIN"
  fi
  cp "$staging/HCRT2.BIN" "$staging/HCRT2.DBG.Z" "$BUILD_DIR/"
  ls -lh "$BIN" "$BUILD_DIR/HCRT2.BIN" "$BUILD_DIR/HCRT2.DBG.Z"
fi
