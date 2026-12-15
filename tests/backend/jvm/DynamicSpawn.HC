// JAVA exports resolve Spawn to the scheduler; native builds call the original.

U0 DynamicGrandchild(U8 *payload) {
  I64 *out=payload,local=43;
  CTask *self=Fs;
  out[9]=self;
  out[10]=self->parent_task==out[3];
  Yield;
  if (Fs==self && Gs==out[2] && self->parent_task==out[3])
    out[11]=local;
}

U0 DynamicChild(U8 *payload) {
  I64 *out=payload,local=23;
  CTask *self=Fs;
  out[3]=self;
  if (self->parent_task==out[4] && Gs==out[2] && self->user_data2==payload)
    out[5]++;
  CTask *child=Spawn(out[1],payload,"grandchild",-1,self,32768);
  out[12]=child;
  Yield;
  while (child && !out[11]) Yield;
  out[6]=child && Fs==self && Gs==out[2] && out[9]==child;
  out[7]=local;
}

I64 DynamicSpawnAndWait(I64 *out) {
  CTask *self=Fs;
  I64 local=19;
  CTask *child=Spawn(out[0],out,"nested child",-1,self);
  out[8]=child;
  if (!child) return -1;
  I64 before=out[5];
  Yield;
  while (!out[7]) Yield;
  if (before || Fs!=self || Gs!=out[2] || out[3]!=child ||
      !out[6] || !out[10] || out[11]!=43 || out[12]!=out[9])
    return -2;
  return local+out[7]+out[11];
}

U0 DynamicParent(U8 *payload) {
  I64 *out=payload;
  out[2]=Gs; out[4]=Fs;
  out[13]=DynamicSpawnAndWait(out);
}

U0 DynamicName(CTask *task,U8 *name,I64 code,U8 *payload) {
  if (!name) name="Unnamed Task";
  I64 n=0;
  while (n<TASK_NAME_LEN-1 && name[n]) {
    task->task_name[n]=name[n];
    task->task_title[n]=name[n];
    n++;
  }
  task->task_name[n]=0;
  task->task_title[n]=0;
  task->title_src=TTS_TASK_NAME;
  task->user_data=code;
  task->user_data2=payload;
}

// Negative case: compiled child tries to schedule an unbound target while
// the parent is suspended. Never run this case against the native scheduler.
U0 CancelChild(U8 *payload) {
  Spawn(4096,payload);
}
U0 CancelParent(U8 *payload) {
  I64 *out=payload;
  out[8]=Spawn(out[0],out,"failure child");
  Yield;
  out[13]=99;
}

// No Yield in this entry: Spawn does not immediately switch threads, and
// the scheduler must still join the new task after the original returns.
U0 DetachedParent(U8 *payload) {
  I64 *out=payload;
  out[2]=Gs; out[3]=Fs;
  out[8]=Spawn(out[0],out);
  out[13]=out[9]==0;
}
