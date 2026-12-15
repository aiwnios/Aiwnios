I64 AirWasmBranch(I64 x)
{
  if (x<0)
    return 17-x+x%7-x/7;
  if (x%7==0 && x==21) return x/7;
  return x*3+9+x%7-x/7;
}

F64 AirWasmFloat(F64 x,F64 y)
{
  return x*y+0.25;
}

F64 AirWasmFloatCall(F64 x,F64 y)
{
  return AirWasmFloat(x,y)+1.5;
}

I64 AirWasmStatic(I64 delta)
{
  static I64 total;
  total+=delta;
  return total;
}

U8 *AirWasmLiteral(Bool other)
{
  if (other)
    return "second";
  return "first";
}

I64 AirWasmCount(I64 n)
{
  I64 i,s=0;
  for (i=0;i<n;i++)
    s+=17*i+2;
  return s;
}

U64 AirWasmAtomic(U64 *p)
{
  lock *p |= 16;
  lock *p ^= 2;
  return *p;
}

I64 AirWasmLoop(I64 n)
{
  I64 i,s=0;
  for (i=0;i<n;i++)
    s+=AirWasmBranch(i)+AirWasmBranch(-i);
  return s;
}

F64 AirWasmHostCall(F64 x)
{
  return Floor(x);
}

I64 AirWasmVargs(I64 base,...)
{
  I64 i;
  for (i=0;i<argc;i++) base+=argv[i]*(i+1);
  return base;
}

I64 AirWasmVargCall(I64 x)
{
  return AirWasmVargs(x,11,-7,31)+x;
}

U0 AirWasmAddInPlace(I64 *p)
{
  *p+=7;
}

I64 AirWasmFrameCall(I64 n)
{
  I64 local=n*3;
  AirWasmAddInPlace(&local);
  return local+n;
}

U0 AirWasmCheck()
{
  U8 *entries=MStrPrint("%d %d %d %d %d %d %d %d %d %d %d %d %d",&AirWasmBranch,&AirWasmFloat,
      &AirWasmFloatCall,&AirWasmStatic,&AirWasmLiteral,&AirWasmCount,&AirWasmAtomic,&AirWasmLoop,&AirWasmHostCall,
      &AirWasmVargs,&AirWasmVargCall,&AirWasmAddInPlace,&AirWasmFrameCall);
  FileWrite("AirWasmEntries",entries,StrLen(entries));
  Free(entries);
  I64 before=AirWasmStatic(9),after=AirWasmStatic(-2);
  U8 *first=AirWasmLiteral(FALSE),*second=AirWasmLiteral(TRUE);
  U64 atom=3;
  if (AirWasmHostCall(-1.25)==-2.0 && AirWasmVargCall(12)==114 && AirWasmFrameCall(8)==39 &&
      AirWasmAtomic(&atom)==17 && atom==17 && AirWasmCount(8)==492 && before==9 && after==7 && first!=second &&
      !StrCmp(first,"first") && !StrCmp(second,"second") &&
      first==AirWasmLiteral(FALSE) && AirWasmBranch(19)==69 && AirWasmBranch(-19)==33 && AirWasmBranch(21)==3 &&
      AirWasmFloat(-2.0,1.5)==-2.75 && AirWasmFloatCall(-2.0,1.5)==-1.25 && AirWasmLoop(8)==312)
    FileWrite("AirWasmResult","PASS",4);
  else
    FileWrite("AirWasmResult","FAIL",4);
}
AirWasmCheck;
