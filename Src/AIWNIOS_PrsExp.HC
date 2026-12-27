extern class CBitSet;

U0 CirInsAfter(CCmpCtrl *cc,CIRNode *after,CIRNode *node) {
  CIRArray *a=cc->ir;
  I64 ai=after->idx,ni=node->idx,nx=a->node[ai]->next;
  a->node[ni]->prev=ai;
  a->node[ni]->next=nx;
  a->node[ai]->next=ni;
  a->node[nx]->prev=ni;
  // order[] is rebuilt in one O(N) pass by CirOrderRebuild before Compile(),
  // avoiding O(N^2) CirOrderInsert shifts during parsing.
}

U0 CirInsBefore(CCmpCtrl *cc,CIRNode *succ,CIRNode *node) {
  //Physically before `succ` == executes after `succ`.  Inserting after succ's
  //physical predecessor lands the node at succ->order_pos+1.
  CirInsAfter(cc,cc->ir->node[succ->prev],node);
}

U0 CirRem(CCmpCtrl *cc,CIRNode *node) {
  CIRArray *a=cc->ir;
  I64 i=node->idx,p=a->node[i]->prev,nx=a->node[i]->next;
  a->node[p]->next=nx;
  a->node[nx]->prev=p;
  node->order_pos=-1;
}

U0 CirFreeAll(CCmpCtrl *cc) {
  CIRArray *a=cc->ir;
  I64 i;
  if(!a)
    return;
  for(i=0;i<a->nchunk;i++)
    Free(a->chunk[i]);
  Free(a->chunk);
  Free(a->node);
  Free(a->arg1_cls);
  Free(a->arg2_cls);
  if(a->order)
    Free(a->order);
  Free(a);
  cc->ir=NULL;
}

//Parse-stack helpers.  The stacks store node indices (0 == no node).
U0 CirPush2(CCmpCtrl *cc,CIRNode *n) {
  I64 idx=0;
  if(n) idx=n->idx;
  PrsPush2(cc->ps,idx);
}

U0 CirPush3(CCmpCtrl *cc,CIRNode *n) {
  I64 idx=0;
  if(n) idx=n->idx;
  PrsPush3(cc->ps,idx);
}

CIRNode *CirPop2(CCmpCtrl *cc) {
  I64 idx=PrsPop2(cc->ps);
  if(!idx)
    return NULL;
  return cc->ir->node[idx];
}

//Thin compatibility wrappers: nodes come from the flat CirNew arena and the
//whole array is released by CirFreeAll when the CCmpCtrl dies.
CIRNode *RpnAlloc(CCmpCtrl *cc) {
  return CirNew(cc);
}

// Allocator for the I64-immediate nodes that pointer arithmetic emits.  Keeps
// the lock flag and type initialization in one place.
CIRNode *NewImmI64(CCmpCtrl *cc,I64 val,CHashClass *cls) {
  CIRNode *n=RpnAlloc(cc);
  if(cc->lock_cnt) n->ic_flags|=ICF_LOCK;
  n->type=IC_IMM_I64;
  n->imm_i64=val;
  n->ic_class=cls;
  return n;
}

// Variant whose class is assigned by the caller (pointer-scale immediates).
CIRNode *NewImmI64Raw(CCmpCtrl *cc,I64 val) {
  CIRNode *n=RpnAlloc(cc);
  if(cc->lock_cnt) n->ic_flags|=ICF_LOCK;
  n->type=IC_IMM_I64;
  n->imm_i64=val;
  return n;
}

U0 RpnArenaFreeAll(CCmpCtrl *cc) {
  CirFreeAll(cc);
}

CIRNode *CirAddScopeNode(CCmpCtrl *cc,I64 op,I64 sflags,I64 arg1_idx,
                         I64 raw_ty,CHashClass *cls,CArrayDim *dim) {
  CIRNode *n=CirNew(cc);
  n->type=op;
  n->ic_flags=sflags;
  n->arg1=arg1_idx;
  n->raw=raw_ty;
  n->ic_class=cls;
  n->ic_dim=dim;
  n->ic_line=cc->lex_include_stk->line_num;
  CirInsAfter(cc,cc->coc.coc_ir_head,n);
  return n;
}

I64 CirNodeRawType(CIRNode *n,CHashClass *cls) {
  I64 rt;
  if (cls && (cls->ptr_stars_cnt || n->ic_dim)) return RT_PTR;
  if (cls) {
    rt=OptClassFwd(cls)->raw_type;
    if (rt==RT_F64) return RT_F64;
    if (rt==RT_U64) return RT_U64;
    return RT_I64;
  }
  if (n && n->raw==RT_F64) return RT_F64;
  return RT_I64;
}

Bool IsPtrNode(CIRNode *rpn) {
  return rpn->ic_class->ptr_stars_cnt||rpn->ic_dim;
}

U0 RPNDel(CCmpCtrl *cc,CIRNode *rpn) {
  CirRem(cc,rpn);
  //Node is arena-owned via CirNew: never Free individual nodes.
  //The whole array is released by CirFreeAll when the CCmpCtrl dies.
}
//This accounts for CHashClass/CHashFun
CHashClass *DerefType(CHashClass *cls) {
  if(!cls->ptr_stars_cnt) return cmp.internal_types[RT_I64-RT_I0];
  if(cls->type&HTT_FUN)
    return cls(CHashFun*)-1;
  return cls-1;
}
CHashClass *AddrOfType(CHashClass *cls) {
  if(cls->type&HTT_FUN)
    return cls(CHashFun*)+1;
  return cls+1;
}
I64 RPNPtrWidth(CIRNode *r) {
  I64 mul=1;
  if(r->ic_dim)
    mul=r->ic_dim->total_cnt;
  if(r->ic_class->type&HTT_CLASS&&r->ic_class->ptr_stars_cnt)
    return mul*DerefType(r->ic_class)->size;
  //Is a function pointer???
  return 1*mul;
}
CHashClass *AssignRawTypeToNode(CCmpCtrl *cc,CIRNode *r) {
  CHashClass *cls;
  I64 rt1,rt2;
  if(r->ic_class)
    return r->ic_class;
  switch(r->type) {
    break;case IC_IMM_I64: return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_IMM_F64: return r->ic_class=cmp.internal_types[RT_F64-RT_I0];
    break;case IC_STR_CONST: return r->ic_class=cmp.internal_types[RT_PTR-RT_I0];
    break;case IC_ADDR_IMPORT:
    if(r->glbl_var->type&HTT_FUN) {
      return r->glbl_var;
    } else if(r->glbl_var->type&HTT_GLBL_VAR) {
      if(r->glbl_var->fun_ptr) {
        return r->ic_class=cmp.internal_types[RT_PTR-RT_I0];
      }
      return r->ic_class=AddrOfType(r->glbl_var->var_class);
    }
    throw('Compiler');
    break;case IC_HEAP_GLBL:
    r->ic_dim=r->glbl_var->dim.next;
    return r->ic_class=r->glbl_var->var_class;
    break;case IC_SIZEOF:
    return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_TYPE:
    goto unimp;
    break;case IC_GET_LABEL:
    goto unimp;
    break;case IC_REG:
    goto unimp;
    break;case IC_TO_I64: return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_TO_F64: return r->ic_class=cmp.internal_types[RT_F64-RT_I0];
    break;case IC_TO_BOOL: return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_TOUPPER: return r->ic_class=cmp.internal_types[RT_U8-RT_I0];
    break;case IC_HOLYC_TYPECAST: return r->ic_class;
    break;case IC_COMMA:
    r->ic_dim=cc->ir->node[r->next]->ic_dim;
    return r->ic_class=AssignRawTypeToNode(cc,cc->ir->node[r->next]);
    break;case IC_ADDR:
    //Address of array reduces to itself
    if(cc->ir->node[r->arg1]->ic_dim) {
      r->ic_class=CirArg1Cls(cc,r);
      r->ic_dim=cc->ir->node[r->arg1]->ic_dim;
      return CirArg1Cls(cc,r);
    }
    return r->ic_class=AddrOfType(AssignRawTypeToNode(cc,cc->ir->node[r->next]));
    break;case IC_COM: //bitwiase COMMPLEMENT
    r->ic_class=AssignRawTypeToNode(cc,cc->ir->node[r->next]);
    r->ic_dim=cc->ir->node[r->next]->ic_dim;
    return r->ic_class;
    break;case IC_NOT:
    return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_UNARY_MINUS:
    r->ic_class=AssignRawTypeToNode(cc,cc->ir->node[r->next]);
    r->ic_dim=cc->ir->node[r->next]->ic_dim;
    return r->ic_class;
    break;case IC_DEREF:
deref:
    r->ic_class=CirArg1Cls(cc,r);
    r->ic_dim=cc->ir->node[r->arg1]->ic_dim;
    if(r->ic_dim)
      r->ic_dim=r->ic_dim->next;
    else
      r->ic_class=DerefType(r->ic_class);
    return r->ic_class;
    break;case IC_DEREF_PP: goto deref;
    break;case IC__PP:
    return r->ic_class=CirArg1Cls(cc,r);
    break;case IC__MM:
    return r->ic_class=CirArg1Cls(cc,r);
    break;case IC_PP_:
    return r->ic_class=CirArg1Cls(cc,r);
    break;case IC_MM_:
    return r->ic_class=CirArg1Cls(cc,r);
    break;case IC_SHL:
binop:
    switch(r->type) {
      break;case IC_SUB:
      rt1=CirArg1Cls(cc,r)->raw_type;
      rt2=CirArg2Cls(cc,r)->raw_type;
      if(IsPtrNode(cc->ir->node[r->arg1])&&IsPtrNode(cc->ir->node[r->arg2]))
        return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
      default:
binop_dft:
      rt1=CirArg1Cls(cc,r)->raw_type;
      rt2=CirArg2Cls(cc,r)->raw_type;  
      if(rt1>rt2)
        return r->ic_class=CirArg1Cls(cc,r);
      return r->ic_class=CirArg2Cls(cc,r);    
      break;case IC_ADD:
      if(cc->ir->node[r->arg1]->ic_dim)
        r->ic_dim=cc->ir->node[r->arg1]->ic_dim;
      else if(cc->ir->node[r->arg2]->ic_dim)
        r->ic_dim=cc->ir->node[r->arg2]->ic_dim;
      else if(CirArg1Cls(cc,r)->ptr_stars_cnt)
        return r->ic_class=CirArg1Cls(cc,r);
      else if(CirArg2Cls(cc,r)->ptr_stars_cnt)
        return r->ic_class=CirArg2Cls(cc,r);
      goto binop_dft;
    }
    break;
    case IC_MAX_I64:
    case IC_MIN_I64:
    case IC_FS:
    case IC_GS:
    case IC_BT:
    case IC_BTS:
    case IC_BTR:
    case IC_BTC:
    case IC_LBTS:
    case IC_LBTR:
    case IC_LBTC:
    r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;
    case IC_MAX_U64:
    case IC_MIN_U64:
    r->ic_class=cmp.internal_types[RT_U64-RT_I0];
    break;
    break;case IC_SHR:
    goto binop;
    break;case IC_SHL_CONST:
    goto binop;
    break;case IC_SHR_CONST:
    goto binop;
    break;case IC_POWER:
    case IC_SQR:
    return r->ic_class=cmp.internal_types[RT_F64-RT_I0];
    break;case IC_MUL:
    goto binop;
    break;case IC_DIV:
    goto binop;
    break;case IC_MOD:
    goto binop;
    break;case IC_AND:
    goto binop;
    break;case IC_OR:
    goto binop;
    break;case IC_XOR:
    goto binop;
    break;case IC_ADD:
    goto binop;
    break;case IC_SUB:
    goto binop;
    break;case IC_ADD_CONST:
    goto binop;
    break;case IC_SUB_CONST:
    goto binop;
    break;case IC_EQU_EQU:
    return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_NOT_EQU:
    return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_LESS:
    return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_GREATER_EQU:
    return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_GREATER:
    return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_LESS_EQU:
    return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_PUSH_CMP: //???
unimp:
    throw('Compiler');
    break;case IC_AND_AND:
    return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_OR_OR:
    return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_XOR_XOR:
    return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    break;case IC_ASSIGN:
assign:
    if(cc->ir->node[r->arg1]->ic_dim) {
      r->ic_dim=cc->ir->node[r->arg1]->ic_dim;
      return r->ic_class=CirArg1Cls(cc,r);
    }
    if(CirArg1Cls(cc,r)->raw_type<RT_I64)
      return r->ic_class=cmp.internal_types[RT_I64-RT_I0];
    return r->ic_class=CirArg1Cls(cc,r);
    break;case IC_ASSIGN_PP:
    goto assign;
    break;case IC_ASSIGN_MM:
    goto assign;
    break;case IC_SHL_EQU:
    goto assign;
    break;case IC_SHR_EQU:
    goto assign;
    break;case IC_MUL_EQU:
    goto assign;
    break;case IC_DIV_EQU:
    goto assign;
    break;case IC_MOD_EQU:
    goto assign;
    break;case IC_AND_EQU:
    goto assign;
    break;case IC_OR_EQU:
    goto assign;
    break;case IC_XOR_EQU:
    goto assign;
    break;case IC_ADD_EQU:
    goto assign;
    break;case IC_SUB_EQU:
    goto assign;
    //TODO actually do something
    break;default: 
    return r->ic_class=cmp.internal_types[RT_U0-RT_I0];
  }
}

