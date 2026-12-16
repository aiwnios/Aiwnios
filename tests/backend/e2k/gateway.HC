import U0 ExitAiwnios(I64i code);
import I64i AIWNIOS_SetJmp(I64i *ctx);
import U0 AIWNIOS_LongJmp(I64i *ctx);
import I64i GetRBP();
import I64i Caller(I64i depth=0);
import I64i CallArgs(U8i *fn,I64i argc,I64i *argv);
import U0 MakeContext(I64i *ctx,U8i *pc,I64i hi);
import I64i AiwnE2kTaskSave(I64i *ctx);
import U0 AiwnE2kTaskRestore(I64i *ctx,I64i lo,I64i hi);
import U0 SetFs(I64i task);
import U0 SetGs(I64i core);
import I64i Fs();
import I64i Gs();
import U0 PutS(U8i *s);

I64i Sum10(I64i a,I64i b,I64i c,I64i d,I64i e,I64i f,I64i g,I64i h,I64i i,I64i j) {
  return a+2*b+3*c+4*d+5*e+6*f+7*g+8*h+9*i+10*j;
}
U0 Hop(I64i *ctx,I64i depth) {
  if(depth>0) Hop(ctx,depth-1);
  if(!Caller(0)||!Caller(1)||!GetRBP) ExitAiwnios(84);
  AIWNIOS_LongJmp(ctx);
  ExitAiwnios(85);
}
I64i root[256],task[256],stk[4096],phase,hi;
U0 ReturnToRoot() {
  SetFs(222);
  SetGs(333);
  AiwnE2kTaskRestore(root,0,0);
  ExitAiwnios(80);
}
U0 Worker() {
  I64i argv[10],ctx[256],copy[256],i,answer;
  if(Fs!=111||Gs!=444||GetRBP<stk||GetRBP>=hi) ExitAiwnios(89);
  for(i=0;i<10;i++) argv[i]=i+1;
  answer=CallArgs(&Sum10,10,argv);
  if(answer!=385) ExitAiwnios(81);
  if(Sum10(1,2,3,4,5,6,7,8,9,10)!=385) ExitAiwnios(82);
  if(!AIWNIOS_SetJmp(ctx)) {
    if(!ctx[0]||!ctx[1]||ctx[2]!=GetRBP) ExitAiwnios(83);
    for(i=0;i<5;i++) {
      copy[i]=ctx[i];
      ctx[i]=0;
    }
    if(!AiwnE2kTaskSave(task)) {
      if(!task[5]||task[6]!=111||task[3]!=copy[3]) ExitAiwnios(90);
      phase=1;
      ReturnToRoot;
    }
    if(Fs!=111||Gs!=555||phase!=1) ExitAiwnios(91);
    Hop(copy,32);
    ExitAiwnios(86);
  }
  if(answer!=385||phase!=1) ExitAiwnios(87);
  phase=2;
  ReturnToRoot;
}
U0 RunTask(I64i core) {
  I64i prev_fs=Fs,prev_gs=Gs;
  SetFs(222);
  SetGs(333);
  if(!AiwnE2kTaskSave(root)) {
    SetFs(111);
    SetGs(core);
    AiwnE2kTaskRestore(task,stk,hi);
    ExitAiwnios(92);
  }
  if(Fs!=222||Gs!=333) ExitAiwnios(93);
  SetFs(prev_fs);
  SetGs(prev_gs);
}
phase=0;
hi=(stk+4096)&-16;
MakeContext(task,&Worker,hi);
RunTask(444);
if(phase!=1) ExitAiwnios(94);
RunTask(555);
if(phase!=2) ExitAiwnios(95);
PutS("e2k-gateway: task resume, copied exception, 10 args and TLS passed\n");
ExitAiwnios(0);
