// Run with the selected, freshly compiled HCRT2.BIN. This JIT oracle
// deliberately does not know or enable the AOT SSA policy.
I64 SsaBcdRef(U64 x)
{
  I64 n, v=0;
  for (n=0;n<16;n++) {
    v=v*10+(x>>60);
    x<<=4;
  }
  return v;
}

U0 SsaHcrtOracle()
{
  U64 h=0x9E3779B97F4A7C15,x=0x5EEDABCDFFFF0001;
  I64 n,v,w,c;
  for (n=0;n<8192;n++) {
    x^=x<<13; x^=x>>7; x^=x<<17;
    v=Bcd2Bin(x);
    if (v!=SsaBcdRef(x)) ExitAiwnios(81);
    w=n-4096;
    c=w;
    if (c<-97) c=-97;
    if (c>113) c=113;
    if (ClampI64(w,-97,113)!=c) ExitAiwnios(82);
    c=w;
    if (c<0) c=-c;
    if (AbsI64(w)!=c) ExitAiwnios(83);
    h=(h*0x3D21F123987)^v;
  }
  if (Bcd2Bin(0x1234)!=1234 || Bcd2Bin(0x9999999999999999)!=9999999999999999)
    ExitAiwnios(84);
  "E2K_SSA_HCRT_PASS 8192 BCD + 8192 clamp + 8192 abs digest=%X\n",h;
}
SsaHcrtOracle;
ExitAiwnios(0);
