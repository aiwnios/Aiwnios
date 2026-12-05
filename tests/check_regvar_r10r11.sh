#!/bin/bash
# Verify explicit `reg R10` / `reg R11` locals and parameters really live in
# their physical GPRs, and that MIR moved its own scratch temps off them.
# The accessor dumps differ by backend: MIR prints `set_pinned_reg_n 10`, while
# Cranelift's CLIF prints `set_pinned_reg_n v9, 10` / `v9 = get_pinned_reg_n.i64 10`.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
fail=0
check() {
  if printf '%s\n' "$1" | grep -aq -- "$2"; then echo "PASS: $2"; else echo "FAIL: $2" >&2; fail=1; fi
}

out=$(cd "$ROOT" && timeout 4 "$ROOT/aiwnios" -dc tests/t/regvar_r10r11.HC 2>&1)
check "$out" 'assign=22,22 asm=77,88 param=123,15'

# Indexed pinned accessors must be emitted for both GPRs.  Accept either dump
# shape: MIR's bare `..._n N` and Cranelift CLIF's `..._n vXX, N` / `vX = ..._n.i64 N`.
clif=$(cd "$ROOT" && AIWN_CL_DUMP=1 timeout 4 "$ROOT/aiwnios" -dc tests/t/regvar_r10r11.HC 2>&1)
for reg in 10 11; do
  if printf '%s\n' "$clif" | grep -Eq "set_pinned_reg_n( +[^,]*,)? +${reg}\\b" &&
     printf '%s\n' "$clif" | grep -Eq "get_pinned_reg_n(\\.i64)? +${reg}\\b"; then
    echo "PASS: physical R${reg} pinned accessors emitted"
  else
    echo "FAIL: physical R${reg} pinned accessors missing" >&2
    fail=1
  fi
done

# MIR's per-function scratch regs must avoid the pinned GPRs.  Cranelift has no
# AIWN_TEMP_DBG output (its register allocator is SSA/Cranelift-owned), so the
# check is skipped there rather than reported as a failure.
temps=$(cd "$ROOT" && AIWN_TEMP_DBG=1 timeout 4 "$ROOT/aiwnios" -dc tests/t/regvar_r10r11.HC 2>&1)
if printf '%s\n' "$temps" | grep -aq 'AIWN temps'; then
  check "$temps" 'AIWN temps aiwn: r8/r9 (pinned r10 r11)'
else
  echo "SKIP: AIWN_TEMP_DBG scratch-temp report (backend does not emit it)"
fi

exit $fail
