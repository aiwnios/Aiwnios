// The same callbacks run in the full image without a window and in --mode prompt.
I64 ScheduledAlloc(I64 n) {
  U8 *p=CAlloc(n);
  *p=n;
  n=*p;
  Free(p);
  return n;
}
I64 ScheduledRead(U8 *p) { return *p+(Fs==Gs->seth_task); }
I64 ScheduledTaskHeap(I64 n) {
  I64 *p=CAlloc(sizeof(I64),Fs);
  *p=n;
  n=*p;
  Free(p);
  return n;
}
I64 ScheduledAdd(I64 x) { return x+1; }
I64 scheduled_done=0;
U0 ScheduledSpawn(U8 *p) { lock scheduled_done+=*p; }

U0 CheckScheduler() {
  CJob *job;
  U8 *p=CAlloc(1);
  I64 out=91,ok,value,i;
  *p=42;
  ok=JobResScan(NULL,&out);
  "empty=%d:%d\n",ok,out;
  job=JobQue(&ScheduledAdd,41,0,1<<JOBf_WAKE_MASTER);
  value=-1;
  if (job) value=JobResGet(job);
  "wake=%d\n",value;
  "queued=%d\n",JobQue(&ScheduledAdd,41,0)!=NULL;
  "scalar=%d\n",JobResGet(JobQue(&ScheduledAdd,41,0,0));
  "alloc=%d\n",JobResGet(JobQue(&ScheduledAlloc,42,0,0));
  "taskheap=%d\n",JobResGet(JobQue(&ScheduledTaskHeap,42,0,0));
  "borrow=%d\n",JobResGet(JobQue(&ScheduledRead,p,0,0));
  Spawn(&ScheduledSpawn,p,"Scheduler",0);
  Yield;
  Sleep(1);
  for (i=0;i<100 && !scheduled_done;i++) Sleep(10);
  "spawn=%d\n",scheduled_done;
  Free(p);
}

CheckScheduler;
ExitAiwnios(0);