U0 PrsOffsetOf(CCmpCtrl *cc)
{
  CHashClass *tmpc;
  CMemberLst *tmpm;
  CIRNode *rpn;
  I64 i;
  if (cc->token!=TK_IDENT)
    LexExcept(cc,"Invalid class at ");
  if (tmpm=cc->local_var_entry)
    tmpc=tmpm->member_class;
  else {
    tmpc=cc->hash_entry;
    if (!tmpc || !(tmpc->type & (HTT_CLASS|HTT_GLBL_VAR)))
      LexExcept(cc,"Invalid class at ");
    else if (tmpc->type & HTT_GLBL_VAR)
      tmpc=tmpc(CHashGlblVar *)->var_class;
  }
  if (Lex(cc)!='.')
    LexExcept(cc,"Expecting '.' at ");
  i=0;
  do {
    if (Lex(cc)!=TK_IDENT || !(tmpm=MemberFind(cc->cur_str,tmpc)))
      LexExcept(cc,"Invalid member at ");
    else if (cc->local_var_entry)
      cc->local_var_entry->use_cnt--;
    i+=tmpm->offset;
    tmpc=tmpm->member_class;
  } while (Lex(cc)=='.');
  RPNAddNew(
    cc,
    IC_IMM_I64,
    i,
    cmp.internal_types[RT_I64-RT_I0]
  );
}
U0 PrsSizeOf(CCmpCtrl *cc)
{
  CIRNode *rpn;
  CHashClass *tmpc;
  CMemberLst *tmpm;
  CDbgInfo *dbg_info;
  I64 i;
  if (cc->token!=TK_IDENT)
    LexExcept(cc,"Invalid class at ");
  if (tmpm=cc->local_var_entry) {
    tmpc=tmpm->member_class;
    i=tmpc->size*tmpm->dim.total_cnt;
    if (Lex(cc)=='.')
      goto pu_sizeof_member;
  } else {
    if (!(tmpc=cc->hash_entry) || !(tmpc->type &
	  (HTT_CLASS|HTT_INTERNAL_TYPE|HTT_GLBL_VAR|
	  HTT_FUN|HTT_EXPORT_SYS_SYM)))
      LexExcept(cc,"Invalid class at ");
    if (tmpc->type&(HTT_FUN|HTT_EXPORT_SYS_SYM)) {
      if (!(dbg_info=tmpc(CHashFun *)->dbg_info))
	LexExcept(cc,"Size not defined at ");
      i=dbg_info->body[dbg_info->max_line+1-dbg_info->min_line]
	    -dbg_info->body[0];
      Lex(cc);
    } else {
      i=tmpc->size;
      while (Lex(cc)=='.') {
pu_sizeof_member:
	if (!(tmpc->type & (HTT_CLASS|HTT_GLBL_VAR)))
	  LexExcept(cc,"Invalid class at ");
	else if (tmpc->type & HTT_GLBL_VAR)
	  tmpc=tmpc(CHashGlblVar *)->var_class;
	if (Lex(cc)!=TK_IDENT || !(tmpm=MemberFind(cc->cur_str,tmpc)))
	  LexExcept(cc,"Invalid member at ");
	else if (cc->local_var_entry)
	  cc->local_var_entry->use_cnt--;
	tmpc=tmpm->member_class;
//Probably others like this:
	//#assert offset(CHashClass.size)==offset(CHashGlblVar.size)
	i=tmpc->size*tmpm->dim.total_cnt;
      }
    }
  }
  if (cc->token=='*') {
    while (Lex(cc)=='*');
    i=sizeof(U8 *);
  }
  RPNAddNew(
    cc,
    IC_IMM_I64,
    i,
    cmp.internal_types[RT_I64-RT_I0],
  );
}
extern CIRNode *DumpRPN(CCmpCtrl *cc,CIRNode *rpn,I64 indent=0);
CIRNode *ICNext(CCmpCtrl *cc,CIRNode *rpn) {
  CIRNode *next=cc->ir->node[rpn->next];
  I64 cnt;
  switch(intermediate_code_table[rpn->type].arg_cnt) {
    case IS_V_ARG:
    cnt=rpn->ic_data;
    while(cnt--)
      next=ICNext(cc,next);
    break;
    case IS_2_ARG:
      next=ICNext(cc,next);
      next=ICNext(cc,next);
    break;
    case IS_1_ARG:
      next=ICNext(cc,next);
    break;
    case IS_0_ARG:
  }
  return next;
}
static I64 aiwn_static_cnt=0;
// AOT inline-asm blobs registered at emission time.
CAiwniosAOTBlob **aiwn_asm_blobs;
I64 aiwn_asm_blobs_n,aiwn_asm_blobs_cap;
U0 AiwnAsmBlobAdd(CAiwniosAOTBlob *b) {
  if(aiwn_asm_blobs_n==aiwn_asm_blobs_cap) {
    I64 nc=16;
    if(aiwn_asm_blobs_cap)
      nc=aiwn_asm_blobs_cap*2;
    CAiwniosAOTBlob **nb=MAlloc(nc*sizeof(CAiwniosAOTBlob *));
    if(aiwn_asm_blobs_n)
      MemCpy(nb,aiwn_asm_blobs,aiwn_asm_blobs_n*sizeof(CAiwniosAOTBlob *));
    if(aiwn_asm_blobs)
      Free(aiwn_asm_blobs);
    aiwn_asm_blobs=nb;
    aiwn_asm_blobs_cap=nc;
  }
  aiwn_asm_blobs[aiwn_asm_blobs_n]=b;
  aiwn_asm_blobs_n=aiwn_asm_blobs_n+1;
}
// Emit IC_ADDR_IMPORT in the C backend's final shape.  The name is resolved
// now, at the emission site: defined symbols become an immediate, imported /
// external / AOT symbols become an IC_RELOC whose CCodeMisc is the relocation
// slot itself.  AOT-local calls keep CMF_SHORT_ADDR and are finalized by
// AiwniosMakeShortJmps into IC_SHORT_ADDR.
U0 AiwnAddrImportFinish(CCmpCtrl *cc,CIRNode *n) {
  CCodeMisc *hm=n->ic_data;
  CHash *h;
  CHashGlblVar *gv;
  CHashFun *fn;
  I64 addr;
  if(!hm||!hm->h)
    return;
  if(hm->flags&CMF_SHORT_ADDR)
    return;
  h=hm->h;
  // Relocation records don't use hi as a jump-table bound. Carry the
  // bound compiler symbol for the optional module capture.
  if(cc->flags&CCF_JVM_MODULE)
    hm->hi=h;
  if(h->type&HTT_GLBL_VAR) {
    gv=h;
    if((gv->flags&GVF_EXTERN)||(cc->flags&CCF_AOT_COMPILE))
      goto mk_reloc;
    addr=gv->data_addr;
  } else if(h->type&HTT_FUN) {
    fn=h;
    if((fn->flags&(1<<Cf_EXTERN))||(cc->flags&CCF_AOT_COMPILE))
      goto mk_reloc;
#ifdef TARGET_WASM
    if(!StrCmp(h->str,"AIWNIOS_SetJmp") ||
       !StrCmp(h->str,"AIWNIOS_LongJmp") ||
       !StrCmp(h->str,"TaskContextSetRIP"))
      goto mk_reloc;
#endif
    addr=fn->exe_addr;
  } else if(h->type&HTT_EXPORT_SYS_SYM) {
    //a resolved image export already holds its final address (a WASM
    //table index in RUN mode).  Ordinary identifier expressions use it
    //directly; string statements must do the same.  A named reloc slot here
    //would be an import created after image load, which nothing resolves.
    //Keep AOT and unresolved exports on the by-name relocation path.
    if(!(cc->flags&CCF_AOT_COMPILE) && !(h->type&HTF_UNRESOLVED) &&
       h(CHashExport*)->val) {
      addr=h(CHashExport*)->val;
      n->type=IC_IMM_I64;
      n->imm_i64=addr;
      return;
    }
    goto mk_reloc;
  } else if(!(h->type&HTF_RESOLVE))
    goto mk_reloc;
  else
    addr=h(CHashExport*)->val;
  n->type=IC_IMM_I64;
  n->imm_i64=addr;
  return;
mk_reloc:
  hm->type=CMT_HASH_ENTRY; // C contract: CMT_RELOC_U64
  hm->str=StrNew(h->str);  // owned by this misc; COCDel frees it
  hm->addr=NULL;           // CL_FinalizeRelocEx treats INVALID_PTR as "set"
  hm->patch_addr=&hm->addr;
  n->type=HC_C_RELOC;
}
//
// add_to_prs_stk will also not assign the tree args
//
#ifdef TARGET_BIG_ENDIAN
U0 BeTagScalarAddr(CIRNode *dst,CHashClass *cls) {
  if(cls&&!cls->ptr_stars_cnt) {
    I64 rt=OptClassFwd(cls)->raw_type;
    if(RT_I16<=rt<=RT_U64) {
      I64 tag=0;
      if(cls->size==2) tag=1;
      else if(cls->size==4) tag=2;
      else if(cls->size==8) tag=3;
      if(tag)
        dst->ic_flags=(dst->ic_flags&~0x00600000)|(tag<<21);
    }
  }
}
#endif
U0 RPNAdd(CCmpCtrl *cc,CIRNode *rpn,Bool add_to_prs_stk=TRUE) {
  CIRNode *rpn2,*a,*b,*rpn3;
  I64 width;
  CHashClass *ic_class;
  CHashFun *powh;
  Bool divide=FALSE;
  if(!(cc->lex_include_stk->flags&LFSF_DEFINE))
    rpn->ic_line=cc->lex_include_stk->line_num;
  CirInsAfter(cc,cc->coc.coc_ir_head,rpn);
  if(add_to_prs_stk) {
    switch(intermediate_code_table[rpn->type].arg_cnt) {
        break;case IS_V_ARG:
        width=rpn->ic_data;
        while(width--) {
	  if(!PrsPop3(cc->ps))
	    LexExcept(cc,"Unexpected end of expression at ");
        }
        break;case IS_2_ARG:
        rpn->arg2=PrsPop3(cc->ps);
        rpn->arg1=PrsPop3(cc->ps);
	if(!rpn->arg1||!rpn->arg2)
	  LexExcept(cc,"Unexpected end of expression at ");
        CirSetArg2Cls(cc,rpn,cc->ir->node[rpn->arg2]->ic_class);
        CirSetArg1Cls(cc,rpn,cc->ir->node[rpn->arg1]->ic_class);
        break;case IS_1_ARG:
        rpn->arg1=PrsPop3(cc->ps);
	if(!rpn->arg1)
	  LexExcept(cc,"Unexpected end of expression at ");
        CirSetArg1Cls(cc,rpn,cc->ir->node[rpn->arg1]->ic_class);
        break;case IS_0_ARG:
    }
    switch(rpn->type) {
        break;case IC_POWER:
	a=ICNext(cc,rpn);
	if(CirArg1Cls(cc,rpn)->raw_type!=RT_F64) {
	  b=RpnAlloc(cc);
	  if(cc->lock_cnt) b->ic_flags|=ICF_LOCK;
	  b->type=IC_TO_F64;
	  b->ic_class=cmp.internal_types[RT_F64-RT_I0];
	  CirInsBefore(cc,cc->ir->node[rpn->arg1],b);
	  rpn->arg1=b->idx;
	  CirSetArg1Cls(cc,rpn,cmp.internal_types[RT_F64-RT_I0]);
	}
	if(CirArg2Cls(cc,rpn)->raw_type!=RT_F64) {
	  b=RpnAlloc(cc);
	  if(cc->lock_cnt) b->ic_flags|=ICF_LOCK;
	  b->type=IC_TO_F64;
	  b->ic_class=cmp.internal_types[RT_F64-RT_I0];
	  CirInsBefore(cc,cc->ir->node[rpn->arg2],b);
	  rpn->arg2=b->idx;
	  CirSetArg2Cls(cc,rpn,cmp.internal_types[RT_F64-RT_I0]);
	}
        rpn->type=IC_CALL_INDIRECT;
        rpn->ic_data=3;
        // This rewrite bypasses RPNAddNew. Keep the same ABI: two
        // operands in length, plus the callee in the HolyC count.
        rpn->length=2;
        powh=HashFind("Pow",cc->htc.hash_table_lst,HTT_FUN);
	if(!powh)
	  throw('Compiler');
        if(cc->flags&CCF_AOT_COMPILE||(powh->flags&(1<<Cf_EXTERN))) {
	  b=RpnAlloc(cc);
	  if(cc->lock_cnt) b->ic_flags|=ICF_LOCK;
	  b->type=IC_ADDR_IMPORT;
	  b->ic_data=CodeMiscHashNew(cc,powh);
	  b->ic_class=powh;
	  AiwnAddrImportFinish(cc,b);
        } else {
	  b=RpnAlloc(cc);
	  if(cc->lock_cnt) b->ic_flags|=ICF_LOCK;
	  b->type=IC_IMM_I64;
	  b->ic_data=powh->exe_addr;
	  b->ic_class=powh;
          if(!(powh->type&HTF_IMPORT))
            b->length=0x4B43414C; // KCAL, as for an explicit Pow(x,y)
        }
        CirInsBefore(cc,a,b);
	rpn->ic_class=powh->return_class;
        break;case IC_PP_:
      case IC_MM_:
      case IC__PP:
      case IC__MM:
        a=cc->ir->node[rpn->arg1];
        if(a->ic_dim||a->ic_class->ptr_stars_cnt) {
	  rpn->ic_data=RPNPtrWidth(a);
        } else
	  rpn->ic_data=1;
        break;case IC_DEREF:
//
      //Dereferencing an array of an array does nothing.
      // Arrays are flat so we only take off a dim,derefence the pointer
      // I64i arr[2][2]={{1,2},{3,4}};
      //   is
      // [1,2,3,4]
      //
        a=cc->ir->node[rpn->arg1];
        if(a->ic_dim)
	  if(a->ic_dim->next) {
	    a->ic_dim=a->ic_dim->next;
	    RPNDel(cc,rpn);
	    CirPush3(cc,a); //Put back on the stack
	    return;
	  }
//Can't "Derefence" a function pointer,it is symbolic
        if(a->ic_class->ptr_stars_cnt==1&&(a->ic_class->type&HTT_FUN)) {
	  a->ic_class=DerefType(a->ic_class);
	  RPNDel(cc,rpn);
	  CirPush3(cc,a); //Put back on the stack
	  return;
        }
        break;case IC_ADDR:
//Address of dereference does nothing.
      //&*a;
        if(cc->ir->node[rpn->arg1]->type==IC_DEREF) {
//rpn=='&'
	  //b=='*'
	  //a=='var'
	  b=cc->ir->node[rpn->arg1];
	  a=cc->ir->node[b->arg1];
	  RPNDel(cc,rpn);
	  CirPush3(cc,a); //Put back on the stack
	  if(b->ic_dim) {
	    a->ic_class=b->ic_class;
	    a->ic_dim=b->ic_dim;
	  } else {
#ifdef TARGET_BIG_ENDIAN
	    BeTagScalarAddr(a,b->ic_class);
#endif
	    a->ic_dim=NULL;
	    a->ic_class=AddrOfType(b->ic_class);
	  }
	  RPNDel(cc,b);
	  return;
        }
        if(cc->htc.fun)
          Bts(&cc->htc.fun->flags,Cf_FRAME_ADDR_TAKEN);
        break;case IC_SUB:
        a=cc->ir->node[rpn->arg1];
        b=cc->ir->node[rpn->arg2];
        if(IsPtrNode(a)) {
	  width=RPNPtrWidth(a);
	  rpn2=NewImmI64(cc,width,cmp.internal_types[RT_I64-RT_I0]);
	  if(IsPtrNode(b)) {
	    divide=TRUE;
	  } else {
//Use a's class for rpn
	    rpn->ic_class=a->ic_class;          
mul:
	    rpn3=RpnAlloc(cc);
	    if(cc->lock_cnt) rpn3->ic_flags|=ICF_LOCK;
	    rpn3->type=IC_MUL;
	    rpn3->length=CIR_ADDR_SCALE;
	    rpn3->ic_class=cmp.internal_types[RT_I64-RT_I0];
	    rpn3->arg2=rpn2->idx;
	    CirSetArg1Cls(cc,rpn3,cmp.internal_types[RT_I64-RT_I0]);
	    CirSetArg2Cls(cc,rpn3,cmp.internal_types[RT_I64-RT_I0]);
	    rpn3->arg1=b->idx;
	    rpn->arg2=rpn3->idx;
	    rpn2->ic_line=rpn->ic_line;
	    rpn3->ic_line=rpn->ic_line;
	    CirInsAfter(cc,rpn,rpn3);
	    CirInsAfter(cc,rpn3,rpn2);
	  }
        }
        break;case IC_ADD_EQU:
      case IC_SUB_EQU:
        a=cc->ir->node[rpn->arg1];
        b=cc->ir->node[rpn->arg2];
        if(a->ic_dim) {
	  width=a->ic_class->size*a->ic_dim->total_cnt;
	  rpn2=NewImmI64(cc,width,cmp.internal_types[RT_I64-RT_I0]);
	  rpn->ic_dim=a->ic_dim;
//Use a's class for rpn
	  rpn->ic_class=a->ic_class;
	  goto mul;
        } else if(IsPtrNode(a)) {
	  width=RPNPtrWidth(a);
	  rpn2=NewImmI64Raw(cc,width);
//Use a's class for rpn
	  rpn->ic_class=a->ic_class;
	  goto mul;    
        }
        break;case IC_ADD:
        a=cc->ir->node[rpn->arg1];
        b=cc->ir->node[rpn->arg2];
#ifdef TARGET_X86
#define AIWN_AOT_IMPORT_FOLD 1
#endif
#ifdef TARGET_RISCV
#define AIWN_AOT_IMPORT_FOLD 1
#endif
#ifdef AIWN_AOT_IMPORT_FOLD
        //I will implement this later for ARM64
        if(cc->flags&CCF_AOT_COMPILE) {
	  if(a->type==IC_ADDR_IMPORT&&b->type==IC_IMM_I64) {
	    width=1;
	    if(a->ic_dim)
	      width=a->ic_class->size*a->ic_dim->total_cnt;
	    else if(IsPtrNode(a))
	      width=RPNPtrWidth(a);
	    a->ic_data(CCodeMisc*)->offset+=b->imm_i64*width;
	    RPNDel(cc,rpn);
	    RPNDel(cc,b);
	    CirPush3(cc,a); //Put back on the stack
	    return;
	  }
	  if(b->type==IC_ADDR_IMPORT&&a->type==IC_IMM_I64) {
	    width=1;
	    if(b->ic_dim)
	      width=b->ic_class->size*b->ic_dim->total_cnt;
	    else if(IsPtrNode(b))
	      width=RPNPtrWidth(b);
	    b->ic_data(CCodeMisc*)->offset+=a->imm_i64*width;
	    RPNDel(cc,rpn);
	    RPNDel(cc,a);
	    CirPush3(cc,b); //Put back on the stack
	    return;
	  }
        }
#endif
        if(a->ic_dim) {
	  width=a->ic_class->size*a->ic_dim->total_cnt;
	  rpn2=NewImmI64(cc,width,cmp.internal_types[RT_I64-RT_I0]);
	  rpn->ic_dim=a->ic_dim;
//Use a's class for rpn
	  rpn->ic_class=a->ic_class;
	  goto mul;
        } else if(IsPtrNode(a)) {
	  width=RPNPtrWidth(a);
	  rpn2=NewImmI64Raw(cc,width);
//Use a's class for rpn
	  rpn->ic_class=a->ic_class;
	  goto mul;    
        }
        if(b->ic_dim) {
	  width=b->ic_class->size*b->ic_dim->total_cnt;
	  rpn2=NewImmI64(cc,width,cmp.internal_types[RT_PTR-RT_I0]);
	  rpn->ic_dim=b->ic_dim;
	  rpn->ic_class=b->ic_class;
mul2:
	  rpn3=RpnAlloc(cc);
	  if(cc->lock_cnt) rpn3->ic_flags|=ICF_LOCK;
	  rpn3->type=IC_MUL;
	  rpn3->length=CIR_ADDR_SCALE;
	  rpn3->ic_class=cmp.internal_types[RT_I64-RT_I0];
	  rpn3->arg2=rpn2->idx;
	  CirSetArg1Cls(cc,rpn3,cmp.internal_types[RT_I64-RT_I0]);
	  CirSetArg2Cls(cc,rpn3,cmp.internal_types[RT_I64-RT_I0]);
	  rpn3->arg1=a->idx;
	  rpn->arg1=rpn3->idx;
	  rpn3->ic_line=rpn->ic_line;
	  CirInsBefore(cc,a,rpn3);
	  CirInsAfter(cc,rpn3,rpn2);
        } else if(IsPtrNode(b)) {
	  width=RPNPtrWidth(b);
	  rpn2=NewImmI64Raw(cc,width);
//Use b's class for rpn
	  rpn->ic_class=b->ic_class;
	  goto mul2;    
        }
    } 
  }
  if(add_to_prs_stk) {
    CirPush3(cc,rpn);
  }
  if(!rpn->ic_class)
    AssignRawTypeToNode(cc,rpn);
  //emit the C backend's post-inc/dec opcode directly.  The parser
  //still uses IC__PP/IC__MM (with their IS_1_ARG table entries) above, so
  //rewrite only after all table-driven handling of this node is complete.
  //IC_PP_/IC_MM_ already equal HC_C_PRE_INC/HC_C_PRE_DEC.
  if(rpn->type==IC__PP)
    rpn->type=HC_C_POST_INC;
  else if(rpn->type==IC__MM)
    rpn->type=HC_C_POST_DEC;
  //IC_HOLYC_TYPECAST already equals C's IC_ITYPECAST (68).  Only its
  //payload needs the C shape: fold a redundant cast into its operand or
  //clear the parser-only fields.
  if(rpn->type==IC_ADDR_IMPORT)
    AiwnAddrImportFinish(cc,rpn);
  // C has no address-of node for a static slot: the RELOC's value IS its
  // address.  Drop the DEREF emitted above and turn IC_ADDR into a NOP.
  if(rpn->type==IC_ADDR&&rpn->arg1) {
    CIRNode *sder=cc->ir->node[rpn->arg1],*sadd,*srel;
    if(sder&&sder->type==HC_C_BASE_PTR) {
#ifdef TARGET_BIG_ENDIAN
      if(!sder->ic_dim)
        BeTagScalarAddr(rpn,sder->ic_class);
#endif
      sder->raw=RT_PTR; // C contract: address-of a frame slot is a pointer
    }
    if(sder&&sder->type==IC_DEREF) {
      sadd=cc->ir->node[sder->arg1];
      if(sadd&&sadd->type==IC_ADD) {
	srel=cc->ir->node[sadd->arg1];
	if(srel&&srel->type==HC_C_RELOC&&srel->ic_data) {
	  CCodeMisc *hm=srel->ic_data;
	  if(hm->flags&CMF_STATIC) {
	    rpn->arg1=sadd->idx;
	    CirSetArg1Cls(cc,rpn,sadd->ic_class);
	    CirRem(cc,sder);
	    rpn->type=HC_C_NOP;
	  }
	}
      }
    }
  }
  // IC_ASM is C's IC_RAW_BYTES opcode: the node becomes IC_LABEL and a
  // separate raw-bytes node carries the blob.  The label slot is a C-layout
  // CCodeMisc owned by the HolyC code context.
  if(rpn->type==IC_ASM) {
    CAiwniosAOTBlob *blob=rpn->ic_data;
    CCodeMisc *lbl;
    CIRNode *rb;
    if(blob&&blob->data&&blob->len>0) {
      lbl=COCMiscNew(cc,CMT_LABEL);
      lbl->addr=NULL; // C contract: unset patch slot (COCMiscNew uses INVALID_PTR)
      lbl->patch_addr=&blob->final_start_addr;
      rpn->type=IC_LABEL;
      rpn->misc=lbl;
      // misc4 is HolyC-only for IC_LABEL; carry the blob to the compile-time
      // fixup census so blobs from discarded/never-compiled contexts are not
      // drained into an unrelated AOT module.
      rpn->ic_dim=blob(CArrayDim*);
      rb=CirNew(cc);
      rb->type=HC_C_RAW_BYTES;
      rb->integer=blob->data;
      rb->length=blob->len;
      rb->raw=RT_U8;
      CirInsBefore(cc,rpn,rb);
    }
  }
  if(rpn->type==IC_HOLYC_TYPECAST) {
    CHashClass *hcls=rpn->ic_class;
    I64 rt=RT_I64,ptrs=0;
    CIRNode *prev;
    if(hcls) {
      rt=hcls->raw_type;
      ptrs=hcls->ptr_stars_cnt;
    }
    prev=NULL;
    if(rpn->arg1)
      prev=cc->ir->node[rpn->arg1];
    if(prev) {
      Bool pf=FALSE,cf=FALSE;
      if(prev->ic_class&&prev->ic_class->raw_type==RT_F64)
        pf=TRUE;
      if(hcls&&hcls->raw_type==RT_F64)
        cf=TRUE;
      if(pf==cf) {
#ifdef TARGET_BIG_ENDIAN
        // On big-endian, keep narrowing integer lvalue typecasts intact so the
        // backend shifts the lvalue address by +(W - E) to the LSB lane.
        if (!pf && prev->type==IC_DEREF && prev->ic_class && hcls &&
            !prev->ic_class->ptr_stars_cnt && !hcls->ptr_stars_cnt &&
            prev->ic_class->size>hcls->size && hcls->size>0) {
          goto keep_be_lval_cast;
        }
#endif
        prev->raw=rpn->raw;
        prev->ic_class=hcls;
        rpn->type=HC_C_NOP;
        goto cast_done;
      }
    }
keep_be_lval_cast:;
    rpn->ic_class=cmp.internal_types[rt-RT_I0]+ptrs;
    rpn->imm_i64=0;
    rpn->raw=RT_I64;
    if(rpn->ic_class)
      rpn->raw=rpn->ic_class->raw_type;
    rpn->length=0;
    rpn->flags=0;
cast_done:;
  }
  if(divide) {
    RPNAdd(cc,rpn2,add_to_prs_stk);
    rpn3=RpnAlloc(cc);
    if(cc->lock_cnt) rpn3->ic_flags|=ICF_LOCK;
    rpn3->type=IC_DIV;
    rpn3->ic_class=cmp.internal_types[RT_I64-RT_I0];
    RPNAdd(cc,rpn3,add_to_prs_stk);
  }
} 
CIRNode *RPNAddNew(CCmpCtrl *cc,I64 type,I64 data=0,CHashClass *cls=NULL,Bool add_to_prs_stk=TRUE) {
  CIRNode *rpn=RpnAlloc(cc);
  if(cc->lock_cnt) rpn->ic_flags|=ICF_LOCK;
  rpn->type=type;
  rpn->ic_data=data;
  // C __IC_CALL contract (c/aiwn_lexparser.h): arity lives in `length`;
  // HolyC historically kept arity+1 in ic_data.  Emit both fields here so
  // the array handed to the backend already has final C values.
  if(type==IC_CALL_INDIRECT&&data>0)
    rpn->length=data-1;
  // __HC_ICAdd_Vargs() in c/parser.c sets .length = arity.  IC_VARGS must
  // carry the same count in `length` or the C backend reads zero, leaves the
  // vargs operand on the stack and mis-selects the varargs argc slot.
  if(type==IC_VARGS)
    rpn->length=data;
  rpn->ic_class=cls;
  RPNAdd(cc,rpn,add_to_prs_stk);
  return rpn;
}
U0 PushOpers(CCmpCtrl *cc,I64 cur_prec,Bool fin=FALSE) {
  CIRNode *rpn,*r2;
  I64 v;
  while(cc->ps->ptr>0) { //cc->ps->stk starts at 1
    v=PrsPop(cc->ps);
    rpn=CirPop2(cc); //NULL if paren
    if(PREC_NULL==v.u32[1]&&!fin) {
      //Put back on stack
      PrsPush(cc->ps,v);
      CirPush2(cc,rpn);
      break;
    } else if(cur_prec.u32[1]==PREC_NULL&&!fin) {
      //PREC_NULL is a paren,so if we have a paren,pop until will get another paren
      goto pop;
    }
    if(v.u32[1]<cur_prec.u32[1]||fin) {
pop:
      if(!rpn) LexExcept(cc,"Invalid expression at ");
      if(rpn->type==IC_ADDR) {
        //
        //Address of array does nothing in terms of SYNTAX
        // But is used internaly so we check ONLY here.
        r2=cc->ir->node[cc->coc.coc_ir_head->next];
	if(!r2->idx) LexExcept(cc,"Can't get address of nothing at ");
        if(r2->ic_dim) {
          //rpn is arena-owned (RpnAlloc): leave it for RpnArenaFreeAll.
          goto next;
        }
      } else if(rpn->type==IC_DEREF) {
         r2=cc->ir->node[cc->coc.coc_ir_head->next];
	if(!r2->idx) LexExcept(cc,"Can't get derefernce nothing at ");
      }
      // Preserve the comparison boundary while there is still a parser
      // operator stack. The postfix tree alone cannot distinguish
      // a==b==c from (a==b)==c. A closing parenthesis pops with PREC_NULL.
      if(!fin && cur_prec.u32[1]==PREC_CMP2 &&
         (v.u32[1]==PREC_CMP2 || v.u32[1]==PREC_CMP))
        rpn->ic_flags|=ICF_PUSH_CMP;
      if(rpn)
        RPNAdd(cc,rpn);
next:;
    } else if(v.u32[1]==cur_prec.u32[1]&&!(cur_prec.u32[1]&ASSOCF_RIGHT)) {
      goto pop;
    } else {
      //Put it back on the stack
      PrsPush(cc->ps,v);
      CirPush2(cc,rpn);
      break;
    }
  }
}

