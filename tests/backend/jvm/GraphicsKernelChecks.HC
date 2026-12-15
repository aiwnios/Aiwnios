I64 GraphicsBytes(I64 field) {
  switch(field) {
  case 0: return sizeof(CGrGlbls);
  case 1: return sizeof(CWinMgrGlbls);
  case 2: return sizeof(gr_palette_std);
  case 3: return 64*sizeof(CCPU);
  case 4: return sizeof(CTask);
  case 5: return sizeof(CMsStateGlbls);
  case 6: return sizeof(CD3I64);
  case 7: return sizeof(CMusicGlbls);
  case 8: return sizeof(CAutoCompleteGlbls);
  case 9: return sizeof(CCntsGlbls);
  }
  return 0;
}

I64 GraphicsInspect(I64 field) {
  switch(field) {
  case 0: return gr.scrn_zoom;
  case 1: return gr.dc2->width;
  case 2: return gr.dc2->height;
  case 3: return gr.dc2->width_internal;
  case 4: return gr.sprite_hash->mask;
  case 5: return gr.pen_brushes[9]->width;
  case 6: return gr.to_8_bits[1];
  case 7: return gr.to_8_colors[5];
  case 8: return gr.win_z_buf[5*TEXT_COLS+5];
  case 9: return gr.scrn_image->body;
  case 10: return winmgr.updates;
  case 11: return TaskValidate(Fs) && Fs->gs==Gs && Gs->seth_task==Fs;
  case 12: return TaskValidate(Fs) && Fs==sys_winmgr_task && Fs->gs==Gs && Fs->parent_task!=Fs &&
    Bt(&Fs->display_flags,DISPLAYf_NO_BORDER) && Bt(&Fs->display_flags,DISPLAYf_SHOW) &&
    gr.dc->win_task==Fs && scrncast.dc2_alias!=NULL;
  case 13: return Bt(&sys_semas[SEMA_REFRESH_IN_PROGRESS],0);
  }
  return 0;
}

// Exercise the original text layer with a high font code that changes when
// the original Ctrl+Alt+F keyboard binding switches to the auxiliary font.
U0 GraphicsWriteSample() {
  TextRect(0,TEXT_COLS-1,0,TEXT_ROWS-1,BLUE<<12);
  TextBorder(Fs,5,50,5,20,WHITE+BLUE<<4,TRUE);
  TextLenStr(Fs,6,6,16,(WHITE+BLUE<<4)<<8,"Aiwnios graphics");
  TextChar(Fs,TRUE,21,6,0xC5+(LTGREEN+BLUE<<4)<<8);
}

U0 GraphicsFixtureSetup() {
  sys_winmgr_task=Fs;
  WinHorz(0,TEXT_COLS-1);
  WinVert(0,TEXT_ROWS-1);
  Fs->display_flags|=(1<<DISPLAYf_NO_BORDER)|(1<<DISPLAYf_SHOW);
  gr.dc->win_task=Fs;
  Fs->win_inhibit&=~WIF_SELF_CTRLS;
  WinZBufUpdate;
}

I64 GraphicsSpawnedSetup(CTask *root) {
  Bool visible=LBtr(&root->display_flags,DISPLAYf_SHOW);
  sys_winmgr_task=Fs;
  WinMgrStart;
  return visible;
}

U0 GraphicsSpawnedCleanup(CTask *root,Bool visible) {
  DCDel(scrncast.dc2_alias);
  scrncast.dc2_alias=NULL;
  gr.dc->win_task=root;
  sys_winmgr_task=root;
  if (visible) LBts(&root->display_flags,DISPLAYf_SHOW);
}

I64 GraphicsJobsCheck() {
  I64 *words=CAlloc(2*sizeof(I64)),count=0;
  Bool locked=Bt(&Fs->task_flags,TASKf_BREAK_LOCKED);
  CJob *job=TaskMsg(Fs,NULL,-MSG_KEY_DOWN,97,30,0);
  if (job && Fs->srv_ctrl.next_waiting==job)
    count++;
  if (locked==Bt(&Fs->task_flags,TASKf_BREAK_LOCKED))
    count++;
  if (ScanMsg(words,words+1)==MSG_KEY_DOWN && words[0]==97 && words[1]==30)
    count++;
  if (ScanMsg(words,words+1)==MSG_KEY_UP && words[0]==97 && words[1]==30)
    count++;
  if (!ScanMsg(words,words+1) && Fs->srv_ctrl.next_waiting==&Fs->srv_ctrl.next_waiting &&
      !Bt(&Fs->srv_ctrl.flags,JOBCf_LOCKED))
    count++;
  Free(words);
  return count;
}

U0 GraphicsInitOldMouse() {
  old_ms.pos.x=old_ms.pos.y=-1000;
  old_ms.pos_text.x=old_ms.pos_text.y=-1000;
  old_ms.presnap.x=old_ms.presnap.y=-1000;
  old_ms.scale.x=old_ms.scale.y=old_ms.scale.z=1.0;
  old_ms.timestamp=cnts.jiffies;
  old_ms.dbl_time=0.350;
  old_ms.show=TRUE;
}

I64 GraphicsDrainJobs(I64 *words) {
  I64 n=0, flags=0, code;
  while (code=ScanMsg(words,words+1)) {
    n++;
    JvmGraphicsInput(code,words[0],words[1]);
    if (code==MSG_KEY_DOWN && words[0]=='x') flags|=1;
    if (code==MSG_KEY_UP && words[0]=='x') flags|=2;
    if (code==MSG_MS_MOVE && 100<=words[0]<=200 && 100<=words[1]<=200) flags|=4;
    if (code==MSG_KEY_DOWN && words[0]==CH_CTRLS) flags|=8;
    if (code==MSG_KEY_UP && words[0]==CH_CTRLS) flags|=16;
  }
  return (flags<<32)|n;
}
