// Initial terminal document: the put/display pair and focus from DocTermNew,
// without its separately provided rich border/menu.
CDoc *JvmDocShellAttach() {
  CDoc *doc;
  if (Fs->display_doc || Fs->put_doc) return NULL;
  Fs->win_inhibit=WIG_USER_TASK_DFT & ~(WIF_SELF_DOC|WIF_SELF_FOCUS);
  WinHorz(28,78,Fs);
  WinVert(4,26,Fs);
  doc=DocNew;
  doc->flags|=DOCF_PLAIN_TEXT|DOCF_NO_CURSOR|DOCF_DONT_SWAP_OUT;
  doc->max_entries=4096;
  doc->desc='Term';
  Fs->put_doc=Fs->display_doc=doc;
  LBts(&Fs->display_flags,DISPLAYf_NO_BORDER);
  LBts(&Fs->display_flags,DISPLAYf_SHOW);
  WinToTop(Fs);
  return doc;
}

U0 JvmDocShellDetach(CDoc *doc) {
  if (Fs->put_doc==doc && Fs->display_doc==doc) {
    Fs->put_doc=Fs->display_doc=NULL;
    LBtr(&Fs->display_flags,DISPLAYf_SHOW);
    if(Fs->parent_task) WinToTop(Fs->parent_task);
    DocDel(doc);
  }
}

// A terminal appends even if WinMgr's recalc repositioned the cursor.
U0 JvmDocShellEnd(CDoc *doc) {
  doc->cur_entry=doc;
  doc->cur_col=0;
}

CDocEntry *JvmDocShellPutS(CDoc *doc,U8 *string) {
  JvmDocShellEnd(doc);
  return DocPutS(doc,string);
}

// Bounded standard-input projection for the real CmdLinePmt. It receives
// genuine queued key-down messages and extracts the edited guest document
// line. Prompt, typing, and output are one and the same DolDoc.
U8 *JvmDocShellRead(CDoc *doc,I64 flags) {
  I64 *words=CAlloc(2*sizeof(I64)),count=0,ch,sc;
  CDocEntry *prompt=DocEntryNewBase(doc,DOCT_PMT),*line;
  U8 *res=NULL;
  JvmDocShellEnd(doc);
  DocInsEntry(doc,prompt);
  while (JvmShellOpen) {
    if (!ScanMsg(words,words+1,1<<MSG_KEY_DOWN)) {
      Yield;
    } else {
      ch=words[0]; sc=words[1];
      if (!(sc&SCF_KEY_DESC)) {
        if (ch==CH_SHIFT_ESC && (flags&GSF_SHIFT_ESC_EXIT)) break;
        if (ch=='\n' && !(sc&SCF_CTRL && sc&SCF_SHIFT)) {
          res=DocScanLine(doc,prompt->next);
          JvmDocShellPutS(doc,JvmShellNewline);
          break;
        }
        if (ch==CH_BACKSPACE && count) {
          JvmDocShellEnd(doc);
          // Only remove the last typed cell, never anything before the prompt.
          line=doc->head.last;
          if(line!=prompt && line->type_u8==DOCT_TEXT && line->max_col>0) {
            line->tag[--line->max_col]=0;
            if(!line->max_col) DocEntryDel(doc,line);
            count--;
          }
        } else if (count<1024 && 32<=ch<127 && !(sc&(SCF_ALT|SCF_CTRL))) {
          JvmDocShellEnd(doc);
          DocPutKey(doc,ch,sc);
          count++;
        }
      }
    }
  }
  Free(words);
  return res;
}

U8 *JvmDocShellLine(CDoc *doc,I64 row) {
  CDocEntry *line=doc->head.next,*entry=line;
  while (entry!=doc && row>0) {
    if(entry->type_u8==DOCT_NEW_LINE) {
      line=entry->next;
      row--;
    }
    entry=entry->next;
  }
  if(row>0 || line==doc) return NULL;
  return DocScanLine(doc,line);
}
