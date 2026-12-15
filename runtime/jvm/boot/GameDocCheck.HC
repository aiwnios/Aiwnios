I64 GameDocCheck(Bool plain=FALSE)
{
  CDoc *doc=DocNew;
  CDocEntry *hold;
  I64 result=0;
  U8 *keep=StrNew("keep"),*drop=StrNew("drop");
  doc->flags=(doc->flags|DOCF_NO_CURSOR|DOCF_DONT_SWAP_OUT)&~DOCF_HIDE_CURSOR;
  if (plain) doc->flags|=DOCF_PLAIN_TEXT;
  else doc->flags&=~(DOCF_PLAIN_TEXT|DOCF_PLAIN_TEXT_TABS);
  DocPutS(doc,keep);
  hold=doc->head.last;
  hold->de_flags|=DOCEF_HOLD;
  DocPutS(doc,drop);
  if (DocCursor(FALSE,doc) && (doc->flags&DOCF_HIDE_CURSOR)) result|=1;
  if (!DocCursor(TRUE,doc) && !(doc->flags&DOCF_HIDE_CURSOR)) result|=2;
  DocClear(doc,FALSE);
  if (doc->head.next==hold && hold->next==doc) result|=4;
  DocClear(doc,TRUE);
  if (doc->head.next==doc && doc->head.last==doc) result|=8;
  DocDel(doc);
  Free(keep); Free(drop);
  return result;
}