// firstsize folds the first actual argument's base class size, with
// pointer layers removed. It does not evaluate that argument again.
CHashClass *PushFirstSize(CCmpCtrl *cc,CHashClass *first_c,CHashClass *param) {
  I64 n;
  F64 value;
  if(!first_c) LexExcept(cc,"firstsize requires a preceding first argument at ");
  while(first_c->ptr_stars_cnt)
    first_c=DerefType(first_c);
  n=OptClassFwd(first_c)->size;
  if(param->raw_type==RT_F64) {
    value=n;
    RPNAddNew(cc,IC_IMM_F64,value(I64),cmp.internal_types[RT_F64-RT_I0]);
    return cmp.internal_types[RT_F64-RT_I0];
  }
  RPNAddNew(cc,IC_IMM_I64,n,cmp.internal_types[RT_I64-RT_I0]);
  return cmp.internal_types[RT_I64-RT_I0];
}

//start_idx is the first argument not emitted yet.
I64 ImplicitFunCall(CCmpCtrl *cc,CHashFun *fun,I64 start_idx=0,CHashClass *first_c=NULL) {
  I64 idx;
  CMemberLst *lst=fun->member_lst_and_root;
  CHashClass *last_c=cc->ir->node[cc->coc.coc_ir_head->next]->ic_class;
  CCodeMisc *cm;
  for(idx=0;idx!=fun->arg_cnt;idx++) {
    if(idx<start_idx)
      goto next;
    while(last_c->ptr_stars_cnt)
      last_c=DerefType(last_c);
    if(lst->flags&MLF_FIRSTSIZE) {
      last_c=PushFirstSize(cc,first_c,lst->member_class);
    } else if(lst->flags&MLF_LASTCLASS&&last_c) {
      cm=COCMiscNew(cc,CMT_STR_CONST);
      cc->flags|=CCF_HAS_MISC_DATA;
      cm->str=StrNew(last_c->str);
      cm->st_len=StrLen(last_c->str)+1;
      RPNAddNew(
          cc,
          IC_STR_CONST,
          cm,
          last_c=cmp.internal_types[RT_U8-RT_I0]+1
        );
    } else if(lst->flags&(MLF_DFT_AVAILABLE|MLF_STR_DFT_AVAILABLE)) {
      last_c=lst->member_class;
      if(lst->member_class->raw_type==RT_F64) {
        RPNAddNew(
          cc,
          IC_IMM_F64,
          lst->dft_val,
          cmp.internal_types[RT_F64-RT_I0]
        );
      } else {
        RPNAddNew(
          cc,
          IC_IMM_I64,
          lst->dft_val,
          cmp.internal_types[RT_I64-RT_I0]
        );
      }
    } else if(lst->flags&MLF_DOT_DOT_DOT) {
      //Do nothing ,argc/argv are implicit
    } else {
      LexExcept(cc,"Missing dft value for argument at: ");
    }
next:
    if(!idx && !start_idx) first_c=last_c;
    lst=lst->next;
  }
  return idx;
}

CCodeMisc *CodeMiscHashNew(CCmpCtrl *cc,CHash* h) {
  CCodeMisc *head=&cc->coc.coc_next_misc,*cur;
  #ifdef TARGET_X86
  //Self-patched rel32 references for symbols defined in this module.
  if(cc->flags&CCF_AOT_COMPILE) {
    if(!(h->type&HTF_IMPORT)&&!(h->type&HTT_GLBL_VAR)) {
      cur=COCMiscNew(cc,CMT_HASH_ENTRY);
      cur->flags|=CMF_SHORT_ADDR;
      cur->h=h;
      return cur;
    }
  }
  #endif
  #ifdef TARGET_RISCV
  // PC-relative AUIPC+ADDI short references only reach module-local symbols.
  // Extern declarations use an absolute relocation slot instead: their JIT
  // address can be arbitrarily far from the loaded AOT module.
  if(cc->flags&CCF_AOT_COMPILE) {
    if(!(h->type&HTF_IMPORT)&&(h->type&(HTF_EXPORT|HTF_RESOLVE))) {
      cur=COCMiscNew(cc,CMT_HASH_ENTRY);
      cur->flags|=CMF_SHORT_ADDR;
      cur->h=h;
      return cur;
    }
  }
  #endif

  /*for(cur=head->next;cur!=head;cur=cur->next) {
    if(cur->h==h)
      return cur;
  }*/
  cur=COCMiscNew(cc,CMT_HASH_ENTRY);
  cur->h=h;
  return cur;
}

