/* Deep tail-recursive sum demonstrating O(1) stack space via AIR TCO
   and TempleOS CallStkGrow() compatibility. */

I64 Recurse(I64 n,I64 acc=0)
{
  if (n<=0)
    return acc;
  return Recurse(n-1,acc+n);
}

I64 StkGrowDemo(I64 depth=1000000)
{
  I64 res=CallStkGrow(0x800,0x10000,&Recurse,depth,0);
  "StkGrow(%d) = %d\n",depth,res;
  return res;
}

StkGrowDemo;
