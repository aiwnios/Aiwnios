// Filesystem + DolDoc + the stock Sort tool; launched on a disposable T: drive.
U0 WorkloadCheck(Bool ok,U8 *name)
{
  if (!ok) {
    "WORKLOAD_FAIL:%s\n",name;
    ExitAiwnios(1);
  }
}

U0 WorkloadUtilities()
{
  I64 i,n;
  U8 pattern[4096],*bytes,*in;
  CDoc *doc;
  CDocEntry *e;
  I64 text_count=0,link_count=0;
  DirMk("WorkloadDir");
  for (i=0;i<sizeof(pattern);i++)
    pattern[i]=(i*73+(i>>4))&255;
  FileWrite("WorkloadDir/Blob.BIN.Z",pattern,sizeof(pattern));
  bytes=FileRead("WorkloadDir/Blob.BIN.Z",&n);
  WorkloadCheck(bytes && n==sizeof(pattern) && !MemCmp(bytes,pattern,n),"compressed round trip");
  Free(bytes);

  doc=DocNew("WorkloadDir/Note.DD");
  DocPrint(doc,"alpha\n$$FG,4$$red$$FG$$\n$$LK,\"test link\",A=\"FI:Note.DD\"$$\nomega\n");
  WorkloadCheck(DocWrite(doc),"DolDoc save");
  DocDel(doc);
  doc=DocRead("WorkloadDir/Note.DD");
  for (e=doc->head.next;e!=doc;e=e->next) {
    if (e->type_u8==DOCT_TEXT) text_count++;
    if (e->type_u8==DOCT_LINK && !StrCmp(e->tag,"test link")) link_count++;
  }
  WorkloadCheck(text_count==3 && link_count==1,"DolDoc parse after reload");
  DocDel(doc);

  in="zulu\nalpha\nbeta\nalpha\ncharlie\n";
  FileWrite("WorkloadDir/Unsorted.TXT",in,StrLen(in));
  WorkloadCheck(Sort("WorkloadDir/Unsorted.TXT","WorkloadDir/Sorted.TXT",1,TRUE)==4,
                "unique sort count");
  bytes=FileRead("WorkloadDir/Sorted.TXT",&n);
  in="alpha\nbeta\ncharlie\nzulu\n";
  WorkloadCheck(bytes && n==StrLen(in) && !MemCmp(bytes,in,n),"unique sort contents");
  Free(bytes);
  "WORKLOAD_UTILITIES_PASS\n";
  FileWrite("UtilitiesPassed","yes",3);
}
WorkloadUtilities;
