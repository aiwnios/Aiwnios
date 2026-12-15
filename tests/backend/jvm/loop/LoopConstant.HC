// Constant-only projection of LexExpression2BinEx / LexExpressionI64.
// Keep the original parser and fold; do not evaluate executable source
// as a fallback while parsing case keys.
I64 LexExpressionI64(CCmpCtrl *cc)
{
  I64 *scratch=CAlloc(2*sizeof(I64)),value;
  COCPush(cc);
  COCInit(cc);
  if (!PrsExpression(cc,NULL,PEF_NO_COMMA))
    LexExcept(cc,"Expected a constant expression at ");
  RPNAddNew(cc,IC_RET,0,cmp.internal_types[RT_I64-RT_I0],FALSE);
  if (!LexConstFold(cc,scratch,scratch+1))
    LexExcept(cc,"Expected a foldable constant expression at ");
  value=scratch[0];
  if (scratch[1]==RT_F64) value=ToI64(value(F64));
  Free(scratch);
  COCPop(cc);
  CirOrderRebuild(cc,cc->coc.coc_ir_head);
  return value;
}
