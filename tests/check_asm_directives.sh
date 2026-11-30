#!/bin/bash
# Verify assembler directives ALIGN, BINFILE, LIST/NOLIST.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
RUN=$HERE/new
mkdir -p "$RUN"
aiwn_copy_file "$ROOT/HCRT2.BIN" "$RUN/HCRT2.BIN"
aiwn_copy_file "$ROOT/HCRT2.DBG.Z" "$RUN/HCRT2.DBG.Z"

printf '\x90\xC3' > "$RUN/binfile_test.bin"
cat > "$RUN/asmdirs.HC" <<'HC'
U0 Main() {
  I64 len=0;
  U8 *a=AsmBuf("asm {\nPAUSE\nALIGN 8,0xCC;\n};;",&len);
  "ALIGN_LEN=%d b0=%02X b1=%02X b2=%02X b7=%02X\n",len,a[0],a[1],a[2],a[7];
  U8 *b=AsmBuf("asm {\nBINFILE \"binfile_test.bin\";\n};;",&len);
  "BINFILE_LEN=%d b0=%02X b1=%02X\n",len,b[0],b[1];
  U8 *c=AsmBuf("asm {\nLIST\nPAUSE\nNOLIST\n};;",&len);
  "LIST_LEN=%d b0=%02X\n",len,c[0];
  U8 *d=AsmBuf("asm {\nUSE64\nMOV RAX,1\n};;",&len);
  "USE64_LEN=%d\n",len;
  U8 *e=AsmBuf("asm {\nUSE32\nMOV EAX,1\n};;",&len);
  "USE32_LEN=%d\n",len;
  U8 *f=AsmBuf("asm {\nUSE16\nMOV AX,1\n};;",&len);
  "USE16_LEN=%d\n",len;
  //Size-less operand: USE64 keeps REX.W (48); USE32/USE16 add 0x67 addr prefix.
  U8 *g=AsmBuf("asm {\nMOV [RBX],1\n};;",&len);
  "SEGSIZE64=%02X %02X\n",g[0],g[1];
  U8 *h=AsmBuf("asm {\nUSE32\nMOV [RBX],1\n};;",&len);
  "SEGSIZE32=%02X %02X\n",h[0],h[1];
  U8 *i=AsmBuf("asm {\nUSE16\nMOV [RBX],1\n};;",&len);
  "SEGSIZE16=%02X %02X modrm=%02X\n",i[0],i[1],i[2];
  //0x67 must NOT be applied to patched frame locals / RIP-relative labels.
  I64 v=0;
  asm {
    USE32
    MOV RAX,123
    MOV U64 &v[RBP],RAX
  };
  "USE32_FRAME=%d\n",v;
  I64 w=9;
  asm {
    USE16
    XOR RAX,RAX
    CMP RAX,0
    JNE @@skip
    MOV RAX,77
  @@skip:
    MOV U64 &w[RBP],RAX
  };
  "USE16_LABEL=%d\n",w;
  //USE16 16-bit ModRM with disp16: 66 40 8B 87 34 12 (MOV AX,[BX+0x1234]).
  U8 *j=AsmBuf("asm {\nUSE16\nMOV AX,[BX+0x1234]\n};;",&len);
  "DISP16=%d %02X %02X %02X %02X %02X %02X\n",len,j[0],j[1],j[2],j[3],j[4],j[5];
  //Curated OP16/OP32 flags: CBW's 0x66 suppressed under USE16, CWDE's added.
  U8 *k=AsmBuf("asm {\nCBW\n};;",&len);
  "CBW64=%d %02X %02X\n",len,k[0],k[1];
  U8 *l=AsmBuf("asm {\nUSE16\nCBW\n};;",&len);
  "CBW16=%d %02X %02X\n",len,l[0],l[1];
  U8 *m=AsmBuf("asm {\nCWDE\n};;",&len);
  "CWDE64=%d %02X %02X\n",len,m[0],m[1];
  U8 *n=AsmBuf("asm {\nUSE16\nCWDE\n};;",&len);
  "CWDE16=%d %02X %02X\n",len,n[0],n[1];
}
Main;
HC

out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c asmdirs.HC 2>&1)
fail=0
check() {
  if printf '%s\n' "$out" | grep -aq -- "$1"; then echo "PASS: $1"; else echo "FAIL: $1" >&2; fail=1; fi
}
check 'ALIGN_LEN=8 b0=F3 b1=90 b2=CC b7=CC'
check 'BINFILE_LEN=2 b0=90 b1=C3'
check 'LIST_LEN=2 b0=F3'
check 'USE64_LEN=7'
check 'USE32_LEN=5'
check 'USE16_LEN=4'
check 'SEGSIZE64=48 C6'
check 'SEGSIZE32=67 40'
check 'SEGSIZE16=40 C6 modrm=07'
check 'USE32_FRAME=123'
check 'USE16_LABEL=77'
check 'DISP16=6 66 40 8B 87 34 12'
check 'CBW64=2 66 98'
check 'CBW16=1 98'
check 'CWDE64=1 98'
check 'CWDE16=2 66 98' 
exit $fail
