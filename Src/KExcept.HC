U0 PutExcept(Bool catch_it=TRUE)
{//Print exception msg and catch exception.
  "Except:%c:",Fs->except_ch;
  "%P:%P:%P:%P:%P:%P\n",Fs->except_callers[0],Fs->except_callers[1],
	Fs->except_callers[2],Fs->except_callers[3],Fs->except_callers[4],
	Fs->except_callers[5],Fs->except_callers[6],Fs->except_callers[7];
  Fs->catch_except=catch_it;
}

// Per-CPU lock-free freelist of CExcept pads (allocated on adam_task heap so
// tasks migrating across cores via Yield can safely recycle pads on any CPU).
#define K_EXCEPT_POOL_MAX 32
CExcept *k_except_pool[MP_PROCESSORS_NUM];
I64 k_except_pool_cnt[MP_PROCESSORS_NUM];

//This returns a pointer to the except pad
U8 *SysTry()
{
  I64 cpu=Gs->num;
  CExcept *tmpt;
  if (0<=cpu<MP_PROCESSORS_NUM && (tmpt=k_except_pool[cpu])) {
    k_except_pool[cpu]=tmpt->next;
    k_except_pool_cnt[cpu]--;
  } else
    tmpt=AMAlloc(sizeof(CExcept));
  QueIns(tmpt,Fs->last_except);
  return &tmpt->AARCH64_except_pad;
}

U0 SysUntry()
{
  I64 cpu=Gs->num;
  CExcept *tmpt=Fs->last_except;
  QueRem(tmpt);
  if (0<=cpu<MP_PROCESSORS_NUM && k_except_pool_cnt[cpu]<K_EXCEPT_POOL_MAX) {
    tmpt->next=k_except_pool[cpu];
    k_except_pool[cpu]=tmpt;
    k_except_pool_cnt[cpu]++;
  } else
    Free(tmpt);
}

U0 EndCatch() {
  if(!Fs->catch_except)
    throw(Fs->except_ch);
}

//
// Nroot here,See PrsTry in parser.c
//
//try 
//  A;
//catch
//  B;
//
//if(!AIWNIOS_SetJmp(SysTry)) {
//  A;
//  SysUntry;
//} else {
//  B;
//  EndTry;
//}
U0 throw(I64 ch=0,Bool no_log=FALSE)
{//ch can be up to 8 chars like $LK,"PutChars",A="MN:PutChars"$().
//In the catcher, fetch ch from Fs->except_ch.
  CExcept *tmpt=Fs->last_except;
  I64 except_pad[32],i,cpu;
  if(tmpt==&(Fs->next_except)) goto panic;
  QueRem(tmpt);
  Fs->except_ch=ch;
  for (i=0;i<TASK_EXCEPT_CALLERS;i++)
    Fs->except_callers[i]=Caller(i+2);
  Fs->catch_except=FALSE;
  if (!no_log)
    ;
  cpu=Gs->num;
  if (0<=cpu<MP_PROCESSORS_NUM && k_except_pool_cnt[cpu]<K_EXCEPT_POOL_MAX) {
    tmpt->next=k_except_pool[cpu];
    k_except_pool[cpu]=tmpt;
    k_except_pool_cnt[cpu]++;
    AIWNIOS_LongJmp(&tmpt->AARCH64_except_pad);
  }
  MemCpy(&except_pad,tmpt->AARCH64_except_pad,32*sizeof(I64));
  Free(tmpt);
  AIWNIOS_LongJmp(&except_pad);
panic:
  PutExcept(FALSE);
  //Panic("Unhandled Exception"); TODO RESTORE
}

Bool BreakLock(CTask *task=NULL)
{//Disables <CTRL-ALT-c>.
  if (!task) task=Fs;
  return !LBts(&task->task_flags,TASKf_BREAK_LOCKED);
}

//BreakUnlock() has its single definition in Sched.HC.  A duplicate
//here used to shadow it (including the TARGET_WASM wake branch).
