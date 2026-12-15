U64 WidthStore8(U8 *d,U64 a,U64 b)
{
  *d=a+b;
  return a;
}
U64 WidthStore16(U16 *d,U64 a,U64 b)
{
  *d=a-b;
  return a;
}
U64 WidthStore32(U32 *d,U64 a,U64 b)
{
  *d=a*b;
  return a;
}
U64 WidthShared(U8 *d,U64 a,U64 b)
{
  U64 full=a+b;
  *d=full;
  return full;
}
U0 WidthShift(U8 *d,U64 a,U64 b)
{
  *d=(a+b)>>8;
}
U0 WidthDiv(U16 *d,U64 a,U64 b)
{
  *d=a/b;
}

U0 WidthCheck()
{
  U8 d8[3];
  U16 d16[3];
  U32 d32[3];
  U64 a=0xff34ab53ab651234,b=0xffffffffdcb43988,i,ret;
  d8[0]=29;d8[2]=229;d16[0]=350;d16[2]=65000;
  d32[0]=1234567;d32[2]=0xf0000123;
  for(i=0;i<2048;i++) {
    a=a*2862933555777941757+3037000493;
    b=b*6364136223846793005+1;
    WidthStore8(d8+1,a,b);
    WidthStore16(d16+1,a,b);
    WidthStore32(d32+1,a,b);
    if(d8[1]!=((a+b)&255)) ExitAiwnios(11);
    if(d16[1]!=((a-b)&65535)) ExitAiwnios(12);
    if(d32[1]!=((a*b)&0xffffffff)) ExitAiwnios(13);
    ret=WidthShared(d8+1,a,b);
    if(d8[1]!=((a+b)&255)||ret!=a+b) ExitAiwnios(14);
    WidthShift(d8+1,a,b);
    if(d8[1]!=(((a+b)>>8)&255)) ExitAiwnios(15);
    WidthDiv(d16+1,a,(b&255)+1);
    if(d16[1]!=((a/((b&255)+1))&65535)) ExitAiwnios(16);
  }
  if(d8[0]!=29 || d8[2]!=229 || d16[0]!=350 || d16[2]!=65000 ||
     d32[0]!=1234567 || d32[2]!=0xf0000123) ExitAiwnios(17);
  "HOLYC_WIDTH_PASS:2048\n";
  ExitAiwnios(0);
}
WidthCheck;
