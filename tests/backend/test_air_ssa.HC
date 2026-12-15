U64 SsaSame(U64 side)
{
  U64 x;
  if(side) x=37;
  else x=37;
  return x+5;
}

U64 SsaDifferent(U64 side)
{
  U64 x;
  if(side) x=91;
  else x=37;
  return x+5;
}

U64 SsaLoopCarried(U64 n)
{
  U64 i,x=7;
  for(i=0;i<n;i++) x=x*3+i;
  return x;
}

U64 SsaLoopSame(U64 n,U64 side)
{
  U64 i,x=7;
  for(i=0;i<n;i++) {
    if((i&1)^side) x=7;
  }
  return x+1;
}

U0 SsaFrameMutator(U64 *x) { *x+=11; }
U64 SsaFrameEscape(U64 n)
{
  U64 i,x=7;
  for(i=0;i<n;i++) SsaFrameMutator(&x);
  return x;
}

I64 bad;
bad+=SsaSame(0)!=42;
bad+=SsaSame(1)!=42;
bad+=SsaDifferent(0)!=42;
bad+=SsaDifferent(1)!=96;
bad+=SsaLoopCarried(0)!=7;
bad+=SsaLoopCarried(4)!=585;
bad+=SsaLoopSame(200,0)!=8;
bad+=SsaLoopSame(201,1)!=8;
bad+=SsaFrameEscape(5)!=62;
"SSA failures=%d\n",bad;
ExitAiwnios;
