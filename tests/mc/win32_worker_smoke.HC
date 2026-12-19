I64 NormalWinJob(I64 arg) {
  Yield;
  Sleep(2);
  return arg*arg+3;
}
U0 NormalWinBatches() {
  CJob *jobs[4];
  I64 n=mp_cnt, j, b, sum, expected, total=0;
  if (n>4) n=4;
  if (n<2) {
    "WIN32_CORE_SMOKE_REQUIRES_MULTICORE:%d\n", n;
    return;
  }
  for (b=0;b<8;b++) {
    for (j=0;j<n;j++)
      jobs[j]=JobQue(&NormalWinJob,j+b,j,0);
    sum=0; expected=0;
    for (j=0;j<n;j++) {
      sum+=JobResGet(jobs[j]);
      expected+=(j+b)*(j+b)+3;
    }
    if (sum!=expected) {
      "WIN32_CORE_SMOKE_FAIL:%d,%d,%d\n",b,sum,expected;
      return;
    }
    total+=sum;
  }
  "WIN32_CORE_SMOKE_PASS:%d cores,%d jobs,total=%d\n", n,n*8,total;
}
NormalWinBatches;
ExitAiwnios;
