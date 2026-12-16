U64 ReadLts(U32 *p) {return (p[0](U64)<<32)|p[1];}
U0 CheckRelocs(U8 *name) {
  CHashExport *e=HashFind(name,Fs->hash_table,HTT_EXPORT_SYS_SYM);
  U8 *p;
  if (!e) ExitAiwnios(81);
  p=e->val;
  if (*(p+16)(U64 *)!=p-3) ExitAiwnios(82);
  if (ReadLts(p+4)!=p+31) ExitAiwnios(83);
  if (ReadLts(p+28)!=p-12) ExitAiwnios(84);
  if (ReadLts(p+36)!=p+7) ExitAiwnios(85);
  if (ReadLts(p+44)!=p+1) ExitAiwnios(86);
  if (*(p+56)(U64 *)!=p+27) ExitAiwnios(88);
  if (*(p+72)(U64 *)!=*(p+64)(U64 *)+3) ExitAiwnios(89);
  if (**(p+64)(U8 **)!='a' || **(p+72)(U8 **)!='d') ExitAiwnios(90);
  if (ReadLts(p+84)!=p+5) ExitAiwnios(91);
  if (!*(p+96)(U64 *) || *(p+104)(U64 *)!=*(p+96)(U64 *)+5) ExitAiwnios(92);
  if (**(p+96)(U8 **) || **(p+104)(U8 **)) ExitAiwnios(93);
}
CheckRelocs("E2kCHostReloc");
if (!Load("TestReloc.BIN")) ExitAiwnios(87);
CheckRelocs("E2kHCReloc");
"PASS: split literals C+HC\n";
ExitAiwnios(0);
