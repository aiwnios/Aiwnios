#!/bin/bash
# Verify AOT symbol-import relocations end-to-end: an .HC with `CALL &Marker`
# inside an asm block is compiled into a BIN via Cmp(), loaded, and the marker's
# side effect confirms the loader patched the direct call correctly.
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

cat > "$RUN/aot_sym_src.HC" <<'HC'
#include "Src/KernelA.HH"
I64 sym_called;
U0 Marker() { sym_called=77; }
U0 AotMain() {
  asm {
    CALL &Marker
  };
  "AOT_ASM_SYMIMPORT_OK=%d\n",sym_called;
}
AotMain;
HC

cat > "$RUN/aot_sym_drv.HC" <<'HC'
U0 Main() {
  Cmp("aot_sym_src.HC",NULL,NULL);
  I64 sz;
  U8 *b=FileRead("aot_sym_src.BIN.Z",&sz);
  if(!b) { "FAIL: no BIN\n"; return; }
  b[4]='T'; b[5]='O'; b[6]='S'; b[7]='B'; // Cmp writes 'X86'; Load wants 'TOSB'
  FileWrite("aot_sym_src.BIN.Z",b,sz);
  Load("aot_sym_src.BIN.Z");
  "AOT_ASM_SYM_LOAD_DONE\n";
}
Main;
HC

out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c aot_sym_drv.HC 2>&1)
fail=0
check() {
  if printf '%s\n' "$out" | grep -aq -- "$1"; then echo "PASS: $1"; else echo "FAIL: $1" >&2; fail=1; fi
}
check 'AOT_ASM_SYMIMPORT_OK=77'
check 'AOT_ASM_SYM_LOAD_DONE'
if printf '%s\n' "$out" | grep -aq 'Unresolved Reference:Marker'; then
  echo "FAIL: Marker left unresolved" >&2
  fail=1
fi
exit $fail