U0 DbgPrint(U8 *fmt,...) {
  U8 *s=StrPrintJoin(NULL,fmt,argc,argv);
  DbgPutS(s);
  Free(s);
}
CIRNode *DumpRPN(CCmpCtrl *cc,CIRNode *rpn,I64 indent=0) {
  I64 idx=0;
  CHashClass *cls=rpn->ic_class;
  CIRNode *next=cc->ir->node[rpn->next];
  if(cls) {
    while(cls->ptr_stars_cnt)
      cls=DerefType(cls);
    DbgPrint("%x%*c%s(%s*%d)",rpn,indent+1,' ',intermediate_code_table[rpn->type].name,cls->str,rpn->ic_class->ptr_stars_cnt);
  } else
	DbgPrint("%x%*c%s",rpn,indent+1,' ',intermediate_code_table[rpn->type].name);
  switch(rpn->type) {
    break;case IC_IMM_I64:
    case IC_FRAME:
    DbgPrint(",%d,",rpn->imm_i64);
    break;case IC_IMM_F64:
    ",%n,",rpn->imm_f64;
  }
  
  switch(intermediate_code_table[rpn->type].arg_cnt) {
    break;case IS_V_ARG:
    DbgPrint("(%d)\n",rpn->ic_data);
    for(idx=0;idx!=rpn->ic_data;idx++)
      next=DumpRPN(cc,next,indent+1);
    break;case IS_2_ARG: 
    DbgPrint(",%x,%x\n",cc->ir->node[rpn->arg1],cc->ir->node[rpn->arg2]);
    next=DumpRPN(cc,next,indent+1);
    next=DumpRPN(cc,next,indent+1);
    break;case IS_1_ARG:
    DbgPrint(",%x\n",cc->ir->node[rpn->arg1]);
    next=DumpRPN(cc,next,indent+1);
    break;case IS_0_ARG:
    DbgPrint("\n");
  }
  return next;
}

U0 PrsBitMember(CCmpCtrl *cc,CMemberLst *m) {
  CIRNode *addr=cc->ir->node[PrsPop3(cc->ps)],*callee,*after=ICNext(cc,addr);
  CHashFun *fn=HashFind("AiwnBitMember",cc->htc.hash_table_lst,HTT_FUN);
  CHashClass *word=cmp.internal_types[RT_I64-RT_I0];
  I64 raw=OptClassFwd(m->member_class)->raw_type;
  I64 layout=m->dft_val|((raw&1)<<16)|(m->size<<24);
  Bool store=cc->token=='=';
  if (!fn)
    LexExcept(cc,"Bitfield runtime is not loaded at ");
  switch (cc->token) {
    case TK_ADD_EQU: case TK_SUB_EQU: case TK_MUL_EQU: case TK_DIV_EQU:
    case TK_MOD_EQU: case TK_OR_EQU: case TK_XOR_EQU: case TK_AND_EQU:
    case TK_SHL_EQU: case TK_SHR_EQU: case TK_PLUS_PLUS: case TK_MINUS_MINUS:
      LexExcept(cc,"Use plain assignment to update bitfields at ");
  }
  if (cc->lock_cnt)
    LexExcept(cc,"Locked bitfield access is not supported at ");
  if (cc->ps->ptr)
    switch (cc->ps->stk[cc->ps->ptr].u32[0]) {
      case IC_ADDR: case IC_PP_: case IC_MM_:
        LexExcept(cc,"Bitfields are not addressable at ");
    }
  if (cc->flags&CCF_AOT_COMPILE || (fn->flags&(1<<Cf_EXTERN)))
    callee=RPNAddNew(cc,IC_ADDR_IMPORT,CodeMiscHashNew(cc,fn),fn,TRUE);
  else {
    callee=RPNAddNew(cc,IC_IMM_I64,fn->exe_addr,fn,TRUE);
    callee->length=0x4B43414C;
  }
  CirRem(cc,callee);
  CirInsBefore(cc,after,callee);
  PrsPush3(cc->ps,addr->idx);
  RPNAddNew(cc,IC_IMM_I64,layout,word,TRUE);
  RPNAddNew(cc,IC_IMM_I64,store,word,TRUE);
  if (store) {
    Lex(cc);
    if (!PrsExpression(cc,NULL,PEF_NO_COMMA))
      LexExcept(cc,"Expected a bitfield value at ");
    CIRNode *rhs=cc->ir->node[cc->coc.coc_ir_head->next];
    PrsPush3(cc->ps,rhs->idx);
    if (rhs->ic_class->raw_type==RT_F64)
      RPNAddNew(cc,IC_TO_I64,0,word,TRUE);
  } else
    RPNAddNew(cc,IC_IMM_I64,0,word,TRUE);
  RPNAddNew(cc,IC_CALL_INDIRECT,5,cmp.internal_types[RT_U64-(raw&1)-RT_I0],TRUE);
}

#ifdef TARGET_BIG_ENDIAN
I64 BeSubwordElemCount(CHashClass *parent,CMemberLst *mlst) {
  if(!parent||!mlst||!mlst->member_class)
    return 0;
  if(!mlst->dim.next||mlst->dim.next->next||mlst->member_class->ptr_stars_cnt)
    return 0;
  I64 w=parent->size;
  I64 e=mlst->member_class->size;
  if((w!=2&&w!=4&&w!=8)||(e!=1&&e!=2&&e!=4)||e>=w)
    return 0;
  if(mlst->dim.total_cnt!=w/e)
    return 0;
  CHashClass *c=parent;
  while(c&&c->size==w) {
    U8 *n=c->str;
    if(n&&(!StrCmp(n,"U16")||!StrCmp(n,"I16")||!StrCmp(n,"U16i")||
           !StrCmp(n,"I16i")||!StrCmp(n,"U32")||!StrCmp(n,"I32")||
           !StrCmp(n,"U32i")||!StrCmp(n,"I32i")||!StrCmp(n,"U64")||
           !StrCmp(n,"I64")||!StrCmp(n,"U64i")||!StrCmp(n,"I64i")))
      return w/e;
    c=c->base_class;
  }
  return 0;
}
#endif

I64 PrsMembers(CCmpCtrl *cc) {
  CIRNode *head=cc->ir->node[cc->coc.coc_ir_head->next],*added,*new;
  if(!head)
    LexExcept(cc,"Expected to get the member of something!");
  CHashClass *cls=head->ic_class,*parent_cls=NULL;
  CArrayDim *ic_dim=head->ic_dim;
  CMemberLst *mlst=NULL;
  CCodeMisc *cm;
  I64 off=0;
  Bool needs_addr=!(cls->ptr_stars_cnt||ic_dim);
  Bool needs_flush=FALSE;
  while(TRUE) {
    if(cc->token=='.') {
      if(needs_addr) {
        needs_addr=FALSE;
        RPNAddNew(cc,IC_ADDR,,cmp.internal_types[RT_I64-RT_I0],TRUE);
      }
      //
      // Nroot here: Here's the deal.
      //  If we get the address of an array access,the derefence gets removed
      //    &a[1]==a+1 //a has ic_dim
      //  So I will remove the ic_dim and make it a pointer as it will be "a pointer"
      //
      added=cc->ir->node[cc->coc.coc_ir_head->next];
      if(added->ic_dim) {
        added->ic_dim=NULL;
        cls=added->ic_class;
      }
      Lex(cc);
      parent_cls=cls;
      mlst=MemberFind(cc->cur_str,cls);
      if(!mlst||ic_dim) {
        LexExcept(cc,"Invalid member at");
      }
      off+=mlst->offset;
      cls=mlst->member_class;
      ic_dim=mlst->dim.next;
      Lex(cc);
      needs_flush=TRUE;
    } else if(cc->token==TK_DEREFERENCE) {
      if(needs_flush) {
        if(off) {
          //Prevent from expading ptr airth.
          cc->ir->node[cc->coc.coc_ir_head->next]->ic_class=cmp.internal_types[RT_I64-RT_I0];
          RPNAddNew(cc,IC_IMM_I64,off,,TRUE);
          added=RPNAddNew(cc,IC_ADD,,,TRUE);
          added->length=CIR_ADDR_FIELD;
        }
        RPNAddNew(cc,IC_DEREF,off,cmp.internal_types[RT_I64-RT_I0],TRUE);
      }
      needs_flush=TRUE;
      off=0;
      if(Lex(cc)!=TK_IDENT)
	LexExcept(cc,"Expected an identifier at");
      needs_addr=FALSE; 
      if(ic_dim) {
        ic_dim=ic_dim->next;
        RPNAddNew(cc,IC_DEREF,,,TRUE);
        parent_cls=cls;
        mlst=MemberFind(cc->cur_str,cls);
      } else if(DerefType(cls)) {
        parent_cls=DerefType(cls);
        mlst=MemberFind(cc->cur_str,parent_cls);
      } else {
        LexExcept(cc,"Use '.' at");
      }
      if(!mlst)
        LexExcept(cc,"Invalid member at");
      off+=mlst->offset;
      Lex(cc);
      cls=mlst->member_class;
      ic_dim=mlst->dim.next;
    } else
      break;
  }
  if(off) {
    //Prevent from expading ptr airth.
    cc->ir->node[cc->coc.coc_ir_head->next]->ic_class=cmp.internal_types[RT_I64-RT_I0];
    RPNAddNew(cc,IC_IMM_I64,off,,TRUE);
    added=RPNAddNew(cc,IC_ADD,off,,TRUE);
    added->length=CIR_ADDR_FIELD;
  }
  if(mlst->flags&MLF_BITFIELD) {
    PrsBitMember(cc,mlst);
    return 0;
  }
  if(mlst->flags&MLF_FUN) {
    //TempleOS stores Function class in ->fun_ptr for some reason(when MLF_FUN is set) 
    cls=mlst->fun_ptr;
  }
            
  if(!ic_dim) {
    new=RPNAddNew(cc,IC_DEREF,off,cls,TRUE);
    return 0;
  }
  added=cc->ir->node[cc->coc.coc_ir_head->next];
  //Here's the deal
  // IC_DEREF's act on their ic_class,so if our last item is a IC_DEFEF
  //  Derefernece as usual,THEN use our dim
  //  a->some_class->array_u8 
  // a->some_class must derefnce to a pointer(8 bytes),then we switch the result type to
  // array of u8[0]. I do this by adding 0 to the result
  if(added->type==IC_DEREF) {
    RPNAddNew(cc,IC_IMM_I64,0,cmp.internal_types[RT_I64-RT_I0],TRUE);
    added=RPNAddNew(cc,IC_ADD,0,cls,TRUE);
    added->length=CIR_ADDR_INDEX;
  }
  added->ic_dim=ic_dim;
  added->ic_class=cls;
#ifdef TARGET_BIG_ENDIAN
  return BeSubwordElemCount(parent_cls,mlst);
#else
  return 0;
#endif
}


CIRNode *CirRPNNext(CCmpCtrl *cc,CIRNode *rpn) {
  I64 i,to;
  if(rpn->type==HC_C_SCOPE_END&&rpn->arg1)
    return cc->ir->node[cc->ir->node[rpn->arg1]->next];
  if(rpn->type==HC_C_SELECT)
    return CirRPNNext(cc,CirRPNNext(cc,CirRPNNext(cc,cc->ir->node[rpn->next])));
  switch(intermediate_code_table[rpn->type].arg_cnt) {
    break;case IS_0_ARG:
      return cc->ir->node[rpn->next];
    break;case IS_1_ARG:
      return CirRPNNext(cc,cc->ir->node[rpn->next]);
    break;case IS_2_ARG:
      return CirRPNNext(cc,CirRPNNext(cc,cc->ir->node[rpn->next]));
    break;case IS_V_ARG:
    to=rpn->ic_data;
    rpn=cc->ir->node[rpn->next];
    for(i=0;i!=to;i++)
      rpn=CirRPNNext(cc,rpn);
    return rpn;
  }
}

I64 PrsStmtExpr(CCmpCtrl *cc,I64 flags) {
  CIRNode *sb,*se,*after;
  CMemberLst *saved_last=NULL,*mcur;
  CHashClass *res_cls=cmp.internal_types[RT_I64-RT_I0];
  CArrayDim *res_dim=NULL;
  I64 res_raw=RT_I64,before_idx,aidx;
  Bool is_decl,is_kw,prev_se=(cc->flags&CCF_IN_STMT_EXPR)!=0;
  if(cc->htc.fun) saved_last=cc->htc.fun->last_in_member_lst;
  Lex(cc);
  sb=CirAddScopeNode(cc,HC_C_NOP,ICF_SCOPE_BEGIN|ICF_SCOPE_STMT,0,0,NULL,NULL);
  cc->flags|=CCF_IN_STMT_EXPR;
  while(cc->token&&cc->token!='}') {
    is_decl=FALSE; is_kw=FALSE;
    if(cc->token=='{'||cc->token==';') is_kw=TRUE;
    else if(cc->token==TK_IDENT&&cc->hash_entry) {
      if(cc->hash_entry->type&(HTT_CLASS|HTT_INTERNAL_TYPE)) is_decl=TRUE;
      else if(cc->hash_entry->type&HTT_KEYWORD) is_kw=TRUE;
    }
    before_idx=cc->coc.coc_ir_head->next;
    if(is_decl&&cc->htc.fun)
      PrsVarLst(cc,cc->htc.fun,PRS0_NULL|PRS1_LOCAL_VAR);
    else
      PrsStmt(cc);
    aidx=cc->coc.coc_ir_head->next;
    if(cc->token=='}'&&!is_decl&&!is_kw&&aidx!=before_idx) {
      after=cc->ir->node[aidx];
      if(after->type!=HC_C_NOP&&after->type!=IC_LABEL&&
         after->type!=IC_JMP&&after->type!=HC_C_GOTO_IF&&
         after->type!=IC_RET&&after->type!=IC_SWITCH&&
         after->type!=IC_NOBOUND_SWITCH) {
        res_cls=AssignRawTypeToNode(cc,after);
        res_dim=after->ic_dim;
        res_raw=CirNodeRawType(after,res_cls);
        CirAddScopeNode(cc,HC_C_NOP,ICF_SCOPE_YIELD,0,res_raw,NULL,NULL);
      } else {
        CirAddScopeNode(cc,HC_C_NOP,ICF_SCOPE_DROP,0,0,NULL,NULL);
      }
    } else {
      CirAddScopeNode(cc,HC_C_NOP,ICF_SCOPE_DROP,0,0,NULL,NULL);
    }
  }
  if(!prev_se) cc->flags&=~CCF_IN_STMT_EXPR;
  if(cc->token!='}') LexExcept(cc,"Missing '}' in statement expression at ");
  Lex(cc);
  if(cc->token!=')') LexExcept(cc,"Missing ')' after statement expression at ");
  Lex(cc);
  if(cc->htc.fun) {
    if(saved_last) mcur=saved_last->next;
    else mcur=cc->htc.fun->member_lst_and_root;
    while(mcur) {
      mcur->flags|=MLF_HIDDEN;
      mcur=mcur->next;
    }
  }
  se=CirAddScopeNode(cc,HC_C_SCOPE_END,ICF_SCOPE_END,sb->idx,res_raw,res_cls,res_dim);
  CirPush3(cc,se);
  if(res_cls&&res_cls->type&HTT_FUN) flags|=PEF_FUN_BEFORE;
  else flags&=~PEF_FUN_BEFORE;
  return flags;
}

