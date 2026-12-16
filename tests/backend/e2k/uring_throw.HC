// VFsFWrite cannot open a directory for writing. The nested HolyC throw
// must make the C import return to its gateway, then resume this pad once.
U0 RingThrowProbe()
{
  I64 i,caught=0;
  VFsSetDrv('T');
  VFsSetPwd("/");
  for (i=0;i<2;i++) {
    try {
      VFsFWrite(".","x",1);
      ExitAiwnios(81);
    } catch {
      if (Fs->except_ch!='OpenFile')
        ExitAiwnios(82);
      Fs->catch_except=TRUE;
      caught++;
    }
    if (!VFsIsDir("."))
      ExitAiwnios(83);
  }
  if (caught!=2)
    ExitAiwnios(84);
  "URING_THROW_PASS\n";
}
RingThrowProbe;
ExitAiwnios(0);
