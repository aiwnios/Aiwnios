// Shared fixture for native HCRT and a live, generated desktop image.
I64 CheckDesktopLinks() {
  CDoc *doc;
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
  "LINK doc2 %s\n",doc->filename.name;
  DocDel(doc);
  return 85;
}
CheckDesktopLinks;
