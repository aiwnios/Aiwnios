#include "TaskSecond.HC"
#include "DynamicSpawn.HC"
I64 *out=CAlloc(9*sizeof(I64));
CTask *saved=Fs,*child=Spawn(&SecondTask,out,"JVM scheduler oracle",-1,Fs);
if (!child || child==saved) ExitAiwnios(81);
I64 attempts=0;
while (!out[0] && attempts++<32) Yield;
if (!out[0]) ExitAiwnios(82);
// The native task may have run its exit path already: don't dereference
// child at this point. Its captured links and payload are still observable.
"task-second %d %d %d %d %d %d %d %d %d\n",out[0],out[1]==child,
  out[2]==Gs,out[3]==saved,out[4]==saved->hash_table,out[5]!=saved->data_heap,
  out[7]!=0,out[8],out[6];
Free(out);
// Parent and child call the same nested fixture as the JVM. Native Aiwnios
// may schedule other threads; compare observed task results, not native order.
I64 *trace=CAlloc(48*sizeof(I64)),*a=CAlloc(7*sizeof(I64)),*b=CAlloc(7*sizeof(I64));
a[0]=b[0]=trace;
a[1]=1; b[1]=2; a[2]=16; b[2]=31;
CTask *other=Spawn(&YieldBody,b,"JVM yield oracle",-1,Fs);
if (!other || other==saved) ExitAiwnios(83);
YieldBody(a);
attempts=0;
while (!b[4] && attempts++<4096) Yield;
if (a[5]!=saved || b[5]!=other || a[6]!=Gs || b[6]!=Gs ||
    trace[0]!=47 || a[4]!=818 || b[4]!=835) ExitAiwnios(84);
"task-yield %d %d %d %d %d %d\n",a[2],b[2],a[4],b[4],a[3],b[3];
Free(b); Free(a); Free(trace);
I64 *dynamic_out=CAlloc(14*sizeof(I64));
dynamic_out[0]=&DynamicChild; dynamic_out[1]=&DynamicGrandchild;
DynamicParent(dynamic_out);
if (dynamic_out[13]!=85) ExitAiwnios(85);
"task-spawn %d %d %d %d %d\n",dynamic_out[5],dynamic_out[7],
  dynamic_out[10],dynamic_out[11],dynamic_out[13];
Free(dynamic_out);
ExitAiwnios(0);
