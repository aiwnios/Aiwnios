U0 ManagedArrayDims(CCmpCtrl *cc,I64 mode,CArrayDim *dim) {
  // The actual HolyC lexer supplies the constant token. Use the same
  // CArrayDim representation as PrsArrayDims for a fixed first dimension.
  dim->next=NULL;
  dim->cnt=0;
  dim->total_cnt=1;
  if(cc->token!='[') return;
  if(mode.u8[1]!=PRS1B_CLASS && mode.u8[1]!=PRS1B_LOCAL_VAR)
    LexExcept(cc,"Array extent needs a local or a record member");
  Lex(cc);
  if(cc->token!=TK_I64 || cc->cur_i64<1 || cc->cur_i64>256)
    LexExcept(cc,"Expected a fixed array extent between 1 and 256");
  I64 n=cc->cur_i64;
  if(Lex(cc)!=']') LexExcept(cc,"Expected ']' after fixed array extent");
  if(Lex(cc)=='[') LexExcept(cc,"Only one fixed array dimension is supported");
  CArrayDim *extent=CAlloc(sizeof(CArrayDim));
  extent->cnt=n;
  extent->total_cnt=1;
  dim->next=extent;
  dim->total_cnt=n;
}

// A known platform function signature in the real compiler hash table.
// Its negative KCAL slot is never a host or guest machine address.
U0 LoopExceptBuiltin(CHashTable *table,CHashClass *word,U8 *name,I64 slot,I64 nargs,I64 dft) {
  CHashFun *fn=PrsFunNew;
  CMemberLst *arg;
  I64 n;
  fn->str=StrNew(name);
  fn->exe_addr=slot;
  fn->return_class=word; // JVM word carrier; callers discard these U0 results.
  fn->arg_cnt=fn->member_cnt=nargs;
  for(n=0;n<nargs;n++) {
    arg=MemberLstNew(REG_UNDEF);
    arg->member_class=word;
    arg->flags=MLF_DFT_AVAILABLE;
    if(n==nargs-1) arg->dft_val=dft;
    *fn->last_in_member_lst=arg;
    fn->last_in_member_lst=&arg->next;
  }
  HashAdd(fn,table);
}

