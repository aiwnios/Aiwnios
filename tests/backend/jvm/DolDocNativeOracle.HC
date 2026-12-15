U0 NativeDocSave(U8 *path,U8 *keys)
{
  U8 *old="pre-existing data that is longer than the edited file\npre-existing tail\n";
  U8 *a=StrNew("alpha $$$$ literal\nbeta\tsecond\n");
  CDoc *doc=DocNew(path);
  FileWrite(path,old,StrLen(old));
  doc->flags|=DOCF_PLAIN_TEXT|DOCF_NO_CURSOR|DOCF_DONT_SWAP_OUT;
  DocPutS(doc,a);
  doc->cur_entry=doc->head.next;
  doc->cur_col=2;
  while (*keys) DocPutKey(doc,*keys++,0);
  DocPutKey(doc,CH_CTRLS,0);
  DocDel(doc);
  Free(a);
}
NativeDocSave("T:/DolDocSaved.txt","(EDIT)");
U8 *key_del=StrNew("xz ");
key_del[2]=CH_BACKSPACE;
NativeDocSave("T:/DolDocEditor.txt",key_del);
Free(key_del);
"Native DolDoc writes 2\n";
U8 *head=StrNew("A"),*other=StrNew("B\tC\n");
"Native DolDoc style %016X\n",JvmDocStyleGeometry(head,other);
Free(other);
Free(head);
ExitAiwnios(0);
