import U0 ExitAiwnios(I64i code);
I64i VAEntry(I64i a,I64i b) { return a*3+b*5; }
I64i VAMerge(I64i a,I64i b,I64i choose) {
  if(choose) a+=b; else a-=b;
  return a*3;
}
I64i VAHelper(I64i b) { return (b^3)+7; }
I64i VACall(I64i a,I64i b) { return a*3+VAHelper(b); }
I64i VAStack(I64i a,I64i b,I64i c,I64i d,I64i e,I64i f,I64i g,I64i h) {
  return a+2*b+3*c+4*d+5*e+6*f+7*g+8*h;
}
U0 VABump(I64i *p) { *p+=11; }
I64i VAEscape(I64i a) { VABump(&a); return a; }
I64i VANoreg(I64i noreg a) { return a*5; }
I64i VANarrow(I8i a,U8i b,I16i c,U16i d,I32i e,U32i f) { return a+b+c+d+e+f; }
I64i VADefault(I64i a=17) { return a*2; }
I64i VAPointer(I64i *p,I64i i) { return p[i]; }
U64i VAUnsigned(U64i a) { return a>>32; }
I64i vadata[2];
vadata[0]=42; vadata[1]=-9;
if(VAEntry(-4,7)!=23 || VAMerge(-5,9,0)!=-42 || VAMerge(-5,9,1)!=12 ||
   VACall(-7,12)!=1 || VAStack(1,2,3,4,5,6,7,8)!=204 || VAEscape(-21)!=-10 ||
   VANoreg(-7)!=-35 || VANarrow(-1,255,-4,1024,-12,65536)!=66798 ||
   VADefault()!=34 || VADefault(-9)!=-18 || VAPointer(vadata,1)!=-9 ||
   VAUnsigned(0x8123456712345678)!=0x81234567) ExitAiwnios(81);
ExitAiwnios(0);
