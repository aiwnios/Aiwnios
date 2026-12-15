// Fixed-work guest-core benchmark, based on MPAdd.HC's JobQue fan-out.
#define SCALE_N (1<<25)
#define SCALE_WARM (1<<20)
#define SCALE_ROUNDS 3

I64 scale_n;
I64 scale_seen[MP_PROCESSORS_NUM],scale_last_sum;
CJob *scale_jobs[MP_PROCESSORS_NUM];

I64 ScaleWorker(I64 cores)
{
  I64 core=Gs->num, lo=scale_n*core/cores, hi=scale_n*(core+1)/cores;
  I64 i,j,total=0;
  U64 x;
  scale_seen[core]=hi-lo;
  for (i=lo;i<hi;i++) {
    x=(i&2047)+1;
    for (j=0;j<8;j++) {
      x=x^(x<<13);
      x=x^(x>>7);
      x=x^(x<<17);
    }
    total+=x&0x7FFFFFFF;
  }
  return total;
}

I64 ScaleRound(I64 n,I64 cores)
{
  I64 i,total=0;
  scale_n=n;
  for (i=0;i<cores;i++) {
    scale_seen[i]=0;
    scale_jobs[i]=JobQue(&ScaleWorker,cores,i,0);
  }
  for (i=0;i<cores;i++)
    total+=JobResGet(scale_jobs[i]);
  for (i=0;i<cores;i++)
    if (scale_seen[i]!=n*(i+1)/cores-n*i/cores)
      return -1;
  return total;
}

I64 ScaleTimed(I64 cores)
{
  F64 begin=tS;
  scale_last_sum=ScaleRound(SCALE_N,cores);
  return ToI64((tS-begin)*1000000);
}

U0 RunScale()
{
  I64 cores=mp_cnt,warm,t0,t1,t2,s0,s1,s2;
  U8 *result;
  if (cores<1 || cores>MP_PROCESSORS_NUM)
    return;
  warm=ScaleRound(SCALE_WARM,cores);
  t0=ScaleTimed(cores); s0=scale_last_sum;
  t1=ScaleTimed(cores); s1=scale_last_sum;
  t2=ScaleTimed(cores); s2=scale_last_sum;
  result=MStrPrint("WASM_SCALE %d %d %d %d %d %d %d %d\n",
    cores,warm,s0,s1,s2,t0,t1,t2);
  FileWrite("/WasmScaleResult",result,StrLen(result));
  Free(result);
}
