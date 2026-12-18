U64 SYS_CTRL_ALT_FLAGS=0; //In KGlbls?

#ifdef TARGET_WASM
/* A sleeping task acts on these requests when its own stack resumes.
 * Keep them in CTask.task_flags so concurrent task pointers never share a
 * scheduler wake word. */
#define TASKf_WASM_WAKE_BREAK 15
#define TASKf_WASM_WAKE_KILL  16
#define TASKf_WASM_PARKED     17
#endif

//Sched.
//This is put in Sched.HC as it use it as a replacement for CLI
Bool BreakLock(CTask *task=NULL)
{//Disables <CTRL-ALT-c>.
  if (!task) task=Fs;
  return !LBts(&task->task_flags,TASKf_BREAK_LOCKED);
}

//Ditto
U0 Break()
{//Send <CTRL-ALT-c>.
  if (Bt(&(Fs->task_flags),TASKf_BREAK_TO_SHIFT_ESC))
    Msg(MSG_KEY_DOWN,CH_SHIFT_ESC,0x20100000201);
  else {
    Fs->wake_jiffy=0;
    TaskRstAwaitingMsg;
    DrvsRelease();
    BlkDevsRelease();
    FlushMsgs;
    throw('Break');
  }
}

//Ditto
Bool BreakUnlock(CTask *task=NULL)
{//Reenables <CTRL-ALT-c> and issues any pending breaks.
  Bool res;
  if (!task) task=Fs;
  res=LBtr(&task->task_flags,TASKf_BREAK_LOCKED);
  if (LBtr(&task->task_flags,TASKf_PENDING_BREAK)) {
    if (task==Fs)
      Break;
#ifdef TARGET_WASM
    else
      LBts(&task->task_flags,TASKf_WASM_WAKE_BREAK);
#else
    else
      TaskContextSetRIP(task->context_save_area,&Break);
#endif
  }
  return res;
}


U0 TaskFocusNext()
{
  CTask *task,*_task=sys_focus_task;
  sys_focus_task=NULL;
  if (!_task) _task=adam_task;
  task=_task->next_task;
  do {
    if (!Bt(&task->win_inhibit,WIf_SELF_FOCUS)) {
      sys_focus_task=task;
      WinToTop(sys_focus_task);
      return;
    }
    task=task->next_task;
  } while (task!=_task);
}
#ifdef TARGET_WASM
/* JSPI: every task owns a WebAssembly stack; a switch suspends the whole
 * stack at AiwnWasmYield and resumes it when the scheduler wakes the task. */
