#!/bin/bash
# Verify the HolyC-callable x86-64 assembler/disassembler API.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
RUN=$HERE/new
mkdir -p "$RUN"
aiwn_copy_file "$ROOT/HCRT2.BIN" "$RUN/HCRT2.BIN"
aiwn_copy_file "$ROOT/HCRT2.DBG.Z" "$RUN/HCRT2.DBG.Z"
T=$RUN/asmcheck.HC
cat > "$T" <<'HC'
U0 Main() {
  I64 len=0,sz=0;
  U8 *buf=AsmBuf("asm {\nMOV RAX,0x1234\nRET\n};;",&len);
  CDoc *d=DocNew;
  "asm: len=%d b0=%02X b1=%02X last=%02X\n",len,buf[0],buf[1],buf[len-1];
  DisasmBuf(d,buf,len);
  U8 *txt=DocSave(d,&sz);
  "dis:\n%s\n",txt;
  Free(buf);
}
Main;
HC
out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c asmcheck.HC 2>&1)
printf '%s\n' "$out" | grep -a -E '^(asm:|dis:|.*(MOV|RET))' || true
echo "$out" | grep -aq 'asm: len=8 b0=48 b1=C7 last=C3' || { echo "FAIL: bad asm bytes" >&2; exit 1; }
echo "$out" | grep -aq 'MOV U64 rax' || { echo "FAIL: disasm missing MOV" >&2; exit 1; }
echo "$out" | grep -aq 'RET' || { echo "FAIL: disasm missing RET" >&2; exit 1; }
echo "PASS: AsmBuf/DisasmBuf"
