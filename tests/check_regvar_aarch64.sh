#!/bin/bash
# AArch64 explicit `reg Xn` physical-register variables under qemu-user.
#
# On AArch64 the allocatable pinned GPRs are x19-x27 (x28 is TLS).  x19-x21
# are reserved by the generated runtime/frame model, so this check uses x22
# and x23.  It verifies reg-to-reg assignment, a `reg Xn` parameter, and
# that an inline-asm write to the physical GPR is visible through the
# variable without a frame-slot sync.  MOVZ needs the assembler's explicit
# shift operand on this target: `MOVZ X22,77,0`.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
. "$HERE/a64_common.sh"
a64_skip_if_not_cross
a64_stage

cat > "$RUN/a64_regvar.HC" <<'HC'
I64 gout,g2,pout;
U0 assign_test() {
  I64 reg X22 a=11;
  I64 reg X23 b=22;
  a=b;
  gout=a; g2=b;
}
U0 asm_test() {
  I64 reg X22 i=1;
  I64 reg X23 j=2;
  asm { MOVZ X22,77,0; MOVZ X23,88,0 };
  gout=i; g2=j;
}
I64 param_test(I64 reg X22 a) { return a+1; }
assign_test;
"assign=%d,%d\n",gout,g2;
asm_test;
"asm=%d,%d\n",gout,g2;
pout=param_test(41);
"param=%d\n",pout;
HC

out=$(a64_run a64_regvar.HC | a64_clean)
fail=0
check() {
  if printf '%s\n' "$out" | grep -aq -- "$1"; then echo "PASS: $2"
  else echo "FAIL: $2 (expected $1)" >&2; printf '%s\n' "$out" | grep -a -E 'assign=|asm=|param=|ERROR' >&2; fail=1; fi
}
check 'assign=22,22' 'reg X22/X23 register-to-register assignment'
check 'asm=77,88' 'inline-asm writes visible through physical reg vars'
check 'param=42' 'reg X22 parameter loaded from ABI argument'

# MIR's own scratch temps must stay off the pinned physical registers.
temps=$(cd "$RUN" && AIWN_TEMP_DBG=1 env \
  LD_LIBRARY_PATH="${A64_QEMU_LIB_PATH:-/usr/lib/aarch64-linux-gnu:/lib/aarch64-linux-gnu}" \
  timeout 4 qemu-aarch64 -L "${A64_QEMU_SYSROOT:-/usr/aarch64-linux-gnu}" \
  "$ROOT/aiwnios" -dc a64_regvar.HC 2>&1)
if printf '%s\n' "$temps" | grep -aq 'AIWN temps aiwn: r9/r10 (pinned)'; then
  echo 'PASS: MIR scratch temps r9/r10 avoid pinned x22/x23'
else
  echo 'FAIL: MIR scratch-temp report missing or wrong' >&2
  printf '%s\n' "$temps" | grep -a 'AIWN temps' | head -3 >&2
  fail=1
fi
exit $fail
