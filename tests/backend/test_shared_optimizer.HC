/* Expected results for shared CIR and AIR canonicalization. */
I64 shared_opt_failures;

U0 SharedOptCheck(U8 *name, U64 got, U64 want)
{
  if (got != want) {
    shared_opt_failures++;
    "SHARED_OPT_FAIL %s actual=0x%X expected=0x%X\n",name,got,want;
  }
}

I64 SharedOptSigned(I64 a, I64 b)
{
  I64 mask=0;
  if (a < b) mask|=1;
  if (a <= b) mask|=2;
  if (a > b) mask|=4;
  if (a >= b) mask|=8;
  if (a == b) mask|=16;
  if (a != b) mask|=32;
  return mask;
}

I64 SharedOptUnsigned(U64 a, U64 b)
{
  if (a < b) return 1;
  if (a > b) return 2;
  return 3;
}

I64 SharedOptOrderedFloat(F64 a, F64 b)
{
  if (a < b) return 1;
  if (a >= b) return 2;
  if (a != b) return 3;
  return 4;
}

I64 SharedOptChain(I64 a, I64 b, I64 c)
{
  if (a < b < c) return 1;
  return 0;
}

U64 SharedOptBits(F64 x) { return x(U64); }
F64 SharedOptIdentity(F64 x) { return x; }
U64 SharedOptBox(I64 bits)
{
  return SharedOptBits(SharedOptIdentity(bits(F64)));
}

U0 SharedOptWrite(I64 *slot) { *slot+=11; }

I64 SharedOptFrame(I64 n)
{
  I64 i,acc=2,values[4];
  for(i=0;i<4;i++) values[i]=i+3;
  for(i=0;i<n;i++) {
    SharedOptWrite(&acc);
    acc+=values[i&3];
  }
  return acc;
}

I64 SharedOptPackBits(I64 hi, I64 lo) { return (hi << 32) | lo; }

I64 SharedOptSignedRem(I64 x, I64 d) { return x % d; }
U64 SharedOptUnsignedRem(U64 x, U64 d) { return x % d; }
I64 SharedOptSignedRem8(I64 x) { return x % 8; }
I64 SharedOptSignedCompound(I64 x) { x %= -8; return x; }
I64 SharedOptSignedRemMin(I64 x) { return x % I64_MIN; }
U64 SharedOptUnsignedRem8(U64 x) { return x % 8; }
U64 SharedOptUnsignedHigh(U64 x) { return x % 0x8000000000000000; }
Bool SharedOptDiv7(I64 x) { return x % 7 == 0; }
Bool SharedOptNotDiv11(I64 x) { return 0 != x % -11; }
Bool SharedOptUnsignedDiv7(U64 x) { return x % 7 == 0; }

I64 SharedOptSignedRem7(I64 x) { return x % 7; }
I64 SharedOptSignedRem11(I64 x) { return x % -11; }
I64 SharedOptSignedRem1000(I64 x) { x %= 1000; return x; }
I64 SharedOptSignedRemMax(I64 x) { return x % I64_MAX; }
U64 SharedOptUnsignedRem7(U64 x) { return x % 7; }
U64 SharedOptUnsignedRem1000(U64 x) { return x % 1000; }
U64 SharedOptUnsignedRemMax(U64 x) { return x % 0xFFFFFFFFFFFFFFFF; }
U64 SharedOptUnsignedRemHigh(U64 x) { return x % 0x8000000000000001; }

