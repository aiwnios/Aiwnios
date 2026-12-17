#!/usr/bin/env bash
# Run TLA+ model checking, exhaustive C11 state-space verifiers, real-code
# model checking (AIR + c/ + Src/*.HC), and optional Frama-C WP proofs.
#
# Usage:
#   scripts/verify-models.sh [--real-only] [--frama-c]
#
# Options:
#   --real-only   Run only section 3 (real-code AIR/c/HolyC model checking).
#   --frama-c     Also run Frama-C WP proofs on vendor/air/tests/proof.c.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLS_DIR="${AIWN_MC_CACHE:-/tmp/mc-tools}"
TLC_JAR="${TLA2TOOLS_JAR:-$TOOLS_DIR/tla2tools.jar}"
CC="${CC:-clang}"
BASE_CFLAGS=(-O1 -Wall -Wextra -Werror -fsanitize=address,undefined)

REAL_ONLY=0
RUN_FRAMA_C=0
for arg in "$@"; do
  case "$arg" in
    --real-only) REAL_ONLY=1 ;;
    --frama-c) RUN_FRAMA_C=1 ;;
    -h|--help)
      sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      echo "Unknown option: $arg" >&2
      exit 2
      ;;
  esac
done

resolve_air_dir() {
  local air_dir="$ROOT_DIR/vendor/air"
  if [[ ! -f "$air_dir/src/wasm.c" ]]; then
    local common_dir
    common_dir="$(git -C "$ROOT_DIR" rev-parse --git-common-dir 2>/dev/null || true)"
    if [[ -n "$common_dir" ]]; then
      local candidate
      candidate="$(cd "$ROOT_DIR" && cd "$common_dir/.." && pwd)/vendor/air"
      if [[ -f "$candidate/src/wasm.c" ]]; then
        air_dir="$candidate"
      fi
    fi
  fi
  if [[ ! -f "$air_dir/src/wasm.c" ]]; then
    echo "[ERROR] vendor/air/src/wasm.c not found (run git submodule update --init vendor/air)" >&2
    return 1
  fi
  printf '%s\n' "$air_dir"
}

write_generated_h() {
  local out_dir=$1
  mkdir -p "$out_dir"
  cat >"$out_dir/generated.h" <<'EOF'
#pragma once
#define AIWNIOS_INSTALL_DIR ""
#define AIWN_ARCH_X86_64 1
#define AIWN_ARCH_AARCH64 0
#define AIWN_ARCH_WASM 0
#define AIWN_ARCH_RISCV64 0
#define AIWN_ARCH_E2K 0
#define AIWN_ARCH_S390X 0
#define AIWN_OS_OPENBSD 0
#define AIWN_OS_NETBSD 0
#define AIWN_OS_HAIKU 0
EOF
}

