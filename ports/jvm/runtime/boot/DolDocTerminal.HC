extern U0 JvmDocShellDetach(CDoc *doc);
I64 TermRightClickLink(CDoc *doc,CDocEntry *e) {return JvmUnsupportedLink(doc,e);}
// Look up the original ST_DOC_CMDS names in the exported DolDoc dictionary.
U8 *DefineSub(I64 idx,U8 *name) {
  I64 i;
  CHashGeneric *e;
  if (StrCmp(name,"ST_DOC_CMDS")) JvmUnsupportedDocLayout;
  for (i=0;i<=doldoc.hash->mask;i++)
    for (e=doldoc.hash->body[i];e;e=e->next)
      if (e->type&DHT_DOC_CMD && e->user_data0==idx) return e->str;
  return NULL;
}

I64 JvmDocTermInspect(I64 field) {
  switch(field) {
    case 0: return Fs->put_doc;
    case 1: return Fs->border_doc;
    case 2: return Fs->put_doc && Fs->put_doc==Fs->display_doc &&
            Fs->cur_menu && Fs->cur_menu->sub && Fs->border_doc &&
            CtrlFindUnique(Fs,CTRLT_WIN_HSCROLL) && CtrlFindUnique(Fs,CTRLT_WIN_VSCROLL);
    case 3: return Fs->win_left;
    case 4: return Fs->win_top;
    case 5: return Fs->win_right;
    case 6: return Fs->win_bottom;
  }
  return 0;
}

U0 JvmDocTermDetach(CDoc *doc) {
  CCtrl *ctrl;
  if (Fs->display_doc==doc && Fs->put_doc==doc) {
    if (ctrl=CtrlFindUnique(Fs,CTRLT_WIN_HSCROLL)) { QueRem(ctrl); Free(ctrl); }
    if (ctrl=CtrlFindUnique(Fs,CTRLT_WIN_VSCROLL)) { QueRem(ctrl); Free(ctrl); }
    MenuDel(Fs->cur_menu);
    Fs->cur_menu=NULL;
    DocDel(Fs->border_doc);
    Fs->border_doc=NULL;
    JvmDocShellDetach(doc);
  }
}
