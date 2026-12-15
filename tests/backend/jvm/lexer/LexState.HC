// Plain source buffer. The HCRT normally supplies this state from CmpCtrlNew.
I64 LexSize(I64 n) {
  switch(n) {
  case 0: return sizeof(CCmpCtrl);
  case 1: return sizeof(CLexFile);
  case 2: return sizeof(CCmpGlbls);
  case 3: return STR_LEN;
  }
  return 0;
}
U0 LexPrepare(CCmpCtrl *cc,CLexFile *file,U8 *input,I64 flags) {
  cc->lex_include_stk=file;
  cc->char_bmp_alpha_numeric=char_bmp_alpha_numeric;
#ifdef LEX_JVM_SOURCE_FILES
  cc->flags=flags;
#else
  cc->flags=flags|CCF_KEEP_SIGN_NUM;
#endif
  file->line_num=1;
  file->buf=file->line_start=file->buf_ptr=cc->cur_buf_ptr=input;
}
I64 LexValue(CCmpCtrl *cc) {
  if(cc->token==TK_I64 || cc->token==TK_CHAR_CONST)
    return cc->cur_i64;
  if(cc->token==TK_F64) return cc->cur_f64(I64);
  return 0;
}
I64 LexLength(CCmpCtrl *cc) {
  if(cc->token==TK_STR || cc->token==TK_IDENT) return cc->cur_str_len;
  return 0;
}
U8 *LexText(CCmpCtrl *cc) { return cc->cur_str; }
I64 LexLine(CCmpCtrl *cc) { return cc->last_line_num; }
