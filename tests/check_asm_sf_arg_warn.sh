#!/bin/bash
# Verify that inline/top-level x86-64 asm blocks using SF_ARGn or equivalent
# positive [RBP+disp] (>= 0x10) dereferences emit a host-ABI LexWarn, while
# valid local/saved-frame/non-RBP operands do not warn.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)

BUILD_DIR="${AIWN_BUILD_DIR:-}"
if [[ -z "$BUILD_DIR" ]]; then
  for d in "$ROOT/build-native-cranelift" "$ROOT/build-native" "$ROOT"; do
    if [[ -x "$d/aiwnios" && -f "$d/HCRT2.BIN" ]]; then
      BUILD_DIR="$d"
      break
    fi
  done
fi
if [[ -z "$BUILD_DIR" || ! -x "$BUILD_DIR/aiwnios" || ! -f "$BUILD_DIR/HCRT2.BIN" ]]; then
  echo "FAIL: no built aiwnios + HCRT2.BIN found (set AIWN_BUILD_DIR)" >&2
  exit 1
fi

STAGE=$(mktemp -d)
trap 'rm -rf -- "$STAGE"' EXIT
cp "$BUILD_DIR/HCRT2.BIN" "$STAGE/"
[[ -f "$BUILD_DIR/HCRT2.DBG.Z" ]] && cp "$BUILD_DIR/HCRT2.DBG.Z" "$STAGE/"
ln -s "$ROOT/Src" "$ROOT/God" "$ROOT/Doc" "$STAGE/"

run_case() {
  local name=$1 expect_warn=$2 code=$3
  printf '%s\nExitAiwnios;\n' "$code" > "$STAGE/${name}.HC"
  local out
  out=$(timeout 10 "$BUILD_DIR/aiwnios" -c -t "$STAGE" "${name}.HC" 2>&1)
  local count
  count=$(printf '%s\n' "$out" | grep -ac 'SF_ARGn / positive \[RBP+disp\]' || true)
  if ((expect_warn > 0)); then
    if ((count == expect_warn)); then
      echo "PASS: $name (warned ${count}x)"
    else
      echo "FAIL: $name (expected ${expect_warn} warning(s), got ${count})" >&2
      printf '%s\n' "$out" >&2
      return 1
    fi
  else
    if ((count == 0)); then
      echo "PASS: $name (0 warnings)"
    else
      echo "FAIL: $name (expected 0 warnings, got ${count})" >&2
      printf '%s\n' "$out" >&2
      return 1
    fi
  fi
}

fail=0

# Positive cases: must warn
run_case warn_sf_arg1 1 'U0 F1() { asm { MOV RAX, SF_ARG1[RBP] }; }' || fail=1
run_case warn_sf_arg2_sized 1 'U0 F2() { asm { MOV RAX, I64 SF_ARG2[RBP] }; }' || fail=1
run_case warn_rbp_plus_sf_arg1 1 'U0 F3() { asm { MOV RAX, [RBP+SF_ARG1] }; }' || fail=1
run_case warn_rbp_plus_hex 1 'U0 F4() { asm { MOV RAX, [RBP+0x10] }; }' || fail=1
run_case warn_hex_rbp 1 'U0 F5() { asm { MOV RAX, 0x18[RBP] }; }' || fail=1
run_case warn_toplevel 1 'asm { TOP_SF_TEST:: MOV RAX, SF_ARG1[RBP]; RET };' || fail=1

# Negative cases: must NOT warn
run_case ok_frame_local 0 'U0 G1() { I64 v=0; asm { MOV RAX, 42; MOV U64 &v[RBP], RAX }; }' || fail=1
run_case ok_neg_disp 0 'U0 G2() { asm { MOV RAX, -8[RBP]; MOV RAX, [RBP-16] }; }' || fail=1
run_case ok_rbp_zero 0 'U0 G3() { asm { MOV RAX, [RBP] }; }' || fail=1
run_case ok_rbp_rip 0 'U0 G4() { asm { MOV RAX, [RBP+8] }; }' || fail=1
run_case ok_other_reg 0 'U0 G5() { asm { MOV RAX, [RBX+0x10]; MOV RAX, 0x18[RSI] }; }' || fail=1

exit $fail
