#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$(mktemp -d "${TMPDIR:-/tmp}/aiwn-real-mc.XXXXXX")"
trap 'rm -rf "$BUILD_DIR"' EXIT

CC="${CC:-clang}"
BASE_CFLAGS=(-O1 -Wall -Wextra -Werror -fsanitize=address,undefined)

# Resolve vendor/air (supports both primary checkout and git worktrees).
AIR_DIR="$ROOT_DIR/vendor/air"
if [[ ! -f "$AIR_DIR/src/wasm.c" ]]; then
  COMMON_DIR="$(git -C "$ROOT_DIR" rev-parse --git-common-dir 2>/dev/null || true)"
  if [[ -n "$COMMON_DIR" ]]; then
    CANDIDATE="$(cd "$ROOT_DIR" && cd "$COMMON_DIR/.." && pwd)/vendor/air"
    if [[ -f "$CANDIDATE/src/wasm.c" ]]; then
      AIR_DIR="$CANDIDATE"
    fi
  fi
fi
if [[ ! -f "$AIR_DIR/src/wasm.c" ]]; then
  echo "[ERROR] vendor/air/src/wasm.c not found (run git submodule update --init vendor/air)" >&2
  exit 1
fi

echo "================================================================"
echo " 1/3 Real AIR Verification (vendor/air/src/wasm.c)"
echo "================================================================"
"$CC" -std=c11 "${BASE_CFLAGS[@]}" \
  -I"$AIR_DIR/src" -I"$AIR_DIR/include" \
  "$ROOT_DIR/tests/mc/mc_air_real.c" -o "$BUILD_DIR/mc_air_real"
"$BUILD_DIR/mc_air_real"

echo ""
echo "================================================================"
echo " 2/3 Real c/ Verification (hash.c, cir.c, mem.c, multic_posix.inc, wasm_state.c)"
echo "================================================================"
mkdir -p "$BUILD_DIR/gen/emscripten"
cat > "$BUILD_DIR/gen/generated.h" <<'EOF'
#pragma once
#define AIWNIOS_INSTALL_DIR ""
#define AIWN_ARCH_X86_64 1
#define AIWN_ARCH_AARCH64 0
#define AIWN_ARCH_WASM 0
#define AIWN_ARCH_RISCV64 0
#define AIWN_ARCH_E2K 0
#define AIWN_OS_OPENBSD 0
#define AIWN_OS_NETBSD 0
EOF
cat > "$BUILD_DIR/gen/emscripten.h" <<'EOF'
#pragma once
#define EMSCRIPTEN_KEEPALIVE
#define EM_JS(ret, name, params, ...) ret name params { __builtin_trap(); }
#define EM_ASYNC_JS(ret, name, params, ...) ret name params { __builtin_trap(); }
#define EM_ASM(...) ((void)0)
#define EM_ASM_INT(...) (0)
#define EM_ASM_PTR(...) ((void *)0)
#define EM_ASM_DOUBLE(...) (0.0)
EOF
cat > "$BUILD_DIR/gen/emscripten/threading.h" <<'EOF'
#pragma once
static inline int emscripten_is_main_runtime_thread(void) { return 1; }
static inline void emscripten_main_thread_process_queued_calls(void) {}
EOF
cat > "$BUILD_DIR/gen/aiwn_wasm_bundle.h" <<'EOF'
#pragma once
#define AIWN_WASM_BUNDLE_COUNT 0
EOF

C_CFLAGS=(-std=gnu11 -D_GNU_SOURCE "${BASE_CFLAGS[@]}" -pthread -I"$ROOT_DIR/c" -I"$BUILD_DIR/gen")
"$CC" "${C_CFLAGS[@]}" -c "$ROOT_DIR/c/hash.c" -o "$BUILD_DIR/hash.o"
"$CC" "${C_CFLAGS[@]}" -c "$ROOT_DIR/c/cir.c" -o "$BUILD_DIR/cir.o"
"$CC" "${C_CFLAGS[@]}" -c "$ROOT_DIR/c/cque.c" -o "$BUILD_DIR/cque.o"
"$CC" "${C_CFLAGS[@]}" -c "$ROOT_DIR/tests/mc/mc_c_real_mem.c" -o "$BUILD_DIR/mem.o"
"$CC" "${C_CFLAGS[@]}" -c "$ROOT_DIR/tests/mc/mc_c_real_multic.c" -o "$BUILD_DIR/multic.o"
"$CC" "${C_CFLAGS[@]}" -Wno-unused-parameter -Wno-unused-function \
  -c "$ROOT_DIR/tests/mc/mc_c_real_wasm_owner.c" -o "$BUILD_DIR/wasm_owner.o"
"$CC" "${C_CFLAGS[@]}" -c "$ROOT_DIR/tests/mc/mc_c_real.c" -o "$BUILD_DIR/mc_c_real.o"

NUMA_LIBS=()
if printf 'int main(void){return 0;}\n' | "$CC" -x c - -lnuma -o "$BUILD_DIR/numa_probe" 2>/dev/null; then
  NUMA_LIBS=(-lnuma)
  rm -f "$BUILD_DIR/numa_probe"
fi

"$CC" -fsanitize=address,undefined -pthread \
  "$BUILD_DIR/hash.o" "$BUILD_DIR/cir.o" "$BUILD_DIR/cque.o" \
  "$BUILD_DIR/mem.o" "$BUILD_DIR/multic.o" "$BUILD_DIR/wasm_owner.o" \
  "$BUILD_DIR/mc_c_real.o" "${NUMA_LIBS[@]}" -o "$BUILD_DIR/mc_c_real"
"$BUILD_DIR/mc_c_real"

echo ""
echo "================================================================"
echo " 3/3 Real Src/*.HC On-the-Fly HolyC->C Verification"
echo "================================================================"
python3 "$ROOT_DIR/tests/mc/hc_to_c.py" --root "$ROOT_DIR" --out "$BUILD_DIR/hc_translated.h"
"$CC" -std=c11 "${BASE_CFLAGS[@]}" -I"$BUILD_DIR" \
  "$ROOT_DIR/tests/mc/mc_holyc_real.c" -o "$BUILD_DIR/mc_holyc_real"
"$BUILD_DIR/mc_holyc_real"

echo ""
echo "[verify-real-code-mc] ALL 3 REAL-CODE VERIFIERS PASSED."
