// Rebind an already compiled signature into this compiler context's real
// HolyC hash table. This never borrows a previous context's allocations.
U0 PromptBindSymbol(CCmpCtrl *cc,U8 *name,I64 slot,I64 nargs,I64 floats)
{
  CHashFun *fn;
  CHashGlblVar *global;
  CMemberLst *arg;
  I64 *signature=floats,n,rank,count;
  CArrayDim *tail,*next,*prior;
  if(nargs<0) {
    rank=-1-nargs;
    global=CAlloc(sizeof(CHashGlblVar));
    global->str=StrNew(name);
    global->type=HTT_GLBL_VAR;
    global->var_class=signature[0];
    tail=&global->dim;
    tail->total_cnt=1;
    for(n=0;n<rank;n++) {
      count=signature[n+1];
      next=CAlloc(sizeof(CArrayDim));
      next->cnt=count;
      next->total_cnt=1;
      for(prior=&global->dim;prior;prior=prior->next)
        prior->total_cnt*=count;
      tail->next=next;
      tail=next;
    }
    if(rank) global->flags|=GVF_ARRAY;
    global->size=global->var_class->size*global->dim.total_cnt;
    global->data_addr=slot;
    HashAdd(global,cc->htc.glbl_hash_table);
    return;
  }
  fn=PrsFunNew;
  fn->str=StrNew(name);
  fn->exe_addr=slot;
  // Native ToBool is an intrinsic: retaining it here prevents the
  // expression parser from first truncating fractional arguments to I64.
  if(!slot && nargs==1) {
    fn->flags|=1<<Ff_INTERNAL;
    fn->exe_addr=IC_TO_BOOL;
  }
  fn->return_class=*signature;
  fn->arg_cnt=fn->member_cnt=nargs;
  for(n=0;n<nargs;n++) {
    arg=MemberLstNew(REG_UNDEF);
    arg->member_class=signature[3*n+1];
    if(signature[3*n+2]) {
      arg->flags|=signature[3*n+2]&(MLF_DFT_AVAILABLE|MLF_FIRSTSIZE|MLF_LASTCLASS);
      arg->dft_val=signature[3*n+3];
    }
    *fn->last_in_member_lst=arg;
    fn->last_in_member_lst=&arg->next;
  }
  if(signature[3*nargs+1])
    fn->flags|=1<<Ff_DOT_DOT_DOT;
  HashAdd(fn,cc->htc.glbl_hash_table);
  if(HashFind(name,cc->htc.glbl_hash_table,HTT_FUN)!=fn)
    LexExcept(cc,"Missing registered HolyC function");
}

