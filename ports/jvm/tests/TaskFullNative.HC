#include "TaskFullWithChecks.HC"
U0 FullNativeCase(I64 scenario) {
  CTask *task=CAlloc(Layout(0));
  CDrv *previous_drive=Fs->cur_dv,*saved_d=blkdev.let_to_drv['D'-'A'];
  U8 *previous_dir=Fs->cur_dir,*home=blkdev.home_dir;
  U8 saved_letter=blkdev.boot_drv_let;
  I64 saved_cols=text.cols,saved_rows=text.rows;
  I64 requested=0,result;
  CDrv standin;
  text.cols=84+scenario;
  text.rows=29+scenario;
  blkdev.boot_drv_let="ADS"[scenario];
  blkdev.home_dir=NULL;
  Fs->cur_dir=NULL;
  if (scenario==1) {
    Fs->cur_dir="/Prior";
    Fs->cur_dv=&standin;
    requested=8192;
  } else if (scenario==2) {
    blkdev.home_dir="D:/Configured";
    blkdev.let_to_drv['D'-'A']=&standin;
  }
  task->task_flags=(1<<TASKf_NONTIMER_RAND)|32;
  task->rand_seed=0x456789FE13;
  result=TaskInit(task,requested);
  Fs->cur_dv=previous_drive;
  Fs->cur_dir=previous_dir;
  blkdev.home_dir=home;
  blkdev.boot_drv_let=saved_letter;
  blkdev.let_to_drv['D'-'A']=saved_d;
  text.cols=saved_cols;
  text.rows=saved_rows;
  "task-full %d %d %d %d %d %d %d %d %d %s\n",scenario,result==task,
    TaskInspect(task),ExpectedCount,MSize(task->stk),task->win_right,task->win_bottom,
    task->border_attr,task->task_flags,task->cur_dir;
}
FullNativeCase(0);
FullNativeCase(1);
FullNativeCase(2);
