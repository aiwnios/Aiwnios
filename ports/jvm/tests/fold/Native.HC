extern Bool LexConstFold(CCmpCtrl *cc,I64 *_val,I64 *_type);
extern CIRNode *CirNewHead(CCmpCtrl *cc);
U0 DumpSource(U8 *input,I64 id) {
  CCmpCtrl *cc=CmpCtrlNew(input,CCF_DONT_FREE_BUF,"input.HC");
  CIRNode *head,*r;
  I64 n,value=0,raw=0,i;
  CCodeMisc *m;
  Bool okay;
  QueInit(&cc->coc.coc_next_misc);
  head=cc->coc.coc_ir_head=CirNewHead(cc);
  Lex(cc);
  PrsExpression(cc,NULL,0);
  "start %d\n",id;
  for(n=head->prev;n!=head->idx;n=r->prev) {
    r=cc->ir->node[n];
    if(r->type==IC_STR_CONST) {
      m=r->ic_data(CCodeMisc *);
      "node %d 0 %d",r->type,m->st_len;
      for(i=0;i<m->st_len;i++) " %d",m->str[i];
      "\n";
    } else
      "node %d %d 0\n",r->type,r->imm_i64;
  }
  okay=LexConstFold(cc,&value,&raw);
  if(okay && cc->ir->node[head->next]->type==IC_STR_CONST) {
    m=cc->ir->node[head->next]->ic_data(CCodeMisc *);
    "result 1 %d %d",raw,m->st_len;
    for(i=0;i<m->st_len;i++) " %d",value(U8 *)[i];
    "\n";
    Free(value);
  } else
    "result %d %d %d\n",okay!=0,raw,value;
  CmpCtrlDel(cc);
}
#include "Cases.HC"
ExitAiwnios(0);
