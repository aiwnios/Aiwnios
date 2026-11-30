#!/bin/bash
# Verify the generated x86-64 opcode table: legacy/VEX round-trips, the
# instructions added to close feature gaps, and Uf() on Cranelift FP code.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
RUN=$HERE/new
mkdir -p "$RUN"
for f in "$ROOT"/HCRT2.BIN "$ROOT"/HCRT2.DBG.Z; do
  [ -f "$f" ] && aiwn_copy_file "$f" "$RUN/$(basename "$f")"
done

pass=0; fail=0
ok() { echo "PASS: $1"; pass=$((pass+1)); }
bad() { echo "FAIL: $1" >&2; fail=$((fail+1)); }

# ---- assembler round-trips ------------------------------------------------
T=$RUN/x64ops_asm.HC
cat > "$T" <<'HC'
U0 A(U8 *name,U8 *txt,I64 want) {
  I64 len=0,i;
  U8 *buf=AsmBuf(txt,&len);
  I64 v=0;
  for(i=0;i<len;i++) v=(v<<8)|buf[i];
  U8 *ok="BAD";
  if(v==want) ok="OK";
  "%s: len=%d bytes=%016X %s\n",name,len,v,ok;
}
U0 Main() {
  A("MOV",  "asm {\nMOV RAX,0x1234\nRET\n};;",0x48C7C034120000C3);
  A("VADDSD","asm {\nVADDSD XMM0,XMM1\nRET\n};;",0xC4F17B58C1C3);
  A("ENDBR64","asm {\nENDBR64\n};;",0xF30F1EFA);
  A("LZCNT","asm {\nLZCNT EAX,ECX\n};;",0xF30FB1C1);
  A("TZCNT","asm {\nTZCNT EAX,ECX\n};;",0xF30FBCC1);
  A("RDRAND","asm {\nRDRAND ESI\n};;",0x0FC7F6);
  A("RDSEED","asm {\nRDSEED ESI\n};;",0x0FC7FE);
  A("ADCX","asm {\nADCX EAX,ECX\n};;",0x660F38F6C1);
  A("ADOX","asm {\nADOX EAX,ECX\n};;",0xF30F38F6C1);
  A("PMULLD","asm {\nPMULLD XMM0,XMM1\n};;",0x66480F3840C1);
  A("ANDN","asm {\nANDN RAX,R8,RCX\n};;",0xC4F240F2C1);
}
Main;
HC
out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c x64ops_asm.HC 2>&1)
printf '%s\n' "$out" | grep -a ' OK$' || true
nok=$(printf '%s\n' "$out" | grep -ac ' OK$')
[ "$nok" -eq 11 ] && ok "11 assembler round-trips" || bad "assembler round-trips ($nok/11 OK)"

# ---- disassembler: newly added mnemonics + display names ------------------
T=$RUN/x64ops_dis.HC
cat > "$T" <<'HC'
U0 P(U8 *name,U8 *bytes,I64 len) {
  I64 sz=0; CDoc *d=DocNew;
  DisasmBuf(d,bytes,len);
  U8 *t=DocSave(d,&sz);
  "%s: %s",name,t;
}
U0 Main() {
  U8 *b=MAlloc(32); I64 i; U8 *p;
  p="\x0F\x1F\x00"; for(i=0;i<3;i++) b[i]=p[i]; P("NOP0F1F",b,3);
  p="\xF3\x0F\x1E\xFA"; for(i=0;i<4;i++) b[i]=p[i]; P("ENDBR64",b,4);
  p="\xF3\x0F\xB1\xC1"; for(i=0;i<4;i++) b[i]=p[i]; P("LZCNT",b,4);
  p="\xF3\x0F\xBC\xC1"; for(i=0;i<4;i++) b[i]=p[i]; P("TZCNT",b,4);
  p="\x0F\xC7\xF0"; for(i=0;i<3;i++) b[i]=p[i]; P("RDRAND",b,3);
  p="\x0F\xC7\xF8"; for(i=0;i<3;i++) b[i]=p[i]; P("RDSEED",b,3);
  p="\x66\x0F\x38\xF6\xC1"; for(i=0;i<5;i++) b[i]=p[i]; P("ADCX",b,5);
  p="\xF3\x0F\x38\xF6\xC1"; for(i=0;i<5;i++) b[i]=p[i]; P("ADOX",b,5);
  p="\xC4\xE2\x00\xF2\xC1"; for(i=0;i<5;i++) b[i]=p[i]; P("ANDN",b,5);
  p="\xC4\xE2\x01\xF7\xC1"; for(i=0;i<5;i++) b[i]=p[i]; P("SHLX",b,5);
  for(i=0;i<32;i++) b[i]=0;
  b[0]=0xA0; b[1]=0x34; b[2]=0x12; P("MOFF8",b,9);
  b[0]=0x67; b[1]=0xA0; b[2]=0x34; b[3]=0x12; P("MOFF67",b,6);
  b[0]=0xDF; b[1]=0x33; P("FBSTP",b,2);
  p="\xF2\x0F\x10\xC1"; for(i=0;i<4;i++) b[i]=p[i]; P("MOVSD2",b,4);
  p="\x6B\xC1\x02"; for(i=0;i<3;i++) b[i]=p[i]; P("IMUL3",b,3);
}
Main;
HC
out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c x64ops_dis.HC 2>&1)
printf '%s\n' "$out" | grep -aE '^(NOP0F1F|ENDBR64|LZCNT|TZCNT|RDRAND|RDSEED|ADCX|ADOX|ANDN|SHLX|MOFF8|MOFF67|FBSTP|MOVSD2|IMUL3)' || true
for spec in \
  'ENDBR64:ENDBR64' 'LZCNT:LZCNT' 'TZCNT:TZCNT' 'RDRAND:RDRAND' \
  'RDSEED:RDSEED' 'ADCX:ADCX' 'ADOX:ADOX' 'ANDN:ANDN' 'SHLX:SHLX' \
  'MOFF8:\[1234\]' 'MOFF67:\[1234\]' 'FBSTP:FBSTP' \
  'MOVSD2:MOVSD' 'IMUL3:IMUL'; do
  key=${spec%%:*}; val=${spec#*:}
  line=$(printf '%s\n' "$out" | grep -aF "$key:" | head -1)
  echo "$line" | grep -aq "$val" && ok "$key -> $val" || bad "$key -> $val"
done

# ---- broader Uf() sweep: no bogus mnemonics in FP-heavy code --------------
cat > "$RUN/x64ops_uf.HC" <<'HC'
Uf("ODECashKarp");
Uf("ODECalcDrag");
Uf("ODERK4OneStep");
Uf("LowPass1");
Uf("ODEApplyAccelerationLimit");
HC
out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c x64ops_uf.HC 2>&1)
bogus=$(printf '%s\n' "$out" | grep -a 'ODE\|LowPass' | grep -aE '\b(STC|OUTSB|OUTSD|OUTSW|ENTER|XLATB|FADDP|ROR)\b' | head -3)
[ -z "$bogus" ] && ok "Uf sweep: no bogus mnemonics" || { echo "$bogus"; bad "Uf sweep: bogus mnemonics"; }
printf '%s\n' "$out" | grep -aq 'VMOVQ' && ok "Uf sweep: VEX mnemonics present" || bad "Uf sweep: VEX missing"

echo "=== pass=$pass fail=$fail"
[ "$fail" -eq 0 ] || exit 1