I64 PrsTernary(CCmpCtrl *cc,I64 flags) {
  CIRNode *cond,*before,*sb,*yt,*yf,*ld=NULL,*tr,*fr,*se;
  CCodeMisc *lb_end,*lb_fls;
  CHashClass *ccls,*tcls,*fcls,*rcls;
  CArrayDim *cdim,*tdim=NULL,*fdim=NULL,*rdim=NULL;
  I64 craw,traw,fraw,rraw;
  PushOpers(cc,(PREC_OR_OR+1)<<32);
  cond=cc->ir->node[PrsPop3(cc->ps)];
  ccls=AssignRawTypeToNode(cc,cond);
  cdim=cond->ic_dim;
  craw=CirNodeRawType(cond,ccls);
  before=CirRPNNext(cc,cond);
  sb=CirNew(cc);
  sb->type=HC_C_NOP;
  sb->ic_flags=ICF_SCOPE_BEGIN;
  sb->ic_line=cc->lex_include_stk->line_num;
  CirInsBefore(cc,before,sb);
  Lex(cc);
  lb_end=COCMiscNew(cc,CMT_LABEL);
  if(cc->token==':') {
    Lex(cc);
    traw=craw; tcls=ccls; tdim=cdim;
    yt=CirAddScopeNode(cc,HC_C_NOP,ICF_SCOPE_YIELD,0,traw,NULL,NULL);
    ld=CirAddScopeNode(cc,HC_C_NOP,ICF_SCOPE_LOAD,0,traw,NULL,NULL);
    RPNAddNew(cc,IC_TO_BOOL,,cmp.internal_types[RT_I64-RT_I0],FALSE);
    RPNAddNew(cc,HC_C_GOTO_IF,lb_end,,FALSE);
    if(!PrsExpression(cc,NULL,PEF_NO_COMMA))
      LexExcept(cc,"Expected expression after '?:' at ");
    fr=cc->ir->node[cc->coc.coc_ir_head->next];
    fcls=AssignRawTypeToNode(cc,fr);
    fdim=fr->ic_dim;
    fraw=CirNodeRawType(fr,fcls);
    yf=CirAddScopeNode(cc,HC_C_NOP,ICF_SCOPE_YIELD,0,fraw,NULL,NULL);
    RPNAddNew(cc,IC_LABEL,lb_end,,FALSE);
  } else {
    lb_fls=COCMiscNew(cc,CMT_LABEL);
    RPNAddNew(cc,IC_NOT,lb_fls,,FALSE);
    RPNAddNew(cc,HC_C_GOTO_IF,lb_fls,,FALSE);
    if(!PrsExpression(cc,NULL,0))
      LexExcept(cc,"Expected true expression after '?' at ");
    if(cc->token!=':')
      LexExcept(cc,"Missing ':' in ternary expression at ");
    Lex(cc);
    tr=cc->ir->node[cc->coc.coc_ir_head->next];
    tcls=AssignRawTypeToNode(cc,tr);
    tdim=tr->ic_dim;
    traw=CirNodeRawType(tr,tcls);
    yt=CirAddScopeNode(cc,HC_C_NOP,ICF_SCOPE_YIELD,0,traw,NULL,NULL);
    RPNAddNew(cc,IC_JMP,lb_end,,FALSE);
    RPNAddNew(cc,IC_LABEL,lb_fls,,FALSE);
    if(!PrsExpression(cc,NULL,PEF_NO_COMMA))
      LexExcept(cc,"Expected false expression after ':' at ");
    fr=cc->ir->node[cc->coc.coc_ir_head->next];
    fcls=AssignRawTypeToNode(cc,fr);
    fdim=fr->ic_dim;
    fraw=CirNodeRawType(fr,fcls);
    yf=CirAddScopeNode(cc,HC_C_NOP,ICF_SCOPE_YIELD,0,fraw,NULL,NULL);
    RPNAddNew(cc,IC_LABEL,lb_end,,FALSE);
  }
  if(traw==RT_F64||fraw==RT_F64) {
    rraw=RT_F64;
    rcls=cmp.internal_types[RT_F64-RT_I0];
    yt->raw=RT_F64; yf->raw=RT_F64;
    if(ld) ld->raw=RT_F64;
  } else if(traw==RT_PTR||(tcls&&tcls->ptr_stars_cnt)||tdim) {
    rraw=RT_PTR; rcls=tcls; rdim=tdim;
  } else if(fraw==RT_PTR||(fcls&&fcls->ptr_stars_cnt)||fdim) {
    rraw=RT_PTR; rcls=fcls; rdim=fdim;
  } else {
    if(traw==RT_U64&&fraw==RT_U64) rraw=RT_U64;
    else rraw=RT_I64;
    if(tcls) rcls=tcls;
    else rcls=fcls;
  }
  se=CirAddScopeNode(cc,HC_C_SCOPE_END,ICF_SCOPE_END,sb->idx,rraw,rcls,rdim);
  CirPush3(cc,se);
  if(rcls&&rcls->type&HTT_FUN) flags|=PEF_FUN_BEFORE;
  else flags&=~PEF_FUN_BEFORE;
  flags&=~PEF_ADDR_OF;
  return flags;
}

I64 PrsBranchlessChoice(CCmpCtrl *cc,I64 flags) {
  CIRNode *tr,*fr,*sel;
  CHashClass *tcls,*fcls,*rcls,*tbase,*fbase;
  CArrayDim *tdim=NULL,*fdim=NULL,*rdim=NULL;
  I64 traw,fraw,rraw;
  Lex(cc);
  if(cc->token!='(') LexExcept(cc,"Expected '(' after __branchless_choice at ");
  Lex(cc);
  if(!PrsExpression(cc,NULL,PEF_NO_COMMA))
    LexExcept(cc,"Expected condition in __branchless_choice at ");
  if(cc->token!=',') LexExcept(cc,"Expected ',' in __branchless_choice at ");
  Lex(cc);
  if(!PrsExpression(cc,NULL,PEF_NO_COMMA))
    LexExcept(cc,"Expected true arm in __branchless_choice at ");
  tr=cc->ir->node[cc->coc.coc_ir_head->next];
  tcls=AssignRawTypeToNode(cc,tr);
  tdim=tr->ic_dim;
  traw=CirNodeRawType(tr,tcls);
  if(cc->token!=',') LexExcept(cc,"Expected ',' in __branchless_choice at ");
  Lex(cc);
  if(!PrsExpression(cc,NULL,PEF_NO_COMMA))
    LexExcept(cc,"Expected false arm in __branchless_choice at ");
  fr=cc->ir->node[cc->coc.coc_ir_head->next];
  fcls=AssignRawTypeToNode(cc,fr);
  fdim=fr->ic_dim;
  fraw=CirNodeRawType(fr,fcls);
  if(cc->token!=')') LexExcept(cc,"Expected ')' after __branchless_choice at ");
  Lex(cc);
  if(tcls&&!tcls->ptr_stars_cnt&&!tdim) {
    tbase=OptClassFwd(tcls);
    if(!(tbase->type&HTT_INTERNAL_TYPE)||tbase->raw_type==RT_U0)
      LexExcept(cc,"__branchless_choice requires scalar or pointer operands at ");
  }
  if(fcls&&!fcls->ptr_stars_cnt&&!fdim) {
    fbase=OptClassFwd(fcls);
    if(!(fbase->type&HTT_INTERNAL_TYPE)||fbase->raw_type==RT_U0)
      LexExcept(cc,"__branchless_choice requires scalar or pointer operands at ");
  }
  if(traw==RT_F64||fraw==RT_F64) {
    rraw=RT_F64; rcls=cmp.internal_types[RT_F64-RT_I0];
  } else if(traw==RT_PTR||(tcls&&tcls->ptr_stars_cnt)||tdim) {
    rraw=RT_PTR; rcls=tcls; rdim=tdim;
  } else if(fraw==RT_PTR||(fcls&&fcls->ptr_stars_cnt)||fdim) {
    rraw=RT_PTR; rcls=fcls; rdim=fdim;
  } else {
    if(traw==RT_U64&&fraw==RT_U64) rraw=RT_U64;
    else rraw=RT_I64;
    if(tcls) rcls=tcls;
    else rcls=fcls;
  }
  sel=CirAddScopeNode(cc,HC_C_SELECT,0,0,rraw,rcls,rdim);
  CirPush3(cc,sel);
  if(rcls&&rcls->type&HTT_FUN) flags|=PEF_FUN_BEFORE;
  else flags&=~PEF_FUN_BEFORE;
  flags&=~PEF_ADDR_OF;
  return flags;
}

// Free-list of CPrsStk scratch stacks: stk[0] holds the next pointer while
// parked.  Recursive PrsExpression calls each need their own stack, but they
// can be recycled between calls instead of malloc/free each time.
CPrsStk *prs_stk_free;

