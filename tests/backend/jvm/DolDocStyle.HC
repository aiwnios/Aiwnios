U64 JvmDocStyleGeometry(U8 *a,U8 *b)
{
  CDoc *doc=DocNew("T:/style.txt");
  CDocEntry *entry;
  U64 mix=0xCBF29CE484222325;
  doc->flags|=DOCF_PLAIN_TEXT|DOCF_NO_CURSOR;
  DocPutS(doc,a);
  entry=DocEntryNewBase(doc,DOCT_FOREGROUND);
  entry->attr=LTGREEN;
  DocInsEntry(doc,entry);
  entry=DocEntryNewBase(doc,DOCT_CURSOR_MOVEMENT);
  entry->cursor_x_offset=3;
  entry->cursor_y_offset=1;
  DocInsEntry(doc,entry);
  DocPutS(doc,b);
  if (!DocRecalc(doc)) {
    DocDel(doc);
    return 0;
  }
  for(entry=doc->head.next;entry!=doc;entry=entry->next) {
    mix=(mix^entry->type)*0x100000001B3;
    mix=(mix^entry->x)*0x100000001B3;
    mix=(mix^entry->y)*0x100000001B3;
    mix=(mix^entry->page_line_num)*0x100000001B3;
  }
  mix=(mix^doc->max_x)*0x100000001B3;
  mix=(mix^doc->max_y)*0x100000001B3;
  DocDel(doc);
  return mix;
}
