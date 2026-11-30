#!/bin/bash
# AArch64 AOT relocation coverage under qemu-user: short refs (local and
# imported), `CALL &Marker`-equivalent symbol calls, and global-VALUE deref.
#
# AArch64 short addresses cannot be baked into ADR (+-1MiB), so
# Src/AIWNIOS_CodeGen.HC emits ADR-to-slot + IET_IMM_I64 and the loader fills
# the slot with the real symbol address.  The global string pointer must be
# dereferenced (IET_ASM_IMM_DEREF64 model), not used as the slot address.
# The x86 byte-encoding AOT checks cannot run on this target; this is their
# AArch64 behavioural counterpart.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
. "$HERE/a64_common.sh"
a64_skip_if_not_cross
a64_stage

SRC=a64_reloc_src.HC
cat > "$RUN/$SRC" <<'HC'
#include "Src/KernelA.HH"
extern I64 ext_called;
extern U0 ExtMarker();
U8 *gmsg="A64_GLOBAL_VALUE_OK\n";
I64 local_called;
U0 LocalMarker() { local_called=88; }
U0 AotMain() {
  LocalMarker();
  "A64_LOCAL_SHORT=%d\n",local_called;
  ExtMarker();
  "A64_IMPORT_SHORT=%d\n",ext_called;
  PutS(gmsg);
}
AotMain;
HC

# ExtMarker is defined by the driver, so it is an imported AOT symbol.
cat > "$RUN/a64_reloc_drv.HC" <<'HC'
I64 ext_called;
U0 ExtMarker() { ext_called=77; }
U0 Main() {
  Cmp("a64_reloc_src.HC",NULL,NULL);
  I64 sz;
  U8 *b=FileRead("a64_reloc_src.BIN.Z",&sz);
  if(!b) { "A64_FAIL: no BIN\n"; return; }
  FileWrite("a64_reloc_code.bin",b,sz);
  b[4]='T'; b[5]='O'; b[6]='S'; b[7]='B';
  FileWrite("a64_reloc_src.BIN.Z",b,sz);
  Load("a64_reloc_src.BIN.Z");
  "A64_AOT_LOAD_DONE\n";
}
Main;
HC

rm -f "$RUN/$SRC.BIN.Z" "$RUN/a64_reloc_code.bin"
out=$(a64_run a64_reloc_drv.HC | a64_clean)
fail=0
check() {
  if printf '%s\n' "$out" | grep -aq -- "$1"; then echo "PASS: $2"
  else echo "FAIL: $2 (expected $1)" >&2; printf '%s\n' "$out" | tail -10 >&2; fail=1; fi
}
check 'A64_LOCAL_SHORT=88' 'local short ref / CALL &LocalMarker'
check 'A64_IMPORT_SHORT=77' 'imported symbol short ref / CALL &ExtMarker'
check 'A64_GLOBAL_VALUE_OK' 'AOT global-VALUE deref'
check 'A64_AOT_LOAD_DONE' 'AOT module returns to loader'
if printf '%s\n' "$out" | grep -aq 'Unresolved Reference:'; then
  echo 'FAIL: unresolved AOT reference' >&2; fail=1
else
  echo 'PASS: no unresolved AOT references'
fi

# The patch table of a fresh BIN must actually carry the two symbol records
# (IET_IMM_I64 slots), not just happen to work at the compile-time address.
if [ -f "$RUN/a64_reloc_code.bin" ] &&
   strings -a "$RUN/a64_reloc_code.bin" | grep -aq 'LocalMarker' &&
   strings -a "$RUN/a64_reloc_code.bin" | grep -aq 'ExtMarker'; then
  echo 'PASS: AOT patch table carries short-ref symbol records'
else
  echo 'FAIL: AOT patch table missing short-ref symbols' >&2; fail=1
fi
exit $fail
