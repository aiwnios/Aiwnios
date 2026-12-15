// Tinkwanios Adam/DolDoc/DocCom.HC at bbdf1b8c97066ffe209e8e0a47f75a27dbf5f9a1.
// The Tinkerer; license in ../LICENSE.

I64 DocCommentEntry(CDoc *doc, CDocEntry *doc_e, U8 *comment)
{
  I64 cnt=0,clen=StrLen(comment);
  U8 *ptr;
  if (StrNCmp(comment,doc_e->tag,clen))
  {
    ptr=CAlloc(clen+1+doc_e->max_col+1,doc->mem_task);
    CatPrint(ptr,"%s",comment);
    CatPrint(ptr,"%s",doc_e->tag);
    Free(doc_e->tag);
    doc_e->tag=ptr;
    cnt++;
  }
  return cnt;
}

I64 DocUnCommentEntry(CDoc *doc, CDocEntry *doc_e, U8 *comment)
{
  I64 cnt=0,clen=StrLen(comment);
  U8 *ptr;
  if (!StrNCmp(comment,doc_e->tag,clen))
  {
    ptr=CAlloc(doc_e->max_col-clen+1,doc->mem_task);
    CatPrint(ptr,"%s",doc_e->tag+clen);
    Free(doc_e->tag);
    doc_e->tag=ptr;
    cnt++;
  }
  return cnt;
}

public I64 DocComment(CDoc *haystack_doc, U8 *needle, U8 *comment)
{//Comment lines matching needle with prefix comment
  Bool unlock;
  CDocEntry *doc_e;
  I64 cnt=0;

  if (haystack_doc && needle)
    {
    unlock=DocLock(haystack_doc);
    DocGoToLine(haystack_doc,0);
    doc_e=haystack_doc->cur_entry;
    while (doc_e!=haystack_doc)
    {
      if (doc_e->de_flags&DOCEF_TAG && doc_e->tag &&
	    StrMatch(needle,doc_e->tag))
      {
        cnt+=DocCommentEntry(haystack_doc,doc_e,comment);
      }
      doc_e=doc_e->next;
    }
    DocGoToLine(haystack_doc,0);
    if (unlock)
      DocUnlock(haystack_doc);
  }
  return cnt;
}

public I64 DocUnComment(CDoc *haystack_doc, U8 *needle, U8 *comment)
{//Uncomment lines matching needle with prefix comment
  Bool unlock;
  CDocEntry *doc_e;
  I64 cnt=0;

  if (haystack_doc && needle)
    {
    unlock=DocLock(haystack_doc);
    DocGoToLine(haystack_doc,0);
    doc_e=haystack_doc->cur_entry;
    while (doc_e!=haystack_doc)
    {
      if (doc_e->de_flags&DOCEF_TAG && doc_e->tag &&
	    StrMatch(needle,doc_e->tag))
      {
        cnt+=DocUnCommentEntry(haystack_doc,doc_e,comment);
      }
      doc_e=doc_e->next;
    }
    DocGoToLine(haystack_doc,0);
    if (unlock)
      DocUnlock(haystack_doc);
  }
  return cnt;
}
