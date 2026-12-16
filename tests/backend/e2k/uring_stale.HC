// Use a disposable boot drive. Reproduce size changes between VirtFileFind
// and VFsFReadSized with the same in/out size alias used by VirtFileRead.
U0 CheckHint(U8 *name,I64 hint,U8 *expected)
{
  U8 *buf=VFsFReadSized(name,&hint,hint);
  if (!expected) {
    if (buf || hint)
      ExitAiwnios(81);
    return;
  }
  if (!buf || hint!=StrLen(expected) || buf[hint] || StrCmp(buf,expected))
    ExitAiwnios(82);
  Free(buf);
}

U0 RingStaleProbe()
{
  U8 *name="RingHint.tmp";
  I64 n;
  VFsSetDrv('T');
  VFsSetPwd("/");
  if (VFsExists(name))
    ExitAiwnios(83);
  CheckHint(name,10,NULL);
  if (!VFsFWrite(name,"abcdefghij",10))
    ExitAiwnios(84);
  n=VFsFSize(name);
  if (n!=10)
    ExitAiwnios(85);
  VFsFTrunc(name,3);
  CheckHint(name,n,"abc");
  n=VFsFSize(name);
  if (n!=3 || !VFsFWrite(name,"0123456789",10))
    ExitAiwnios(86);
  CheckHint(name,n,"0123456789");
  n=VFsFSize(name);
  CheckHint(name,n,"0123456789");
  VFsFTrunc(name,0);
  CheckHint(name,n,"");
  if (!VFsDel(name))
    ExitAiwnios(87);
  CheckHint(name,n,NULL);
  "URING_STALE_PASS\n";
}
RingStaleProbe;
ExitAiwnios(0);
