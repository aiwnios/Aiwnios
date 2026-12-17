/* Automated TCO regression test:
 *  - Demo/StkGrow.HC + CallStkGrow compatibility
 *  - Deep self-tail-recursion (1,000,000+ depth on 128 KiB task stack)
 *  - Multi-arg parallel-copy tail recursion
 *  - Void (U0) tail recursion
 *  - Constant stack pointer verification (depth 1 vs depth 100,000)
 *  - Mutual / sibling tail-call recursion (200,000 depth)
 *  - Non-tail recursion correctness
 */

#include "Demo/StkGrow.HC";

I64 TcoSum(I64 n,I64 acc)
{
  if (n<=0)
    return acc;
  return TcoSum(n-1,acc+n);
}

I64 TcoFib(I64 n,I64 a,I64 b)
{
  if (n<=0)
    return a;
  return TcoFib(n-1,b,a+b);
}

I64 g_void_done=0;
U0 TcoVoidCountdown(I64 n)
{
  if (n<=0) {
    g_void_done=1;
    return;
  }
  TcoVoidCountdown(n-1);
}

I64 TcoCurStkPtr()
{
  I64 local_probe=0;
  return &local_probe;
}

I64 g_sp_first=0;
I64 g_sp_last=0;
I64 TcoProbeStk(I64 n,I64 acc)
{
  if (n==100000)
    g_sp_first=TcoCurStkPtr;
  if (n==1)
    g_sp_last=TcoCurStkPtr;
  if (n<=0)
    return acc;
  return TcoProbeStk(n-1,acc+1);
}

extern I64 TcoOdd(I64 n);
I64 TcoEven(I64 n)
{
  if (n<=0)
    return 1;
  return TcoOdd(n-1);
}
I64 TcoOdd(I64 n)
{
  if (n<=0)
    return 0;
  return TcoEven(n-1);
}

I64 TcoNonTailSum(I64 n)
{
  if (n<=0)
    return 0;
  return n+TcoNonTailSum(n-1);
}

U0 RunTcoTests()
{
  I64 r_demo=StkGrowDemo(1000000);
  if (r_demo!=500000500000) {
    "FAIL: StkGrowDemo=%d\n",r_demo;
    ExitAiwnios(1);
  }
  if (CallStkGrow(0x800,0x10000,NULL)!=0) {
    "FAIL: CallStkGrow(NULL)!=0\n";
    ExitAiwnios(2);
  }

  I64 r_sum=TcoSum(1000000,0);
  if (r_sum!=500000500000) {
    "FAIL: TcoSum=%d\n",r_sum;
    ExitAiwnios(3);
  }

  I64 r_fib=TcoFib(50,0,1);
  if (r_fib!=12586269025) {
    "FAIL: TcoFib=%d\n",r_fib;
    ExitAiwnios(4);
  }

  g_void_done=0;
  TcoVoidCountdown(1000000);
  if (g_void_done!=1) {
    "FAIL: TcoVoidCountdown\n";
    ExitAiwnios(5);
  }

  g_sp_first=0;
  g_sp_last=0;
  I64 r_probe=TcoProbeStk(100000,0);
  if (r_probe!=100000 || g_sp_first==0 || g_sp_first!=g_sp_last) {
    "FAIL: TcoProbeStk r=%d first=0x%X last=0x%X\n",r_probe,g_sp_first,g_sp_last;
    ExitAiwnios(6);
  }

  I64 r_even=TcoEven(200000);
  I64 r_odd=TcoEven(200001);
  if (r_even!=1 || r_odd!=0) {
    "FAIL: mutual even=%d odd=%d\n",r_even,r_odd;
    ExitAiwnios(7);
  }

  I64 r_nt=TcoNonTailSum(100);
  if (r_nt!=5050) {
    "FAIL: TcoNonTailSum=%d\n",r_nt;
    ExitAiwnios(8);
  }

  "TCO_PASS sp=0x%X sum=%d fib=%d\n",g_sp_first,r_sum,r_fib;
}

RunTcoTests;
