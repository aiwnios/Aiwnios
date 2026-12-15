// Shared fixture for native HCRT and a live, generated desktop image.
I64 CheckDesktopLinks() {
  CDoc *doc,*scratch;
  CDocEntry *entry;
  U8 *tag;
  CD3I64 scroll;
  I64 saved=Fs->scroll_x;
  SleepUntil(cnts.jiffies+2);
  TaskDerivedValsUpdate(Fs,FALSE);
  Fs->scroll_x=23;
  WinScrollNull(Fs,&scroll);
  "LINK pan %d %d\n",Fs->scroll_x,scroll.x;
  WinScrollRestore(Fs,&scroll);
  "LINK restore %d\n",Fs->scroll_x;
  Fs->scroll_x=saved;
  "LINK window %d\n",WinInside(0,0);
  "LINK pixel %d\n",IsPixCovered0(Fs,1,1);
  MsSet(11,22,33,1,0);
  "LINK mouse %d %d %d %d\n",ms.pos.x,ms.pos.y,ms.pos.z,ms.lb;
  MsHardSet(11,22,33,0,0);
  MsSet(,,,0,0);
  doc=DocNew;
  "LINK doc %d\n",DocCharDist(doc,3,4);
  DocDel(doc);
  doc=DocNew("abc");
  "LINK proof %d %d %d %d %d %d %d %d %d\n",doc->doc_signature,doc->head.next==doc,doc->head.last==doc,
    doc->find_replace->scan_fwd,doc->find_replace->match_case,doc->find_replace->pmt,
    doc->dollar_buf_size,doc->win_task==Fs,doc->mem_task==Fs;
  "LINK doc2 %s\n",doc->filename.name;
  doc->dollar_buf_ptr=82;
  doc->dollar_buf[0]=42;
  ChkDollarBufSize(doc);
  "LINK expand %d %d\n",doc->dollar_buf_size,doc->dollar_buf[0];
  // Allocate a live text entry directly on the shared DataHeap via CAlloc
  // and link it into the DocNew document; DocRst must release both cleanly.
  tag=CAlloc(2);
  tag[0]='A';tag[1]=0;
  entry=CAlloc(sizeof(CDocEntry));
  entry->type=DOCT_TEXT;
  entry->de_flags=DOCEF_TAG;
  entry->tag=tag;
  entry->max_col=1;
  entry->next=doc;entry->last=doc;
  doc->head.next=entry;doc->head.last=entry;
  doc->cur_entry=entry;
  "LINK before %d %d %d %d\n",doc->head.next!=doc,doc->cur_entry==entry,entry->type,entry->tag[0];
  doc->x=19;doc->cur_col=17;
  DocRst(doc,TRUE);
  "LINK reset %d %d %d %d %d %d %d %d\n",doc->x,doc->cur_col,doc->line,doc->col,doc->min_x,doc->max_y,
    doc->head.next==doc,!!(doc->flags&DOCEF_HIGHLIGHT);
  DocDel(doc);
  doc=DocNew("T:/examples/Hello.HC");
  DocRst(doc,TRUE);
  "LINK source %d %d %d %d\n",!!(doc->flags&DOCEF_HIGHLIGHT),doc->cur_entry==doc,doc->old_cur_entry==doc,
    doc->old_win_top==Fs->win_top;
  DocDel(doc);
  return 85;
}
CheckDesktopLinks;
