I64 FoldSize(I64 n) {
  switch(n) {
  case 0: return sizeof(CCmpCtrl);
  case 1: return sizeof(CCodeMisc);
  }
  return 0;
}
I64 FoldStringOp() { return IC_STR_CONST; }
U0 FoldBegin(CCmpCtrl *cc) { cc->coc.coc_ir_head=CirNewHead(cc); }
U0 FoldPush(CCmpCtrl *cc,I64 op,I64 bits,U8 *string,CCodeMisc *misc,I64 size) {
  CIRNode *r=CirNew(cc);
  r->type=op;
  if(op==IC_STR_CONST) {
    if(misc) {
      misc->str=string;
      misc->st_len=size;
    }
    r->ic_data=misc(I64);
  } else
    r->imm_i64=bits;
  CirInsAfter(cc,cc->coc.coc_ir_head,r);
}

Bool FoldArenaOK(CCmpCtrl *cc,I64 count) {
  CIRArray *a=cc->ir;
  I64 i;
  CIRNode *head=cc->coc.coc_ir_head,*node=head;
  if(!a || !head)
    return FALSE;
  CirOrderRebuild(cc,head);
  if(a->n_order!=count+1 || head->pad!=head->idx)
    return FALSE;
  for(i=1;i<=count;i++) {
    CIRNode *next=a->node[node->prev];
    if(next->next!=node->idx || next->idx!=a->order[i] ||
       next->order_pos!=i || next->pad!=head->idx)
      return FALSE;
    node=next;
  }
  return node->prev==head->idx && head->next==node->idx;
}
