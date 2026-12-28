#!/usr/bin/env bash
# Run constants verification, TLA+ model checking (TLC2), exhaustive C11
# state-space verifiers, real-code model checking (AIR + c/ + Src/*.HC + s390x
# BE bitops + BSD W^X B-tree + Win32 waitable objects + the Aiwnios/HolyC
# stable sorts) under BOTH ASan+UBSan AND TSan, and AIR's own decoupled
# verification suite (vendor/air/scripts/verify-models.sh).
#
# Usage:
#   scripts/verify-models.sh [--real-only | --win32-mt-only] [--frama-c]
#
# Options:
#   --real-only   Run only constant checks, real-code verifiers (ASan+UBSan +
#                 TSan), and AIR's --real-only suite (skipping TLC2).
#   --win32-mt-only   Run only the Win32 functional verifier (Linux).
#   --frama-c     Also run Frama-C WP proofs on vendor/air/tests/proof.c.
#
# Environment:
#   AIWN_TLA_GC   TLC JVM collector: parallel (default), zgc, serial, or g1.
#                 Keep the default parallel; zgc is available for experiments
#                 but measured slower and far more memory-hungry on the i9.
#   AIWN_MUTATION_CONTROL  1 = also run the sort mutation controls
#                 (tests/mc/mutation_control.py) on scratch copies.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLS_DIR="${AIWN_MC_CACHE:-/tmp/mc-tools}"
TLC_JAR="${TLA2TOOLS_JAR:-$TOOLS_DIR/tla2tools.jar}"
# Pinned to immutable v1.7.4 release (v1.8.0 is a rolling pre-release whose asset
# SHA-256 changes nightly).
TLA2TOOLS_URL="https://github.com/tlaplus/tlaplus/releases/download/v1.7.4/tla2tools.jar"
TLA2TOOLS_SHA256="936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88"
case "${AIWN_TLA_GC:-parallel}" in
  parallel|ParallelGC|"") TLA_GC_FLAG="-XX:+UseParallelGC" ;;
  zgc|ZGC) TLA_GC_FLAG="-XX:+UseZGC" ;;
  serial|SerialGC) TLA_GC_FLAG="-XX:+UseSerialGC" ;;
  g1|G1GC) TLA_GC_FLAG="-XX:+UseG1GC" ;;
  *) echo "[verify-models] invalid AIWN_TLA_GC=${AIWN_TLA_GC} (use parallel|zgc|serial|g1)" >&2; exit 2 ;;
esac
export TLA_GC_FLAG
CC="${CC:-clang}"
BASE_CFLAGS=(-O1 -Wall -Wextra -Werror -fsanitize=address,undefined)
TSAN_CFLAGS=(-O1 -Wall -Wextra -Werror -fsanitize=thread)

REAL_ONLY=0
RUN_FRAMA_C=0
WIN32_MT_ONLY=0
for arg in "$@"; do
  case "$arg" in
    --real-only) REAL_ONLY=1 ;;
    --frama-c) RUN_FRAMA_C=1 ;;
    --win32-mt-only) WIN32_MT_ONLY=1 ;;
    -h|--help)
      sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      echo "Unknown option: $arg" >&2
      exit 2
      ;;
  esac
done

sha256_file() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | awk '{print $1}'
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | awk '{print $1}'
  else
    python3 -c 'import hashlib,sys; print(hashlib.sha256(open(sys.argv[1],"rb").read()).hexdigest())' "$1"
  fi
}

ensure_tlc_jar() {
  mkdir -p "$TOOLS_DIR" "$(dirname "$TLC_JAR")"
  if [[ -f "$TLC_JAR" && "${TLA2TOOLS_SKIP_SHA256:-0}" != "1" ]]; then
    local got
    got="$(sha256_file "$TLC_JAR")"
    if [[ "$got" != "$TLA2TOOLS_SHA256" ]]; then
      echo "[verify-models] Cached $TLC_JAR SHA-256 mismatch ($got != $TLA2TOOLS_SHA256); re-downloading pinned v1.7.4..." >&2
      rm -f "$TLC_JAR"
    fi
  fi
  if [[ ! -f "$TLC_JAR" ]]; then
    echo "[verify-models] Downloading pinned tla2tools.jar (v1.7.4) -> $TLC_JAR ..."
    curl -fsSL "$TLA2TOOLS_URL" -o "$TLC_JAR"
    local got
    got="$(sha256_file "$TLC_JAR")"
    if [[ "$got" != "$TLA2TOOLS_SHA256" ]]; then
      echo "[ERROR] tla2tools.jar SHA-256 mismatch: got $got, expected $TLA2TOOLS_SHA256" >&2
      rm -f "$TLC_JAR"
      exit 1
    fi
  fi
}