run_real_code_mc() {
  local build_dir air_dir
  build_dir="$(mktemp -d "${TMPDIR:-/tmp}/aiwn-real-mc.XXXXXX")"
  trap 'rm -rf -- "$build_dir"' RETURN
  air_dir="$(resolve_air_dir)"

  echo "--- 3.1 Real AIR Verification (vendor/air/src/wasm.c) ---"
  "$CC" -std=c11 "${BASE_CFLAGS[@]}" \
    -I"$air_dir/src" -I"$air_dir/include" \
    "$ROOT_DIR/tests/mc/mc_air_real.c" -o "$build_dir/mc_air_real"
  "$build_dir/mc_air_real"

  echo "--- 3.2 Real c/ Verification (hash.c, cir.c, mem.c, multic_posix.inc, wasm_state.c) ---"
  mkdir -p "$build_dir/gen/emscripten"
  write_generated_h "$build_dir/gen"
  cat >"$build_dir/gen/emscripten.h" <<'EOF'
#pragma once
#define EMSCRIPTEN_KEEPALIVE
#define EM_JS(ret, name, params, ...) ret name params { __builtin_trap(); }
#define EM_ASYNC_JS(ret, name, params, ...) ret name params { __builtin_trap(); }
#define EM_ASM(...) ((void)0)
#define EM_ASM_INT(...) (0)
#define EM_ASM_PTR(...) ((void *)0)
#define EM_ASM_DOUBLE(...) (0.0)
EOF
  cat >"$build_dir/gen/emscripten/threading.h" <<'EOF'
#pragma once
static inline int emscripten_is_main_runtime_thread(void) { return 1; }
static inline void emscripten_main_thread_process_queued_calls(void) {}
EOF
  cat >"$build_dir/gen/aiwn_wasm_bundle.h" <<'EOF'
#pragma once
#define AIWN_WASM_BUNDLE_COUNT 0
EOF

  local c_cflags=(-std=gnu11 -D_GNU_SOURCE "${BASE_CFLAGS[@]}" -pthread -I"$ROOT_DIR/c" -I"$build_dir/gen")
  "$CC" "${c_cflags[@]}" -c "$ROOT_DIR/c/hash.c" -o "$build_dir/hash.o"
  "$CC" "${c_cflags[@]}" -c "$ROOT_DIR/c/cir.c" -o "$build_dir/cir.o"
  "$CC" "${c_cflags[@]}" -c "$ROOT_DIR/c/cque.c" -o "$build_dir/cque.o"
  "$CC" "${c_cflags[@]}" -c "$ROOT_DIR/tests/mc/mc_c_real_mem.c" -o "$build_dir/mem.o"
  "$CC" "${c_cflags[@]}" -c "$ROOT_DIR/tests/mc/mc_c_real_multic.c" -o "$build_dir/multic.o"
  "$CC" "${c_cflags[@]}" -Wno-unused-parameter -Wno-unused-function \
    -c "$ROOT_DIR/tests/mc/mc_c_real_wasm_owner.c" -o "$build_dir/wasm_owner.o"
  "$CC" "${c_cflags[@]}" -c "$ROOT_DIR/tests/mc/mc_c_real.c" -o "$build_dir/mc_c_real.o"

  local numa_libs=()
  if printf 'int main(void){return 0;}\n' | "$CC" -x c - -lnuma -o "$build_dir/numa_probe" 2>/dev/null; then
    numa_libs=(-lnuma)
    rm -f "$build_dir/numa_probe"
  fi

  "$CC" -fsanitize=address,undefined -pthread \
    "$build_dir/hash.o" "$build_dir/cir.o" "$build_dir/cque.o" \
    "$build_dir/mem.o" "$build_dir/multic.o" "$build_dir/wasm_owner.o" \
    "$build_dir/mc_c_real.o" "${numa_libs[@]}" -o "$build_dir/mc_c_real"
  "$build_dir/mc_c_real"

  echo "--- 3.3 Real Src/*.HC On-the-Fly HolyC->C Verification ---"
  python3 "$ROOT_DIR/tests/mc/hc_to_c.py" --root "$ROOT_DIR" --out "$build_dir/hc_translated.h"
  "$CC" -std=c11 "${BASE_CFLAGS[@]}" -I"$build_dir" \
    "$ROOT_DIR/tests/mc/mc_holyc_real.c" -o "$build_dir/mc_holyc_real"
  "$build_dir/mc_holyc_real"
}

overall_fail=0

