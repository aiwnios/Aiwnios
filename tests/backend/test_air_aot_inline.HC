#include "Src/KernelA.HH"

U64 InlineSealedLeaf(U64 x) { return x*7+5; }
U64 InlineSealedCaller(U64 x) { return InlineSealedLeaf(x)+2; }
U64 InlineTinyBias(U64 x) { return x+9; }
U64 InlineTinyMulti(U64 x)
{
  U64 y=InlineTinyBias(x)+InlineSealedLeaf(x);
  if (x&1)
    return y+InlineSealedLeaf(x+1);
  return y-InlineTinyBias(x+2);
}
U64 InlineLateDivisor(U64 x)
{
  return x/InlineTinyBias(2);
}
U64 InlineSealedLoop(U64 n)
{
  U64 i,sum=0;
  for(i=0;i<n;i++) sum+=InlineSealedLeaf(i);
  return sum;
}
U64 InlineIndirect(U64 (*fn)(U64),U64 x) { return fn(x)+2; }
extern U64 InlineLaterLeaf(U64 x);
U64 InlineForward(U64 x) { return InlineLaterLeaf(x)+3; }
U64 InlineLaterLeaf(U64 x) { return x*11+9; }
import I64 __GetTicksHP();
I64 InlineImportControl() { return __GetTicksHP(); }

I64 inline_failures;
inline_failures+=InlineSealedCaller(13)!=98;
inline_failures+=InlineTinyMulti(13)!=221;
inline_failures+=InlineTinyMulti(12)!=87;
inline_failures+=InlineLateDivisor(1000)!=90;
inline_failures+=InlineIndirect(&InlineSealedLeaf,13)!=98;
inline_failures+=InlineForward(13)!=155;
inline_failures+=InlineImportControl()<0;
inline_failures+=InlineSealedLoop(127)!=56642;
"INLINE_AOT failures=%d\n",inline_failures;
