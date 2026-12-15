// The same definitions can be JIT-compiled or included in an AOT module.
I64 TCDirect(I64 n) { I64 x=n+3; return x*2+n; }
I64 TCMerge(I64 n,Bool b) {
  I64 x;
  if (b) x=n+5; else x=n^9;
  return x*5;
}
I64 TCLoop(I64 n,I64 seed) {
  I64 i,x=seed;
  for (i=1;i<=n;i++) x+=i;
  return x;
}
I64 TCObserve(I64 n) { return (n^3)+7; }
I64 TCOverCall(I64 n) {
  I64 x=n*3+1;
  I64 y=TCObserve(n+17);
  return x+y;
}
U0 TCBump(I64 *p) { *p+=11; }
I64 TCAddr(I64 n) { I64 x=n*2; TCBump(&x); return x; }
I64 TCNarrow(I64 n) { U8 a=n; I16 b=n*3; return a+b; }
I64 TCPtr(I64 *p,Bool b) { I64 *q=p; if (b) q++; return *q; }
U64 TCOverlay(U64 n) { U64 x=n; x.u8[1]=0x71; return x; }
I64 TCNoreg(I64 n) { I64 noreg x=n; x++; return x; }
U0 TCCheck() {
  I64 data[2],i;
  data[0]=42; data[1]=-9;
  for(i=-32;i<32;i++) {
    if(TCDirect(i)!=3*i+6 || TCMerge(i,0)!=(i^9)*5 ||
       TCMerge(i,1)!=(i+5)*5 || TCLoop(4,i)!=i+10 ||
       TCLoop(0,i)!=i || TCOverCall(i)!=i*3+1+((i+17)^3)+7 ||
       TCAddr(i)!=2*i+11 || TCNoreg(i)!=i+1) ExitAiwnios(82);
  }
  if(TCNarrow(-1)!=252 || TCNarrow(128)!=512 ||
     TCPtr(data,0)!=42 || TCPtr(data,1)!=-9 ||
     TCOverlay(0x12345678)!=0x12347178) ExitAiwnios(83);
  "TYPED_LOCALS_OK\n";
}
