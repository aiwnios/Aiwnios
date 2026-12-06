U0 CoreAPSethTask()
{
  CJobCtrl *ctrl=&(Fs->srv_ctrl);
  Bool bl;
  U8 *ul;
  CTask *task,task1;
  I64 mS,t,dt,sw;
  while (TRUE) {
    bl=BreakLock;
    do {
      TaskKillDying;
      //Dirty fix by nroot.
      //Messages will return a JOBT_DONE(0) from a JobRunOne
      //Seth task's dont need messages so i will flush them
      FlushMsgs;
      do PAUSE
      while (LBts(&ctrl->flags,JOBCf_LOCKED));
    } while (ctrl->next_waiting!=ctrl && JobRunOne(0,ctrl));
    if(bl)
      BreakUnlock;
    LBts(&(Fs->task_flags),TASKf_AWAITING_MSG);
    LBtr(&(ctrl->flags),JOBCf_LOCKED);
    LBts(&(Fs->task_flags),TASKf_IDLE);
    mS=0.1*JIFFY_FREQ,t=__GetTicks;
    task1=Fs;
    for(task=Fs->next_task;task!=task1;task=task->next_task) {
      if(Bt(&task->task_flags,TASKf_SUSPENDED)||Bt(&task->task_flags,TASKf_AWAITING_MSG))
        goto next;
      if(task->wake_jiffy-t<mS)
        mS=task->wake_jiffy-t;
next:;
    }
    dt=0;
    if(mS>0) {
      __Sleep(mS);
      dt=__GetTicks-t;
      if (dt>0)
        Gs->idle_pt_hits+=dt;
    }
    sw=Gs->swap_cnter;
    Yield;
    if (mS>0 && dt<=0 && Gs->swap_cnter==sw) {
      dt=__GetTicks-t;
      if (dt>0)
        Gs->idle_pt_hits+=dt;
    }
    Gs->total_jiffies=__GetTicks;
    LBtr(&(Fs->task_flags),TASKf_IDLE);
  }
}
