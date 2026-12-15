// Initial terminal document: the put/display pair and focus from DocTermNew,
// without its separately provided rich border/menu.
CDoc *JvmDocShellAttach() {
  CDoc *doc,*header;
  I64 top=4;
  if (Fs->display_doc || Fs->put_doc) return NULL;
  Fs->win_inhibit=WIG_USER_TASK_DFT & ~(WIF_SELF_DOC|WIF_SELF_FOCUS);
  // The combined desktop already laid out Start.DD in our parent.
  // Keep the command line below its last row instead of erasing the links.
  if (Fs->parent_task && (header=Fs->parent_task->display_doc) &&
      header->head.last!=header && header->head.last->y>=top)
    top=header->head.last->y+1;
  WinHorz(28,78,Fs);
  WinVert(top,top+22,Fs);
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
    // JobRunOne has already returned focus to its master. Raising the parent
    // here would recursively select this dying, still-linked child again.
    if(Fs->parent_task && sys_focus_task==Fs) WinToTop(Fs->parent_task);
    DocDel(doc);
  }
}

// A terminal appends even if WinMgr's recalc repositioned the cursor.
U0 JvmDocShellEnd(CDoc *doc) {
  doc->cur_entry=doc;
  doc->cur_col=0;
}

CDocEntry *JvmDocShellPutS(CDoc *doc,U8 *string) {
  // Prompt echo and diagnostics are text, not partial DolDoc commands.
  CDocEntry *result;
  Bool plain=LBts(&doc->flags,DOCf_PLAIN_TEXT);
  JvmDocShellEnd(doc);
  result=DocPutS(doc,string);
  if (!plain) LBtr(&doc->flags,DOCf_PLAIN_TEXT);
  return result;
}

// Bounded standard-input projection for the real CmdLinePmt. It receives
// genuine queued key-down messages and extracts the edited guest document
// line. Prompt, typing, and output are one and the same DolDoc.
U8 *JvmDocShellRead(CDoc *doc,I64 flags) {
  I64 *words=CAlloc(2*sizeof(I64)),count=0,ch,sc;
  CDocEntry *prompt=DocEntryNewBase(doc,DOCT_PMT),*line;
  U8 *res=NULL;
  Bool plain;
  JvmDocShellEnd(doc);
  DocInsEntry(doc,prompt);
  Bool old_key_desc=LBtr(&Fs->win_inhibit,WIf_SELF_KEY_DESC);
  while (JvmShellOpen) {
    if (!ScanMsg(words,words+1,1<<MSG_KEY_DOWN)) {
      Yield;
    } else {
      ch=words[0]; sc=words[1];
      if (!(sc&SCF_KEY_DESC)) {
        // WinMgr has selected the entry on button-down and posts Space
        // on release. Let EdCharIns run it before returning to the prompt.
        if (JvmTerminalActive && ch==CH_SPACE && !(sc&(SCF_CTRL|SCF_SHIFT|SCF_ALT)) &&
            doc->cur_entry!=doc && doc->cur_entry->de_flags&DOCEF_LINK) {
          DocPutKey(doc,ch,sc);
          JvmDocShellEnd(doc);
          ch=0;
        }
        if (JvmTerminalActive && !(sc&SCF_ALT) && (sc.u8[0]==SC_F1 ||
             (sc&SCF_CTRL && (SC_F1<=sc.u8[0]<=SC_F10 || '0'<=ch<='9')))) {
          JvmACFill(sc,ch);
          ch=0;
        }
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
          plain=LBts(&doc->flags,DOCf_PLAIN_TEXT);
          DocPutKey(doc,ch,sc);
          if (!plain) LBtr(&doc->flags,DOCf_PLAIN_TEXT);
          count++;
        }
      }
    }
  }
  LBEqu(&Fs->win_inhibit,WIf_SELF_KEY_DESC,old_key_desc);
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
