extern U0 JvmDocRejectedMarkup(U8 *);

U0 JvmDocViewerFlags(U8 *source,I64 type,I64 flags)
{//The original reader remains in charge of parsing. Close interactive branches
 //before allowing their arguments or the renderer to touch the record.
  I64 permitted=DOCEF_TAG|DOCEF_AUX_STR|DOCEF_DEFINE|DOCEF_HTML_LINK|
      DOCEF_LEFT_X|DOCEF_CENTER_X|DOCEF_RIGHT_X|DOCEF_TOP_Y|
      DOCEF_CENTER_Y|DOCEF_BOTTOM_Y|DOCEF_SHIFTED_X|DOCEF_SHIFTED_Y|
      DOCEF_PAGE_REL_Y|DOCEF_MARGIN_REL_X|DOCEF_WIN_REL|DOCEF_LINK|
      DOCEF_HOLD|DOCEF_FROM_START|DOCEF_NO_CLICK_ON|DOCG_BL_IV_UL|
      DOCEF_WORD_WRAP|DOCEF_HIGHLIGHT;
  if (JvmTerminalActive && type==DOCT_TEXT && flags&DOCEF_LINK) permitted|=DOCEF_POPUP;
  // HTML-code entries are inert metadata in a normal (non-HTML) recalc.
  if (JvmTerminalActive && type==DOCT_HTML_CODE && !(flags & ~permitted)) return;
  if (JvmTerminalActive && type==DOCT_MACRO &&
      !(flags & ~(permitted|DOCEF_LEFT_MACRO|DOCEF_POPUP|DOCEF_ESC))) return;
  if (JvmTerminalActive && type==DOCT_SPRITE &&
      !(flags & ~(permitted|DOCEF_LEFT_MACRO|DOCEF_POPUP|DOCEF_HAS_BIN))) return;
  if (JvmTerminalActive && type==DOCT_TREE &&
      !(flags & ~(permitted|DOCEF_TREE|DOCEF_CHECKED_COLLAPSED|DOCEF_CHECK_COLLAPSABLE))) return;
  if (type==DOCT_CURSOR_MOVEMENT)
    permitted|=DOCEF_LEFT_EXP|DOCEF_RIGHT_EXP;
  if (type<DOCT_TEXT || type>DOCT_LINK || flags & ~permitted)
    JvmDocRejectedMarkup(source);
}

U0 JvmDocViewerBounds(U8 *source,CDocEntry *entry)
{
  if (entry->type_u8>=DOCT_PAGE_LEN && entry->type_u8<=DOCT_INDENT) {
    if (entry->attr==DOC_DFT || entry->attr< -256 || entry->attr>4096)
      JvmDocRejectedMarkup(source);
    if (entry->type_u8==DOCT_PAGE_LEN && entry->attr<=0)
      JvmDocRejectedMarkup(source);
  }
  if (entry->type_u8>=DOCT_FOREGROUND && entry->type_u8<=DOCT_DFT_BACKGROUND &&
      entry->attr!=DOC_DFT && !(0<=entry->attr<16))
    JvmDocRejectedMarkup(source);
  if (entry->type_u8==DOCT_CURSOR_MOVEMENT &&
      (entry->left_exp< -4096 || entry->left_exp>4096 ||
       entry->right_exp< -4096 || entry->right_exp>4096))
    JvmDocRejectedMarkup(source);
}

I64 JvmDocLiteral(CCmpCtrl *cc)
{
  I64 negate=0,value;
  if (cc->token=='-'||cc->token=='+') {
    negate=cc->token=='-';
    Lex(cc);
  }
  if (cc->token!=TK_I64 && cc->token!=TK_CHAR_CONST)
    JvmUnsupportedDocLayout;
  value=cc->cur_i64;
  Lex(cc);
  if (negate) value=-value;
  // Border descriptors in DocTerm.HC use literal sums such as LEN=144-1.
  while (JvmTerminalActive && (cc->token=='+' || cc->token=='-')) {
    negate=cc->token=='-';
    if (Lex(cc)!=TK_I64) JvmUnsupportedDocLayout;
    if (negate) value-=cc->cur_i64; else value+=cc->cur_i64;
    Lex(cc);
  }
  return value;
}

U0 JvmDocReleaseLex(CCmpCtrl *cc)
{
  if (cc->cur_str) Free(cc->cur_str);
  cc->cur_str=NULL;
}

CDoc *JvmDocReadOnly(U8 *name)
{
  CDoc *doc;
  if (Fs->display_doc || Fs->put_doc || Fs->border_doc) return NULL;
  doc=DocRead(name,DOCF_NO_CURSOR|DOCF_DONT_SWAP_OUT);
  Fs->put_doc=Fs->display_doc=doc;
  doc->user_data=Bt(&Fs->display_flags,DISPLAYf_SHOW) |
      ToI64(Fs->win_inhibit)<<1;
  LBts(&Fs->display_flags,DISPLAYf_SHOW);
  Fs->win_inhibit&=~WIF_SELF_DOC;
  WinToTop(Fs);
  return doc;
}

U0 JvmDocAssertNoBins(CDoc *doc) {
  if (doc->bin_head.next!=&doc->bin_head) JvmUnsupportedDocLayout;
}

I64 JvmDocVerifyRead(CDoc *doc) {
  CDocEntry *e;
  I64 n=0,links=0;
  if (!doc || !DocRecalc(doc)) return -1;
  for(e=doc->head.next;e!=doc;e=e->next) {
    if (e->type_u8==DOCT_ERROR) return -1;
    if (e->type_u8==DOCT_LINK) links++;
    n++;
  }
  return (links<<32)|n;
}

U0 JvmDocFreeMarkupTables() {
  CHash *e,*next;
  I64 i;
  if (!doldoc.hash) return;
  for (i=0;i<=doldoc.hash->mask;i++)
    for (e=doldoc.hash->body[i];e;e=next) {
      next=e->next;
      Free(e->str);
      Free(e);
    }
  Free(doldoc.hash->body);
  Free(doldoc.hash);
  doldoc.hash=NULL;
}
