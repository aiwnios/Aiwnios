// Match the original fullscreen guest window used by the JVM viewer.
InitCPUs;
GrInit1;
GrInit2;
GrSetUpTables;
sys_winmgr_task=Fs;
WinHorz(0,TEXT_COLS-1);
WinVert(0,TEXT_ROWS-1);
LBts(&Fs->display_flags,DISPLAYf_NO_BORDER);
LBts(&Fs->display_flags,DISPLAYf_SHOW);
TaskDerivedValsUpdate(Fs,FALSE);

CDoc *welcome_doc=DocRead("T:/Doc/Start.DD",DOCF_NO_CURSOR|DOCF_DONT_SWAP_OUT);
CDocEntry *welcome_entry;
I64 entries=0,links=0;
DocRecalc(welcome_doc);
for (welcome_entry=welcome_doc->head.next;welcome_entry!=welcome_doc;welcome_entry=welcome_entry->next) {
  if (welcome_entry->type_u8==DOCT_ERROR) ExitAiwnios(1);
  if (welcome_entry->type_u8==DOCT_LINK) links++;
  entries++;
}
"boot-doldoc-open %d %d %016X\n",entries,links,JvmDocWelcomeHash(welcome_doc);
DocDel(welcome_doc);
ExitAiwnios(0);