// Parse the same nested array / record shape as PrsVarInit2. dst belongs
// to one checked global or static allocation. A missing dst denotes a
// scalar default argument whose raw value is returned to the caller.
I64 PromptInitValue(CCmpCtrl *cc,CHashClass *type,CArrayDim *dim,U8 *dst,I64 depth)
{
  CArrayDim *axis;
  CMemberLst *field;
  I64 n,bytes,value,width=type->size;
  Bool braces;
  if(depth>32 || width<=0) LexExcept(cc,"Invalid initializer shape");
  if(dim && (axis=dim->next)) {
    bytes=axis->total_cnt*width;
    braces=cc->token=='{';
    if(braces) Lex(cc);
    n=0;
    while(n<axis->cnt && cc->token!='}' && cc->token!=';') {
      PromptInitValue(cc,type,axis,dst+n*bytes,depth+1);
      n++;
      if(cc->token!=',' || (!braces && n==axis->cnt)) break;
      Lex(cc);
    }
    if(braces) {
      if(cc->token!='}') LexExcept(cc,"Expected closing brace after array initializer");
      Lex(cc);
    }
    // The innermost partial dimension repeats its final element.
    // Omitted rows of a multidimensional initializer remain zero.
    if(n && !axis->next) for(;n<axis->cnt;n++) MemCpy(dst+n*bytes,dst+(n-1)*bytes,bytes);
    return 0;
  }
  if(!type->ptr_stars_cnt && type->raw_type==RT_PTR && type->type&HTT_CLASS) {
    if(!dst || cc->token!='{') LexExcept(cc,"Expected a record initializer");
    Lex(cc);
    for(field=type->member_lst_and_root;field;field=field->next) {
      if(field->flags&MLF_BITFIELD)
        LexExcept(cc,"Use member assignments to initialize bitfields at ");
      if(field->offset<0 || field->size<0 || field->offset>width-field->size)
        LexExcept(cc,"Invalid record initializer layout");
      PromptInitValue(cc,field->member_class,&field->dim,dst+field->offset,depth+1);
      if(cc->token==',') Lex(cc);
    }
    if(cc->token!='}') LexExcept(cc,"Expected closing brace after record initializer");
    Lex(cc);
    return 0;
  }
  COCPush(cc);
  COCInit(cc);
  if(!PrsExpression(cc,NULL,PEF_NO_COMMA)) LexExcept(cc,"Expected a scalar initializer");
  RPNAddNew(cc,IC_RET,0,type,FALSE);
  CirOrderRebuild(cc,cc->coc.coc_ir_head);
  value=PromptInitBits(cc,type==cmp.internal_types[RT_F64-RT_I0]);
  COCPop(cc);
  CirOrderRebuild(cc,cc->coc.coc_ir_head);
  if(dst) {
    switch(width) {
      case 1: *dst=value; break;
      case 2: *dst(U16*)=value; break;
      case 4: *dst(U32*)=value; break;
      case 8: *dst(I64*)=value; break;
      default: LexExcept(cc,"Invalid initializer width");
    }
  }
  return value;
}