resolve_air_dir() {
  local air_dir="${AIWN_AIR_DIR:-$ROOT_DIR/vendor/air}"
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
    echo "[ERROR] vendor/air/src/wasm.c not found (run git submodule update --init vendor/air or set AIWN_AIR_DIR)" >&2
    return 1
  fi
  printf '%s\n' "$air_dir"
}

run_c_real_suite() {
  local mode="$1"
  local san_flag="$2"
  local build_dir="$3"
  local out_dir="$build_dir/$mode"
  mkdir -p "$out_dir"

  local c_cflags=(-std=gnu11 -D_GNU_SOURCE -O1 -Wall -Wextra -Werror "$san_flag" -pthread -I"$ROOT_DIR/c" -I"$ROOT_DIR/vendor/air/include" -I"$build_dir/gen")
  "$CC" "${c_cflags[@]}" -c "$ROOT_DIR/c/hash.c" -o "$out_dir/hash.o"
  "$CC" "${c_cflags[@]}" -DAIWN_CIR_STANDALONE -c "$ROOT_DIR/c/cir.c" -o "$out_dir/cir.o"
  "$CC" "${c_cflags[@]}" -c "$ROOT_DIR/c/cque.c" -o "$out_dir/cque.o"
  "$CC" "${c_cflags[@]}" -c "$ROOT_DIR/tests/mc/mc_c_real_mem.c" -o "$out_dir/mem.o"
  "$CC" "${c_cflags[@]}" -c "$ROOT_DIR/tests/mc/mc_c_real_multic.c" -o "$out_dir/multic.o"
  "$CC" "${c_cflags[@]}" -Wno-unused-parameter -Wno-unused-function \
    -c "$ROOT_DIR/tests/mc/mc_c_real_wasm_owner.c" -o "$out_dir/wasm_owner.o"
  "$CC" "${c_cflags[@]}" -c "$ROOT_DIR/tests/mc/mc_c_real.c" -o "$out_dir/mc_c_real.o"

  local numa_libs=()
  if printf 'int main(void){return 0;}\n' | "$CC" -x c - -lnuma -o "$out_dir/numa_probe" 2>/dev/null; then
    numa_libs=(-lnuma)
    rm -f "$out_dir/numa_probe"
  fi

  "$CC" "$san_flag" -pthread \
    "$out_dir/hash.o" "$out_dir/cir.o" "$out_dir/cque.o" \
    "$out_dir/mem.o" "$out_dir/multic.o" "$out_dir/wasm_owner.o" \
    "$out_dir/mc_c_real.o" "${numa_libs[@]}" -o "$out_dir/mc_c_real"
  "$out_dir/mc_c_real"
}

run_bsd_wx_suite() {
  local mode="$1"
  local san_flag="$2"
  local build_dir="$3"
  local out_dir="$build_dir/$mode"
  mkdir -p "$out_dir"

  "$CC" -std=c11 -O1 -Wall -Wextra -Werror "$san_flag" -pthread \
    -DAIWN_OS_OPENBSD=1 -DAIWN_OS_NETBSD=0 \
    "$ROOT_DIR/tests/mc/test_bsd_wx_tree.c" -o "$out_dir/test_bsd_wx_openbsd"
  "$out_dir/test_bsd_wx_openbsd"

  "$CC" -std=c11 -O1 -Wall -Wextra -Werror "$san_flag" -pthread \
    -DAIWN_OS_OPENBSD=0 -DAIWN_OS_NETBSD=1 \
    "$ROOT_DIR/tests/mc/test_bsd_wx_tree.c" -o "$out_dir/test_bsd_wx_netbsd"
  "$out_dir/test_bsd_wx_netbsd"
}

