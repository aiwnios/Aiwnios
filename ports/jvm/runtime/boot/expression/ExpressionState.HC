I64 ExpressionSize(I64 n) {
  switch(n) {
  case 0: return sizeof(CHashClass);
  case 1: return sizeof(CPrsStk);
  case 2: return sizeof(CIntermediateStruct);
  case 3: return IC_ICS_NUM;
  case 4: return offset(CIntermediateStruct.arg_cnt);
  }
  return 0;
}
U0 ExpressionTypes(CHashClass *i,CHashClass *f,CHashClass *u0) {
  i->size=8; i->raw_type=RT_I64; i->type=HTT_INTERNAL_TYPE;
  f->size=8; f->raw_type=RT_F64; f->type=HTT_INTERNAL_TYPE;
  u0->size=0; u0->raw_type=RT_U0; u0->type=HTT_INTERNAL_TYPE;
  cmp.internal_types[RT_I64-RT_I0]=i;
  cmp.internal_types[RT_F64-RT_I0]=f;
  cmp.internal_types[RT_U0-RT_I0]=u0;
}
Bool ExpressionEOF(CCmpCtrl *cc) { return cc->token==TK_EOF; }
I64 ExpressionCount(CCmpCtrl *cc) {
  CirOrderRebuild(cc,cc->coc.coc_ir_head);
  return cc->ir->n_order-1;
}
I64 ExpressionNode(CCmpCtrl *cc,I64 i,Bool want_bits) {
  CIRNode *node=cc->ir->node[cc->ir->order[i]];
  if(want_bits) return node->imm_i64;
  return node->type;
}

// Fetch the actual opcode definitions used to construct the live CIR nodes.
I64 ExpressionOpcode(I64 n) {
  switch(n) {
  case 0: return IC_IMM_I64;
  case 1: return IC_UNARY_MINUS;
  case 2: return IC_COM;
  case 3: return IC_NOT;
  case 4: return IC_ADD;
  case 5: return IC_SUB;
  case 6: return IC_MUL;
  case 7: return IC_DIV;
  case 8: return IC_MOD;
  case 9: return IC_AND;
  case 10: return IC_OR;
  case 11: return IC_XOR;
  case 12: return IC_SHL;
  case 13: return IC_SHR;
  case 14: return IC_EQU_EQU;
  case 15: return IC_NOT_EQU;
  case 16: return IC_LESS;
  case 17: return IC_LESS_EQU;
  case 18: return IC_GREATER;
  case 19: return IC_GREATER_EQU;
  }
  return -1;
}