if (( ! REAL_ONLY )); then
  mkdir -p "$TOOLS_DIR" "$(dirname "$TLC_JAR")"

  if [[ ! -f "$TLC_JAR" ]]; then
    echo "[verify-models] Staging tla2tools.jar in $TLC_JAR ..."
    curl -fsSL https://github.com/tlaplus/tlaplus/releases/latest/download/tla2tools.jar -o "$TLC_JAR"
  fi

  echo "================================================================"
  echo " 1. TLA+ Model Checking (Real TLC)"
  echo "================================================================"

  for cfg in "$ROOT_DIR"/specs/*.cfg; do
    [[ -e "$cfg" ]] || continue
    base="$(basename "$cfg" .cfg)"
    tla="$ROOT_DIR/specs/${base}.tla"
    if [[ ! -f "$tla" ]]; then
      echo "[ERROR] Missing TLA+ module for config: $cfg" >&2
      overall_fail=1
      continue
    fi

    metadir="$TOOLS_DIR/states_${base}"
    rm -rf "$metadir"
    mkdir -p "$metadir"
    log="$TOOLS_DIR/tlc_${base}.log"

    echo "--- Running TLC on specs/${base}.tla (config: ${base}.cfg) ---"
    workers="auto"
    set +e
    java -XX:+UseParallelGC -cp "$TLC_JAR" tlc2.TLC \
      -cleanup -noGenerateSpecTE -workers "$workers" -metadir "$metadir" \
      -config "$cfg" "$tla" >"$log" 2>&1
    rc=$?
    set -e

    # Ensure no stray TTrace specs or states dirs remain inside the repo.
    rm -f "$ROOT_DIR"/specs/*_TTrace_*.tla
    rm -rf "$ROOT_DIR"/specs/states

    grep -E "Model checking completed|Error: Invariant|Error: Temporal|Error: Deadlock|Error: Parsing|Semantic errors|states generated|distinct states|The depth of" "$log" || true

    if [[ $rc -ne 0 ]]; then
      echo "[FAIL] TLC failed on $base (rc=$rc)" >&2
      cat "$log" >&2
      overall_fail=1
    else
      echo "[PASS] $base verified cleanly."
    fi
  done

  echo ""
  echo "================================================================"
  echo " 2. Exhaustive C11 State-Space Verifiers (ASan + UBSan)"
  echo "================================================================"

  echo "--- Compiling & running tests/mc/mc_air_exhaustive.c ---"
  "$CC" "${BASE_CFLAGS[@]}" \
    "$ROOT_DIR/tests/mc/mc_air_exhaustive.c" -o "$TOOLS_DIR/mc_air_exhaustive"
  "$TOOLS_DIR/mc_air_exhaustive"

  echo "--- Compiling & running tests/mc/mc_c_invariants.c (standalone) ---"
  "$CC" "${BASE_CFLAGS[@]}" \
    "$ROOT_DIR/tests/mc/mc_c_invariants.c" -o "$TOOLS_DIR/mc_c_invariants"
  "$TOOLS_DIR/mc_c_invariants"

  echo "--- Compiling & running tests/mc/mc_c_invariants.c + real c/cir.c + real c/hash.c ---"
  write_generated_h "$TOOLS_DIR/gen"
  "$CC" "${BASE_CFLAGS[@]}" \
    -I"$ROOT_DIR/c" -I"$TOOLS_DIR/gen" -c "$ROOT_DIR/c/cir.c" -o "$TOOLS_DIR/cir.o"
  "$CC" "${BASE_CFLAGS[@]}" \
    -I"$ROOT_DIR/c" -I"$TOOLS_DIR/gen" -c "$ROOT_DIR/c/hash.c" -o "$TOOLS_DIR/hash.o"
  "$CC" "${BASE_CFLAGS[@]}" \
    -DMC_LINK_REAL_CIR -DMC_LINK_REAL_HASH -I"$ROOT_DIR/c" -I"$TOOLS_DIR/gen" \
    "$ROOT_DIR/tests/mc/mc_c_invariants.c" "$TOOLS_DIR/cir.o" "$TOOLS_DIR/hash.o" -o "$TOOLS_DIR/mc_c_real"
  "$TOOLS_DIR/mc_c_real"

  echo "--- Compiling & running tests/mc/test_bsd_wx_tree.c (OpenBSD + NetBSD) ---"
  "$CC" -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread \
    -DAIWN_OS_OPENBSD=1 -DAIWN_OS_NETBSD=0 \
    "$ROOT_DIR/tests/mc/test_bsd_wx_tree.c" -o "$TOOLS_DIR/test_bsd_wx_openbsd"
  "$TOOLS_DIR/test_bsd_wx_openbsd"
  "$CC" -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread \
    -DAIWN_OS_OPENBSD=0 -DAIWN_OS_NETBSD=1 \
    "$ROOT_DIR/tests/mc/test_bsd_wx_tree.c" -o "$TOOLS_DIR/test_bsd_wx_netbsd"
  "$TOOLS_DIR/test_bsd_wx_netbsd"
fi

echo ""
echo "================================================================"
echo " 3. Real-Code Model Checking (AIR + c/ + On-the-Fly Src/*.HC)"
echo "================================================================"
run_real_code_mc

if (( RUN_FRAMA_C )); then
  echo ""
  echo "================================================================"
  echo " 4. Frama-C WP Proofs (vendor/air/tests/proof.c)"
  echo "================================================================"
  air_dir="$(resolve_air_dir)"
  frama-c -cpp-extra-args="-I$air_dir/include" -wp -wp-rte -wp-prover qed,z3 -wp-timeout 15 \
    -wp-fct air_operand,air_arity,air_has_side_effect,air_fold_un,air_fold_bin,air_fold_icmp,air_is_pow2,air_is_identity_rhs,air_is_zero_rhs,x64_put,x64_rex_w,x64_modrm,x64_cc_from_air,x64_fixup,x64_patch_rel32 \
    "$air_dir/tests/proof.c"
fi

if [[ $overall_fail -ne 0 ]]; then
  echo "[verify-models] FAILED." >&2
  exit 1
fi

echo ""
echo "[verify-models] ALL VERIFICATIONS COMPLETED SUCCESSFULLY."
