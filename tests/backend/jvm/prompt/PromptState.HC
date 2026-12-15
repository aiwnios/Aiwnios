U0 PromptStart(CCmpCtrl *cc) { cc->flags|=CCF_CMD_LINE|CCF_PMT; }
U0 PromptStop(CCmpCtrl *cc) { cc->flags&=~CCF_PMT; }
I64 PromptAnswer(I64 field) {
  switch(field) {
  case 0: return sizeof(CTask);
  case 1: return Fs->answer;
  case 2: return Fs->answer_type;
  case 3: return Fs->answer_time(I64);
  case 4: return Fs->new_answer!=0;
  case 5: return ST_I64;
  case 6: return RT_I64;
  case 7: return Fs->last_cc;
  case 8: return Fs->catch_except!=0;
  case 9: return Fs->except_ch;
  case 10: return RT_F64;
  case 11: return ST_F64;
  }
  return 0;
}

// The isolated scalar profile has its own tables, but the live task keeps the
// actual UserTaskCont compiler queue and exception state.
U0 PromptConfigure(CCmpCtrl *cc,I64 flags) { cc->flags|=flags; }
U0 PromptTestQueue() { QueInit(&Fs->next_cc); }
U0 PromptCompilerExcept(CCmpCtrl *cc) {
  cc->error_cnt++;
  Fs->except_ch='Compiler';
  Fs->catch_except=FALSE;
}
U0 PromptCatchExcept(Bool caught) { Fs->catch_except=caught; }
U8 *PromptTitle() { return &Fs->task_title; }
I64 PromptTitleSource() { return Fs->title_src; }
U0 PromptRestoreTitle(I64 src) { Fs->title_src=src; }
