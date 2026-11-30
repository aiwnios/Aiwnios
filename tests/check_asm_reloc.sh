#!/bin/bash
# Verify JIT inline-assembly relocations: patch-free asm, frame locals,
# symbol imports and local labels.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
RUN=$HERE/new
mkdir -p "$RUN"
aiwn_copy_file "$ROOT/HCRT2.BIN" "$RUN/HCRT2.BIN"
aiwn_copy_file "$ROOT/HCRT2.DBG.Z" "$RUN/HCRT2.DBG.Z"

# AIWN: generated code uses the host ABI.  Win64 passes pointer/integer args
# in RCX,RDX,R8,R9 and reserves 32 bytes of shadow space; SysV uses RDI,RSI,
# RDX,RCX,R8,R9.  The generated HolyC source selects the argument register at
# compile time with #ifdef (the harness only decides which macro to define).
ABI_DEFINE=
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) ABI_DEFINE='#define WIN64_ABI 1' ;;
esac

run_hc() {
  local name=$1
  (cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c "$name.HC" 2>&1)
}

fail=0
check() {
  local label=$1 out=$2 pattern=$3
  if printf '%s\n' "$out" | grep -aq -- "$pattern"; then
    echo "PASS: $label"
  else
    echo "FAIL: $label (expected '$pattern')" >&2
    fail=1
  fi
}

# (a) Patch-free inline asm still runs.  No RET: a RET inside an inline asm
# block returns from the enclosing function (matching stock/TempleOS), so the
# trailing print would never execute.
cat > "$RUN/asm_reloc_a.HC" <<'HC'
U0 Main() {
  I64 v=7;
  asm {
    MOV RAX,123
  };
  "A_V=%d\n",v;
}
Main;
HC
check "patch-free asm" "$(run_hc asm_reloc_a)" 'A_V=7'

# (b) Frame-local operand: MOV U64 &v[RBP],RAX must write the local.
cat > "$RUN/asm_reloc_b.HC" <<'HC'
U0 Main() {
  I64 v=0;
  asm {
    MOV RAX,123
    MOV U64 &v[RBP],RAX
  };
  "B_V=%d\n",v;
}
Main;
HC
check "frame-local relocation" "$(run_hc asm_reloc_b)" 'B_V=123'

# (c) Symbol import: set the host ABI arg-0 register from a global, then CALL PutS.
{
  echo "$ABI_DEFINE"
  cat <<'HC'
U8 *msg="HELLO_ASM\n";
U0 Main() {
  asm {
#ifdef WIN64_ABI
    MOV RCX,msg
#else
    MOV RDI,msg
#endif
    CALL &PutS
    // RET omitted: a RET in inline asm returns from the enclosing function
  };
  "C_DONE\n";
}
Main;
HC
} > "$RUN/asm_reloc_c.HC"
out=$(run_hc asm_reloc_c)
check "symbol import call" "$out" 'HELLO_ASM'
check "asm returns cleanly" "$out" 'C_DONE'

# (d) Local label + relative branch.
cat > "$RUN/asm_reloc_d.HC" <<'HC'
U0 Main() {
  asm {
    XOR RAX,RAX
    CMP RAX,0
    JNE @@skip
    MOV RAX,55
  @@skip:
    // RET omitted: a RET in inline asm returns from the enclosing function
  };
  "D_DONE\n";
}
Main;
HC
check "local label branch" "$(run_hc asm_reloc_d)" 'D_DONE'

exit $fail
