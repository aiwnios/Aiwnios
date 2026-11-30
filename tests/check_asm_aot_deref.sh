#!/bin/bash
# Verify AOT absolute-immediate asm relocations to GLOBAL variable VALUES.
# `MOV RDI,gmsg` in an AOT asm block must load the pointer's VALUE (the string
# address), not the address of its storage slot.  This requires a deferred IET
# deref because the slot is filled by an IET_MAIN init thunk during load.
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

cat > "$RUN/aot_deref_drv.HC" <<'HC'
U0 Main() {
  Cmp("aot_deref_src.HC",NULL,NULL);
  I64 sz;
  U8 *b=FileRead("aot_deref_src.BIN.Z",&sz);
  if(!b) { "FAIL: no BIN\n"; return; }
  b[4]='T'; b[5]='O'; b[6]='S'; b[7]='B'; // Cmp writes 'X86'; Load wants 'TOSB'
  FileWrite("aot_deref_src.BIN.Z",b,sz);
  Load("aot_deref_src.BIN.Z");
}
Main;
HC

# AIWN: Win64 passes arg 0 in RCX; SysV/TempleOS in RDI.  Compile-time
# selection inside the generated source (the harness only defines the macro).
ABI_DEFINE=
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) ABI_DEFINE='#define WIN64_ABI 1' ;;
esac
{
  echo "$ABI_DEFINE"
  cat <<'HC'
#include "Src/KernelA.HH"
U8 *gmsg="AOT_GLOBAL_VALUE_OK\n";
U0 AotMain() {
  asm {
#ifdef WIN64_ABI
    MOV RCX,gmsg
#else
    MOV RDI,gmsg
#endif
    CALL &PutS
  };
  "AOT_DEREF_DONE\n";
}
AotMain;
HC
} > "$RUN/aot_deref_src.HC"

rm -f "$RUN/aot_deref_src.BIN.Z"
out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c aot_deref_drv.HC 2>&1)
fail=0
check() {
  if printf '%s\n' "$out" | grep -aq -- "$1"; then echo "PASS: $1"; else echo "FAIL: $1" >&2; fail=1; fi
}
check 'AOT_GLOBAL_VALUE_OK'
check 'AOT_DEREF_DONE'
if printf '%s\n' "$out" | grep -aq 'Unresolved Reference:gmsg'; then
  echo "FAIL: gmsg left unresolved" >&2
  fail=1
fi
exit $fail
