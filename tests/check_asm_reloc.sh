#!/bin/bash
# Verify JIT inline-assembly relocations: patch-free asm, frame locals,
# symbol imports and local labels.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
RUN=$HERE/new
mkdir -p "$RUN"
ln -sf "$ROOT/HCRT2.BIN" "$RUN/HCRT2.BIN"
ln -sf "$ROOT/HCRT2.DBG.Z" "$RUN/HCRT2.DBG.Z"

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

# (c) Symbol import: set RDI from a global, then CALL the C import PutS.
cat > "$RUN/asm_reloc_c.HC" <<'HC'
U8 *msg="HELLO_ASM\n";
U0 Main() {
  asm {
    MOV RDI,msg
    CALL &PutS
    // RET omitted: a RET in inline asm returns from the enclosing function
  };
  "C_DONE\n";
}
Main;
HC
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