CHashClass *LoopPrimitive(CHashTable *h,I64 raw,I64 bytes,U8 *name) {
  CHashClass *t=PrsClassNew;
  t->size=bytes; t->raw_type=raw; t->type=HTT_INTERNAL_TYPE;
  t->str=StrNew(name);
  cmp.internal_types[raw-RT_I0]=t;
  HashAdd(t,h);
  return t;
}
U0 LoopBind(CCmpCtrl *cc) {
  CHashTable *h=HashTableNew(64);
  CHashClass *i;
  cc->htc.hash_table_lst=cc->htc.glbl_hash_table=cc->htc.local_hash_table=cc->htc.define_hash_table=h;
  cc->htc.hash_mask=HTG_TYPE_MASK-HTT_IMPORT_SYS_SYM;
  LoopPrimitive(h,RT_I8,1,"I8");
  LoopPrimitive(h,RT_U8,1,"U8");
  LoopPrimitive(h,RT_I16,2,"I16");
  LoopPrimitive(h,RT_U16,2,"U16");
  LoopPrimitive(h,RT_I32,4,"I32");
  LoopPrimitive(h,RT_U32,4,"U32");
  i=LoopPrimitive(h,RT_I64,8,"I64");
  cmp.internal_types[RT_PTR-RT_I0]=i;
  // KernelA.HH defines native Bool as U64, not I8 or a truthiness conversion.
  LoopPrimitive(h,RT_U64,8,"Bool");
  LoopPrimitive(h,RT_U64,8,"U64");
  LoopPrimitive(h,RT_F64,8,"F64");
#ifdef JVM_SOURCE_FILES
  CmpAddKw(h,"include",KW_INCLUDE);
  CmpAddKw(h,"define",KW_DEFINE);
#endif
  CmpAddKw(h,"extern",KW_EXTERN);
  CmpAddKw(h,"class",KW_CLASS);
  CmpAddKw(h,"union",KW_UNION);
  CmpAddKw(h,"while",KW_WHILE);
  CmpAddKw(h,"do",KW_DO);
  CmpAddKw(h,"goto",KW_GOTO);
  CmpAddKw(h,"for",KW_FOR);
  CmpAddKw(h,"if",KW_IF);
  CmpAddKw(h,"else",KW_ELSE);
  CmpAddKw(h,"break",KW_BREAK);
  CmpAddKw(h,"return",KW_RETURN);
  CmpAddKw(h,"try",KW_TRY);
  CmpAddKw(h,"catch",KW_CATCH);
  LoopExceptBuiltin(h,i,"throw",-1,2,FALSE);
  LoopExceptBuiltin(h,i,"PutExcept",-2,1,TRUE);
  Lex(cc);
}
// Value slots are signed words or single pointers. Class layout/member
// offsets are assigned by the normal PrsClass/PrsVarLst frontend.
Bool LoopDataType(CHashClass *t) {
  if(!t) return FALSE;
  if(t->ptr_stars_cnt==1 && t->type&HTT_CLASS) return TRUE;
  return !t->ptr_stars_cnt && (RT_I8<=t->raw_type<=RT_U64 || t->raw_type==RT_F64);
}
U8 *LoopFunction(CCmpCtrl *cc,I64 function_index,I64 *is_import) {
  ManagedDeclScratch *decl;
  CHashClass *type;
  CHashFun *f;
  CMemberLst *m;
  I64 keyword;
  cc->htc.local_var_lst=cc->htc.fun=NULL;
  while(TRUE) {
    if(cc->token==TK_EOF) return NULL;
    keyword=PrsKeyWord(cc);
    if(keyword!=KW_CLASS && keyword!=KW_UNION) break;
    Lex(cc);
    type=PrsClass(cc,keyword,0,FALSE);
    if(cc->token!=';') LexExcept(cc,"Missing ';' after class declaration");
    Lex(cc);
  }
  *is_import=PrsKeyWord(cc)==KW_EXTERN;
  if(*is_import) Lex(cc);
  cc->fun_lex_file=cc->lex_include_stk;
  decl=CAlloc(sizeof(ManagedDeclScratch));
  if(cc->token!=TK_IDENT || !(decl->klass=cc->hash_entry))
    LexExcept(cc,"Expected a function result type");
  Lex(cc);
  type=PrsType(cc,&decl->klass,&decl->mode,NULL,&decl->name,
       &decl->fun_ptr,&decl->symbol,&decl->dim,0);
  if(!LoopDataType(type) || type->ptr_stars_cnt || !decl->name || decl->fun_ptr ||
     decl->symbol || cc->token!='(')
    LexExcept(cc,"Expected an integral or F64 function");
  f=PrsFunJoin(cc,type,decl->name,0);
  Free(decl);
  if(f->arg_cnt>16 || (!*is_import && cc->token!='{') || (*is_import && cc->token!=';'))
    LexExcept(cc,"Expected a function body with at most sixteen word parameters");
  for(m=f->member_lst_and_root;m;m=m->next)
    if(!LoopDataType(m->member_class) || m->fun_ptr || !m->cir_local_id ||
       m->flags&(MLF_DFT_AVAILABLE|MLF_DOT_DOT_DOT|MLF_LASTCLASS))
      LexExcept(cc,"Only plain word parameters in the JVM profile");

  // A managed function's address in this parser is a module symbol slot,
  // never a machine address. The ordinary HolyC KCAL marker preserves the
  // distinction from an integer literal through CIR lowering.
  f->exe_addr=function_index+1;
  LBtr(&f->flags,Cf_EXTERN);
  if(*is_import) {
    // The target is an explicitly bound managed symbol. Parsing later calls
    // uses the same symbolic KCAL slot as a module-local function.
    cc->htc.fun=f;
    Lex(cc);
    return f->str;
  }
  if(cc->ir) CirFreeAll(cc);
  COCInit(cc);
  cc->flags&=~CCF_HAS_RETURN;
  cc->stmt_lvl=0;
  cc->fun_last_exp=0;
  cc->htc.local_var_lst=cc->htc.fun=f;
  PrsStmt(cc);
  if(!(cc->flags&CCF_HAS_RETURN))
    LexExcept(cc,"Expected explicit return");
  for(m=f->member_lst_and_root;m;m=m->next) {
    if(m->dim.next) {
      if(!LoopDataType(m->member_class) || m->member_class->ptr_stars_cnt ||
         m->offset>=0 || m->flags&MLF_STATIC)
        LexExcept(cc,"Only fixed word, narrow or F64 local arrays in the JVM profile");
    } else if(!LoopDataType(m->member_class) || !m->cir_local_id)
      LexExcept(cc,"Only typed word locals or fixed arrays in the JVM profile");
  }
  return f->str;
}
I64 LoopSignature(CCmpCtrl *cc,I64 field) {
  if(field==3) return RT_F64;
  if(!field) return cc->htc.fun->arg_cnt;
  if(field==4) {
    CMemberLst *m;
    for(m=cc->htc.fun->member_lst_and_root;m;m=m->next)
      if(m->dim.next) return -cc->htc.fun->size;
    return 0;
  }
  if(field==1) return cc->htc.fun->member_cnt;
  return cc->htc.fun->return_class==cmp.internal_types[RT_F64-RT_I0];
}
I64 LoopVariable(CCmpCtrl *cc,I64 i) {
  CMemberLst *m=cc->htc.fun->member_lst_and_root;
  while(i-- && m) m=m->next;
  if(!m || !m->cir_local_id) return 0;
  if(m->member_class->ptr_stars_cnt) return -((m->cir_local_id<<4)|RT_PTR);
  return -((m->cir_local_id<<4)|m->member_class->raw_type);
}
I64 LoopOpcode(I64 n) {
  switch(n) {
  case 0: return IC_LABEL;
  case 1: return IC_JMP;
  case 2: return HC_C_GOTO_IF;
  case 3: return IC_RET;
  case 4: return HC_C_BASE_PTR;
  case 5: return IC_ASSIGN;
  case 6: return IC_DEREF;
  case 7: return IC_CALL_INDIRECT;
  case 8: return IC_ADD_EQU;
  case 9: return IC_SUB_EQU;
  case 10: return IC_MUL_EQU;
  case 11: return HC_C_PRE_INC;
  case 12: return HC_C_POST_INC;
  case 13: return HC_C_PRE_DEC;
  case 14: return HC_C_POST_DEC;
  case 15: return IC_IMM_F64;
  case 16: return IC_TO_F64;
  case 17: return IC_TO_I64;
  case 18: return IC_ADDR;
  case 19: return IC_HOLYC_TYPECAST;
  }
  return -1;
}
I64 LoopData(CCmpCtrl *cc,I64 i,I64 key) {
  CIRNode *node=cc->ir->node[cc->ir->order[i]];
  switch(key) {
  case 0: return node->idx;
  case 1: return node->arg1;
  case 2: return node->arg2;
  case 3: return node->local_id;
  case 4: return RT_I8<=node->raw<=RT_F64;
  case 5: return node->ic_class;
  case 6: return node->length;
  case 7:
    if(!node->arg1) return 0;
    // PrsMembers emits a byte offset as IC_ADD(CIR_ADDR_FIELD) before
    // IC_DEREF and repeats the offset in ic_data solely as metadata.
    if(!CirArg1Cls(cc,node) || !CirArg1Cls(cc,node)->ptr_stars_cnt)
      if(!cc->ir->node[node->arg1]->ic_dim &&
         cc->ir->node[node->arg1]->length!=JVM_GLOBAL_LITERAL &&
         cc->ir->node[node->arg1]->length!=CIR_ADDR_FIELD &&
         cc->ir->node[node->arg1]->length!=CIR_ADDR_SCALE) return 0;
    if(!LoopDataType(node->ic_class)) return 0;
    if(node->ic_class->ptr_stars_cnt) return 8;
    return node->ic_class->size;
  case 8: return node->ic_class==cmp.internal_types[RT_F64-RT_I0];
  case 9: return node->ic_dim!=NULL;
  case 10: if(node->type==IC_LABEL) return node->ic_data(CCodeMisc*)->hi; return 0;
  case 11: if(node->type==IC_LABEL) return node->ic_data(CCodeMisc*)->lo; return 0;
  case 12:
    if(!node->ic_class || node->ic_dim || node->ic_class->ptr_stars_cnt) return RT_PTR;
    return node->ic_class->raw_type;
  case 13:
    return !node->ic_dim && LoopDataType(node->ic_class) &&
           (node->ic_class->ptr_stars_cnt || node->ic_class->raw_type!=RT_F64);
  }
  return 0;
}

I64 LoopExceptionLayout(I64 field) {
  switch(field) {
  case 0: return sizeof(CTask);
  case 1: return offset(CTask.except_ch);
  case 2: return offset(CTask.catch_except);
  case 3: return sizeof(Bool);
  }
  return 0;
}
