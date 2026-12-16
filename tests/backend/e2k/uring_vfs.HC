// Run in a disposable boot drive. Exercise native imports through the stock
// HolyC VFS, including a partial final batch and nested directory snapshots.
U0 RingVfsProbe()
{
  I64 i,n=0,total=0,len;
  U8 *name,*data;
  CDirEntry *list,*de;
  DirMk("T:/RingProbe");
  DirMk("T:/RingProbe/Sub");
  for (i=1;i<=29;i++) {
    name=MStrPrint("T:/RingProbe/item%d.txt",i);
    FileWrite(name,"01234567890123456789012345678",i);
    Free(name);
  }
  FileWrite("T:/RingProbe/Sub/nested.txt","here",4);
  FileWrite("T:/RingProbe/item29.txt","new",3);
  data=FileRead("T:/RingProbe/item29.txt",&len);
  list=FilesFind("T:/RingProbe/*.txt",FUF_JUST_FILES|FUF_RECURSE);
  for (de=list;de;de=de->next) {
    n++;
    total+=de->size;
  }
  DirTreeDel(list);
  if (n==30 && total==413 && data && len==3 && !StrCmp(data,"new") &&
      FileFind("T:/RingProbe/Sub",NULL,FUF_JUST_DIRS) &&
      !FileFind("T:/RingProbe/Sub",NULL,FUF_JUST_FILES))
    "URING_VFS_PASS\n";
  else
    "URING_VFS_FAIL files=%d bytes=%d len=%d\n",n,total,len;
  Free(data);
}
RingVfsProbe;
ExitAiwnios;
