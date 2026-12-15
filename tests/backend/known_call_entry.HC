I64 KCScale(I64 x) { return x*3+7; }
I64 KCAlternate(I64 x) { return x*5-2; }
I64 KCDirect(I64 n) {
  I64 i,s=0;
  for(i=0;i<n;i++) s+=KCScale(i&63);
  return s;
}
I64 KCDynamic(I64 (*fp)(I64 x),I64 n) {
  I64 i,s=0;
  for(i=0;i<n;i++) s+=(*fp)(i&63);
  return s;
}
F64 KCMix(I64 a,F64 b,I64 c,F64 d,I64 e,F64 f,I64 g,F64 h,I64 i) {
  return a+2*b+3*c+4*d+5*e+6*f+7*g+8*h+9*i;
}
I64 KCVariadic(I64 bias,...) {
 I64 i; for(i=0;i<argc;i++) bias+=argv[i]; return bias;
}
U0 KCTest() {
 if(KCDirect(64)!=6496) ExitAiwnios(81);
 if(KCDynamic(&KCScale,64)!=6496 || KCDynamic(&KCAlternate,64)!=9952) ExitAiwnios(82);
 if(KCMix(1,2.0,3,4.0,5,6.0,7,8.0,9)!=285.0) ExitAiwnios(83);
 if(KCVariadic(2,3,5,7,11)!=28) ExitAiwnios(84);
 "KNOWN_CALL_OK\n";
}