I64 SharedOptSignedDiv(I64 x, I64 d) { return x / d; }
U64 SharedOptUnsignedDiv(U64 x, U64 d) { return x / d; }
I64 SharedOptSignedDiv8(I64 x) { return x / 8; }
I64 SharedOptSignedDivNeg8(I64 x) { x /= -8; return x; }
I64 SharedOptSignedDiv7(I64 x) { return x / 7; }
I64 SharedOptSignedDivNeg11(I64 x) { return x / -11; }
I64 SharedOptSignedDivMin(I64 x) { return x / I64_MIN; }
I64 SharedOptSignedDivMax(I64 x) { return x / I64_MAX; }
U64 SharedOptUnsignedDiv8(U64 x) { return x / 8; }
U64 SharedOptUnsignedQuot7(U64 x) { return x / 7; }
U64 SharedOptUnsignedDiv1000(U64 x) { x /= 1000; return x; }
U64 SharedOptUnsignedDivHigh(U64 x) { return x / 0x8000000000000001; }
U64 SharedOptUnsignedDivMax(U64 x) { return x / 0xFFFFFFFFFFFFFFFF; }
U64 SharedOptMulRight(U64 x) { x *= 8; return x; }
U64 SharedOptMulLeft(U64 x) { return 16 * x; }
U64 SharedOptMulHigh(U64 x) { return x * 0x8000000000000000; }
U64 SharedOptSameValue(U64 x) {
  return ((x ^ x) | (x - x) | (x & x)) + ((x | x) == x) + (x < x);
}
I64 shared_opt_effects;
I64 SharedOptNext() { return ++shared_opt_effects; }

U0 SharedOptCheckArithmetic(I64 x)
{
  U64 u=x(U64);
  SharedOptCheck("signed div 8",SharedOptSignedDiv8(x),SharedOptSignedDiv(x,8));
  SharedOptCheck("signed compound div -8",SharedOptSignedDivNeg8(x),SharedOptSignedDiv(x,-8));
  SharedOptCheck("signed div 7",SharedOptSignedDiv7(x),SharedOptSignedDiv(x,7));
  SharedOptCheck("signed div -11",SharedOptSignedDivNeg11(x),SharedOptSignedDiv(x,-11));
  SharedOptCheck("signed div INT64_MIN",SharedOptSignedDivMin(x),SharedOptSignedDiv(x,I64_MIN));
  SharedOptCheck("signed div INT64_MAX",SharedOptSignedDivMax(x),SharedOptSignedDiv(x,I64_MAX));
  SharedOptCheck("unsigned div 8",SharedOptUnsignedDiv8(u),SharedOptUnsignedDiv(u,8));
  SharedOptCheck("unsigned div 7",SharedOptUnsignedQuot7(u),SharedOptUnsignedDiv(u,7));
  SharedOptCheck("unsigned compound div 1000",SharedOptUnsignedDiv1000(u),SharedOptUnsignedDiv(u,1000));
  SharedOptCheck("unsigned div 2^63+1",SharedOptUnsignedDivHigh(u),SharedOptUnsignedDiv(u,0x8000000000000001));
  SharedOptCheck("unsigned div UINT64_MAX",SharedOptUnsignedDivMax(u),SharedOptUnsignedDiv(u,0xFFFFFFFFFFFFFFFF));
  SharedOptCheck("compound multiply",SharedOptMulRight(u),u << 3);
  SharedOptCheck("commuted multiply",SharedOptMulLeft(u),u << 4);
  SharedOptCheck("multiply 2^63",SharedOptMulHigh(u),u << 63);
  SharedOptCheck("integer same value",SharedOptSameValue(u),u+1);
}

