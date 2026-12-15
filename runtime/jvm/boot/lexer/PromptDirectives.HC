extern U0 CirFreeAll(CCmpCtrl *cc);
extern I64 PrsKeyWord(CCmpCtrl *cc);

// The first token in a source file can itself be a conditional. Establish
// an outer CIR head before the regular constant expression parser pushes it.
I64 LexExpression(CCmpCtrl *cc)
{
  if (!cc->coc.coc_ir_head) COCInit(cc);
  return LexExpressionI64(cc);
}

// JVM projection of PrsStreamBlk: compile and execute statements through
// the same guest ExeCmdLine and checked imports as the surrounding source.
// A statement retires its own CIR arena, so saving just coc isn't enough.
U0 PrsStreamBlk(CCmpCtrl *cc)
{
  CCmpCtrl *saved;
  CLexHashTableContext *h;
  I64 n=0;
  if (cc->token!='{') LexExcept(cc,"Missing '{' after #exe");
  for (h=cc->htc.next;h;h=h->next)
    if (++n>=32) LexExcept(cc,"#exe nesting exceeds 32");
  saved=MAlloc(sizeof(CCmpCtrl));
  MemCpy(saved,cc,sizeof(CCmpCtrl));
  cc->htc.next=&saved->htc;
  cc->htc.local_var_lst=cc->htc.fun=NULL;
  cc->htc.local_hash_table=cc->htc.hash_table_lst=cc->htc.glbl_hash_table;
  cc->stmt_lvl=cc->fun_last_exp=0;
  cc->ps=NULL;
  cc->ir=NULL;
  cc->coc.coc_ir_head=NULL;
  cc->coc.coc_next=NULL;
  cc->flags=cc->flags & ~(CCF_ASM_EXPRESSIONS|CCF_AOT_COMPILE|CCF_PMT) | CCF_EXE_BLK;
  Lex(cc);
  ExeCmdLine(cc);
  if (cc->token!='}') LexExcept(cc,"Missing '}' after #exe");
  CirFreeAll(cc);
  cc->ir=saved->ir;
  cc->ps=saved->ps;
  cc->stmt_lvl=saved->stmt_lvl;
  cc->fun_last_exp=saved->fun_last_exp;
  cc->fun_lex_file=saved->fun_lex_file;
  cc->lb_leave=saved->lb_leave;
  cc->lb_static=saved->lb_static;
  MemCpy(&cc->htc,&saved->htc,sizeof(CLexHashTableContext));
  MemCpy(&cc->coc,&saved->coc,sizeof(CCodeCtrl));
  cc->flags=saved->flags&~CCF_USE_LAST_U16 | cc->flags&CCF_USE_LAST_U16;
  Free(saved);
  Lex(cc);
}

// DefineLoad/DefineLstLoad publish in the task lifetime, not in the temporary
// compiler heap. Only the hash links belong to each fresh prompt context.
CHashDefineStr *PromptMakeDefine(U8 *name,U8 *data,U8 **idx,I64 cnt)
{
  CHashDefineStr *entry=CAlloc(sizeof(CHashDefineStr));
  entry->type=HTT_DEFINE_STR;
  entry->str=name;
  entry->data=data;
  entry->sub_idx=idx;
  entry->cnt=cnt;
  return entry;
}

U0 PromptAttachDefine(CCmpCtrl *cc,CHashDefineStr *entry)
{
  CHashDefineStr *link=CAlloc(sizeof(CHashDefineStr));
  MemCpy(link,entry,sizeof(CHashDefineStr));
  HashAdd(link,cc->htc.define_hash_table);
}

I64 PromptQueryDefine(CCmpCtrl *cc,U8 *name,I64 op,I64 sub)
{
  CHashDefineStr *entry=HashFind(name,cc->htc.define_hash_table,HTT_DEFINE_STR);
  if (!entry) LexExcept(cc,"Undefined Define");
  if (!op) return entry->data;
  if (op==1) return entry->cnt;
  if (sub>=0 && sub<entry->cnt) return entry->sub_idx[sub];
  return NULL;
}
