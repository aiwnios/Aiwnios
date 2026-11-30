#!/bin/bash
# AArch64 inline-asm / AOT wrapper check (cross binary under qemu-user).
#
# `PAUSE` in an AOT inline-asm blob must call the AArch64 wrapper emitted by
# c/backend.c: stp x29,x30,[sp,#-16]! / fmov x29,d0 / yield /
# ldp x29,x30,[sp],#16 / ret.  The old x86 prologue jumped into undefined
# instructions; this check verifies both the encoded wrapper bytes and the
# runtime invariant that the x29 backchain is unchanged across the call and
# that the AOT function returns normally.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
. "$HERE/a64_common.sh"
a64_skip_if_not_cross
a64_stage

SRC=a64_pause_src.HC
cat > "$RUN/$SRC" <<'HC'
#include "Src/KernelA.HH"
U64 c1,c2;
U0 AotMain() {
  c1=Caller(2);
  asm { PAUSE };
  c2=Caller(2);
  "A64_ASM_PAUSE c1=%x c2=%x\n",c1,c2;
}
AotMain;
HC

# Also write the *uncompressed* BIN so the wrapper bytes can be disassembled.
cat > "$RUN/a64_pause_drv.HC" <<'HC'
U0 Main() {
  Cmp("a64_pause_src.HC",NULL,NULL);
  I64 sz;
  U8 *b=FileRead("a64_pause_src.BIN.Z",&sz);
  if(!b) { "A64_FAIL: no BIN\n"; return; }
  FileWrite("a64_pause_code.bin",b,sz);
  b[4]='T'; b[5]='O'; b[6]='S'; b[7]='B';
  FileWrite("a64_pause_src.BIN.Z",b,sz);
  Load("a64_pause_src.BIN.Z");
  "A64_AOT_LOAD_DONE\n";
}
Main;
HC

rm -f "$RUN/$SRC.BIN.Z" "$RUN/a64_pause_code.bin"
out=$(a64_run a64_pause_drv.HC | a64_clean)
fail=0
check() {
  if printf '%s\n' "$out" | grep -aq -- "$1"; then echo "PASS: $2"
  else echo "FAIL: $2" >&2; printf '%s\n' "$out" | tail -8 >&2; fail=1; fi
}
check 'A64_AOT_LOAD_DONE' 'AOT module loads and returns from Load()'
if printf '%s\n' "$out" | grep -aqE 'A64_ASM_PAUSE c1=([1-9a-f][0-9a-f]*) c2=\1'; then
  echo "PASS: AArch64 PAUSE wrapper preserves the x29 backchain"
else
  echo "FAIL: AArch64 PAUSE wrapper x29 backchain" >&2
  printf '%s\n' "$out" | grep -a 'A64_ASM_PAUSE' >&2
  fail=1
fi
if printf '%s\n' "$out" | grep -aq 'A64_FAIL'; then
  echo 'FAIL: AOT compile/load failed' >&2; fail=1
fi

# Byte-level evidence: find the AArch64 prologue in the emitted BIN and
# disassemble the whole 20-byte wrapper with aarch64-linux-gnu-objdump.
hex=$(python3 - "$RUN/a64_pause_code.bin" <<'PY'
import sys
p = bytes.fromhex('fd7bbfa91d00669e')
d = open(sys.argv[1], 'rb').read()
i = d.find(p)
print('' if i < 0 else d[i:i+20].hex())
PY
)
if [ -n "$hex" ] && [ "$hex" != "NOTFOUND" ]; then
  printf '%s' "$hex" | xxd -r -p > "$RUN/a64_pause_wrapper.bin"
  dis=$(aarch64-linux-gnu-objdump -D -b binary -m aarch64 "$RUN/a64_pause_wrapper.bin" 2>/dev/null)
  echo "$dis" | grep -a -E 'stp.*x29, x30, \[sp, #-16\]!|fmov.*x29, d0|yield|ldp.*x29, x30, \[sp\], #16|\bret\b' || true
  for pat in 'stp.*x29, x30, \[sp, #-16\]!' 'fmov.*x29, d0' 'yield' \
             'ldp.*x29, x30, \[sp\], #16' '\bret\b'; do
    if printf '%s\n' "$dis" | grep -aqE "$pat"; then
      echo "PASS: wrapper instruction $pat"
    else
      echo "FAIL: wrapper instruction $pat missing" >&2; fail=1
    fi
  done
else
  echo 'FAIL: AArch64 wrapper prologue bytes not found in AOT BIN' >&2; fail=1
fi
exit $fail
