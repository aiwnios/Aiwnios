// Observe the exact suite's real progress bars without editing its source.
U0 TinkObserve(I64) {
  I64 n, last=-1;
  while (TRUE) {
    n=progress4;
    if (progress3_max && n!=last) {
      FileWrite("T:/TinkDesktopProgress",progress3_desc,StrLen(progress3_desc));
      last=n;
    }
    Sleep(200);
  }
}

U0 TinkRun(I64) {
  I64 size, code=0;
  U8 *doc,*message;
  if (!FileFind("T:/PersonalMenu.DD.Z")) {
    FileWrite("T:/TinkDesktopProgress","AppMenu did not create PersonalMenu",35);
    ExitAiwnios(1);
    return;
  }
  DocTermNew;
  WinMax;
  LBts(&Fs->display_flags,DISPLAYf_SHOW);
  WinToTop;
  WinZBufUpdate;
  try {
    ExeFile2("T:/RunTinkwanios.HC");
  } catch {
    code=Fs->except_ch;
    Fs->catch_except=TRUE;
  }
  doc=DocSave(DocPut,&size);
  if (doc) {
    FileWrite("T:/TinkDesktopOutput.DD",doc,size);
    Free(doc);
  }
  if (code) {
    message=MStrPrint("Guest exception: %08X\n",code);
    FileWrite("T:/TinkDesktopFailure",message,StrLen(message));
    Free(message);
  }
  ExitAiwnios(code!=0);
}

Spawn(&TinkObserve,NULL,"Tinkwanios progress");
Spawn(&TinkRun,NULL,"Tinkwanios OS test suite");
