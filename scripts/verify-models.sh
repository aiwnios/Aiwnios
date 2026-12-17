#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLS_DIR="/tmp/mc-tools"
TLC_JAR="$TOOLS_DIR/tla2tools.jar"

mkdir -p "$TOOLS_DIR"

if [[ ! -f "$TLC_JAR" ]]; then
  echo "[verify-models] Staging tla2tools.jar in $TLC_JAR ..."
  curl -fsSL https://github.com/tlaplus/tlaplus/releases/latest/download/tla2tools.jar -o "$TLC_JAR"
fi

echo "================================================================"
echo " 1. TLA+ Model Checking (Real TLC)"
echo "================================================================"

overall_fail=0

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

  # Print concise statistics & status.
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
clang -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
  "$ROOT_DIR/tests/mc/mc_air_exhaustive.c" -o "$TOOLS_DIR/mc_air_exhaustive"
"$TOOLS_DIR/mc_air_exhaustive"

echo "--- Compiling & running tests/mc/mc_c_invariants.c (standalone) ---"
clang -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
  "$ROOT_DIR/tests/mc/mc_c_invariants.c" -o "$TOOLS_DIR/mc_c_invariants"
"$TOOLS_DIR/mc_c_invariants"

echo "--- Compiling & running tests/mc/mc_c_invariants.c + real c/cir.c + real c/hash.c ---"
mkdir -p "$TOOLS_DIR/gen"
cat >"$TOOLS_DIR/gen/generated.h" <<'EOF'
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
clang -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I"$ROOT_DIR/c" -I"$TOOLS_DIR/gen" -c "$ROOT_DIR/c/cir.c" -o "$TOOLS_DIR/cir.o"
clang -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I"$ROOT_DIR/c" -I"$TOOLS_DIR/gen" -c "$ROOT_DIR/c/hash.c" -o "$TOOLS_DIR/hash.o"
clang -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -DMC_LINK_REAL_CIR -DMC_LINK_REAL_HASH -I"$ROOT_DIR/c" -I"$TOOLS_DIR/gen" \
  "$ROOT_DIR/tests/mc/mc_c_invariants.c" "$TOOLS_DIR/cir.o" "$TOOLS_DIR/hash.o" -o "$TOOLS_DIR/mc_c_real"
"$TOOLS_DIR/mc_c_real"

echo "--- Compiling & running tests/mc/test_bsd_wx_tree.c (OpenBSD + NetBSD) ---"
clang -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread \
  -DAIWN_OS_OPENBSD=1 -DAIWN_OS_NETBSD=0 \
  "$ROOT_DIR/tests/mc/test_bsd_wx_tree.c" -o "$TOOLS_DIR/test_bsd_wx_openbsd"
"$TOOLS_DIR/test_bsd_wx_openbsd"
clang -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread \
  -DAIWN_OS_OPENBSD=0 -DAIWN_OS_NETBSD=1 \
  "$ROOT_DIR/tests/mc/test_bsd_wx_tree.c" -o "$TOOLS_DIR/test_bsd_wx_netbsd"
"$TOOLS_DIR/test_bsd_wx_netbsd"

echo ""
echo "================================================================"
echo " 3. Real-Code Model Checking (AIR + c/ + On-the-Fly Src/*.HC)"
echo "================================================================"
"$ROOT_DIR/scripts/verify-real-code-mc.sh"

if [[ $overall_fail -ne 0 ]]; then
  echo "[verify-models] FAILED." >&2
  exit 1
fi

echo ""
echo "[verify-models] ALL VERIFICATIONS COMPLETED SUCCESSFULLY."
