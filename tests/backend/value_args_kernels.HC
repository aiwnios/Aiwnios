I64 VAEntry(I64 a,I64 b) { return a*3+b*5; }
I64 VAMerge(I64 a,I64 b,I64 choose) {
  if(choose) a+=b; else a-=b;
  return a*3;
}
I64 VAHelper(I64 b) { return (b^3)+7; }
I64 VACall(I64 a,I64 b) { return a*3+VAHelper(b); }
I64 VALoop(I64 k,I64 a) {
  while(k>0) { a=(a&65535)+k; k--; }
  return a;
}
I64 VAStack(I64 a,I64 b,I64 c,I64 d,I64 e,I64 f,I64 g,I64 h) {
  return a+2*b+3*c+4*d+5*e+6*f+7*g+8*h;
}
I64 VAPointer(I64 *p,I64 i) { return p[i]; }
U64 VAUnsigned(U64 a) { return a>>32; }

U0 VABump(I64 *p) { *p+=11; }
I64 VAEscape(I64 a) { VABump(&a); return a; }
I64 VANoreg(I64 noreg a) { return a*5; }
I64 VANarrow(I8 a,U8 b,I16 c,U16 d,I32 e,U32 f) { return a+b+c+d+e+f; }
I64 VADefault(I64 a=17) { return a*2; }
I64 VAVararg(I64 a,...) { return a+argc; }
U64 VAOverlay(U64 a) { a.u8[1]=0x71; return a; }
I64 VAAsm(I64 a) { asm { MOV RAX,RAX }; return a*3; }

U0 VACheck() {
  I64 n,data[2],want,k;
  data[0]=42; data[1]=-9;
  for(n=-32;n<=32;n++) {
    want=n;
    for(k=6;k>0;k--) want=(want&65535)+k;
    if(VAEntry(n,7)!=n*3+35 || VAMerge(n,9,0)!=(n-9)*3 ||
       VAMerge(n,9,1)!=(n+9)*3 || VACall(n,12)!=n*3+22 ||
       VALoop(0,n)!=n || VALoop(6,n)!=want ||
       VAEscape(n)!=n+11 || VANoreg(n)!=n*5 ||
       VAPointer(data,n&1)!=data[n&1] || VAAsm(n)!=n*3) ExitAiwnios(82);
  }
  if(VAStack(1,2,3,4,5,6,7,8)!=204 ||
     VANarrow(-1,255,-4,1024,-12,65536)!=66798 ||
     VAUnsigned(0x8123456712345678)!=0x81234567 ||
     VADefault()!=34 || VADefault(-9)!=-18 || VAVararg(10,12,16)!=12 ||
     VAOverlay(0x12345678)!=0x12347178) ExitAiwnios(83);
  "VALUE_ARGS_OK\n";
}
