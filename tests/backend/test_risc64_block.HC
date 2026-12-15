/* Expected-result checks shared by the AArch64 and RV64 block backends. */
#ifdef TARGET_AARCH64
// Use the same CIR bit operations declared by KernelA.HH for RV64.
_intern IC_LBTS Bool LBts(U8 *,I64);
_intern IC_LBTR Bool LBtr(U8 *,I64);
#endif

I64 block_failures = 0;

U0 ExpectBlock(U8 *name, I64 actual, I64 expected)
{
  if (actual != expected) {
    block_failures++;
    "RISC_BLOCK_FAIL %s actual=%d expected=%d\n",name,actual,expected;
  }
}

// Exhaust both register banks in an interleaved argument list.
F64 BlockMixed(
    I64 a,F64 x,I64 b,F64 y,I64 c,F64 z,I64 d,F64 w,
    I64 e,F64 u,I64 f,F64 v,I64 g,F64 p,I64 h,F64 q,
    F64 r,I64 i,F64 s,I64 j)
{
  return a+2*b+3*c+4*d+5*e+6*f+7*g+8*h+9*i+10*j+
         x+2*y+3*z+4*w+5*u+6*v+7*p+8*q+9*r+10*s;
}

I64 BlockAdd(I64 a,I64 b) { return a+b; }

I64 BlockIndirect(I64 a,I64 b,I64 c)
{
  I64 (*fp)(I64 u,I64 v);
  fp=&BlockAdd;
#ifdef TARGET_AARCH64
  I64 reg X19 accum=a+c;
#else
  I64 reg R19 accum=a+c;
#endif
  return accum+(*fp)(a,b)+(*fp)(b,c);
}

I64 BlockVarargs(I64 base,...)
{
  I64 result=base, i;
  for (i=0;i<argc;i++) result+=argv[i]*(i+1);
  return result;
}

I64 BlockFrameAlias(I64 n)
{
  I64 i, sum=5, *ptr=&sum;
  for (i=0;i<n;i++) *ptr+=i;
  return sum;
}

I64 BlockCalleeAffine(I64 value, I64 bias) { return 3*value+bias; }

I64 BlockCallLoop(I64 n, I64 bias)
{
  I64 i, result=0;
  for (i=0;i<n;i++)
    result+=BlockCalleeAffine(i,bias);
  return result;
}

F64 BlockCalleeHalf(I64 value) { return ToF64(value)*0.5; }

F64 BlockFloatCallLoop(I64 n)
{
  I64 i;
  F64 result=0.25;
  for (i=0;i<n;i++)
    result+=BlockCalleeHalf(i);
  return result;
}

U0 BlockCallStore(I64 *slot,I64 value) { *slot+=value; }

I64 BlockEscapingCallLoop(I64 n)
{
  I64 i,result=3;
  for (i=0;i<n;i++)
    BlockCallStore(&result,i+1);
  return result;
}

I64 BlockCallRemainder(I64 value) { return value%211; }
I64 BlockNegativeDivisor(I64 value) { return value%-211; }

U0 BlockNarrowAtomics()
{
  U8 bytes[4];
  U16 halves[2];
  I32 word=-9;
  bytes[0]=41; bytes[1]=255; bytes[2]=95; bytes[3]=17;
  halves[0]=65530; halves[1]=511;
  lock bytes[1]++;
  lock halves[0]+=9;
  lock halves[1]^=0xF;
  lock word-=4;
  ExpectBlock("atomic left byte",bytes[0],41);
  ExpectBlock("atomic byte wraps",bytes[1],0);
  ExpectBlock("atomic right byte",bytes[2],95);
  ExpectBlock("atomic half wraps",halves[0],3);
  ExpectBlock("atomic xor half",halves[1],496);
  ExpectBlock("atomic signed word",word,-13);
  ExpectBlock("locked bit previous zero",LBts(bytes,23),0);
  ExpectBlock("locked bit previous one",LBtr(bytes,23),1);
  ExpectBlock("locked bit neighbor",bytes[2],95);
}

ExpectBlock("mixed registers and stack",
    2*BlockMixed(1,0.5,2,1.5,3,2.5,4,3.5,5,4.5,
                 6,5.5,7,6.5,8,7.5,8.5,9,9.5,10),1485);
ExpectBlock("indirect and live across calls",BlockIndirect(2,3,5),20);
ExpectBlock("varargs",BlockVarargs(100,1,2,3,4,5),155);
ExpectBlock("address-taken loop local",BlockFrameAlias(5),15);
ExpectBlock("calling loop with zero iterations",BlockCallLoop(0,5),0);
ExpectBlock("integer frame slots across calls",BlockCallLoop(13,-7),143);
ExpectBlock("floating frame slot across calls",ToI64(4*BlockFloatCallLoop(6)),31);
ExpectBlock("callee mutates escaped frame slot",BlockEscapingCallLoop(5),18);
ExpectBlock("signed call remainder",BlockCallRemainder(-423),-1);
ExpectBlock("negative divisor",BlockNegativeDivisor(423),1);
ExpectBlock("minimum signed remainder",BlockCallRemainder(I64_MIN),-140);
BlockNarrowAtomics;
"RISC_BLOCK failures=%d\n",block_failures;
ExitAiwnios(0);