Bool PrsExpression(CCmpCtrl *cc,U8 **ul=NULL,I64 flags=0,CPrsStk *_ps=NULL) { //TODO REMOVE Ul
  I64 cur_prec,stk_ptr,tok=cc->token,idx,arity,v,mode,str_len;
  CIRNode *orig_next=cc->ir->node[cc->coc.coc_ir_head->next],*argc,*argv,*next;
  CCodeMisc *misc;
  I64 intern_code;
  Bool finish=FALSE;
  CPrsStk *old=cc->ps;
  CArrayDim tmpad,*ic_dim;
  if(!_ps) {
    if(prs_stk_free) {
      cc->ps=prs_stk_free;
      prs_stk_free=prs_stk_free->stk[0](CPrsStk *);
    } else
      cc->ps=MAlloc(sizeof CPrsStk);
    cc->ps->ptr=0;
    cc->ps->ptr2=0;
    cc->ps->ptr3=0;
  } else {
    cc->ps=_ps;
  }
  I64 last_consumes_right=1;
  CHashFun *ic_fun=NULL,*last_c=NULL;
  CHashClass *first_c=NULL;
  CHashExport *tmpex;
  CHashClass *tmpc;
  CMemberLst *mlst;
  CAsmUndefHash *tmpauh;
//u32[0] is type
  //u32[1] is prec
  CIRNode *rpn,*rpn2;
  I64 pending_subword_cnt=0;
  CIRNode *pending_subword_node=NULL;
  while(!finish) {
    rpn=NULL;
    cur_prec=-1;
    tok=cc->token;
    if((flags&PEF_NO_COMMA)&&(tok==',')) {
      finish=TRUE;
      break;
    }
    switch(tok) {
        break;start:
        case TK_PLUS_PLUS:
	  if(last_consumes_right) {
	    cur_prec=((PREC_UNARY_PRE|ASSOCF_RIGHT)<<32|IC_PP_);
	    last_consumes_right=1;
	  } else {
	    cur_prec=(PREC_UNARY_POST<<32|IC__PP);
	    last_consumes_right=0;
	  }
	  break;case TK_MINUS_MINUS:
	  if(last_consumes_right) {
	    cur_prec=((PREC_UNARY_PRE|ASSOCF_RIGHT)<<32|IC_MM_);
	    last_consumes_right=1;
	  } else {
	    cur_prec=(PREC_UNARY_POST<<32|IC__MM);
	    last_consumes_right=0;
	  }
	  break;case '&':
	  if(last_consumes_right) {
	    cur_prec=((PREC_UNARY_PRE|ASSOCF_RIGHT)<<32|IC_ADDR);
	  } else {
	    cur_prec=(PREC_AND<<32|IC_AND);
	  }
	  last_consumes_right=1;
	  break;case '*':
	  if(last_consumes_right) {
	    cur_prec=((PREC_UNARY_PRE|ASSOCF_RIGHT)<<32|IC_DEREF);
	    last_consumes_right=1;
	  } else {
	    cur_prec=(PREC_MUL<<32|IC_MUL);
	    last_consumes_right=1;
	  }
	  break;case ',':
	  if(last_consumes_right)
	    LexExcept(cc,"Unexpected ',' at ");
	  cur_prec=(PREC_MAX<<32|IC_COMMA);
	  last_consumes_right=1;
	  break;case '+':
	  if(last_consumes_right) {
//Positive does nothing
	    cur_prec=-1;
	  } else {
	    cur_prec=(PREC_ADD<<32|IC_ADD);
	    last_consumes_right=1;
	  }
	  break;case '-':
	  if(last_consumes_right) {
	    cur_prec=((PREC_UNARY_PRE|ASSOCF_RIGHT)<<32|IC_UNARY_MINUS);
	    last_consumes_right=1;
	  } else {
	    cur_prec=(PREC_ADD<<32|IC_SUB);
	    last_consumes_right=1;
	  }
	  break;case '~':
	  if(last_consumes_right) {
	    cur_prec=((PREC_UNARY_PRE|ASSOCF_RIGHT)<<32|IC_COM);
	    last_consumes_right=1;
	  } else
	    LexExcept(cc,"Expected '~'.");
	  break;case '!':
	  if(last_consumes_right) {
	    cur_prec=((PREC_UNARY_PRE|ASSOCF_RIGHT)<<32|IC_NOT);
	    last_consumes_right=1;
	  } else
	    LexExcept(cc,"Expected '!'.");
	  break;end:
        if(cur_prec!=-1) { //See above '+' operator
	  if(cur_prec.u32[0]==IC_ADDR) {
	    flags|=PEF_ADDR_OF;
	  } else
	    flags&=~PEF_ADDR_OF;
	  PushOpers(cc,cur_prec);
	  rpn=RpnAlloc(cc);
	  if(cc->lock_cnt) rpn->ic_flags|=ICF_LOCK;
	  rpn->type=cur_prec.u32[0];
	  PrsPush(cc->ps,cur_prec);
	  CirPush2(cc,rpn);
	  rpn->prev=rpn->idx; rpn->next=rpn->idx;
        }
//After getting an operator,we are no longer accepting function calls for now
        flags&=~PEF_FUN_BEFORE;
        tok=Lex(cc);
        break;start:
        if(last_consumes_right)
	  LexExcept(cc,"Unexpected operator.");
        case '`':
	  cur_prec=(PREC_EXP<<32|IC_POWER);
	  last_consumes_right=1;
	  break;case TK_SHL:
	  cur_prec=(PREC_EXP<<32|IC_SHL);
	  last_consumes_right=1;
	  break;case TK_SHR:
	  cur_prec=(PREC_EXP<<32|IC_SHR);
	  last_consumes_right=1;
	  break;case '/':
	  cur_prec=(PREC_MUL<<32|IC_DIV);
	  last_consumes_right=1;
	  break;case '%':
	  cur_prec=(PREC_MUL<<32|IC_MOD);
	  last_consumes_right=1;
	  break;case '|':
	  cur_prec=(PREC_OR<<32|IC_OR);
	  last_consumes_right=1;
	  break;case '^':
	  cur_prec=(PREC_XOR<<32|IC_XOR);
	  last_consumes_right=1;
	  break;case '<':
	  cur_prec=(PREC_CMP<<32|IC_LESS);
	  last_consumes_right=1;
	  break;case '>':
	  cur_prec=(PREC_CMP<<32|IC_GREATER);
	  last_consumes_right=1;
	  break;case TK_GREATER_EQU:
	  cur_prec=(PREC_CMP<<32|IC_GREATER_EQU);
	  last_consumes_right=1;      
	  break;case TK_LESS_EQU:
	  cur_prec=(PREC_CMP<<32|IC_LESS_EQU);
	  last_consumes_right=1;
	  break;case TK_EQU_EQU:
	  cur_prec=(PREC_CMP2<<32|IC_EQU_EQU);
	  last_consumes_right=1;      
	  break;case TK_NOT_EQU:
	  cur_prec=(PREC_CMP2<<32|IC_NOT_EQU);
	  last_consumes_right=1;
	  break;case TK_AND_AND:
	  cur_prec=(PREC_AND_AND<<32|IC_AND_AND);
	  last_consumes_right=1;
	  break;case TK_XOR_XOR:
	  cur_prec=(PREC_XOR_XOR<<32|IC_XOR_XOR);
	  last_consumes_right=1;
	  break;case TK_OR_OR:
	  cur_prec=(PREC_OR_OR<<32|IC_OR_OR);
	  last_consumes_right=1;
	  break;case TK_SUB_EQU:
	  cur_prec=((PREC_ASSIGN|ASSOCF_RIGHT)<<32|IC_SUB_EQU);
	  last_consumes_right=1;
	  break;case TK_ADD_EQU:
	  cur_prec=((PREC_ASSIGN|ASSOCF_RIGHT)<<32|IC_ADD_EQU);
	  last_consumes_right=1;
	  break;case TK_XOR_EQU:
	  cur_prec=((PREC_ASSIGN|ASSOCF_RIGHT)<<32|IC_XOR_EQU);
	  last_consumes_right=1;
	  break;case TK_OR_EQU:
	  cur_prec=((PREC_ASSIGN|ASSOCF_RIGHT)<<32|IC_OR_EQU);
	  last_consumes_right=1;
	  break;case TK_AND_EQU:
	  cur_prec=((PREC_ASSIGN|ASSOCF_RIGHT)<<32|IC_AND_EQU);
	  last_consumes_right=1;
	  break;case TK_DIV_EQU:
	  cur_prec=((PREC_ASSIGN|ASSOCF_RIGHT)<<32|IC_DIV_EQU);
	  last_consumes_right=1;
	  break;case TK_MOD_EQU:
	  cur_prec=((PREC_ASSIGN|ASSOCF_RIGHT)<<32|IC_MOD_EQU);
	  last_consumes_right=1;
	  break;case TK_MUL_EQU:
	  cur_prec=((PREC_ASSIGN|ASSOCF_RIGHT)<<32|IC_MUL_EQU);
	  last_consumes_right=1;
	  break;case TK_SHL_EQU:
	  cur_prec=((PREC_ASSIGN|ASSOCF_RIGHT)<<32|IC_SHL_EQU);
	  last_consumes_right=1;
	  break;case TK_SHR_EQU:
	  cur_prec=((PREC_ASSIGN|ASSOCF_RIGHT)<<32|IC_SHR_EQU);
	  last_consumes_right=1;
	  break;case '=':
	  cur_prec=((PREC_ASSIGN|ASSOCF_RIGHT)<<32|IC_ASSIGN);
	  last_consumes_right=1;
      end:
        PushOpers(cc,cur_prec);
        flags&=~PEF_ADDR_OF;
        rpn=RpnAlloc(cc);
        if(cc->lock_cnt) rpn->ic_flags|=ICF_LOCK;
        rpn->type=cur_prec.u32[0];
        PrsPush(cc->ps,cur_prec);
        CirPush2(cc,rpn);
        Lex(cc);
//After getting an operator,we are no longer accepting function calls for now
        flags&=~PEF_FUN_BEFORE;
        break;case '?':
        if(last_consumes_right)
          LexExcept(cc,"Unexpected '?' at ");
        flags=PrsTernary(cc,flags);
        last_consumes_right=0;
        break;case TK_DEREFERENCE: //->,not *
      case '.':
        pending_subword_cnt=PrsMembers(cc);
        next=cc->ir->node[cc->coc.coc_ir_head->next];
        if(pending_subword_cnt>1)
          pending_subword_node=next;
        else
          pending_subword_node=NULL;
        if(next->ic_class->type&HTT_FUN) {
	  flags|=PEF_FUN_BEFORE;
        } else
	  flags&=~PEF_FUN_BEFORE;
        break;case '(':
        tok=Lex(cc);
        next=cc->ir->node[cc->coc.coc_ir_head->next];
        if((flags&PEF_FUN_BEFORE)&&next->ic_class->type&HTT_FUN) {
	  last_consumes_right=0;
	  if(tok==TK_IDENT&&cc->hash_entry) {
//Check for typecast 
	    if(cc->hash_entry->type&(HTT_CLASS|HTT_INTERNAL_TYPE)) {
//
	      // Heres the Donald Trump deal. If we have a (implicit) function call before a typecast 
	      //  we will first call the function,it makes no sense to typecast a function
	      //
	      ic_fun=cc->ir->node[cc->ps->stk3[cc->ps->ptr3]]->ic_class;
	      if(!ic_fun->ptr_stars_cnt) {
	        arity=ImplicitFunCall(cc,cc->ir->node[cc->coc.coc_ir_head->next]->ic_class);
	        RPNAddNew(
		      cc,
		      IC_CALL_INDIRECT,
		      arity+1,
		      ic_fun->return_class
		      );
	      }
typecast:
	      tmpc=cc->hash_entry;
//TODO release tmpad
	      Lex(cc);
	      mode=PRS0_TYPECAST|PRS1_NULL;
	      tmpc=PrsType(cc,&tmpc,&mode,NULL,NULL,&ic_fun,NULL,&tmpad,0);
	      if(ic_fun) //ic_funs are extensions of CHashClass
	        tmpc=ic_fun;
	      rpn=RPNAddNew(cc,IC_HOLYC_TYPECAST,tmpc,tmpc);
	      rpn->ic_dim=tmpad.next;
	      if(cc->token!=')') {
	        LexExcept(cc,"Expected a ')'.");
	      } else
	        Lex(cc);
	      goto end_paren;
	    }
	  }
	  ic_fun=AssignRawTypeToNode(cc,cc->ir->node[cc->coc.coc_ir_head->next]);
	  if(ic_fun->ptr_stars_cnt)
	    ic_fun=DerefType(ic_fun);
	  if(!(ic_fun->type&HTT_FUN)) {
	    LexExcept(cc,"Invalid type to call at ");
	  }
	  mlst=ic_fun->member_lst_and_root;
	  arity=0;
	  first_c=NULL;
	  for(idx=0;idx!=ic_fun->arg_cnt;idx++) {
	    if(mlst->flags&MLF_DOT_DOT_DOT) goto vargs;
	    if(cc->token==',') {
	      if(mlst->flags&MLF_FIRSTSIZE) {
	        last_c=PushFirstSize(cc,first_c,mlst->member_class);
	        arity++;
	      } else if(mlst->flags&MLF_LASTCLASS) {
	        while(last_c->ptr_stars_cnt)
		  last_c=DerefType(last_c);
	        misc=COCMiscNew(cc,CMT_STR_CONST);
	        cc->flags|=CCF_HAS_MISC_DATA;
	        misc->str=StrNew(last_c->str);
	        misc->st_len=StrLen(last_c->str)+1;
	        RPNAddNew(
		      cc,
		      IC_STR_CONST,
		      misc,
		      last_c=cmp.internal_types[RT_U8-RT_I0]+1
		      );
	        arity++;
	      } else if(mlst->flags&(MLF_DFT_AVAILABLE|MLF_STR_DFT_AVAILABLE)) {
	        last_c=mlst->member_class;
	        if(mlst->member_class->raw_type==RT_F64) {
		  RPNAddNew(
		        cc,
		        IC_IMM_F64,
		        mlst->dft_val,
		        cmp.internal_types[RT_F64-RT_I0]
		        );
		  arity++;
	        } else {
		  RPNAddNew(
		        cc,
		        IC_IMM_I64,
		        mlst->dft_val,
		        cmp.internal_types[RT_I64-RT_I0]
		        );
		  arity++;
	        }
	      } else
	        LexExcept(cc,"Missing dft argument at:");
	      if(!idx) first_c=last_c;
	      Lex(cc);
	    } else if(cc->token!=')') {
	      if(!PrsExpression(cc,,PEF_NO_COMMA))
	        LexExcept(cc,"Expected a function argument at:");
	      PrsPush3(cc->ps,cc->ir->node[cc->coc.coc_ir_head->next]->idx);
	      arity++;
	      rpn=cc->ir->node[cc->coc.coc_ir_head->next];
	      last_c=rpn->ic_class;
	      if(!idx) first_c=last_c;
	      if(rpn->ic_class->raw_type==RT_F64&&mlst->member_class->raw_type!=RT_F64) {
#ifdef TARGET_X86
//const fold
		if(!((ic_fun->flags&(1<<Ff_INTERNAL))&&ic_fun->exe_addr==IC_TO_BOOL))
		  RPNAddNew(cc,IC_TO_I64,,cmp.internal_types[RT_I64-RT_I0],TRUE);
#else
                 RPNAddNew(cc,IC_TO_I64,,cmp.internal_types[RT_I64-RT_I0],TRUE);
#endif
	      } else if(rpn->ic_class->raw_type!=RT_F64&&mlst->member_class->raw_type==RT_F64) {
	        RPNAddNew(cc,IC_TO_F64,,cmp.internal_types[RT_F64-RT_I0],TRUE);
	      }
	      if(cc->token==',') {
	        Lex(cc);
	      }
	      else if(cc->token==')') {
	        goto end_call;
	      } else
	        LexExcept(cc,"Expected a ')'.");
	    } else {
end_call:
	      break;
	    }
	    mlst=mlst->next;
	  }
	  arity=ImplicitFunCall(cc,ic_fun,arity,first_c);
vargs:
	  if(ic_fun->flags&(1<<Ff_DOT_DOT_DOT)) {
	    arity+=2;
	    argc=RPNAddNew(cc,IC_IMM_I64,0);
	    idx=0;
	    while(cc->token!=')') {
	      if(PrsExpression(cc,NULL,PEF_NO_COMMA)) {
	        PrsPush3(cc->ps,cc->ir->node[cc->coc.coc_ir_head->next]->idx);
	        idx++;
	      }
	      if(cc->token==',')
	        Lex(cc);
	      else if(cc->token==')') {
	        break;
	      } else
	        LexExcept(cc,"Expected a ')'.");
	    }
	    argv=RPNAddNew(cc,IC_VARGS,idx);
	    argc->ic_data=idx;
	  }
	  if(cc->token!=')')
	    LexExcept(cc,"Expected a ')'.");
	  Lex(cc);
	  arity++; //Include the function in the arity
//Check for _intern functions 
	  if(!(ic_fun->flags&(1<<Ff_INTERNAL))) {
	    rpn=RPNAddNew(
		  cc,
		  IC_CALL_INDIRECT,
		  arity,
		  ic_fun->return_class
		  );
	  } else {
use_intern:
	    rpn=RPNAddNew(
		  cc,
		  IC_CALL_INDIRECT,
		  arity,
		  ic_fun->return_class
		  );
//"SWAP" out the new rpn type with the desired one
	    rpn->type=ic_fun->exe_addr; 		  
	    rpn->ic_data=0;
//next is the old dummy function,not needed as we are using an intermendiate
	    RPNDel(cc,next);
	    //the IC_I64(__Fs/__Gs) offset operand is emitted by
	    //AiwniosCompile, after the I64->F64 immediate pass.  Creating it
	    //here would let that pass rewrite a segment offset (which must
	    //always stay an integer) into an F64 literal when the segment
	    //load sits inside a floating-point expression tree.
	  }
        } else {
	  if(tok==TK_IDENT&&cc->hash_entry) {
	    if(cc->hash_entry->type&(HTT_CLASS|HTT_INTERNAL_TYPE))
	      goto typecast;
	  }
	  if(last_consumes_right&&tok=='{') {
	    flags=PrsStmtExpr(cc,flags);
	    last_consumes_right=0;
	    goto end_paren;
	  }
	  cur_prec=PREC_NULL<<32;
	  PrsPush(cc->ps,cur_prec);
	  PrsPush2(cc->ps,NULL);
	  last_consumes_right=1;
        }
end_paren:
        break;case ')':
        last_consumes_right=0;
//PrsPush starts at 1,and top is ->ptr
        for(idx=1;idx<=cc->ps->ptr;idx++) {
	  if(cc->ps->stk[idx].u32[1]==PREC_NULL) {
	    goto found_end_paren;
	  }
        }
//LexExcept(cc,"Unexpected ')'.");
        finish=TRUE;
        goto paren_unexp;
found_end_paren:;
        Lex(cc);
        PushOpers(cc,PREC_NULL<<32);
//PushOpers doesnt POP parens
        PrsPop(cc->ps);
        PrsPop2(cc->ps);
        next=cc->ir->node[cc->coc.coc_ir_head->next];
        if(next->idx&&next->ic_class->type&HTT_FUN) {
	  flags|=PEF_FUN_BEFORE;
        } else
	  flags&=~PEF_FUN_BEFORE;
paren_unexp:;
        break;case '[':
        if(cc->flags&CCF_ASM_EXPRESSIONS) {
	  finish=TRUE;
	  break;
        }
        I64 sw_cnt=0;
        if(pending_subword_cnt>1&&
           cc->ir->node[cc->coc.coc_ir_head->next]==pending_subword_node)
          sw_cnt=pending_subword_cnt;
        pending_subword_cnt=0;
        pending_subword_node=NULL;
        Lex(cc);
        PrsPush(cc->ps,(PREC_NULL<<32)|'[]');
        PrsPush2(cc->ps,sw_cnt);
        last_consumes_right=1;
        break;case ']':
//PrsPush starts at 1,and top is ->ptr
        for(idx=1;idx<=cc->ps->ptr;idx++) {
	  if(cc->ps->stk[idx]==(PREC_NULL<<32)|'[]') {
	    goto found_end_square;
	  }
        }
        finish=TRUE;
        goto paren_unexp;
found_end_square:
//[] doesnt pop the (PREC_NULL<<32)|'[]'
        PushOpers(cc,PREC_NULL);
        PrsPop(cc->ps);
        I64 pop_sw_cnt=PrsPop2(cc->ps);
        Lex(cc);
        next=cc->ir->node[cc->coc.coc_ir_head->next];
        if(!next->idx)
	  LexExcept(cc,"Expected not empty '[]' at ");
        if(next->ic_class->raw_type==RT_F64)
	  RPNAddNew(cc,IC_TO_I64);
#ifdef TARGET_BIG_ENDIAN
        if(pop_sw_cnt>1) {
          next=cc->ir->node[cc->coc.coc_ir_head->next];
          if(next->type==IC_IMM_I64) {
            next->imm_i64=(pop_sw_cnt-1)-next->imm_i64;
          } else {
            RPNAddNew(cc,IC_UNARY_MINUS);
            RPNAddNew(cc,IC_IMM_I64,pop_sw_cnt-1,cmp.internal_types[RT_I64-RT_I0],TRUE);
            RPNAddNew(cc,IC_ADD);
          }
        }
#endif
        // The intermediate sum is a byte address even for an F64 array.
        // Keep the element class and dimensions for IC_DEREF, but tell
        // the backend not to lower the address calculation as a float.
        RPNAddNew(cc,IC_ADD)->length=CIR_ADDR_INDEX;
        RPNAddNew(cc,IC_DEREF);
        last_consumes_right=0;
        next=cc->ir->node[cc->coc.coc_ir_head->next];
        if(next->ic_class->type&HTT_FUN) {
	  flags|=PEF_FUN_BEFORE;
        } else
	  flags&=~PEF_FUN_BEFORE;
        break;start:
        if(!last_consumes_right)
	  finish=TRUE;
        case TK_STR:
	  if(finish) break;
	  cc->flags|=CCF_HAS_MISC_DATA;
	  misc=COCMiscNew(cc,CMT_STR_CONST);
	  misc->str=LexExtStr(cc,&str_len);
	  misc->st_len=str_len;
	  RPNAddNew(cc,IC_STR_CONST,misc);
	  last_consumes_right=0;
	  break;case TK_INS_BIN:
	  if(finish) break;
	  cc->flags|=CCF_HAS_MISC_DATA;
	  misc=COCMiscNew(cc,CMT_STR_CONST);
	  misc->st_len=cc->cur_str_len;
	  misc->str=MAlloc(misc->st_len+1);
	  MemCpy(misc->str,cc->cur_str,cc->cur_str_len);
	  RPNAddNew(cc,IC_STR_CONST,misc);
	  last_consumes_right=0;
	  Lex(cc);
	  break;case TK_CHAR_CONST:
	  if(finish) break;
	  RPNAddNew(cc,IC_IMM_I64,cc->cur_i64,cmp.internal_types[RT_I64-RT_I0]);
	  last_consumes_right=0;
	  Lex(cc);
	  break;case TK_I64:
	  if(finish) break;
	  RPNAddNew(cc,IC_IMM_I64,cc->cur_i64,cmp.internal_types[RT_I64-RT_I0]);
	  last_consumes_right=0;
	  Lex(cc);
	  break;case TK_F64:
	  if(finish) break;
	  RPNAddNew(cc,IC_IMM_F64,cc->cur_f64(I64),cmp.internal_types[RT_F64-RT_I0]);
	  last_consumes_right=0;
	  Lex(cc);
	  break;case TK_IDENT:
	  if(finish) break;
	  last_consumes_right=0;
	  if(cc->flags&CCF_ASM_EXPRESSIONS) {
	    //Capture a DEFINED symbol's name BY VALUE for AOT relocation keying.
	    //PrsAsmImm clears this before parsing and takes it after.  Undefined
	    //symbols already carry their name in the undef-hash chain.  Copy now:
	    //Lex() frees/reallocs cc->cur_str on every subsequent token.
	    if(cc->hash_entry &&
               cc->hash_entry->type&(HTT_FUN|HTT_GLBL_VAR|HTT_EXPORT_SYS_SYM)) {
	      U8 *asrc=cc->hash_entry->str;
	      I64 ak;
	      for(ak=0;ak<63&&asrc&&asrc[ak];ak++)
	        aiwn_asm_sym_name[ak]=asrc[ak];
	      aiwn_asm_sym_name[ak]=0;
	    }
	    if(cc->local_var_entry&&cc->htc.fun) {
	      if(flags&PEF_ADDR_OF) {
	        PrsPop(cc->ps);
	        RPNDel(cc,CirPop2(cc));
	      } else
	        LexExcept(cc,"Expected a '&' at ");
	      cc->local_var_entry->reg=REG_NONE;
	      tmpex=CAlloc(sizeof(CHashExport));
	      tmpex->str=MStrPrint("%s.%s",cc->htc.fun->str,cc->cur_str);
	      tmpex->type=HTT_EXPORT_SYS_SYM | HTF_UNRESOLVED;
	      goto ins_label;
	    } else if(cc->hash_entry&&cc->hash_entry->type&HTT_CLASS) {
//MOV RAX, CTask.addr[RBX]
	      PrsOffsetOf(cc);
	      break;
	    } else if(!cc->hash_entry) {
new:
	      tmpex=CAlloc(sizeof(CHashExport));
	      tmpex->str=StrNew(cc->cur_str);
	      if (*tmpex->str=='@' && tmpex->str[1]=='@') {
	        tmpex->type=HTT_EXPORT_SYS_SYM | HTF_UNRESOLVED | HTF_LOCAL;
//
	        //Nroot here,I turn local labels into scope.@@local
	        //
	        Free(tmpex->str);
	        tmpex->str=MStrPrint("%d.%s",cc->asm_local_scope,cc->cur_str);
//HashAdd(tmpex,cc->htc.local_hash_table);
	        cc->flags|=CCF_LOCAL;
	        goto ins_label;
	      } else {
	        tmpex->type=HTT_EXPORT_SYS_SYM | HTF_UNRESOLVED;
ins_label:
	        tmpc=HashFind(tmpex->str,cc->htc.glbl_hash_table,HTT_EXPORT_SYS_SYM);
	        if (tmpc)
		  HashAddAfter(tmpex,tmpc,cc->htc.glbl_hash_table);
	        else
		  HashAdd(tmpex,cc->htc.glbl_hash_table);
	      }
	      cc->flags|=CCF_UNRESOLVED;
	      rpn=RPNAddNew(
		    cc,
		    IC_ADDR_IMPORT,
		    CodeMiscHashNew(cc,tmpex),
		    cmp.internal_types[RT_I64-RT_I0],
		    );
	      Lex(cc);
	      tmpauh=CAlloc(sizeof CAsmUndefHash);
	      tmpauh->hash=tmpex;
	      tmpauh->next=cc->asm_undef_hash;
	      cc->asm_undef_hash=tmpauh;
	      goto fin_ident;
	    } else if(cc->hash_entry->type&HTT_EXPORT_SYS_SYM&&cc->hash_entry->type&HTF_RESOLVE) {
	      //In AOT asm expressions, emitting IC_ADDR_IMPORT makes the CMT pass
	      //create a bogus IET entry at the wrong rip (corrupting the module).
	      //The asm blob's IET relocation side-channel handles this symbol.
	      if(cc->flags&CCF_ASM_EXPRESSIONS && cc->flags&CCF_AOT_COMPILE)
	        rpn=RPNAddNew(cc,IC_IMM_I64,0,cmp.internal_types[RT_I64-RT_I0]);
	      else
	        rpn=RPNAddNew(
		      cc,
		      IC_ADDR_IMPORT,
		      CodeMiscHashNew(cc,cc->hash_entry),
		      cmp.internal_types[RT_I64-RT_I0],
		      );
	      Lex(cc);
	      goto fin_ident;
	    } else if(cc->hash_entry->type&HTT_EXPORT_SYS_SYM) {
	      goto new;
	    }
	  }
	  if(!StrCmp(cc->cur_str,"__branchless_choice")||
	     !StrCmp(cc->cur_str,"__builtin_branchless_choice")) {
	    flags=PrsBranchlessChoice(cc,flags);
	    goto fin_ident_final;
	  }
	  if((cc->flags&CCF_IN_STMT_EXPR)&&
	     (!StrCmp(cc->cur_str,"throw")||!StrCmp(cc->cur_str,"AIWNIOS_throw"))) {
	    LexExcept(cc,"'throw' not allowed inside statement expression at ");
	  }
	  if(cc->local_var_entry) {
	    if(cc->local_var_entry->flags&MLF_STATIC) {
	      // A static local is C's IC_RELOC (the per-function statics slot)
	      // plus the member's offset, dereferenced unless `&` consumes it.
	      CMemberLst *smem=cc->local_var_entry;
	      CIRNode *offnode,*addnode,*dn;
	      misc=COCMiscNew(cc,CMT_HASH_ENTRY);
	      misc->addr=NULL;
	      misc->patch_addr=&misc->addr;
	      misc->flags|=CMF_STATIC;
	      if(!cc->aiwn_stat_nam)
		cc->aiwn_stat_nam=MStrPrint(".STATIC_%d",aiwn_static_cnt++);
	      misc->str=StrNew(cc->aiwn_stat_nam);
	      rpn=RPNAddNew(cc,HC_C_RELOC,misc,smem->member_class);
	      rpn->raw=RT_PTR;
	      offnode=CirNew(cc);
	      offnode->type=IC_IMM_I64;
	      offnode->imm_i64=smem->offset;
	      offnode->ic_class=cmp.internal_types[RT_I64-RT_I0];
	      offnode->raw=RT_I64;
	      CirInsBefore(cc,rpn,offnode);
	      addnode=CirNew(cc);
	      addnode->type=IC_ADD;
	      addnode->arg1=rpn->idx;
	      addnode->arg2=offnode->idx;
	      addnode->ic_class=rpn->ic_class;
	      addnode->length=CIR_ADDR_INDEX;
	      addnode->raw=RT_PTR;
	      CirInsBefore(cc,offnode,addnode);
	      dn=CirNew(cc);
	      dn->type=IC_DEREF;
	      dn->arg1=addnode->idx;
	      dn->ic_class=rpn->ic_class;
	      dn->raw=RT_I64;
      if(rpn->ic_class)
	dn->raw=rpn->ic_class->raw_type;
	      CirInsBefore(cc,addnode,dn);
	    } else if(0<=cc->local_var_entry->reg<REG_NONE) {
	      // Named hardware reg (reg R15): R15 is Cranelift's pinned register.
	      I64 pin_id=cc->local_var_entry->reg;
	      if(pin_id==15) pin_id=AIWN_PINNED_R15_ID;
	      else if(0<pin_id&&pin_id<REG_NONE&&
	              pin_id!=4&&pin_id!=5) //RSP/RBP are the stack/frame pointer
	        pin_id=AIWN_REGVAR_BASE-pin_id; //frame-slot + asm sync for Rn
	      if(pin_id<=AIWN_PINNED_R15_ID) {
	        rpn=RPNAddNew(cc,HC_C_IREG,pin_id,cc->local_var_entry->member_class);
	        rpn->imm_i64=pin_id;
	        // IC_REG's C shape: raw from the class (I64 for an untyped reg).
	        rpn->raw=RT_I64;
	        if(rpn->ic_class)
	          rpn->raw=rpn->ic_class->raw_type;
	      } else {
	        rpn=RPNAddNew(cc,HC_C_BASE_PTR,
		      cc->local_var_entry->offset,
		      cc->local_var_entry->member_class);
	      }
	    } else {
	      rpn=RPNAddNew(cc,HC_C_BASE_PTR,
		    cc->local_var_entry->offset,
		    cc->local_var_entry->member_class
		    );
	    }
	    if(rpn->type==HC_C_BASE_PTR && cc->local_var_entry->cir_local_id) {
              I64 tr=OptClassFwd(cc->local_var_entry->member_class)->raw_type;
              if(cc->local_var_entry->member_class->ptr_stars_cnt || cc->local_var_entry->fun_ptr) tr=RT_PTR;
              rpn->local_id=-((cc->local_var_entry->cir_local_id<<4)|tr);
            }
	    if(cc->local_var_entry->flags&MLF_FUN) {
//TempleOS stores Function class in ->fun_ptr for some reason(when MLF_FUN is set) 
	      rpn->ic_class=cc->local_var_entry->fun_ptr;
	    }
	    rpn->ic_dim=cc->local_var_entry->dim.next;
	    if(rpn->type==HC_C_BASE_PTR) {
	      // IC_FRAME's C shape.  The class stays parser-visible (PrsMembers
	      // resolves members through it); only the backend's raw type is
	      // finalized here.  An IC_ADDR successor is handled in RPNAdd.
	      CHashClass *fc=rpn->ic_class;
	      rpn->raw=RT_I64;
	      if(fc&&!fc->ptr_stars_cnt&&!rpn->ic_dim)
	        rpn->raw=fc->raw_type;
	      if(fc&&fc->ptr_stars_cnt&&rpn->raw==RT_I64)
	        rpn->raw=RT_PTR;
	      if(fc&&fc->ptr_stars_cnt&&fc->raw_type==RT_I64)
	        rpn->raw=RT_PTR;
	    }
	    Lex(cc);
	  } else if(cc->hash_entry) {
	    if(cc->hash_entry->type&HTT_OPCODE||cc->hash_entry->type&HTT_REG) {
	      finish=TRUE;
	      goto fin_ident;
	    }
	    if(cc->hash_entry->type&HTT_FUN) {
	      ic_fun=cc->hash_entry;
	      if(ic_fun->flags&(1<<Ff_INTERNAL)) {
	        rpn=RPNAddNew(
		      cc,
		      IC_IMM_I64,
		      cc->hash_entry(CHashFun*)->exe_addr,
		      cc->hash_entry,
		      );
	      } else if((cc->hash_entry(CHashFun*)->flags&(1<<Cf_EXTERN))||cc->flags&CCF_AOT_COMPILE) {
		if(cc->flags&CCF_AOT_COMPILE) {
		  if(cc->flags&CCF_ASM_EXPRESSIONS)
		    rpn=RPNAddNew(cc,IC_IMM_I64,0,cmp.internal_types[RT_I64-RT_I0]);
		  else
	            rpn=RPNAddNew(
		        cc,
		        IC_ADDR_IMPORT,
		        CodeMiscHashNew(cc,cc->hash_entry),
		        cc->hash_entry,
		        );
		      // C imports are relocated through CL_FinalizeRelocEx;
		      // only AOT-local symbols can use a short E8-style reference,
		      // and CodeMiscHashNew() already tags those.  Marking an import
		      // CMF_SHORT_ADDR left ->addr pointing at the relocation slot,
		      // which the post-compile walk then mistook for a CCodeMisc.
		      #ifdef TARGET_RISCV
		      if(!(cc->hash_entry->type&HTF_IMPORT)&&
			    (cc->hash_entry->type&(HTF_EXPORT|HTF_RESOLVE)))
			rpn->ic_data(CCodeMisc*)->flags|=CMF_SHORT_ADDR;
		      #endif
		} else {
		  rpn=RPNAddNew(
		      cc,
		      IC_IMM_I64,
		      &cc->hash_entry(CHashFun*)->exe_addr,
		      cmp.internal_types[RT_I64-RT_I0]
		  );
	          rpn=RPNAddNew(
		      cc,
		      IC_DEREF,
		      0,
		      cc->hash_entry,
		      );
		}
	      } else {
	        rpn=RPNAddNew(
		      cc,
		      IC_IMM_I64,
		      cc->hash_entry(CHashFun*)->exe_addr,
		      cc->hash_entry,
		      );
                // This expression captured the executable entry, not a mutable
                // extern slot. No CHashFun lifetime extends beyond the parse.
                if(!(ic_fun->type&HTF_IMPORT))
                  rpn->length=0x4B43414C; // KCAL, IC_IMM_I64 payload only
              }
	      Lex(cc);
	      next=rpn;
	      if(cc->ps->ptr&&cc->ps->stk[cc->ps->ptr].u32[0]==IC_ADDR) {
	        if(ic_fun->flags&(1<<Ff_INTERNAL)) {
//Account for &Fs->task_flags
		  if(cc->token=='('||cc->token=='.'||cc->token==TK_DEREFERENCE) {
//All is good,not '(' so continue as usal
		    if(cc->token!='(')
		      goto implicit_call;
		  } else
		    LexExcept(cc,"Can't get address of internal function at ");
	        } else {
//Continue as usual
		  //Dont derefernce to function pointer if it is a call or "&Call()->member"
		  if(cc->token=='('||cc->token=='.'||cc->token==TK_DEREFERENCE) {
		    if(cc->token!='(')
		      goto implicit_call;
		  } else {
		    rpn->ic_class=AddrOfType(rpn->ic_class); //Emulate a pointer star
		    PrsPop(cc->ps);
		    PrsPop2(cc->ps); //Arena-owned node: leave for RpnArenaFreeAll
		  }
	        }
	      } else if(cc->token!='(') {
//Is an implicit function call
	        implicit_call:
	        arity=ImplicitFunCall(cc,ic_fun,0);
	        if(ic_fun->flags&(1<<Ff_DOT_DOT_DOT)) {
#ifdef TARGET_RISCV
//An argc of 0 still needs an IC_VARGS node: it is what tells the back end
//this is a varargs call (has_vargs_node in c/backend.c's IC_CALL) and makes
//it pass an argv array.  Without it the callee's GET_VARGS_PTR reads a
//garbage pointer -- a varargs fun called as `Fun;` faults on argv[0].
		  RPNAddNew(cc,IC_IMM_I64,0); //argc=0
		  RPNAddNew(cc,IC_VARGS,0);   //empty argv
		  arity+=2;
#else
		  RPNAddNew(cc,IC_IMM_I64,0); //Add argc,argv not needed
		  arity++;
#endif
	        }
	        arity++;//Include function
	        if(ic_fun->flags&(1<<Ff_INTERNAL)) {
		  goto use_intern;
	        } else
		  RPNAddNew(
		        cc,
		        IC_CALL_INDIRECT,
		        arity,
		        ic_fun->return_class
		        );
	        goto fin_ident;
	      }
	    } else if(cc->hash_entry->type&HTT_GLBL_VAR) {
	      if(cc->hash_entry(CHashGlblVar*)->data_addr&&!(cc->flags&CCF_AOT_COMPILE)) {
	        rpn=RPNAddNew(
		      cc,
		      IC_IMM_I64,
		      cc->hash_entry(CHashGlblVar*)->data_addr,
		      cmp.internal_types[RT_I64-RT_I0],
		      );
	      } else if(cc->flags&CCF_AOT_COMPILE) {
	        if(cc->flags&CCF_ASM_EXPRESSIONS)
	          rpn=RPNAddNew(cc,IC_IMM_I64,0,cmp.internal_types[RT_I64-RT_I0]);
	        else
	          rpn=RPNAddNew(
		        cc,
		        IC_ADDR_IMPORT,
		        CodeMiscHashNew(cc,cc->hash_entry),
		        cc->hash_entry(CHashGlblVar*)->var_class,
		        );
	      } else {
		  rpn=RPNAddNew(
		      cc,
		      IC_IMM_I64,
		      &cc->hash_entry(CHashGlblVar*)->data_addr,
		      cmp.internal_types[RT_I64-RT_I0]
		  );
	          rpn=RPNAddNew(
		      cc,
		      IC_DEREF,
		      0,
		      cmp.internal_types[RT_I64-RT_I0],
		      );
	      }
	      if(cc->hash_entry(CHashGlblVar*)->fun_ptr) {
	        rpn=RPNAddNew(
		      cc,
		      IC_DEREF,
		      0,
		      cc->hash_entry(CHashGlblVar*)->fun_ptr,
		      );
	      } else {
	        rpn=RPNAddNew(
		      cc,
		      IC_DEREF,
		      0,
		      cc->hash_entry(CHashGlblVar*)->var_class,
		      );
	      }
	      rpn->ic_dim=cc->hash_entry(CHashGlblVar*)->dim.next;
	      Lex(cc);
	    } else if(cc->hash_entry->type&HTT_EXPORT_SYS_SYM) {
	        rpn=RPNAddNew(
		      cc,
		      IC_IMM_I64,
		      cc->hash_entry(CHashExport*)->val,
		      cmp.internal_types[RT_I64-RT_I0],
		      );
	      Lex(cc);
	    } else if(cc->hash_entry->type&HTT_KEYWORD) {
	      switch(cc->hash_entry(CHashGeneric *)->user_data0) {
		  break;case KW_SIZEOF:
		  idx=0;
		  while (Lex(cc)=='(')
		    idx++;
		  PrsSizeOf(cc);
		  while (idx--) {
		    if (cc->token!=')')
		      LexExcept(cc,"Missing ')' at ");
		    Lex(cc);
		  }
		  break;case KW_OFFSET:
		  idx=0;
		  while (Lex(cc)=='(')
		    idx++;
		  PrsOffsetOf(cc);
		  while (idx--) {
		    if (cc->token!=')')
		      LexExcept(cc,"Missing ')' at ");
		    Lex(cc);
		  }
		  break;default:
		  LexExcept(cc,"Unexpected keyword at: ");
	      }
	    } else {
	      LexExcept(cc,"Unknown symbol at ");
	    }
	  } else
	    LexExcept(cc,"Unknown symbol at ");
	  rpn=cc->ir->node[cc->coc.coc_ir_head->next];
	  if(ic_dim=rpn->ic_dim) {
	    RPNAddNew(cc,IC_ADDR,,,TRUE);
//IC_ADDR of IC_DEREF will cancel each other out,so re-assign the dim
	    rpn=cc->ir->node[cc->coc.coc_ir_head->next];
	    rpn->ic_dim=ic_dim;
	  }
fin_ident:
	  next=cc->ir->node[cc->coc.coc_ir_head->next];
	  if(next->idx&&next->ic_class->type&HTT_FUN) {
	    flags|=PEF_FUN_BEFORE;
	  } else
	    flags&=~PEF_FUN_BEFORE;
fin_ident_final:;
	  break;end:
        flags&=~PEF_ADDR_OF;
        break;default:
        goto fin;
    }
  }
fin:
  PushOpers(cc,PREC_NULL<<32,TRUE);
  if(!_ps) {
    cc->ps->stk[0]=prs_stk_free(I64);
    prs_stk_free=cc->ps;
  }
  cc->ps=old;
  return cc->ir->node[cc->coc.coc_ir_head->next]!=orig_next;
}