#define TaskContextSave 0
extern U0 AiwnWasmYield(I64 park_task,I64 next_task);
#else
#ifdef TARGET_E2K
// Scheduler contexts have a guest task owner, unlike an exception pad.
#define TaskContextSave AiwnE2kTaskSave(Fs->context_save_area)
#else
#define TaskContextSave AIWNIOS_SetJmp(Fs->context_save_area)
#ifndef TARGET_S390X
// Per-target software breakpoint patching via WriteProtectMemCpy; skip on s390x.
#define AIWN_TASK_PATCH_BPTS 1
#endif
#endif
#endif
extern I64 TaskEnd();
U0 TaskContextRestore(CTask *task) {
#ifdef TARGET_WASM
  CTask *self=Fs;
  if (task!=self)
    Gs->swap_cnter++;
  LBts(&self->task_flags,TASKf_WASM_PARKED);
  AiwnWasmYield(self,task);
  /* The waking stack may have left Fs pointing at another task; re-assert
   * our own identity, as native does after its context switch. */
  SetFs(self);
  LBtr(&self->task_flags,TASKf_WASM_PARKED);
  if(LBtr(&self->task_flags,TASKf_WASM_WAKE_KILL)) {
    LBtr(&self->task_flags,TASKf_WASM_WAKE_BREAK);
    /* Native: TaskEnd() is called on the focused task from Yield, then the
     * yielding stack switches away.  Here the focused task's own resumed
     * stack runs TaskEnd and hands the CPU to its successor. */
    CTask *next=TaskEnd();
    if(next)
      AiwnWasmYield(self,next);
    SetFs(self);
    return;
  }
  if(LBtr(&self->task_flags,TASKf_WASM_WAKE_BREAK))
    Break; /* throw('Break') on the resumed stack -- native's &Break RIP */
  return;
#endif
  //TODO increase Gs->swap_center;
#ifdef AIWN_TASK_PATCH_BPTS
  CBpt *bp;
#ifdef TARGET_X86
  U8 bpt_op=OC_BPT;
#endif
#ifdef TARGET_AARCH64
  U32 bpt_op=0xd4200000;
#endif
#ifdef TARGET_RISCV
  U32 bpt_op=0x00100073;
#endif
  if(!Bt(&task->task_flags,TASKf_DISABLE_BPTS)) {
    for(bp=task->bpt_lst;bp;bp=bp->next) {
#ifdef TARGET_X86
      WriteProtectMemCpy(bp->addr,&bpt_op,1);
#endif
#ifdef TARGET_AARCH64
      WriteProtectMemCpy(bp->addr,&bpt_op,4);
#endif
#ifdef TARGET_RISCV
      WriteProtectMemCpy(bp->addr,&bpt_op,4);
#endif
    }
  }
#endif
  if (task!=Fs)
    Gs->swap_cnter++;
  task->swap_cnter++;
  SetFs(task);
#ifdef TARGET_E2K
  // Spawned tasks own their software stacks across separate IET_MAIN
  // entries. The gateway must still reject a retired native activation.
  U8 *hi=NULL;
  if (task->stk)
    hi=(task->stk+MSize(task->stk))&-16;
  AiwnE2kTaskRestore(task->context_save_area,task->stk,hi);
#else
  AIWNIOS_LongJmp(task->context_save_area);
#endif
}
U0 Yield() {
  CTask *task=Fs;
#ifdef TARGET_WASM
  /* The yielding task's identity for the JS park key.  Native captures it
   * in setjmp at entry (TaskContextSave below); the scan at `next:` may
   * SetFs() to a killed task before TaskEnd(), so reading Fs at restore
   * time would park this stack under the killed task's key and lose it. */
  CTask *self_task=Fs;
#endif
  I64 now=__GetTicks; // one clock read per yield, not one per skipped task
  Gs->last_yield=cnts.jiffies=now;
#ifdef AIWN_TASK_PATCH_BPTS
  CBpt *bp;
  if(!Bt(&task->task_flags,TASKf_DISABLE_BPTS)) {
    for(bp=task->bpt_lst;bp;bp=bp->next) {
#ifdef TARGET_X86
      WriteProtectMemCpy(bp->addr,&bp->val,1);
#endif
#ifdef TARGET_AARCH64
      WriteProtectMemCpy(bp->addr,&bp->val,4);
#endif
#ifdef TARGET_RISCV
      WriteProtectMemCpy(bp->addr,&bp->val,4);
#endif
    }
  }
#endif
  if(TaskContextSave) {
    return;
  }  
  if(SYS_CTRL_ALT_FLAGS
    &(1<<CTRL_ALT_DEL|1<<CTRL_ALT_TAB|1<<CTRL_ALT_X|1<<CTRL_ALT_C)) {
    if(Gs->num) {
      goto restore;
    }
#ifdef TARGET_WASM
    /* JSPI stacks cannot be redirected from C (no capturable %rip): record
     * the action against the focused task and let its own resumed stack turn
     * it into Break/TaskEnd.  The scheduler switches to that very task via
     * the restore path below, so delivery happens at the native moment. */
    if(LBtr(&SYS_CTRL_ALT_FLAGS,CTRL_ALT_X)&&sys_focus_task) {
      LBts(&sys_focus_task->task_flags,TASKf_KILL_TASK);
      LBts(&sys_focus_task->task_flags,TASKf_WASM_WAKE_KILL);
      task=sys_focus_task;
      goto restore;
    }
    if(LBtr(&SYS_CTRL_ALT_FLAGS,CTRL_ALT_C)) {
      if(!sys_focus_task)
        goto restore;
      task=sys_focus_task;
      if(Bt(&task->win_inhibit,WIf_SELF_FOCUS))
        goto restore;
      if(Bt(&task->task_flags,TASKf_BREAK_LOCKED)) {
        LBts(&task->task_flags,TASKf_PENDING_BREAK);
        goto restore;
      }
      LBts(&task->task_flags,TASKf_WASM_WAKE_BREAK);
      goto restore;
    }
#endif
    if(LBtr(&SYS_CTRL_ALT_FLAGS,CTRL_ALT_TAB)) {
      if(sys_focus_task) {
        TaskFocusNext;
        goto restore;
      }
    }
    if(LBtr(&SYS_CTRL_ALT_FLAGS,CTRL_ALT_X)&&sys_focus_task) {
      LBts(&sys_focus_task->task_flags,TASKf_KILL_TASK);
      task=sys_focus_task;
      SetFs(sys_focus_task);
      task=TaskEnd();
      goto restore;
    }
    if(LBtr(&SYS_CTRL_ALT_FLAGS,CTRL_ALT_C)) {
      if(!sys_focus_task) {
        goto restore;
      }
      task=sys_focus_task;
      if(Bt(&task->win_inhibit,WIf_SELF_FOCUS)) {
        goto restore;
      }
      if(Bt(&task->task_flags,TASKf_BREAK_LOCKED)) {
        LBts(&task->task_flags,TASKf_PENDING_BREAK);
        goto restore;
      }
      TaskContextSetRIP(task->context_save_area,&Break);
      if(Bt(&task->task_flags,TASKf_BREAK_TO_SHIFT_ESC)) {
        goto restore;
      }
      goto restore;
    }
  }
not_seth:
next:
  task=task->next_task;
  if(task==Gs->seth_task)
    goto restore;
  if(Bt(&task->task_flags,TASKf_KILL_TASK)) {
#ifdef TARGET_WASM
    /* Defer cb-bearing dying tasks to their own stack: TaskEnd would run
     * the cb here with Fs==task, and cb Exit() Yields again -- parking
     * THIS stack under the dying task's key, which no scan will ever wake
     * once unlinked.  WAKE_KILL delivery in TaskContextRestore runs
     * TaskEnd on the dying task's resumed stack instead.  A task with a
     * cb provably started (cb is its first act), so a parked segment
     * exists to deliver to; self-kill stays inline. */
    if(task!=self_task && (task->task_end_cb || Bt(&task->task_flags,TASKf_WASM_PARKED))) {
      task->wake_jiffy=0;
      LBts(&task->task_flags,TASKf_WASM_WAKE_KILL);
      goto restore;
    }
#endif
    SetFs(task);
    task=TaskEnd();
    goto next;
  }
  if(task->wake_jiffy>now) {
    goto next;
  }

  if(!(task->task_flags&(1<<TASKf_AWAITING_MSG|1<<TASKf_SUSPENDED))) {
    goto restore;
  } else
    goto next;
restore:
#ifdef TARGET_WASM
  /* JSPI: the park must be registered under the YIELDING task's identity.
   * Native switches Fs here before longjmp'ing into the next context, but on
   * WASM that made AiwnWasmYield(Fs,task) register the suspended stack under
   * the NEXT task's key, then immediately wake that same key -- so the
   * yielding stack's continuation (e.g. a try block's SysUntry) was never
   * resumable.  The resumed stack re-asserts Fs(self) in TaskContextRestore.
   * self_task (captured at entry) also covers the scan having SetFs()ed to
   * a killed task (TASKf_KILL_TASK -> TaskEnd() path above): without it the
   * stack parks under the killed task's key and no wake ever reaches it. */
  SetFs(self_task);
#else
  SetFs(task);
#endif
  TaskContextRestore(task);
}

U0 TaskQueIns(CTask *task,CTask *pred=NULL)
{//Insert a task in the scheduler running task queue.
//You have no business with this, probably.
  CTask *last;
  Bool bl=BreakLock;
  if (!pred) pred=Fs;
  last=pred->last_task;
  last->next_task=pred->last_task=task;
  task->last_task=last;
  task->next_task=pred;
  if(bl)
    BreakUnlock;
}

U0 TaskQueRem(CTask *task)
{//Remove a task from the scheduler running task queue.
//Use $LK,"Suspend",A="MN:Suspend"$().
  CTask *next,*last;
  Bool bl=BreakLock;
  next=task->next_task;
  last=task->last_task;
  last->next_task=next;
  next->last_task=last;
  if(bl)
    BreakUnlock;
}

U0 TaskQueInsChild(CTask *task)
{
  CTask *last,*pred;
  Bool bl=BreakLock;
  pred=task->parent_task->last_child_task;
  last=pred->last_sibling_task;
  last->next_sibling_task=pred->last_sibling_task=task;
  task->last_sibling_task=last;
  task->next_sibling_task=pred;
  if(bl)
    BreakUnlock;
}
