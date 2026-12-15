// The second stock FileWrite must delete the old virtual file, not just
// overwrite its prefix. Keep another file in the same directory.
U0 RewriteProbe() {
  I64 n, other_size;
  U8 *buf, *other;
  DirMk("T:/DiskProbe");
  FileWrite("T:/DiskProbe/keep.txt","other",5);
  FileWrite("T:/DiskProbe/change.txt","long original",13);
  FileWrite("T:/DiskProbe/change.txt","new",3);
  buf=FileRead("T:/DiskProbe/change.txt",&n);
  other=FileRead("T:/DiskProbe/keep.txt",&other_size);
  if (buf && n==3 && !StrCmp(buf,"new") &&
      other && other_size==5 && !StrCmp(other,"other"))
    "FILE_REWRITE_PASS\n";
  Free(buf);
  Free(other);
}
RewriteProbe;
