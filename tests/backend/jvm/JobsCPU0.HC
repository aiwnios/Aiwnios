CJob *job_prior;
I64 JobWork(U8 *p)
{
  *p=*p+2;
  return *p+(Fs==Gs->seth_task);
}
I64 JobCheck()
{
  U8 *p=CAlloc(2);
  p[1]=40;
  job_prior=JobQue(&JobWork,p+1,0,0);
  I64 n=JobResGet(job_prior);
  n+=p[1];
  Free(p);
  return n;
}
I64 JobBatch()
{
  U8 *p=CAlloc(1);
  I64 *r=CAlloc(8);
  *p=10;
  CJob *a=JobQue(&JobWork,p,0,0);
  CJob *b=JobQue(&JobWork,p,0,0);
  if (a==b || a==job_prior || b==job_prior) return -1;
  if (JobResScan(a,r)) return -2;
  if (JobResGet(b)!=15 || !JobResScan(a,r) || *r!=13) return -3;
  JobQue(&JobWork,p,0);
  Yield;
  I64 n=*p+*r+22;
  Free(r);
  Free(p);
  return n;
}
I64 JobWrong(I64 x) {return x;}
I64 JobFault(U8 *p) {return 1/(*p);}
I64 JobRecover()
{
  U8 *p=CAlloc(1);
  return JobResGet(JobQue(&JobFault,p,0,0));
}
JobCheck;
