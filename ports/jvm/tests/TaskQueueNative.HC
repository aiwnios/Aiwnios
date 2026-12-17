#define PROBE_STRIDE 32
U0 TaskQueueSnapshot(U8 *mem,I64 phase) {
  I64 i;
  for (i=0;i<4;i++) {
    U8 *data=mem+i*PROBE_STRIDE;
    CQue *node=data+8;
    if (*(data(U64 *))!=0xADADADADADADADAD ||
        *((data+24)(U64 *))!=0xADADADADADADADAD)
      ExitAiwnios(81);
    I64 next=-1,last=-1;
    if (node->next) next=(node->next(U8 *)-mem-8)/PROBE_STRIDE;
    if (node->last) last=(node->last(U8 *)-mem-8)/PROBE_STRIDE;
    "task-queue %d %d %d %d\n",phase,i,next,last;
  }
}
{
  U8 *mem=MAlloc(4*PROBE_STRIDE);
  MemSet(mem,0xAD,4*PROBE_STRIDE);
  I64 i;
  for (i=0;i<4;i++) MemSet(mem+i*PROBE_STRIDE+8,0,16);
  CQue *h=mem+8,*a=mem+40,*b=mem+72,*c=mem+104;
  QueInit(h);
  TaskQueueSnapshot(mem,0);
  QueIns(a,h);
  TaskQueueSnapshot(mem,1);
  QueInsRev(b,h);
  TaskQueueSnapshot(mem,2);
  QueIns(c,h);
  TaskQueueSnapshot(mem,3);
  QueRem(c);
  TaskQueueSnapshot(mem,4);
  QueRem(a);
  TaskQueueSnapshot(mem,5);
  QueRem(b);
  TaskQueueSnapshot(mem,6);
  Free(mem);
  ExitAiwnios(0);
}