U0 ParserTest() {
  CCmpCtrl *cctrl=CmpCtrlNew(
    "1+3/4+5 ",
    CCF_DONT_FREE_BUF,
    "TEST.HC"
  );
  Lex(cctrl);
  cctrl->coc.coc_ir_head=CirNewHead(cctrl);
  PrsExpression(cctrl,NULL,0);
  DumpRPN(cctrl,cctrl->ir->node[cctrl->coc.coc_ir_head->next]);
  cctrl=CmpCtrlNew(
    "(1+(3))/(4+5) ",
    CCF_DONT_FREE_BUF,
    "TEST.HC"
  );
  Lex(cctrl);
  cctrl->coc.coc_ir_head=CirNewHead(cctrl);
  PrsExpression(cctrl,NULL,0);
  "FIN2\n";
  DumpRPN(cctrl,cctrl->ir->node[cctrl->coc.coc_ir_head->next]);
  cctrl=CmpCtrlNew(
    "(1+2)(I64i*)[3+4] ",
    CCF_DONT_FREE_BUF,
    "TEST.HC"
  );
  Lex(cctrl);
  cctrl->coc.coc_ir_head=CirNewHead(cctrl);
  PrsExpression(cctrl,NULL,0);
  DumpRPN(cctrl,cctrl->ir->node[cctrl->coc.coc_ir_head->next]);  
}