U0 SharedOptCheckRemainders(I64 x)
{
  U64 u=x(U64);
  SharedOptCheck("signed rem 7",SharedOptSignedRem7(x),SharedOptSignedRem(x,7));
  SharedOptCheck("signed rem -11",SharedOptSignedRem11(x),SharedOptSignedRem(x,-11));
  SharedOptCheck("signed compound 1000",SharedOptSignedRem1000(x),SharedOptSignedRem(x,1000));
  SharedOptCheck("signed rem INT64_MAX",SharedOptSignedRemMax(x),SharedOptSignedRem(x,I64_MAX));
  SharedOptCheck("unsigned rem 7",SharedOptUnsignedRem7(u),SharedOptUnsignedRem(u,7));
  SharedOptCheck("unsigned rem 1000",SharedOptUnsignedRem1000(u),SharedOptUnsignedRem(u,1000));
  SharedOptCheck("unsigned rem UINT64_MAX",SharedOptUnsignedRemMax(u),SharedOptUnsignedRem(u,0xFFFFFFFFFFFFFFFF));
  SharedOptCheck("unsigned rem 2^63+1",SharedOptUnsignedRemHigh(u),SharedOptUnsignedRem(u,0x8000000000000001));
  SharedOptCheck("signed rem 8",SharedOptSignedRem8(x),SharedOptSignedRem(x,8));
  SharedOptCheck("signed rem -8",SharedOptSignedCompound(x),SharedOptSignedRem(x,-8));
  SharedOptCheck("signed rem INT64_MIN",SharedOptSignedRemMin(x),SharedOptSignedRem(x,I64_MIN));
  SharedOptCheck("unsigned rem 8",SharedOptUnsignedRem8(u),SharedOptUnsignedRem(u,8));
  SharedOptCheck("unsigned rem 2^63",SharedOptUnsignedHigh(u),SharedOptUnsignedRem(u,0x8000000000000000));
  SharedOptCheck("signed divisible by 7",SharedOptDiv7(x),SharedOptSignedRem(x,7)==0);
  SharedOptCheck("signed not divisible by -11",SharedOptNotDiv11(x),SharedOptSignedRem(x,-11)!=0);
  SharedOptCheck("unsigned divisible by 7",SharedOptUnsignedDiv7(u),SharedOptUnsignedRem(u,7)==0);
}

U0 SharedOptRunRemainders()
{
  I64 i;
  U64 x=0xE1C5E7BA99887766;
  for(i=0;i<32;i++) {
    SharedOptCheckRemainders(I64_MIN+i);
    SharedOptCheckArithmetic(I64_MIN+i);
    SharedOptCheckRemainders(I64_MAX-i);
    SharedOptCheckArithmetic(I64_MAX-i);
    SharedOptCheckRemainders(i-16);
    SharedOptCheckArithmetic(i-16);
  }
  for(i=0;i<1024;i++) {
    x=x*6364136223846793005+1;
    SharedOptCheckRemainders(x(I64));
    SharedOptCheckArithmetic(x(I64));
  }
}

U0 SharedOptRun()
{
  I64 nan_bits=SharedOptPackBits(0x7FF80000,0x42);
  I64 zero_bits=SharedOptPackBits(0x80000000,0);
  SharedOptCheck("signed less",SharedOptSigned(-1,0),35);
  SharedOptCheck("signed equal",SharedOptSigned(I64_MIN,I64_MIN),26);
  SharedOptCheck("signed greater",SharedOptSigned(I64_MAX,I64_MIN),44);
  SharedOptCheck("unsigned high bit",SharedOptUnsigned(0x8000000000000000,0),2);
  SharedOptCheck("unsigned reverse",SharedOptUnsigned(0,0x8000000000000000),1);
  SharedOptCheck("unsigned equal",SharedOptUnsigned(0,0),3);
  SharedOptCheck("unordered NaN",SharedOptOrderedFloat(nan_bits(F64),1.0),3);
  SharedOptCheck("negative zero in compare",SharedOptOrderedFloat(zero_bits(F64),0.0),2);
  SharedOptCheck("chained true",SharedOptChain(1,2,3),1);
  SharedOptCheck("chained false on left",SharedOptChain(4,2,3),0);
  SharedOptCheck("chained false on right",SharedOptChain(1,3,2),0);
  SharedOptCheck("NaN payload",SharedOptBox(nan_bits),0x7FF8000000000042);
  SharedOptCheck("negative zero bits",SharedOptBox(zero_bits),0x8000000000000000);
  SharedOptCheck("frame address passed to callee",SharedOptFrame(5),78);
  SharedOptRunRemainders;
  SharedOptCheck("separate calls not identical",SharedOptNext()^SharedOptNext(),3);
  SharedOptCheck("side effects survive",shared_opt_effects,2);
  "SHARED_OPT failures=%d\n",shared_opt_failures;
}

SharedOptRun;
