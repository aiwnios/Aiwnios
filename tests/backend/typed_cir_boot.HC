import U0 ExitAiwnios(I64i code);
I64i LocalMerge(I64i n) {
  I64i x;
  if (n&1) x=n+3; else x=n^5;
  return x*2;
}
I64i LocalLoop(I64i n) {
  I64i i,sum=0;
  for (i=0;i<n;i++) sum+=i;
  return sum;
}
U0 LocalBump(I64i *p) { *p+=11; }
I64i LocalAddress(I64i n) { I64i x=n; LocalBump(&x); return x; }
if(LocalMerge(3)!=12 || LocalMerge(8)!=26 || LocalAddress(10)!=21 ||
   LocalLoop(0)!=0 || LocalLoop(10)!=45) ExitAiwnios(81);
ExitAiwnios(0);
