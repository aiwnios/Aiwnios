// Scheduling-test adapter: layouts come from HolyC, not Java constants.
I64 ScheduleInspect(CTask *task,I64 field) {
  switch(field) {
  case 0: return task->next_task;
  case 1: return task->last_task;
  case 2: return task->parent_task;
  case 3: return task->next_child_task;
  case 4: return task->last_child_task;
  case 5: return task->next_sibling_task;
  case 6: return task->last_sibling_task;
  case 7: return task->data_heap;
  case 8: return task->hash_table;
  case 9: return task->hash_table->next;
  case 10: return task->stk;
  case 11: return task->task_signature;
  case 12: return task->gs;
  }
  return 0;
}

U0 SchedulePrepare(CTask *task,CTask *parent,CCPU *cpu,U8 *payload) {
  task->task_signature=TASK_SIGNATURE_VAL;
  task->parent_task=parent;
  task->gs=cpu;
  task->user_data2=payload;
}

U0 ScheduleLink(CTask *task,CTask *parent) {
  task->hash_table->next=parent->hash_table;
}

// This is the sibling-ring splice from native TaskEnd, without native
// context teardown, debugger, Job, or platform scheduler side effects.
U0 ScheduleRemoveChild(CTask *task) {
  CTask *next=task->next_sibling_task,*last=task->last_sibling_task;
  last->next_sibling_task=next;
  next->last_sibling_task=last;
}

U0 SecondTask(U8 *payload) {
  I64 *out=payload;
  CTask *self=Fs;
  U8 *scratch=CAlloc(17);
  CMemUnused *header=scratch;
  header--;
  out[0]++;
  out[1]=self;
  out[2]=Gs;
  out[3]=self->parent_task;
  out[4]=self->hash_table->next;
  out[5]=header->hc;
  out[6]=MSize(scratch);
  out[7]=self->user_data2==payload;
  out[8]=scratch[0]|scratch[16];
  Free(scratch);
}

// Both callers enter this ordinary compiled HolyC method. Each invocation
// holds its own frame, heap block and TLS state across repeated Yield calls.
I64 YieldNested(I64 *trace,I64 id,I64 turns) {
  CTask *self=Fs;
  CCPU *cpu=Gs;
  I64 *block=CAlloc(2*sizeof(I64)),i=0,n=100+id;
  CMemUnused *header=block;
  header--;
  block[0]=self; block[1]=n;
  while (i<turns) {
    if (trace[0]<0 || trace[0]>=47) { Free(block); return -1; }
    trace[1+trace[0]++]=1000*id+i;
    Yield;
    if (Fs!=self || Gs!=cpu || block[0]!=self || block[1]!=n ||
        header->hc!=self->data_heap) {
      Free(block);
      return -1;
    }
    block[1]=++n;
    i++;
  }
  Free(block);
  return n;
}
U0 YieldBody(I64 *arg) {
  I64 *trace=arg[0],id=arg[1],turns=arg[2],outer=700+id;
  arg[3]++;
  I64 result=YieldNested(trace,id,turns)+outer;
  arg[5]=Fs; arg[6]=Gs;
  arg[4]=result; // publish completion last to the native parent
}