run_win32_mt_suite() {
  local build_dir="$1"
  # This target uses Linux's monotonic condition-variable clock and ELF
  # section garbage collection (QueDel depends on the unused runtime free).
  echo "--- Win32 Functional Sleep/Wake, Debugger FIFO and Allocation Recovery ---"
  local win_cflags=(-std=c11 -pthread -ffunction-sections -fdata-sections
                    -Wl,--gc-sections -I"$ROOT_DIR/c")
  "$CC" "${win_cflags[@]}" "${BASE_CFLAGS[@]}" -fno-sanitize-recover=all \
    "$ROOT_DIR/tests/mc/mc_win32_mt.c" "$ROOT_DIR/c/cque.c" -o "$build_dir/mc_win32_mt_asan"
  "$build_dir/mc_win32_mt_asan"
  "$CC" "${win_cflags[@]}" "${TSAN_CFLAGS[@]}" \
    "$ROOT_DIR/tests/mc/mc_win32_mt.c" "$ROOT_DIR/c/cque.c" -o "$build_dir/mc_win32_mt_tsan"
  "$build_dir/mc_win32_mt_tsan"
}

run_tlc_suite_script() {
  local label="$1"
  local script="$2"
  local out_dir="$TOOLS_DIR/$3"
  rm -rf "$out_dir"
  mkdir -p "$out_dir"
  echo "--- Running $label ---"
  set +e
  sh "$script" "$TLC_JAR" "$out_dir"
  local rc=$?
  set -e
  rm -f "$ROOT_DIR"/tests/specs/*_TTrace_*.tla "$ROOT_DIR"/tests/specs/*_TTrace_*.bin
  rm -rf "$ROOT_DIR"/tests/specs/states
  if [[ $rc -ne 0 ]]; then
    echo "[FAIL] $label failed (rc=$rc)" >&2
    for log in "$out_dir"/*.log; do
      [[ -f "$log" ]] && { echo "=== $log ===" >&2; cat "$log" >&2; }
    done
    overall_fail=1
  else
    echo "[PASS] $label verified cleanly."
  fi
}

run_real_code_mc() {
  local build_dir air_dir
  build_dir="$(mktemp -d "${TMPDIR:-/tmp}/aiwn-real-mc.XXXXXX")"
  trap 'rm -rf -- "$build_dir"' RETURN
  air_dir="$(resolve_air_dir)"

  echo "--- 3.1 Real AIR Verification (vendor/air/src/wasm.c, ASan+UBSan) ---"
  "$CC" -std=c11 "${BASE_CFLAGS[@]}" \
    -I"$air_dir/src" -I"$air_dir/include" \
    "$ROOT_DIR/tests/mc/mc_air_real.c" -o "$build_dir/mc_air_real" -DAIR_EXPERIMENTAL_E2K_PACKED=0
  "$build_dir/mc_air_real"

  echo "--- 3.2 Real c/ Verification (hash.c, cir.c, mem.c, multic_posix.inc, wasm_state.c) ---"
  mkdir -p "$build_dir/gen/emscripten"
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

  echo "  [3.2a] ASan + UBSan"
  run_c_real_suite asan -fsanitize=address,undefined "$build_dir"
  echo "  [3.2b] TSan (-fsanitize=thread)"
  run_c_real_suite tsan -fsanitize=thread "$build_dir"

  echo "--- 3.3 Real BSD W^X Twin-Alias B-Tree + Seqlock Verification (OpenBSD + NetBSD) ---"
  echo "  [3.3a] ASan + UBSan"
  run_bsd_wx_suite asan -fsanitize=address,undefined "$build_dir"
  echo "  [3.3b] TSan (-fsanitize=thread)"
  run_bsd_wx_suite tsan -fsanitize=thread "$build_dir"

  echo "--- 3.4 s390x Big-Endian Real-Macro Bitop Equivalence & Concurrency Verification ---"
  "$CC" -std=c11 "${BASE_CFLAGS[@]}" -pthread -I"$ROOT_DIR/c" \
    "$ROOT_DIR/tests/mc/mc_s390x_bitops.c" -o "$build_dir/mc_s390x_bitops_asan"
  "$build_dir/mc_s390x_bitops_asan"
  "$CC" -std=c11 "${TSAN_CFLAGS[@]}" -pthread -I"$ROOT_DIR/c" \
    "$ROOT_DIR/tests/mc/mc_s390x_bitops.c" -o "$build_dir/mc_s390x_bitops_tsan"
  "$build_dir/mc_s390x_bitops_tsan"

  if [[ "$(uname -s)" == Linux ]]; then
    run_win32_mt_suite "$build_dir"
  fi

  echo "--- 3.5 Real Src/*.HC On-the-Fly HolyC->C Verification (ASan+UBSan) ---"
  python3 "$ROOT_DIR/tests/mc/hc_to_c.py" --root "$ROOT_DIR" --out "$build_dir/hc_translated.h"
  "$CC" -std=c11 "${BASE_CFLAGS[@]}" -I"$build_dir" \
    "$ROOT_DIR/tests/mc/mc_holyc_real.c" -o "$build_dir/mc_holyc_real"
  "$build_dir/mc_holyc_real"

  echo "--- 3.6 Real air/sort.h Verification (ASan+UBSan, default and -U__SIZEOF_INT128__) ---"
  "$CC" -std=c11 "${BASE_CFLAGS[@]}" -I"$ROOT_DIR" -I"$ROOT_DIR/vendor/air/include" \
    "$ROOT_DIR/tests/mc/mc_aiwn_sort_real.c" -o "$build_dir/mc_aiwn_sort_real"
  "$build_dir/mc_aiwn_sort_real"
  "$CC" -std=c11 "${BASE_CFLAGS[@]}" -U__SIZEOF_INT128__ -I"$ROOT_DIR" -I"$ROOT_DIR/vendor/air/include" \
    "$ROOT_DIR/tests/mc/mc_aiwn_sort_real.c" -o "$build_dir/mc_aiwn_sort_real_p"
  "$build_dir/mc_aiwn_sort_real_p"

  echo "--- 3.7 Real Src/QSort.HC On-the-Fly HolyC->C Verification (ASan+UBSan) ---"
  python3 "$ROOT_DIR/tests/mc/hc_to_c.py" --root "$ROOT_DIR" \
    --qsort --out "$build_dir/qsort_translated.h"
  # HolyC is untyped: QSort dispatches one comparator to workers that call it
  # with U8** and U8*. Keep the verbatim translation and disable only those two
  # pointer diagnostics plus UBSan's function-type check for this harness.
  "$CC" -std=c11 "${BASE_CFLAGS[@]}" \
    -Wno-incompatible-pointer-types -Wno-incompatible-function-pointer-types \
    -fno-sanitize=function -fno-strict-aliasing -I"$build_dir" \
    "$ROOT_DIR/tests/mc/mc_qsort_real.c" -o "$build_dir/mc_qsort_real"
  "$build_dir/mc_qsort_real"

  if [[ "${AIWN_MUTATION_CONTROL:-0}" == "1" ]]; then
    echo "--- 3.8 Mutation controls for the sort harnesses (scratch copies only) ---"
    python3 "$ROOT_DIR/tests/mc/mutation_control.py" --root "$ROOT_DIR" --cc "$CC"
  fi
}

if (( WIN32_MT_ONLY )); then
  if [[ "$(uname -s)" != Linux ]] || (( REAL_ONLY || RUN_FRAMA_C )); then
    echo "--win32-mt-only requires Linux and no other options" >&2
    exit 2
  fi
  build_dir="$(mktemp -d "${TMPDIR:-/tmp}/aiwn-win32-mc.XXXXXX")"
  trap 'rm -rf -- "$build_dir"' EXIT
  run_win32_mt_suite "$build_dir"
  exit 0
fi

overall_fail=0

echo "================================================================"
echo " 0. Cross-Checking Constants (Src/ + c/ + tests/specs/*.tla + tests/mc/)"
echo "================================================================"
python3 "$ROOT_DIR/tests/specs/check_constants.py"

if (( ! REAL_ONLY )); then
  ensure_tlc_jar

  echo ""
  echo "================================================================"
  echo " 1. TLA+ Model Checking (Real TLC)"
  echo "================================================================"

  for cfg in "$ROOT_DIR"/tests/specs/*.cfg; do
    [[ -e "$cfg" ]] || continue
    base="$(basename "$cfg" .cfg)"
    # Multi-config / adverse-control TLA+ suites are checked by their dedicated
    # runners below rather than 1-to-1 ${base}.tla positive TLC invocations.
    case "$base" in
      AiwnBsdWxOwnership|AiwnPosixQuiescence|AiwnWinMt|AiwnWinMtContext|AiwnWinMtInit|AiwnWinMtShutdown)
        continue
        ;;
    esac
    tla="$ROOT_DIR/tests/specs/${base}.tla"
    if [[ ! -f "$tla" ]]; then
      echo "[ERROR] Missing TLA+ module for config: $cfg" >&2
      overall_fail=1
      continue
    fi

    metadir="$TOOLS_DIR/states_${base}"
    rm -rf "$metadir"
    mkdir -p "$metadir"
    log="$TOOLS_DIR/tlc_${base}.log"

    echo "--- Running TLC on tests/specs/${base}.tla (config: ${base}.cfg) ---"
    workers="auto"
    set +e
    java "$TLA_GC_FLAG" -cp "$TLC_JAR" tlc2.TLC \
      -cleanup -workers "$workers" -metadir "$metadir" \
      -config "$cfg" "$tla" >"$log" 2>&1
    rc=$?
    set -e

    # Ensure no stray TTrace specs or states dirs remain inside the repo.
    rm -f "$ROOT_DIR"/tests/specs/*_TTrace_*.tla "$ROOT_DIR"/tests/specs/*_TTrace_*.bin
    rm -rf "$ROOT_DIR"/tests/specs/states

    grep -E "Model checking completed|Error: Invariant|Error: Temporal|Error: Deadlock|Error: Parsing|Semantic errors|states generated|distinct states|The depth of" "$log" || true

    if [[ $rc -ne 0 ]]; then
      echo "[FAIL] TLC failed on $base (rc=$rc)" >&2
      cat "$log" >&2
      overall_fail=1
    else
      echo "[PASS] $base verified cleanly."
    fi
  done

  run_tlc_suite_script "tests/specs/aiwn-bsd-posix-ownership-check.sh" \
    "$ROOT_DIR/tests/specs/aiwn-bsd-posix-ownership-check.sh" "tlc_bsd_posix_ownership"
  run_tlc_suite_script "tests/specs/aiwn-winmt-check.sh" \
    "$ROOT_DIR/tests/specs/aiwn-winmt-check.sh" "tlc_winmt"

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
  "$CC" "${BASE_CFLAGS[@]}" \
    -I"$ROOT_DIR/c" -I"$ROOT_DIR/vendor/air/include" -DAIWN_CIR_STANDALONE -c "$ROOT_DIR/c/cir.c" -o "$TOOLS_DIR/cir.o"
  "$CC" "${BASE_CFLAGS[@]}" \
    -I"$ROOT_DIR/c" -I"$ROOT_DIR/vendor/air/include" -c "$ROOT_DIR/c/hash.c" -o "$TOOLS_DIR/hash.o"
  "$CC" "${BASE_CFLAGS[@]}" \
    -DMC_LINK_REAL_CIR -DMC_LINK_REAL_HASH -I"$ROOT_DIR/c" -I"$ROOT_DIR/vendor/air/include" \
    "$ROOT_DIR/tests/mc/mc_c_invariants.c" "$TOOLS_DIR/cir.o" "$TOOLS_DIR/hash.o" -o "$TOOLS_DIR/mc_c_real"
  "$TOOLS_DIR/mc_c_real"
fi

echo ""
echo "================================================================"
echo " 3. Real-Code Model Checking (AIR + c/ + BSD W^X + s390x + Src/*.HC)"
echo "================================================================"
run_real_code_mc

echo ""
echo "================================================================"
echo " 3b. Orphaned Verifiers (scripts/verify-orphans.sh)"
echo "================================================================"
"$ROOT_DIR/scripts/verify-orphans.sh"

air_dir="$(resolve_air_dir)"
if [[ -x "$air_dir/scripts/verify-models.sh" ]]; then
  echo ""
  echo "================================================================"
  echo " 4. Decoupled AIR Verification ($air_dir/scripts/verify-models.sh)"
  echo "================================================================"
  air_args=()
  if (( REAL_ONLY )); then air_args+=(--real-only); fi
  if (( RUN_FRAMA_C )); then air_args+=(--frama-c); fi
  "$air_dir/scripts/verify-models.sh" "${air_args[@]}"
elif (( RUN_FRAMA_C )); then
  echo ""
  echo "================================================================"
  echo " 4. Frama-C WP Proofs (vendor/air/tests/proof.c)"
  echo "================================================================"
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
