// This script runs after HCRT is loaded. A second KernelA.HH shadows
// its resolved runtime functions with extern declarations.

I64 WeightI(I64 a,I64 b,I64 c,I64 d,I64 e,I64 f,I64 g,I64 h,I64 i)
{
  return a+2*b+3*c+4*d+5*e+6*f+7*g+8*h+9*i;
}
F64 WeightF(F64 a,F64 b,F64 c,F64 d,F64 e,F64 f,F64 g,F64 h,F64 i)
{
  return a+2*b+3*c+4*d+5*e+6*f+7*g+8*h+9*i;
}
F64 ConstF()
{
  return 9.25;
}
F64 StackF(F64 a,F64 b,F64 c,F64 d,F64 e,F64 f,F64 g,F64 h,F64 i,
           F64 j,F64 k,F64 l,F64 m,F64 n,F64 o,F64 p,F64 q)
{
  return a+b+c+d+e+f+g+h+i+j+k+l+m+n+o+p+q;
}
I64 RegisterAsm()
{
  I64 reg R18 x=1;
  asm { ADDI s2,zero,77 };
  return x;
}

"RV_INTEGER:%d\n",WeightI(1,2,3,4,5,6,7,8,9);
"RV_FLOAT:%.2f\n",WeightF(1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.25);
"RV_FCONST:%.2f\n",ConstF;
"RV_FSTACK:%.2f\n",StackF(1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.0,
                            10.0,11.0,12.0,13.0,14.0,15.0,16.0,17.25);
"RV_ASM:%d\n",RegisterAsm;
ExitAiwnios;
