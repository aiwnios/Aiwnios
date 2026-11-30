#!/bin/bash
# Verify multiple register variables in one function, including the user's
# key scenario: asm writes a physical register and the reg var reads it back.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
RUN=$HERE/new
mkdir -p "$RUN"
aiwn_copy_file "$ROOT/HCRT2.BIN" "$RUN/HCRT2.BIN"
aiwn_copy_file "$ROOT/HCRT2.DBG.Z" "$RUN/HCRT2.DBG.Z"

cat > "$RUN/regvar_all.HC" <<'HC'
U0 Main() {
  I64 reg R15 i=5;
  I64 reg RDI j=6;
  I64 reg RSI k=7;
  "INIT i=%d j=%d k=%d\n",i,j,k;
  asm {
    MOV R15,41
    MOV RDI,42
    MOV RSI,43
  };
  "AFTER i=%d j=%d k=%d\n",i,j,k;
  i=51; j=52; k=53;
  "SET i=%d j=%d k=%d\n",i,j,k;
  I64 *pj=&j;
  "ADDRJ=%d\n",*pj;
}
Main;
HC

out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c regvar_all.HC 2>&1)
fail=0
check() {
  if printf '%s\n' "$out" | grep -aq -- "$1"; then echo "PASS: $1"; else echo "FAIL: $1" >&2; fail=1; fi
}
check 'INIT i=5 j=6 k=7'
check 'AFTER i=41 j=42 k=43'
check 'SET i=51 j=52 k=53'
check 'ADDRJ=52'
if printf '%s\n' "$out" | grep -aq 'panic\|SIGSEGV'; then
  echo "FAIL: crash" >&2; fail=1
fi
exit $fail
