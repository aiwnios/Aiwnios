#ifdef JVM_SOURCE_FILES
extern I64 PromptArrayExtent(CCmpCtrl *cc);
#endif

U0 ManagedArrayDims(CCmpCtrl *cc,I64 mode,CArrayDim *dim) {
  // The actual HolyC lexer supplies the constant token. Use the same
  // CArrayDim representation as PrsArrayDims for a fixed first dimension.
  dim->next=NULL;
  dim->cnt=0;
  dim->total_cnt=1;
  if(cc->token!='[') return;
  if(mode.u8[1]!=PRS1B_CLASS && mode.u8[1]!=PRS1B_LOCAL_VAR
#ifdef JVM_SOURCE_FILES
     && mode.u8[1]!=PRS1B_STATIC_LOCAL_VAR
     && (mode.u8[1]!=PRS1B_NULL || mode.u8[0]!=PRS0_NULL)
#endif
    )
    LexExcept(cc,"Array extent needs a local or a record member");
  I64 n,rank=0;
  CArrayDim *tail=dim,*next,*prior;
  while(cc->token=='[') {
    if(++rank>8) LexExcept(cc,"HolyC array rank exceeds eight dimensions");
    Lex(cc);
#ifdef JVM_SOURCE_FILES
    // A field or local cannot evaluate code while its enclosing body
    // remains open. Use the same constant folder as switch case labels.
    if(mode.u8[1]!=PRS1B_NULL) n=LexExpressionI64(cc);
    else {
      COCPush(cc);
      COCInit(cc);
      if(!PrsExpression(cc,NULL,PEF_NO_COMMA))
        LexExcept(cc,"Expected a HolyC array extent");
      RPNAddNew(cc,IC_RET,0,cmp.internal_types[RT_I64-RT_I0],FALSE);
      n=PromptArrayExtent(cc);
      COCPop(cc);
      CirOrderRebuild(cc,cc->coc.coc_ir_head);
    }
#else
    {
      if(cc->token!=TK_I64) LexExcept(cc,"Expected a fixed array extent between 1 and 65536");
      n=cc->cur_i64;
      Lex(cc);
    }
#endif
    if(n<1 || n>65536 || dim->total_cnt>(1<<24)/n)
      LexExcept(cc,"HolyC fixed array shape exceeds its dimension or element budget");
    if(cc->token!=']') LexExcept(cc,"Expected ']' after fixed array extent");
    next=CAlloc(sizeof(CArrayDim));
    next->cnt=n;
    next->total_cnt=1;
    for(prior=dim;prior;prior=prior->next)
      prior->total_cnt*=n;
    tail->next=next;
    tail=next;
    Lex(cc);
  }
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
#ifdef JVM_SOURCE_FILES
  LoopPrimitive(h,RT_U0,0,"U0");
#endif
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
  // JVM_PRIMITIVE_VIEWS
#ifdef JVM_SOURCE_FILES
  CmpAddKw(h,"public",KW_PUBLIC);
  CmpAddKw(h,"static",KW_STATIC);
  CmpAddKw(h,"include",KW_INCLUDE);
  CmpAddKw(h,"define",KW_DEFINE);
  CmpAddKw(h,"help_index",KW_HELP_INDEX);
  CmpAddKw(h,"ifdef",KW_IFDEF);
  CmpAddKw(h,"ifndef",KW_IFNDEF);
  CmpAddKw(h,"ifaot",KW_IFAOT);
  CmpAddKw(h,"ifjit",KW_IFJIT);
  CmpAddKw(h,"endif",KW_ENDIF);
  CmpAddKw(h,"exe",KW_EXE);
  CmpAddKw(h,"switch",KW_SWITCH);
  CmpAddKw(h,"case",KW_CASE);
  CmpAddKw(h,"default",KW_DFT);
  CmpAddKw(h,"start",KW_START);
  CmpAddKw(h,"end",KW_END);
#endif
  CmpAddKw(h,"sizeof",KW_SIZEOF);
  CmpAddKw(h,"offset",KW_OFFSET);
  CmpAddKw(h,"lastclass",KW_LASTCLASS);
  CmpAddKw(h,"firstsize",KW_FIRSTSIZE);
  CmpAddKw(h,"extern",KW_EXTERN);
  CmpAddKw(h,"class",KW_CLASS);
  CmpAddKw(h,"union",KW_UNION);
  CmpAddKw(h,"reg",KW_REG);
  CmpAddKw(h,"noreg",KW_NOREG);
  CmpAddKw(h,"no_warn",KW_NO_WARN);
  CmpAddKw(h,"while",KW_WHILE);
  CmpAddKw(h,"do",KW_DO);
  CmpAddKw(h,"goto",KW_GOTO);
  CmpAddKw(h,"for",KW_FOR);
  CmpAddKw(h,"if",KW_IF);
  CmpAddKw(h,"else",KW_ELSE);
  CmpAddKw(h,"break",KW_BREAK);
  CmpAddKw(h,"return",KW_RETURN);
  CmpAddKw(h,"lock",KW_LOCK);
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
  if(0<t->ptr_stars_cnt<=PTR_STARS_NUM && t->type&(HTT_CLASS|HTT_FUN|HTT_INTERNAL_TYPE)) return TRUE;
  return !t->ptr_stars_cnt && (RT_I8<=t->raw_type<=RT_U64 || t->raw_type==RT_F64);
}
I64 LoopRecordBytes(CHashClass *t) {
  if(!t || t->ptr_stars_cnt || !(t->type&HTT_CLASS) || t->raw_type!=RT_PTR)
    return 0;
  if(0<t->size<=65536) return t->size;
  return 0;
}
I64 LoopFrameScalarBytes(CIRNode *node) {
  if(node->type!=HC_C_BASE_PTR || node->local_id || node->ic_dim ||
     !LoopDataType(node->ic_class)) return 0;
  if(node->ic_class->ptr_stars_cnt) return 8;
  return node->ic_class->size;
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
       m->flags&(MLF_DFT_AVAILABLE|MLF_DOT_DOT_DOT|MLF_LASTCLASS|MLF_FIRSTSIZE))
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
    if(m->dim.next || LoopRecordBytes(m->member_class)) {
      if((!LoopDataType(m->member_class) && !LoopRecordBytes(m->member_class)) ||
         m->member_class->ptr_stars_cnt || m->offset>=0 || m->flags&MLF_STATIC)
        LexExcept(cc,"Expected a fixed array or record in the local frame");
    } else if(!LoopDataType(m->member_class) ||
              (!m->cir_local_id && (m->offset>=0 || m->flags&MLF_STATIC)))
      LexExcept(cc,"Only typed word locals or fixed arrays in the JVM profile");
  }
  return f->str;
}
I64 LoopSignature(CCmpCtrl *cc,I64 field) {
  CMemberLst *m;
  if(field>=16) {
    // 16..31: parameter type, 32..47: default flags, 48..63: raw default.
    I64 n=field&15;
    m=cc->htc.fun->member_lst_and_root;
    for(;n && m;n--) m=m->next;
    if(m && field>=48) return m->dft_val;
    if(m && field>=32) return m->flags&(MLF_DFT_AVAILABLE|MLF_FIRSTSIZE|MLF_LASTCLASS);
    if(m) return m->member_class;
    return 0;
  }
  if(field==3) return RT_F64;
  if(!field) return cc->htc.fun->arg_cnt;
  if(field==4) {
    for(m=cc->htc.fun->member_lst_and_root;m;m=m->next)
      if(m->dim.next || (m->offset<0 && !m->cir_local_id &&
                         (LoopRecordBytes(m->member_class) || LoopDataType(m->member_class))))
        return -cc->htc.fun->size;
    return 0;
  }
  if(field==1) return cc->htc.fun->member_cnt;
  if(field==6) return cc->htc.fun->return_class;
  if(field==7) return cc->htc.fun->flags&(1<<Ff_DOT_DOT_DOT);
  if(field==5) return cc->htc.fun->return_class==cmp.internal_types[RT_U0-RT_I0];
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
  case 20: return IC_AND_AND;
  case 21: return IC_OR_OR;
  case 22: return IC_XOR_XOR;
  case 23: return IC_DIV_EQU;
  case 24: return IC_STR_CONST;
  case 25: return IC_AND_EQU;
  case 26: return IC_OR_EQU;
  case 27: return IC_XOR_EQU;
  case 28: return IC_SHL_EQU;
  case 29: return IC_SHR_EQU;
  case 30: return IC_MOD_EQU;
  case 31: return IC_TO_BOOL;
  case 32: return IC_COMMA;
  case 33: return IC_VARGS;
  case 34: return IC_SWITCH;
  case 35: return IC_NOBOUND_SWITCH;
  case 36: return IC_SUB_CALL;
  case 37: return IC_SUB_RET;
  }
  return -1;
}
I64 LoopData(CCmpCtrl *cc,I64 i,I64 key) {
  CIRNode *node=cc->ir->node[cc->ir->order[i]],*arg;
  I64 ordinal,arity;
#ifdef JVM_SOURCE_FILES
  if (key==20 || key==21 || key>=50 && node->type!=IC_VARGS) {
    if(node->type!=IC_SWITCH && node->type!=IC_NOBOUND_SWITCH) return 0;
    CCodeMisc *jump=node->ic_data;
    if(!jump || !(jump->flags&CMF_SWITCH_RANGES) || !jump->jmp_table) return -1;
    I64 *ranges=jump->jmp_table;
    if(key==20) return *ranges;
    if(key==21) return jump->dft;
    if(key-50>=3*(*ranges)) return 0;
    return ranges[1+key-50];
  }
#endif
  // IC_VARGS carries up to 127 live word operands. Its high argument keys
  // are disjoint from switch range metadata by node type.
  if(31<=key<49 || node->type==IC_VARGS && 49<=key<159) {
    // Includes synthetic RET operands and all call slots, even where the
    // producer has not yet populated cached arg1/arg2 links.
    switch(intermediate_code_table[node->type].arg_cnt) {
      case IS_0_ARG: arity=0; break;
      case IS_1_ARG: arity=1; break;
      case IS_2_ARG: arity=2; break;
      case IS_V_ARG: arity=node->ic_data; break;
      default: arity=0;
    }
    if(key==31) return arity;
    ordinal=key-32;
    if(ordinal>=arity) return 0;
    arg=cc->ir->node[node->next];
    while(ordinal-- && arg && arg->idx) arg=ICNext(cc,arg);
    if(arg) return arg->idx;
    return 0;
  }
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
    if(!CirArg1Cls(cc,node) || !CirArg1Cls(cc,node)->ptr_stars_cnt) {
      arg=cc->ir->node[node->arg1];
      // For p->member->first, the first DEREF may be a word load,
      // not a pointer type. The second dereference still goes through
      // checked guest memory, never a native address.
      if(!arg->ic_dim && arg->length!=JVM_GLOBAL_LITERAL &&
         arg->length!=CIR_ADDR_FIELD && arg->length!=CIR_ADDR_SCALE &&
         !(arg->type==IC_DEREF && arg->ic_class==cmp.internal_types[RT_I64-RT_I0])) {
        // For a field at byte zero, PrsMembers omits the ADD entirely.
        if(arg->type!=IC_ADDR || !arg->arg1) return 0;
        arg=cc->ir->node[arg->arg1];
        if(arg->type!=HC_C_BASE_PTR || (!arg->local_id && !LoopRecordBytes(arg->ic_class) &&
                                        !LoopFrameScalarBytes(arg))) return 0;
      }
    }
    if(node->ic_class && node->ic_class->type&HTT_FUN) return 8;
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
  case 14: if(node->type==IC_STR_CONST) return node->ic_data(CCodeMisc*)->str; return 0;
  case 15: if(node->type==IC_STR_CONST) return node->ic_data(CCodeMisc*)->st_len; return 0;
  case 16: if(node->type==HC_C_BASE_PTR) return LoopRecordBytes(node->ic_class); return 0;
  case 17: return node->length==CIR_ADDR_FIELD;
  case 18: return LoopFrameScalarBytes(node);
  case 22: return node->ic_flags&ICF_PUSH_CMP;
  case 23: return node->ic_flags&ICF_LOCK;
  case 19:
    if(node->type!=IC_DEREF || !node->ic_class ||
       !(node->ic_class->type&HTT_FUN) || node->ic_class->ptr_stars_cnt)
      return FALSE;
    // Dereferencing an already-loaded function pointer is a code designator,
    // not another memory access. A field's address still needs one load.
    arg=cc->ir->node[node->arg1];
    return arg && arg->ic_class && (arg->ic_class->type&HTT_FUN);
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
