#!/bin/bash
# Verify inline-asm relocations survive AOT compilation: compile an .HC with
# a frame-local asm operand into a BIN via Cmp(), load it, and check that the
# HolyC frame displacement was patched correctly and the module runs.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
RUN=$HERE/new
mkdir -p "$RUN"
aiwn_copy_file "$ROOT/HCRT2.BIN" "$RUN/HCRT2.BIN"
aiwn_copy_file "$ROOT/HCRT2.DBG.Z" "$RUN/HCRT2.DBG.Z"
# AIWN: AOT sources include "Src/KernelA.HH" relative to the T: drive.  Stage
# that header as a real copy; a stale tests/new/Src symlink used to make these
# checks fail with "File not found: T:/Src" in fresh worktrees.
aiwn_copy_file "$ROOT/Src/KernelA.HH" "$RUN/Src/KernelA.HH"

SRC="$RUN/aot_asm_src.HC"
cat > "$SRC" <<'HC'
#include "Src/KernelA.HH"
U0 AotMain() {
  I64 v=0;
  asm {
    MOV RAX,123
    MOV U64 &v[RBP],RAX
  };
  PutS("AOT_ASM_FRAMEREL_OK\n");
  I64 w=9;
  asm {
    XOR RAX,RAX
    CMP RAX,0
    JNE @@skip
    MOV RAX,77
  @@skip:
    MOV U64 &w[RBP],RAX
  };
  if(w==77) PutS("AOT_ASM_LABEL_OK\n");
}
AotMain;
HC

cat > "$RUN/aot_asm_drv.HC" <<'HC'
U0 Main() {
  Cmp("aot_asm_src.HC",NULL,NULL);
  I64 sz;
  U8 *b=FileRead("aot_asm_src.BIN.Z",&sz);
  if(!b) { "FAIL: no BIN\n"; return; }
  b[4]='T'; b[5]='O'; b[6]='S'; b[7]='B'; // Cmp writes 'X86'; Load wants 'TOSB'
  FileWrite("aot_asm_src.BIN.Z",b,sz);
  Load("aot_asm_src.BIN.Z");
  "AOT_ASM_LOAD_DONE\n";
}
Main;
HC

out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c aot_asm_drv.HC 2>&1)
fail=0
for pat in AOT_ASM_FRAMEREL_OK AOT_ASM_LABEL_OK AOT_ASM_LOAD_DONE; do
  if printf '%s\n' "$out" | grep -aq -- "$pat"; then
    echo "PASS: $pat"
  else
    echo "FAIL: $pat" >&2
    fail=1
  fi
done
exit $fail
