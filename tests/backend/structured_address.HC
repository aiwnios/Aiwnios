class SARec { U32 tag; I32 value; };
class SALong { U64 a,b; I64 c; };
I64 SARead(SARec *p,I64 i) {return p[i].value;}
U64 SAReadU8(SARec *p,U8 i) {return p[i].tag;}
I64 SASigned(SARec *p,I8 i) {return p[i].value;}
U0 SAWrite(SARec *p,I64 i,I32 val) {p[i].value=val;}
I64 SASide(SARec *p,I64 *n) {return p[(*n)++].value;}
I64 SANonPow(SALong *p,I64 i) {return p[i].c;}
I64 SASum(SARec *p,I64 rounds) {
  I64 n,s=0;
  for(n=0;n<rounds;n++) s+=p[(n*13)&255].value;
  return s;
}
U0 SACheck() {
  SARec r[256]; SALong wide[4]; I64 i,n=2;
  for(i=0;i<256;i++) {r[i].value=-i*3; r[i].tag=i+17;}
  for(i=0;i<4;i++) wide[i].c=i*109;
  if(SASum(r,256*4)!=-391680 || SARead(r,255)!=-765 ||
     SASigned(r+4,-3)!=-3 || SAReadU8(r,257)!=18 || SANonPow(wide,2)!=218)
    ExitAiwnios(81);
  if(SASide(r,&n)!=-6 || n!=3) ExitAiwnios(82);
  SAWrite(r+7,-2,-12345);
  if(r[5].value!=-12345 || r[5].tag!=22 || r[4].value!=-12 || r[6].value!=-18)
    ExitAiwnios(83);
  "STRUCTURED_ADDRESS_OK\n";
}
