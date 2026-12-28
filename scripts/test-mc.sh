#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/aiwn-mc.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

CC="${CC:-clang}"
CFLAGS=(-std=c11 -O1 -g -Wall -Wextra -Werror -fno-omit-frame-pointer -fsanitize=address,undefined)

echo "[1/4] Checking TLA+ state-bit constants against Src/KernelA.HH and Src/Sched.HC..."
python3 "$ROOT/tests/specs/check_constants.py"

echo "[2/4] Building and running deterministic schedule explorer (tests/mc/sched_sim.c)..."
"$CC" "${CFLAGS[@]}" "$ROOT/tests/mc/sched_sim.c" -o "$TMP_DIR/sched_sim"
"$TMP_DIR/sched_sim"

echo "[3/4] Building and running C11 concurrency harnesses (ASan+UBSan+pthread)..."
for src in genmc_multic_posix.c genmc_mem_arenas.c genmc_wasm_owners.c; do
  exe="$TMP_DIR/${src%.c}"
  "$CC" "${CFLAGS[@]}" -pthread "$ROOT/tests/mc/$src" -o "$exe"
  "$exe"
  echo "  $src (native pthread+ASan+UBSan): PASS"
done

echo "  real-code sort harnesses (air/sort.h + Src/QSort.HC)..."
"$CC" "${CFLAGS[@]}" -I"$ROOT" -I"$ROOT/vendor/air/include" \
  "$ROOT/tests/mc/mc_aiwn_sort_real.c" -o "$TMP_DIR/mc_aiwn_sort_real"
"$TMP_DIR/mc_aiwn_sort_real"
python3 "$ROOT/tests/mc/hc_to_c.py" --root "$ROOT" \
  --qsort --out "$TMP_DIR/qsort_translated.h"
"$CC" "${CFLAGS[@]}" -Wno-incompatible-pointer-types \
  -Wno-incompatible-function-pointer-types -fno-sanitize=function \
  -fno-strict-aliasing \
  -I"$TMP_DIR" "$ROOT/tests/mc/mc_qsort_real.c" -o "$TMP_DIR/mc_qsort_real"
"$TMP_DIR/mc_qsort_real"
echo "  real-code sorts (ASan+UBSan): PASS"

echo "[4/4] Checking optional external model checkers (GenMC / TLC)..."
if command -v genmc >/dev/null 2>&1; then
  for src in genmc_multic_posix.c genmc_mem_arenas.c genmc_wasm_owners.c; do
    echo "  Running genmc on $src..."
    genmc -- "$ROOT/tests/mc/$src"
  done
else
  echo "  genmc not installed; skipping GenMC stateless check (install genmc to run)."
fi

if [[ "${AIWN_MC_SKIP_TLC:-0}" == "1" ]]; then
  echo "  AIWN_MC_SKIP_TLC=1; skipping TLC here (covered by verify-models.sh)."
elif command -v tlc >/dev/null 2>&1; then
  echo "  Running TLC on tests/specs/AiwnSchedWasm.tla..."
  tlc -workers auto -metadir "$TMP_DIR/tlc" -config "$ROOT/tests/specs/AiwnSchedWasm.cfg" \
    "$ROOT/tests/specs/AiwnSchedWasm.tla"
elif [[ -n "${TLA2TOOLS_JAR:-}" && -f "${TLA2TOOLS_JAR:-}" ]] && command -v java >/dev/null 2>&1; then
  echo "  Running TLC via TLA2TOOLS_JAR on tests/specs/AiwnSchedWasm.tla..."
  java -XX:+UseParallelGC -cp "$TLA2TOOLS_JAR" tlc2.TLC \
    -workers auto -metadir "$TMP_DIR/tlc" \
    -config "$ROOT/tests/specs/AiwnSchedWasm.cfg" "$ROOT/tests/specs/AiwnSchedWasm.tla"
else
  echo "  tlc / TLA2TOOLS_JAR not installed; skipping TLC model check."
fi

echo "Model checking suite completed successfully."