// JVM projection of PrsGlblVarLst/PrsFun for managed declarations. The
// actual type, function header, and statement parsers consume the tokens.
U0 PrsGlblVarLst(CCmpCtrl *cc,I64 saved_mode,CHashClass *saved_tmpc,
  I64 saved_val,I64 fsp_flags)
{
  ManagedDeclScratch *decl;
  CHashClass *type;
  U8 *name;
  CHashFun *fn;
  CMemberLst *arg;
  I64 i,slot,level=cc->stmt_lvl,extent,raw,ptr,width,rank,*signature;
  CArrayDim *axis;
  Bool initialized,is_float,is_void,is_record,float_tail=FALSE;
  while(TRUE) {
    decl=CAlloc(sizeof(ManagedDeclScratch));
    decl->klass=saved_tmpc;
    decl->mode=saved_mode;
    type=PrsType(cc,&decl->klass,&decl->mode,NULL,&decl->name,
                 &decl->fun_ptr,&decl->symbol,&decl->dim,fsp_flags);
    name=decl->name;
    raw=type->raw_type;
    extent=0;
    if(decl->dim.next) extent=decl->dim.total_cnt;
    ptr=type->ptr_stars_cnt;
    is_float=!ptr && type==cmp.internal_types[RT_F64-RT_I0];
    is_void=type==cmp.internal_types[RT_U0-RT_I0];
    is_record=!ptr && raw==RT_PTR && type->type&HTT_CLASS;
    if(!name || decl->fun_ptr ||
       ((saved_mode&255)!=PRS0_NULL && ((saved_mode&255)!=PRS0_EXTERN || cc->token!='(')) || fsp_flags&~FSF_PUBLIC ||
       (!ptr && !is_record && !is_float && !is_void && !(RT_I8<=raw<=RT_U64)))
      LexExcept(cc,"Expected a scalar, pointer, record or fixed array declaration");
    // A prompt declaration may shadow a kernel/platform symbol, just as the
    // native compiler's hash replacement does. PromptHost rejects redeclaring
    // a symbol this terminal already defined.
    if(cc->token=='(') {
      Free(decl);
      if(extent) LexExcept(cc,"A function cannot have an array return type");
      break;
    }
    if(is_void) LexExcept(cc,"A global data object cannot have type U0");
    initialized=cc->token=='=';
    width=type->size;
    if(ptr) width=8;
    rank=0;
    for(axis=decl->dim.next;axis;axis=axis->next) rank++;
    signature=CAlloc((rank+1)*sizeof(I64));
    signature[0]=type;
    i=1;
    for(axis=decl->dim.next;axis;axis=axis->next) signature[i++]=axis->cnt;
    slot=PromptAllocateGlobal(name,width,rank,signature,is_float);
    PromptBindSymbol(cc,name,slot,-1-rank,signature);
    Free(signature);
    if(initialized) {
      Lex(cc);
      PromptInitValue(cc,type,&decl->dim,slot,0);
    }
    Free(decl);
    if(cc->token!=';' && cc->token!=',')
      LexExcept(cc,"Missing ';' or ',' after the prompt global");
    PromptInstallGlobal(cc);
    if(cc->token==';') {
      PrsStmtNext(cc,CMPF_PMT_BOUNDARY);
      return;
    }
    Lex(cc);
  }
  slot=PromptFunctionSlot(name);
  fn=PrsFunJoin(cc,type,name,fsp_flags);
  if(fn->arg_cnt>16 || ((saved_mode&255)==PRS0_EXTERN && cc->token!=';') ||
     ((saved_mode&255)!=PRS0_EXTERN && cc->token!='{'))
    LexExcept(cc,"Expected a function body with at most sixteen scalar parameters");
  arg=fn->member_lst_and_root;
  for(i=0;i<fn->arg_cnt;i++,arg=arg->next)
    if((!(RT_I8<=arg->member_class->raw_type<=RT_U64) &&
        arg->member_class!=cmp.internal_types[RT_F64-RT_I0] &&
        !arg->member_class->ptr_stars_cnt) || arg->fun_ptr ||
       !arg->cir_local_id || arg->flags&MLF_DOT_DOT_DOT)
      LexExcept(cc,"Only integral, float, or typed pointer parameters at the prompt");
  fn->exe_addr=slot;
  LBtr(&fn->flags,Cf_EXTERN);
  cc->htc.local_var_lst=cc->htc.fun=fn;
  if((saved_mode&255)==PRS0_EXTERN) {
    PromptInstallFunction(cc,fn->str,FALSE,TRUE);
    cc->htc.local_var_lst=cc->htc.fun=NULL;
    PrsStmtNext(cc,CMPF_PMT_BOUNDARY);
    return;
  }
  cc->fun_lex_file=cc->lex_include_stk;
  COCPush(cc);
  COCInit(cc);
  cc->flags&=~CCF_HAS_RETURN;
  cc->stmt_lvl=0;
  cc->fun_last_exp=0;
  PrsStmt(cc,0,NULL,CMPF_PMT_BOUNDARY);
  if(!(cc->flags&CCF_HAS_RETURN)) {
    // Native PrsFun warns on a non-void fallthrough, but the final
    // expression still returns a value; a bare fallthrough returns zero.
    if(cc->ir->node[cc->coc.coc_ir_head->next]->type!=IC_RET) {
      // Preserve the original PrsFun U0 fallthrough contract: the word
      // return convention transports the last expression, or zero.
      if(cc->fun_last_exp && cc->fun_last_exp==cc->coc.coc_ir_head->next) {
        type=AssignRawTypeToNode(cc,cc->ir->node[cc->fun_last_exp]);
        // Preserve the F64 expression until the JVM publication boundary.
        // Native U0 returns its raw bits, not an integer conversion.
        float_tail=is_void && type==cmp.internal_types[RT_F64-RT_I0];
        RPNAddNew(cc,IC_RET,0,type,FALSE);
      } else {
        RPNAddNew(cc,IC_IMM_I64,0,cmp.internal_types[RT_I64-RT_I0],FALSE);
        RPNAddNew(cc,IC_RET,0,fn->return_class,FALSE);
      }
    }
  }
  PromptInstallFunction(cc,fn->str,float_tail,FALSE);
  COCPop(cc);
  CirOrderRebuild(cc,cc->coc.coc_ir_head);
  cc->htc.local_var_lst=cc->htc.fun=cc->fun_lex_file=NULL;
  cc->stmt_lvl=level;
}
