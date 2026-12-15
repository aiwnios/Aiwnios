I64 ap_signal;
I64 APWork(U8 *p)
{
  if (Fs!=Gs->seth_task || Gs->num!=mp_cnt-1 || Fs->gs!=Gs || !Fs->data_heap)
    return -1;
  *p=*p+1;
  return *p+Gs->num;
}
U0 APChild(U8 *p)
{
  CTask *self=Fs;
  CCPU *cpu=Gs;
  Sleep(1);
  Yield;
  if (self==Fs && cpu==Gs && Fs->gs==Gs && Fs!=Gs->seth_task &&
      Gs->num==mp_cnt-1 && Fs->data_heap) {
    *p=*p+1;
    LBts(&ap_signal,0);
  }
}
I64 ap_count;
CJob *ap_prior,*ap_auto;
I64 APCounter(U8 *p)
{
  if (Gs->num!=mp_cnt-1 || Fs!=Gs->seth_task)
    return -1;
  ap_count++;
  LBts(&ap_signal,0);
  return ap_count;
}
I64 APHeld(U8 *p)
{
  return 73;
}
// Only descriptors freed by stock JobDel may be recycled. Keep an
// uncollected result alive while crossing the queue's 4096-cell limit.
I64 APRecycle()
{
  I64 n=mp_cnt-1,i;
  ap_prior=JobQue(&APCounter,NULL,n,0);
  if (JobResGet(ap_prior)!=1) return -1;
  CJob *held=JobQue(&APHeld,NULL,n,0);
  F64 deadline=tS+15.0;
  for (i=0;i<4200;i++) {
    LBtr(&ap_signal,0);
    ap_auto=JobQue(&APCounter,NULL,n);
    if (ap_prior==ap_auto || held==ap_auto) return -2;
    while (!Bt(&ap_signal,0) && tS<deadline) {}
    if (!Bt(&ap_signal,0)) return -3;
  }
  CJob *last=JobQue(&APCounter,NULL,n,0);
  if (last==ap_auto || last==ap_prior) return -4;
  if (JobResGet(held)!=73) return -5;
  return JobResGet(last);
}
I64 APCheck()
{
  if (mp_cnt<2 || Gs->num) return -1;
  I64 n=mp_cnt-1,i;
  U8 *p=CAlloc(1);
  CTask *child=Spawn(&APChild,p,"AP",n);
  F64 limit=tS+3.0;
  // No Yield on CPU0: a time-sliced CPU0 fallback would time out.
  while (!Bt(&ap_signal,0) && tS<limit) {}
  Kill(child);
  if (!Bt(&ap_signal,0) || *p!=1 || Gs->num) return -2;
  for (i=0;i<32;i++)
    if (JobResGet(JobQue(&APWork,p,n,0))!=i+2+n) return -3;
  i=*p;
  Free(p);
  if (i!=33) return -4;
  if (APRecycle!=4202) return -5;
  return 88;
}
APCheck;