// Constant folding for LexExpression*.  A global flag tells the eval
// wrappers that the expression was folded and no machine code was emitted.
Bool LexConstFold(CCmpCtrl *cc,I64 *_val,I64 *_type)
{
  CIRNode *head=cc->coc.coc_ir_head;
  CIRNode *r;
  I64 stk[64],ty[64],sp=0,i,a,b;
  F64 af;
  CCodeMisc *fold_m;
  U8 *fold_str;
// NOTE: the structural chain is newest-first via ->next; execution order is
// oldest-first via ->prev (see CirOrderRebuild).  IC_RET is inserted last, so
// walking ->next would see it first and bail before folding anything.
  for(i=head->prev;i&&i!=head->idx;i=r->prev) {
    r=cc->ir->node[i];
    if(r->type==IC_RET)
      break;
    switch(r->type) {
      case IC_IMM_I64:
	if(sp>=64) return FALSE;
	stk[sp]=r->imm_i64; ty[sp++]=0;
	break;
      case IC_IMM_F64:
	if(sp>=64) return FALSE;
	stk[sp]=r->imm_f64(I64); ty[sp++]=1;
	break;
      case IC_STR_CONST:
// The JIT lowering of IC_STR_CONST copies the literal into the default heap
// via A_CALLOC and returns its address.  Do the same here so string tables
// (x86_op_name[], x86_op_op_disp_name[]) skip Cranelift as well.
        if(sp>=64) return FALSE;
        fold_m=r->ic_data(CCodeMisc *);
        if(!fold_m) return FALSE;
        fold_str=__CAlloc(fold_m->st_len+1,NULL);
        MemCpy(fold_str,fold_m->str,fold_m->st_len);
        fold_str[fold_m->st_len]=0;
        stk[sp]=fold_str; ty[sp++]=0;
        break;
      case IC_UNARY_MINUS:
	if(sp<1) return FALSE;
	if(ty[sp-1]) { af=stk[sp-1](F64); stk[sp-1]=(-af)(I64); }
	else stk[sp-1]=-stk[sp-1];
	break;
      case IC_COM:
	if(sp<1||ty[sp-1]) return FALSE;
	stk[sp-1]=~stk[sp-1];
	break;
      case IC_NOT:
	if(sp<1) return FALSE;
	stk[sp-1]=!stk[sp-1];
	break;
      case IC_ADD: case IC_SUB: case IC_MUL: case IC_DIV: case IC_MOD:
      case IC_AND: case IC_OR: case IC_XOR: case IC_SHL: case IC_SHR:
      case IC_EQU_EQU: case IC_NOT_EQU: case IC_LESS: case IC_GREATER:
      case IC_LESS_EQU: case IC_GREATER_EQU:
	if(sp<2) return FALSE;
	b=stk[--sp]; a=stk[--sp];
	if(ty[sp]||ty[sp+1]) return FALSE;
	switch(r->type) {
	  case IC_ADD: a+=b; break;
	  case IC_SUB: a-=b; break;
	  case IC_MUL: a*=b; break;
	  case IC_DIV: if(!b) return FALSE; a/=b; break;
	  case IC_MOD: if(!b) return FALSE; a%=b; break;
	  case IC_AND: a&=b; break;
	  case IC_OR: a|=b; break;
	  case IC_XOR: a^=b; break;
	  case IC_SHL: a<<=b; break;
	  case IC_SHR: a>>=b; break;
	  case IC_EQU_EQU: a=a==b; break;
	  case IC_NOT_EQU: a=a!=b; break;
	  case IC_LESS: a=a<b; break;
	  case IC_GREATER: a=a>b; break;
	  case IC_LESS_EQU: a=a<=b; break;
	  case IC_GREATER_EQU: a=a>=b; break;
	}
	stk[sp++]=a; ty[sp-1]=0;
	break;
      default:
	return FALSE;
    }
  }
  if(sp!=1) return FALSE;
  *_val=stk[0];
  if(_type) {
    if(ty[0]) *_type=RT_F64;
    else *_type=RT_I64;
  }
  return TRUE;
}

#ifdef TARGET_WASM
#define AIWN_JIT_LEX_EXPR 1
#endif
#ifdef TARGET_E2K
#define AIWN_JIT_LEX_EXPR 1
#endif
U8 *LexExpression2BinEx(CCmpCtrl *cc,I64 *_type=NULL,I64 *_const_val=NULL)
{//Compile cc expression. You call the code.
  U8 *res=NULL;
  I64 size;
  CHashFun *old_fun;
#ifdef AIWN_JIT_LEX_EXPR
  I64 old_flags;
#endif
  Bool old_trace=LBtr(&cc->flags,CCf_PASS_TRACE_PRESENT);
  COCPush(cc);
  COCInit(cc);
  if (PrsExpression(cc,NULL,PEF_NO_COMMA)) {
    RPNAddNew(cc,IC_RET,0,AssignRawTypeToNode(cc,cc->ir->node[cc->coc.coc_ir_head->next]),FALSE);
    lex_fold_hit=FALSE;
    if (_const_val && LexConstFold(cc,_const_val,_type)) {
      lex_fold_hit=TRUE;
      goto lex_fold_done;
    }
    old_fun=cc->htc.fun; //Changed by nroot
    cc->htc.fun=NULL;
#ifdef AIWN_JIT_LEX_EXPR
    /* Default arguments and LexExpression are executed by the compiler,
       never appended to the AOT image. WASM needs a live table index.
       E2K needs the actual JIT page residue, not the current AOT cursor,
       and must not append relocations for this transient expression. */
    old_flags=cc->flags;
    cc->flags&=~CCF_AOT_COMPILE;
#endif
    res=AiwniosCompile(cc);
#ifdef AIWN_JIT_LEX_EXPR
    cc->flags=old_flags;
#endif
    cc->htc.fun=old_fun;
    if(_type) *_type=AssignRawTypeToNode(cc,cc->ir->node[cc->coc.coc_ir_head->next])->raw_type; 
  } else
    res=NULL;
lex_fold_done:
  COCPop(cc);
  if(old_trace)
    LBts(&cc->flags,CCf_PASS_TRACE_PRESENT);
  else
    LBtr(&cc->flags,CCf_PASS_TRACE_PRESENT);
  return res;
}

U8 *LexExpression2Bin(CCmpCtrl *cc,I64 *_type=NULL)
{
  return LexExpression2BinEx(cc,_type,NULL);
}

Bool IsLexExpression2Bin(CCmpCtrl *cc,U8 **_machine_code)
{//Compile cc expression to bin. Return err status.
  return !!(*_machine_code=LexExpression2Bin(cc));
}

I64 LexExpressionI64(CCmpCtrl *cc)
{//Compile cc expression, forcing to I64 and eval.
  I64 (*machine_code)();
  I64 res,type,constant;
  machine_code=LexExpression2BinEx(cc,&type,&constant);
  if (lex_fold_hit) {
    if (type==RT_F64) return ToI64(constant(F64));
    return constant;
  }
  if (machine_code) {
    res=(*machine_code)();
#ifndef TARGET_WASM
    Free(machine_code); /* wasm machine_code is a table index, not a heap block */
#endif
    if (type==RT_F64)
      res=ToI64(res(F64));
  } else
    res=0;
  return res;
}

F64 LexExpressionF64(CCmpCtrl *cc)
{//Compile cc expression, forcing to F64 and eval.
  I64 (*machine_code)();
  I64 res,type,constant;
  machine_code=LexExpression2BinEx(cc,&type,&constant);
  if (lex_fold_hit) {
    if (type==RT_F64) return constant(F64);
    return ToF64(constant);
  }
  if (machine_code) {
    res=(*machine_code)();
#ifndef TARGET_WASM
    Free(machine_code); /* wasm machine_code is a table index, not a heap block */
#endif
    if (type!=RT_F64)
      res(F64)=ToF64(res);
  } else
    res=0;
  return res(F64);
}

I64 LexExpression(CCmpCtrl *cc)
{//Compile cc expression and eval.  Might be I64 or F64: return raw bits.
  I64 (*machine_code)();
  I64 res,constant;
  machine_code=LexExpression2BinEx(cc,NULL,&constant);
  if (lex_fold_hit)
    return constant;
  if (machine_code) {
    res=(*machine_code)();
#ifndef TARGET_WASM
    Free(machine_code); /* wasm machine_code is a table index, not a heap block */
#endif
  } else
    res=0;
  return res;
}

CIRNode *RPNNext(CCmpCtrl *cc,CIRNode *rpn) {
  I64 i,to;
  if(rpn->type==HC_C_SCOPE_END&&rpn->arg1)
    return cc->ir->node[cc->ir->node[rpn->arg1]->next];
  if(rpn->type==HC_C_SELECT)
    return RPNNext(cc,RPNNext(cc,RPNNext(cc,cc->ir->node[rpn->next])));
  switch(intermediate_code_table[rpn->type].arg_cnt) {
    break;case IS_0_ARG:
      return cc->ir->node[rpn->next];
    break;case IS_1_ARG:
      return RPNNext(cc,cc->ir->node[rpn->next]);
    break;case IS_2_ARG:
      return RPNNext(cc,RPNNext(cc,cc->ir->node[rpn->next]));
    break;case IS_V_ARG:
    to=rpn->ic_data;
    rpn=cc->ir->node[rpn->next];
    for(i=0;i!=to;i++)
      rpn=RPNNext(cc,rpn);
    return rpn;
  }
}
CIRNode *RPNArgN(CCmpCtrl *cc,CIRNode *rpn,I64 arg) {
  I64 i;
  rpn=cc->ir->node[rpn->next];
  for(i=0;i!=arg;i++) {
    rpn=RPNNext(cc,rpn);
  }
  return rpn;
}
