U64 JitBranch(U64 x,U64 i)
{
  U64 n;
  for (n=0;n<8;n++) {
    if (x&1)
      x=(x*1664525+i+n)&0xFFFFFFFF;
    else if (x&2)
      x=(x+(x<<5)+i)&0xFFFFFFFF;
    else
      x=(x^(i>>2)^n)+1013904223;
    if (x&16)
      x=x^(x>>13);
    if (x&128)
      x=x+1234567;
  }
  return x;
}

U64 JitLeaf(U64 x,U64 i)
{
  return (x*1664525+i+1013904223)&0xFFFFFFFF;
}

U0 JitBench()
{
  I64 phase,r,i;
  U64 sum;
  F64 start,elapsed;
  U8 *line;
  CDoc *results=DocNew;
  for (phase=0;phase<2;phase++) {
    for (r=0;r<6;r++) {
      sum=123;
      start=tS;
      if (!phase)
        for (i=0;i<1000000;i++)
          sum=JitBranch(sum,i);
      else
        for (i=0;i<16000000;i++)
          sum=JitLeaf(sum,i);
      elapsed=tS-start;
      DocPrint(results,"%d %d %d %5.6f\n",phase,r,sum,elapsed);
    }
  }
  line=DocSave(results);
  FileWrite("JitBenchResult",line,StrLen(line));
  Free(line);
  DocDel(results);
}
