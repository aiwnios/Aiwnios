I64 JvmDocLayout(I64 field) {
  switch(field) {
  case 0: return sizeof(CDolDocGlbls);

  }
  return 0;
}

U0 JvmDocDefaults() {
  // Native DocInit sets text to TX+T, and this bitmap is independent of parsing.
  doldoc.dft_de_flags[DOCT_TEXT]=DOCEF_TAG;
  doldoc.type_flags_data[0]=1<<DOCT_DATA|1<<DOCT_HEX_ED|1<<DOCT_CHECK_BOX;
}

I64 JvmDocExercise(U8 *name,U8 *a,U8 *b) {
  CDoc *doc=DocNew(name);
  doc->flags|=DOCF_PLAIN_TEXT|DOCF_NO_CURSOR|DOCF_DONT_SWAP_OUT;
  DocPutS(doc,a);
  doc->cur_entry=doc->head.next;
  doc->cur_col=2;
  while (*b) DocPutKey(doc,*b++,0);
  DocPutKey(doc,CH_CTRLS,0);
  DocDel(doc);
  return TRUE;
}

CDoc *JvmDocAttach(U8 *name,U8 *contents) {
  CDoc *doc;
  if (Fs->display_doc || Fs->put_doc || Fs->border_doc) return NULL;
  doc=DocNew(name);
  doc->flags|=DOCF_PLAIN_TEXT|DOCF_NO_CURSOR|DOCF_DONT_SWAP_OUT;
  DocPutS(doc,contents);
  Fs->put_doc=Fs->display_doc=doc;
  doc->user_data=Bt(&Fs->display_flags,DISPLAYf_SHOW) | ToI64(Fs->win_inhibit)<<1;
  LBts(&Fs->display_flags,DISPLAYf_SHOW);
  Fs->win_inhibit&=~(WIF_SELF_DOC|WIF_SELF_FOCUS|WIF_SELF_MS_L|WIF_FOCUS_TASK_MS_L);
  WinToTop(Fs);
  return doc;
}

U0 JvmDocDetach(CDoc *doc) {
  if (Fs->display_doc==doc && Fs->put_doc==doc) {
    Fs->display_doc=Fs->put_doc=NULL;
    LBEqu(&Fs->display_flags,DISPLAYf_SHOW,doc->user_data&1);
    Fs->win_inhibit=doc->user_data>>1;
    DocDel(doc);
  }
}

U0 JvmDocPaint(CTask *task,CDoc *doc) {
  if (task->display_doc==doc)
    DocRecalc(doc,RECALCt_TO_SCRN|RECALCF_HAS_CURSOR);
}

U0 JvmDocMessage(I64 code,I64 ch,I64 scan,CDoc *doc) {
  if (code==MSG_KEY_DOWN && (ch==CH_CTRLS || ((32<=ch<127 || ch=='\n' || ch=='\t' || ch==CH_BACKSPACE) &&
       !(scan&(SCF_CTRL|SCF_ALT)))))
    DocPutKey(doc,ch,scan);
}
