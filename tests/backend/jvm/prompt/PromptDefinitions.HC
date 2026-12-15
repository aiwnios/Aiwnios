// Rebind an already compiled signature into this compiler context's real
// HolyC hash table. This never borrows a previous context's allocations.
U0 PromptBindSymbol(CCmpCtrl *cc,U8 *name,I64 slot,I64 nargs,I64 floats)
{
  CHashFun *fn;
  CHashGlblVar *global;
  CMemberLst *arg;
  I64 n;
  if(nargs<0) {
    global=CAlloc(sizeof(CHashGlblVar));
    global->str=StrNew(name);
    global->size=8;
    global->type=HTT_GLBL_VAR;
    global->var_class=cmp.internal_types[RT_I64-RT_I0];
    if(floats) global->var_class=cmp.internal_types[RT_F64-RT_I0];
    global->dim.total_cnt=1;
    global->data_addr=slot;
    HashAdd(global,cc->htc.glbl_hash_table);
    return;
  }
  fn=PrsFunNew;
  fn->str=StrNew(name);
  fn->exe_addr=slot;
  fn->return_class=cmp.internal_types[RT_I64-RT_I0];
  if(floats & (1<<16)) fn->return_class=cmp.internal_types[RT_F64-RT_I0];
  fn->arg_cnt=fn->member_cnt=nargs;
  for(n=0;n<nargs;n++) {
    arg=MemberLstNew(REG_UNDEF);
    arg->member_class=cmp.internal_types[RT_I64-RT_I0];
    if(floats & (1<<n)) arg->member_class=cmp.internal_types[RT_F64-RT_I0];
    *fn->last_in_member_lst=arg;
    fn->last_in_member_lst=&arg->next;
  }
  HashAdd(fn,cc->htc.glbl_hash_table);
}

// JVM projection of PrsGlblVarLst/PrsFun for new simple declarations. The
// actual type, function header, and statement parsers consume the tokens.
U0 PrsGlblVarLst(CCmpCtrl *cc,I64 saved_mode,CHashClass *saved_tmpc,
  I64 saved_val,I64 fsp_flags)
{
  ManagedDeclScratch *decl=CAlloc(sizeof(ManagedDeclScratch));
  CHashClass *type;
  U8 *name;
  CHashFun *fn;
  CMemberLst *arg;
  I64 i,slot,level=cc->stmt_lvl;
  Bool initialized;
  decl->klass=saved_tmpc;
  decl->mode=saved_mode;
  type=PrsType(cc,&decl->klass,&decl->mode,NULL,&decl->name,
               &decl->fun_ptr,&decl->symbol,&decl->dim,fsp_flags);
  name=decl->name;
  if(!name || decl->fun_ptr || decl->symbol || decl->dim.next ||
     (saved_mode&255)!=PRS0_NULL || fsp_flags ||
     (type!=cmp.internal_types[RT_I64-RT_I0] && type!=cmp.internal_types[RT_F64-RT_I0]))
    LexExcept(cc,"Only new scalar declarations are supported by this prompt");
  if(HashFind(name,cc->htc.glbl_hash_table,HTG_TYPE_MASK))
    LexExcept(cc,"Prompt symbol already defined");
  Free(decl);
  if(cc->token!='(') {
    slot=PromptAllocateGlobal(name,type==cmp.internal_types[RT_F64-RT_I0]);
    PromptBindSymbol(cc,name,slot,-1,type==cmp.internal_types[RT_F64-RT_I0]);
    initialized=cc->token=='=';
    if(initialized) {
      COCPush(cc);
      COCInit(cc);
      Lex(cc);
      if(!PrsExpression(cc,NULL,PEF_NO_COMMA))
        LexExcept(cc,"Expected a scalar initializer");
      RPNAddNew(cc,IC_RET,0,type,FALSE);
    }
    if(cc->token!=';') LexExcept(cc,"Missing ';' after the prompt global");
    PromptInstallGlobal(cc,initialized);
    if(initialized) {
      COCPop(cc);
      CirOrderRebuild(cc,cc->coc.coc_ir_head);
    }
    PrsStmtNext(cc,CMPF_PMT_BOUNDARY);
    return;
  }
  slot=PromptFunctionSlot(name);
  fn=PrsFunJoin(cc,type,name,0);
  if(fn->arg_cnt>16 || cc->token!='{')
    LexExcept(cc,"Expected a function body with at most sixteen scalar parameters");
  arg=fn->member_lst_and_root;
  for(i=0;i<fn->arg_cnt;i++,arg=arg->next)
    if((arg->member_class!=cmp.internal_types[RT_I64-RT_I0] &&
        arg->member_class!=cmp.internal_types[RT_F64-RT_I0]) || arg->fun_ptr ||
       !arg->cir_local_id || arg->flags&(MLF_DFT_AVAILABLE|MLF_DOT_DOT_DOT|MLF_LASTCLASS))
      LexExcept(cc,"Only plain scalar parameters at the prompt");
  fn->exe_addr=slot;
  LBtr(&fn->flags,Cf_EXTERN);
  cc->htc.local_var_lst=cc->htc.fun=fn;
  cc->fun_lex_file=cc->lex_include_stk;
  COCPush(cc);
  COCInit(cc);
  cc->flags&=~CCF_HAS_RETURN;
  cc->stmt_lvl=0;
  cc->fun_last_exp=0;
  PrsStmt(cc,0,NULL,CMPF_PMT_BOUNDARY);
  if(!(cc->flags&CCF_HAS_RETURN))
    LexExcept(cc,"Expected explicit return");
  PromptInstallFunction(cc,fn->str);
  COCPop(cc);
  CirOrderRebuild(cc,cc->coc.coc_ir_head);
  cc->htc.local_var_lst=cc->htc.fun=cc->fun_lex_file=NULL;
  cc->stmt_lvl=level;
}
