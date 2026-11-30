#!/bin/bash
# Verify true register-variable semantics: reg Rn locals live in the physical
# GPR for the whole function; reg-to-reg assignment and inline asm writes are
# visible through the variable without frame-slot sync.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
RUN=$HERE/new
mkdir -p "$RUN"
aiwn_copy_file "$ROOT/HCRT2.BIN" "$RUN/HCRT2.BIN"
aiwn_copy_file "$ROOT/HCRT2.DBG.Z" "$RUN/HCRT2.DBG.Z"

cat > "$RUN/regvar_phys.HC" <<'HC'
I64 ri,rj,gout,g2;
U0 assign_test() {
  I64 reg RDI i;
  I64 reg RSI j;
  i=11; j=22;
  i=j;             // direct physical RSI -> RDI
  ri=i; rj=j;
}
U0 asm_test() {
  I64 reg RDI i;
  I64 reg RSI j;
  i=1; j=2;
  asm { MOV RDI,77; MOV RSI,88 };  // asm writes the physical regs
  gout=i; g2=j;
}
assign_test;
asm_test;
"ri=%d rj=%d gout=%d g2=%d\n",ri,rj,gout,g2;
HC

out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c regvar_phys.HC 2>&1)
fail=0
if printf '%s\n' "$out" | grep -aq 'ri=22 rj=22 gout=77 g2=88'; then
  echo "PASS: physical reg-var assignment + asm write"
else
  echo "FAIL: physical reg-var semantics" >&2
  printf '%s\n' "$out" | tail -5 >&2
  fail=1
fi
# CLIF evidence: indexed pinned accessors are emitted for reg vars
clif=$(cd "$RUN" && AIWN_CL_DUMP=1 timeout 4 "$ROOT/aiwnios" -c regvar_phys.HC 2>&1)
if printf '%s\n' "$clif" | grep -aq 'set_pinned_reg_n' &&
   printf '%s\n' "$clif" | grep -aq 'get_pinned_reg_n'; then
  echo "PASS: indexed pinned-reg CLIF emitted"
else
  echo "FAIL: indexed pinned-reg CLIF missing" >&2
  fail=1
fi
# Function parameters declared `reg Rn` must be loaded into the physical
# register and preserved across the call (HolyC callee-save semantics).
cat > "$RUN/regvar_param.HC" <<'HC'
I64 gout;
I64 f(I64 reg R11 a) { return a; }
U0 Main() { gout=f(3); "param=%d\n",gout; }
Main;
HC
pout=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c regvar_param.HC 2>&1)
if printf '%s\n' "$pout" | grep -aq 'param=3'; then
  echo "PASS: reg R11 parameter loaded from argument"
else
  echo "FAIL: reg R11 parameter" >&2
  printf '%s\n' "$pout" | tail -5 >&2
  fail=1
fi
exit $fail
