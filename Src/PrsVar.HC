static I64 PrsCastScalarBits(I64 r,I64 src_rt,I64 dst_rt)
{
  if (src_rt==RT_F64 && dst_rt!=RT_F64)
    return r(F64);
  if (src_rt!=RT_F64 && dst_rt==RT_F64) {
    F64 f=r;
    return f(I64);
  }
  return r;
}

static U0 PrsEmitInitThunk(CCmpCtrl *cc,I64 (*machine_code)(),I64 size)
{
  if (!machine_code) return;
#ifdef TARGET_WASM
  AOTAddIE(cc,IET_MAIN,NULL,machine_code(I64)); /* table index; blob already queued */
#else
  AOTAddIE(cc,IET_MAIN,NULL,cc->aotc->rip);
  AOTStoreCodeBuf(cc,machine_code(U8 *),size);
  Free(machine_code);
#endif
}

static Bool PrsCanCirLocal(CCmpCtrl *cc,CHashClass *tmpc,CMemberLst *tmpm,I64 limit)
{
  CHashClass *mc=tmpm->member_class;
  I64 rt;
  if (tmpc->member_cnt>limit || tmpm->reg==REG_NONE ||
      (0<=tmpm->reg<REG_NONE) || tmpm->dim.next ||
      (cc->opts&(1<<OPTf_NO_REG_VAR)))
    return FALSE;
  if (tmpm->fun_ptr || mc->ptr_stars_cnt)
    return TRUE;
  rt=OptClassFwd(mc)->raw_type;
  return (mc->size==8 && RT_I64<=rt<=RT_U64) || rt==RT_F64;
}

U0 PrsVarInit(CCmpCtrl *cc,U8 **_dst,CHashClass *tmpc,CArrayDim *tmpad,
	U8 *data_addr_rip,U8 **_base,Bool data_heap,I64 pass,CHash *to)
{
  U8 *dst=*_dst;
  I64 (*machine_code)();
  I64 i,j,r,old_flags,type,size,constant;
  CMemberLst *tmpm;
  CIRNode *rpn;
  CIntermediateCode *tmpi;
  CAOTCtrl *aotc=cc->aotc;
  CAOTAbsAddr *tmpa;
  CCodeMisc *cm;
  CAOTImportExport *tmpie;
  Bool is_str;
  	
  tmpc=OptClassFwd(tmpc);
  if (tmpm=tmpc->member_lst_and_root) {
    LexExpectTok(cc,'{',"Expecting '{' at ");
    LexPopNoRestore(cc);
    LexPush(cc);
    Lex(cc);
    while (tmpm) {
      if (tmpm->flags&MLF_BITFIELD)
        LexExcept(cc,"Use member assignments to initialize bitfields at ");
      PrsVarInit2(cc,&dst,tmpm->member_class,&tmpm->dim,
	    data_addr_rip,_base,data_heap,pass,to);
      if (cc->token==',')
	Lex(cc);
      tmpm=tmpm->next;
    }
    LexPopNoRestore(cc);
    LexExpectTokEat(cc,'}',"Missing '}' at ");
  } else {
    is_str = tmpc->ptr_stars_cnt==1 &&
      ((tmpc-1)->raw_type==RT_I8 || (tmpc-1)->raw_type==RT_U8) &&
      !tmpad && cc->token==TK_STR;
    old_flags=cc->flags;
    cc->flags=CCF_NO_ABSS | cc->flags &
      ~(CCF_AOT_COMPILE|CCF_HAS_MISC_DATA|CCF_NOT_CONST);
    machine_code=LexExpression2BinEx(cc,&type,&constant);
// Pure constant initializers need no Cranelift JIT.  Generated tables such
// as X64Opcodes.HC have tens of thousands of these, and compiling each one
// dominates their parse time.  AOT mode needs the full compile path because
// it emits an assignment thunk instead of storing the constant directly.
    if (lex_fold_hit && !(old_flags&CCF_AOT_COMPILE)) {
      LexPopNoRestore(cc);
      r=PrsCastScalarBits(constant,type,tmpc->raw_type);
      EMemCpy(dst,&r,tmpc->size);
      dst+=tmpc->size;
      cc->flags=cc->flags&~CCF_NO_ABSS|old_flags&
        (CCF_HAS_MISC_DATA|CCF_AOT_COMPILE);
      *_dst=dst;
      return;
    }
    if (old_flags&CCF_AOT_COMPILE) {
      cc->flags=cc->flags&~CCF_NO_ABSS|CCF_AOT_COMPILE;
#ifndef TARGET_WASM
      Free(machine_code);
#endif
      if (pass==2) {
        MemSet(dst,0,tmpc->size);
        LexPopRestore(cc);
        Lex(cc);
        COCPush(cc);
        COCInit(cc);
        if (to) {
          cm=CodeMiscHashNew(cc,to);
          cm->offset=dst-*_base;
          RPNAddNew(cc,IC_ADDR_IMPORT,cm,tmpc+1,FALSE);
          RPNAddNew(cc,IC_DEREF,0,tmpc,FALSE);
        }
        if (cc->token==',') //DUMB FIX by nroot
          Lex(cc);
        if (!PrsExpression(cc,NULL,PEF_NO_COMMA)) //Changed by nroot
          throw('Compiler');
        if (to) {
          RPNAddNew(cc,IC_ASSIGN,,tmpc,FALSE);
          RPNAddNew(cc,IC_RET,0,tmpc,FALSE);
          PrsAlignAOTCode4(cc);
          machine_code=COCCompile(cc,&size,NULL,NULL);
          PrsEmitInitThunk(cc,machine_code,size);
        }
        COCPop(cc);
      } else
        LexPopNoRestore(cc);
    } else {
      LexPopNoRestore(cc);
      if (!machine_code)
        throw('Compiler');
      r=(*machine_code)();
#ifndef TARGET_WASM
      if ((!(cc->flags & CCF_HAS_MISC_DATA)||pass==1) && !is_str)
        Free(machine_code); /* wasm machine_code is a table index, not a heap block */
#endif
      r=PrsCastScalarBits(r,type,tmpc->raw_type);
      EMemCpy(dst,&r,tmpc->size);
    }
    dst+=tmpc->size;
    cc->flags=cc->flags&
	  ~CCF_NO_ABSS|old_flags&(CCF_HAS_MISC_DATA|CCF_AOT_COMPILE);
  }
  *_dst=dst;
}

class CVI2
{
  CVI2 *next,*last;
  U0 base;
};

U0 PrsVarInit2(CCmpCtrl *cc,U8 **_dst,CHashClass *tmpc,
	CArrayDim *tmpad,U8 *data_addr_rip,U8 **_base,Bool data_heap,I64 pass,CHash *to)
{
  I64 i,j,cnt;
  U8 *st,*_b;
  CVI2 head,*tmpvi,*tmpvi1;
  CArrayDim *tmpad1;
  tmpc=OptClassFwd(tmpc);
  if (tmpad1=tmpad->next) {
    if (!tmpc->ptr_stars_cnt &&
	  (tmpc->raw_type==RT_I8 || tmpc->raw_type==RT_U8) &&
	  cc->token==TK_STR) {
      LexPopNoRestore(cc);
      st=LexExtStr(cc,&i);
      if (tmpad1->cnt<0) {//[]
	tmpad1->cnt=i;
	tmpad->total_cnt=i*tmpad1->total_cnt;
	Free(*_base);
	*_base=MAlloc(i);
      MemCpy(*_base,st,i);
	*_dst=*_base+i;
      } else {
	MemCpy(*_dst,st,tmpad1->cnt);
	*_dst+=tmpad1->cnt;
      }
      Free(st);
      LexPush(cc);
    } else {
      if (cc->token=='{') {
	LexPopNoRestore(cc);
	LexPush(cc);
	Lex(cc);
      }
      if (tmpad1->cnt<0) {//[]
	QueInit(&head);
	cnt=0;
	while (cc->token!='}') {
	  tmpvi=MAlloc(offset(CVI2.base)+tmpad1->total_cnt*tmpc->size);
	  _b=&tmpvi->base;
	  PrsVarInit2(cc,&_b,tmpc,tmpad1,data_addr_rip,_base,data_heap,pass,to);
	  QueIns(tmpvi,head.last);
	  if (cc->token==',')
	    Lex(cc);
	  cnt++;
	}
	Lex(cc); //skip '}'
	tmpad1->cnt=cnt;
	tmpad->total_cnt=cnt*tmpad1->total_cnt;
	j=tmpad1->total_cnt*tmpc->size;
	i=cnt*j;
	Free(*_base);
	*_base=_b=MAlloc(i);
	tmpvi=head.next;
	while (tmpvi!=&head) {
	  tmpvi1=tmpvi->next;
	  MemCpy(_b,&tmpvi->base,j);
	  _b+=j;
	  Free(tmpvi);
	  tmpvi=tmpvi1;
	}
	*_dst=_b;
      } else {
	for (i=0;i<tmpad1->cnt;i++) {
	  PrsVarInit2(cc,_dst,tmpc,tmpad1,data_addr_rip,_base,data_heap,pass,to);
	  if (tmpad1->cnt>1 && cc->token==',')
	    Lex(cc);
	}
	if (cc->token=='}')
	  Lex(cc);
      }
    }
  } else {
    PrsVarInit(cc,_dst,tmpc,tmpad1,data_addr_rip,_base,data_heap,pass,to);
    LexPush(cc);
  }
}

U0 PrsGlblInit(CCmpCtrl *cc,CHashGlblVar *tmpg,I64 pass)
{
  U8 *dst=tmpg->data_addr;
  PrsVarInit2(cc,&dst,tmpg->var_class,&tmpg->dim,
	tmpg->data_addr_rip,&tmpg->data_addr,
	(cc->opts&(1<<OPTf_GLBLS_ON_DATA_HEAP))!=0||
	(cc->flags&CCF_AOT_COMPILE)!=0,pass,tmpg);
}

U0 PrsStaticInit(CCmpCtrl *cc,CMemberLst *tmpm,I64 pass)
{
  U8 *dst=tmpm->static_data;
  CHashClass *tmpc=tmpm->member_class;
  CHashFun *old_fun=cc->htc.fun; //Added by nroot,DONT ALLOW COCCompile to pick up function args
  I64 (*machine_code)();
  I64 i,size;
  CAOTImportExport *tmpie;

  cc->htc.fun=NULL;

  if (cc->flags&CCF_AOT_COMPILE && pass==2) {
    COCPush(cc);
    COCInit(cc);
  }
  PrsVarInit2(cc,&dst,tmpc,&tmpm->dim,tmpm->static_data_rip,
        &tmpm->static_data,(cc->flags&CCF_AOT_COMPILE)!=0,pass,NULL);
  if (cc->flags&CCF_AOT_COMPILE && pass==2) {
    if (cc->coc.coc_ir_head->next!=cc->coc.coc_ir_head->idx) {
      RPNAddNew(cc,IC_RET,,AssignRawTypeToNode(cc,cc->ir->node[cc->coc.coc_ir_head->next]),FALSE);
      PrsAlignAOTCode4(cc);
      machine_code=COCCompile(cc,&size,NULL,NULL);
      PrsEmitInitThunk(cc,machine_code,size);
    } //TODO: else del misc?
    COCPop(cc);
  }

  cc->htc.fun=old_fun;
}

U0 PrsArrayDims(CCmpCtrl *cc,I64 mode,CArrayDim *dim)
{//dim->next!=0 for array
  CArrayDim *tmpad,*tmpad1;
  I64 j;
  dim->next=NULL;
  dim->cnt=0;
  dim->total_cnt=1;
  tmpad1=&dim->next;
  if (cc->token=='[') {
    if (mode.u8[1]==PRS1B_FUN_ARG)
      LexExcept(cc,"No arrays in fun args at ");
    do {
      if (Lex(cc)==']' && !dim->next)
	j=0;
      else {
	if ((j=LexExpressionI64(cc))<0)
	  LexExcept(cc,"Invalid array size at ");
      }
      tmpad=MAlloc(sizeof(CArrayDim));
      tmpad->next=NULL;
      tmpad1=&dim;
      do {
      //
      //Nroot Fix,getting addres of &dim is an 8byte ptr,SO DONT WRITE INTO IT IT
      // [RBP]
      // [RBP-8] &dim(writing a member may corrupt RBP)
      //
      if(&dim!=tmpad1)
        tmpad1->total_cnt*=j;
	if (!tmpad1->next) {
	  tmpad1->next=tmpad;
	  break;
	}
	tmpad1=tmpad1->next;
      } while (tmpad1);
      tmpad1=tmpad;
      tmpad->cnt=j;
      tmpad->total_cnt=1;
      LexExpectTok(cc,']',"Missing ']' at ");
    } while (Lex(cc)=='[');
  }
}

CHashClass *PrsType(CCmpCtrl *cc,CHashClass **_tmpc1,
  I64 *_mode,CMemberLst *tmpm,U8 **_ident,CHashFun **_fun_ptr,
  CHashExport **_tmpex,CArrayDim *tmpad,I64 fsp_flags)
{
  I64 k,ptr_stars_cnt,mode=*_mode;
  CHashClass *tmpc1=*_tmpc1,*tmpc2;
  CHashFun *fun_ptr=NULL;
  CHashExport *tmpex=NULL;

  pt_start:
  if (!tmpc1 || !(tmpc1->type & (HTT_CLASS|HTT_INTERNAL_TYPE)))
    LexExcept(cc,"Invalid class at ");

  ptr_stars_cnt=0;
  while (cc->token=='*') {
    if (mode.u8[1]) {
      LexPopNoRestore(cc);
      LexPush(cc);
    }
    Lex(cc);
    tmpc1++;
    if (++ptr_stars_cnt>PTR_STARS_NUM)
      LexExcept(cc,"Too many *'s at ");
  }

  k=PrsKeyWord(cc);
  if (k==KW_UNION || k==KW_CLASS) {
    Lex(cc);
    tmpc2=PrsClass(cc,k,fsp_flags,mode&255==PRS0_EXTERN);
    tmpc2->fwd_class=tmpc1;
    tmpc1=tmpc2;
    if (_tmpc1) *_tmpc1=tmpc1;
    mode=PRS0_NULL|PRS1_NULL;
    goto pt_start;
  }

  if (cc->token=='(') {
    if (Lex(cc)!='*')
      LexExcept(cc,"Expecting '*' at ");
    ptr_stars_cnt=1; //fun_ptr
    while (Lex(cc)=='*')
      ptr_stars_cnt++; //fun_ptr
    if (ptr_stars_cnt>PTR_STARS_NUM)
      LexExcept(cc,"Too many *'s at ");
  } else
    ptr_stars_cnt=-1; //fun_ptr

  if (_ident) {
    if (cc->token==TK_IDENT) {
      tmpex=cc->hash_entry;
      *_ident=cc->cur_str;
      cc->cur_str=NULL;
      Lex(cc);
    } else {
      if (!mode.u8[1])
	*_ident=NULL;
      else if (cc->token==',' || cc->token==';' || cc->token==')') {
	tmpex=NULL;
	*_ident=StrNew("_anon_");
	tmpm->flags|=MLF_NO_UNUSED_WARN;
      } else
	LexExcept(cc,"Expecting identifier at ");
    }
  }

  if (ptr_stars_cnt>=0) { //fun_ptr
    LexExpectTokEat(cc,')',"Missing ')' at ");
    LexExpectTok(cc,'(',"Expecting '(' at ");
    fun_ptr=PrsFunJoin(cc,tmpc1,NULL,fsp_flags)+ptr_stars_cnt;
    tmpc1=cmp.internal_types[RT_PTR-RT_I0]+ptr_stars_cnt;
  }
  PrsArrayDims(cc,mode,tmpad);

  tmpc2=OptClassFwd(tmpc1);
  if (tmpc2->ptr_stars_cnt) {
    tmpc2-=tmpc2->ptr_stars_cnt;
    if (tmpc2->type&HTT_INTERNAL_TYPE && !tmpc2->size)
      LexWarn(cc,"use \"U8 *\" instead of \"U0 *\" at ");
  }

  if (_mode)	*_mode=mode;
  if (_fun_ptr)	*_fun_ptr=fun_ptr;
  if (_tmpex)	*_tmpex=tmpex;
  return tmpc1;
}

static U0 PrsAddDotArg(CCmpCtrl *cc,CHashFun *tmpf,I64 _reg,U8 *name,CHashClass *cls,I64 sz)
{
  CMemberLst *tmpm=MemberLstNew(_reg);
  tmpm->flags=MLF_DOT_DOT_DOT;
  tmpm->member_class=cls;
  tmpm->str=StrNew(name);
  tmpm->offset=tmpf->size;
  tmpm->size=sz;
  tmpf->size+=8;
  tmpm->dim.total_cnt=1;
  MemberAdd(cc,tmpm,tmpf,PRS1B_FUN_ARG);
}

U0 PrsDotDotDot(CCmpCtrl *cc,CHashFun *tmpf,I64 _reg)
{
  CHashClass *i64_cls=cmp.internal_types[RT_I64-RT_I0];
  LBts(&tmpf->flags,Ff_DOT_DOT_DOT);
  Lex(cc);
  PrsAddDotArg(cc,tmpf,_reg,"argc",i64_cls,8);
  PrsAddDotArg(cc,tmpf,_reg,"argv",i64_cls+1,1);
  if (cc->token==')')
    Lex(cc);
}

U0 PrsVarLst(CCmpCtrl *cc,CHashClass *tmpc,I64 mode,I64 union_base=0)
{
  I64 i,k,old_flags=cc->flags,old_flags2,type,_reg;
  CHashClass *tmpc1,*tmpc2;
  CHash *tmph;
  CMemberLst *tmpm;
  CMemberLstMeta *tmp_meta;
  U8 *(*machine_code)();
  Bool undef_array_size,first;
  I64 bf_used=0,bf_size=0,bf_base=0,bf_width,bf_offset,bf_raw;
  cc->flags|=CCF_DONT_MAKE_RES;
  if (mode.u8[1]==PRS1B_CLASS)
    cc->flags|=CCF_CLASS_DOL_OFFSET;
  if ((mode.u8[1]!=PRS1B_LOCAL_VAR && mode.u8[1]!=PRS1B_STATIC_LOCAL_VAR ||
	mode&PRSF_UNION) && (cc->token=='(' || cc->token=='{'))
    Lex(cc);
  while (TRUE) {
    cc->class_dol_offset = mode&PRSF_UNION ? union_base : tmpc->size;
    while (cc->token==';')
      Lex(cc);
    while (cc->token=='\d') {
      bf_used=bf_size=0;
      if (Lex(cc)!='=') //skip $$
	LexExcept(cc,"Expecting '=' at ");
      Lex(cc); //skip =
      cc->class_dol_offset=LexExpression(cc);
      if (-cc->class_dol_offset>tmpc->neg_offset)
	tmpc->neg_offset=-cc->class_dol_offset;
      if (mode&PRSF_UNION)
	union_base=cc->class_dol_offset;
      else
	tmpc->size=cc->class_dol_offset;
      LexExpectTokEat(cc,';',"Missing ';' at");
    }
    if (cc->token==')' || cc->token=='}') {
      Lex(cc);
      goto pvl_done;
    }
    _reg=REG_UNDEF;
pvl_restart1:
    switch (PrsKeyWord(cc)) {
      case KW_REG:
#ifdef TARGET_E2K
      case KW_NOREG:
	LexExcept(cc,"Explicit reg/noreg variables are unavailable on e2k at ");
#else
	Bts(&tmpc->flags,Cf_EXPLICIT_REG);
	_reg=REG_ALLOC;
	if (Lex(cc)==TK_IDENT) {
	  k=DefineMatch(cc->cur_str,"ST_U64_REGS");
	  if (k>=0) {
#ifdef TARGET_WASM
	    LexExcept(cc,"Explicit physical register variables are unavailable on wasm at ");
#else
	    _reg=k;
	    Lex(cc);
#endif
	  }
	}
	goto pvl_restart1;
      case KW_NOREG:
	Bts(&tmpc->flags,Cf_EXPLICIT_REG);
	_reg=REG_NONE;
	Lex(cc);
	goto pvl_restart1;
#endif
    }

    if (cc->token==TK_ELLIPSIS && mode.u8[1]==PRS1B_FUN_ARG) {
      PrsDotDotDot(cc,tmpc,_reg);
      goto pvl_done;
    }
    tmph = cc->token==TK_IDENT ? cc->hash_entry : NULL;
    if (!tmph)
      LexExcept(cc,"Expecting type at ");
    k=PrsKeyWord(cc);
    if (k==KW_UNION) {
      bf_used=bf_size=0;
      Lex(cc);
      PrsVarLst(cc,tmpc,mode|PRSF_UNION,mode&PRSF_UNION ? union_base : tmpc->size);
    } else if (k==KW_CLASS && mode.u8[1]==PRS1B_CLASS) {
      // Anonymous nested class inside a union/class (e.g., big-endian padding
      // so CDocEntryBase.type_u8 aliases the LSB of U32 type).
      bf_used=bf_size=0;
      Lex(cc);
      if (mode&PRSF_UNION) {
        i=tmpc->size;
        tmpc->size=union_base;
        PrsVarLst(cc,tmpc,mode&~PRSF_UNION,union_base);
        if (tmpc->size<i) tmpc->size=i;
      } else
        PrsVarLst(cc,tmpc,mode&~PRSF_UNION,tmpc->size);
    } else {
      if (!(tmph->type & (HTT_CLASS|HTT_INTERNAL_TYPE)))
	LexExcept(cc,"Expecting type at ");
      first=TRUE;
pvl_restart2:
      tmpc1=tmph;
      LexPush(cc);
      Lex(cc); //skip type or ','
      tmpm=MemberLstNew(_reg);
      _reg=REG_UNDEF;
      if (mode.u8[1]==PRS1B_STATIC_LOCAL_VAR) {
	tmpm->flags|=MLF_STATIC;
	tmpm->reg=REG_NONE;
      }
      if (mode.u8[1]==PRS1B_FUN_ARG || mode.u8[1]==PRS1B_LOCAL_VAR) {
pvl_restart3:
	switch (PrsKeyWord(cc)) {
	  case KW_REG:
#ifdef TARGET_E2K
	  case KW_NOREG:
	    LexExcept(cc,"Explicit reg/noreg variables are unavailable on e2k at ");
#else
	    tmpm->reg=REG_ALLOC;
	    LexPopNoRestore(cc);
	    LexPush(cc);
	    if (Lex(cc)==TK_IDENT) {
	      k=DefineMatch(cc->cur_str,"ST_U64_REGS");
	      if (k>=0) {
#ifdef TARGET_WASM
		LexExcept(cc,"Explicit physical register variables are unavailable on wasm at ");
#else
		tmpm->reg=k;
		LexPopNoRestore(cc);
		LexPush(cc);
		Lex(cc);
#endif
	      }
	    }
	    goto pvl_restart3;
	  case KW_NOREG:
	    tmpm->reg=REG_NONE;
	    LexPopNoRestore(cc);
	    LexPush(cc);
	    Lex(cc);
	    goto pvl_restart3;
#endif
	}
      }
      tmpm->member_class=PrsType(cc,&tmpc1,&mode,tmpm,&tmpm->str,
	    &tmpm->fun_ptr,NULL,&tmpm->dim,0);
      if (tmpm->fun_ptr)
	tmpm->flags|=MLF_FUN;
      MemberAdd(cc,tmpm,tmpc,first ? mode.u8[1] : PRS1B_NULL);
      tmpc->member_cnt++;
      if(mode.u8[1]==PRS1B_LOCAL_VAR &&
         (tmpm->dim.next || (tmpm->member_class && tmpm->member_class->member_cnt)))
        Bts(&tmpc->flags,Cf_FRAME_ADDR_TAKEN);
      // Source identity only; no allocation, sorting or register scoring.
      if (!(mode&PRSF_UNION)) {
        if (mode.u8[1]==PRS1B_LOCAL_VAR && PrsCanCirLocal(cc,tmpc,tmpm,127))
          tmpm->cir_local_id=tmpc->member_cnt;
        else if (mode.u8[1]==PRS1B_FUN_ARG && cc->token!='=' &&
                 PrsCanCirLocal(cc,tmpc,tmpm,CIR_VALUE_ARG_LIMIT))
          tmpm->cir_local_id=CIR_VALUE_ARG_BIAS+tmpc->member_cnt-1;
      }
      if (mode.u8[1]==PRS1B_STATIC_LOCAL_VAR) {
	// The statics census happens at declaration time so the IR emitter can
	// bake the member's slot offset into its ADD immediate.  Walk the
	// function's members in declaration order, exactly like the old census.
	CMemberLst *sm;
	I64 soff=0,ssz;
	sm=NULL;
	if (cc->htc.fun)
	  sm=cc->htc.fun->member_lst_and_root;
	for (;sm&&sm!=tmpm;sm=sm->next) {
	  if (sm->flags&MLF_STATIC) {
	    soff+=sm->member_class->size*sm->dim.total_cnt;
	    if (soff&7) soff+=8-(soff&7);
	  }
	}
	tmpm->offset=soff;
	ssz=soff+tmpm->member_class->size*tmpm->dim.total_cnt;
	if (ssz&7) ssz+=8-(ssz&7);
	cc->aiwn_statics_sz=ssz;
      }

      tmpc2=tmpm->member_class;
      i=tmpc2->size*tmpm->dim.total_cnt;
      switch (mode.u8[1]) {
	case PRS1B_STATIC_LOCAL_VAR:
	  if (i<0) {
	    i=0;
	    undef_array_size=TRUE;
	  } else
	    undef_array_size=FALSE;
	  if (mode&PRSF_UNION)
	    LexExcept(cc,"Static unions are not implemented ");
	  k=(i+7)&~7;
	  tmpm->static_data=MAlloc(k);
	  if (cc->flags&CCF_AOT_COMPILE)	{ //TODO gutted by nroot
	    AOTSwitchSection(cc,2);
	    tmpm->static_data_rip=cc->aotc->rip;
	    k>>=3;
	    while (k--)
	      AOTStoreCodeU64(cc,0);
	  }/* else TODO RESTORE
	    if (sys_var_init_flag)
	      MemSet(tmpm->static_data,sys_var_init_val,k);
    */
    else
      MemSet(tmpm->static_data,0,k);
	  LexPopNoRestore(cc);
	  if (cc->token=='=') {
	    cc->flags=cc->flags&
		  ~CCF_DONT_MAKE_RES|old_flags&CCF_DONT_MAKE_RES;
	    if (undef_array_size) {
	      LexPush(cc);
	      LexPush(cc);
	      Lex(cc); //skip =
	      PrsStaticInit(cc,tmpm,1);
	      LexPopNoRestore(cc);
	      i=tmpc2->size*tmpm->dim.total_cnt;
	      k=(i+7)&~7;
	      if (cc->flags&CCF_AOT_COMPILE)	{
		k>>=3;
		while (k--)
		  AOTStoreCodeU64(cc,0);
	      } else
		/*if (sys_var_init_flag) TODO RESTORE
		  MemSet(tmpm->static_data,sys_var_init_val,k);*/
        MemSet(tmpm->static_data,0,k); //TODO remove
	      LexPopRestore(cc);
	    }
	    LexPush(cc);
	    Lex(cc); //skip =
	    PrsStaticInit(cc,tmpm,2);
	    LexPopNoRestore(cc);
	    if (cc->flags&CCF_AOT_COMPILE)
	      for (k=0;k<i;k++)
		AOTStoreCodeU8At(cc,tmpm->static_data_rip+k,
		      tmpm->static_data[k]);
	    tmpm->use_cnt=0;
	    cc->flags|=CCF_DONT_MAKE_RES;
	  }
	  if (cc->flags&CCF_AOT_COMPILE)
	    Free(tmpm->static_data);
	  break;
	case PRS1B_LOCAL_VAR:
	  if (mode&PRSF_UNION) {
	    if (union_base-tmpc->size<i)
	      i=union_base-i-tmpc->size;
	    else
	      i=0;
	  }
	  tmpc->size=(tmpc->size-i)&~(i>=8 ? 7 : i>=4 ? 3 : i>=2 ? 1 : 0);
	  tmpm->offset=tmpc->size;
	  tmpm->size=i;
	  if (cc->token=='=') {
	    cc->flags=cc->flags&~CCF_DONT_MAKE_RES|
		  old_flags&CCF_DONT_MAKE_RES;
	    LexPopRestore(cc);
	    Lex(cc);
	    if (!PrsExpression(cc,NULL,PEF_NO_COMMA))
	      throw('Compiler');
	    tmpm->use_cnt=0;
	    cc->flags|=CCF_DONT_MAKE_RES;
	  } else
	    LexPopNoRestore(cc);
	  break;
	case PRS1B_FUN_ARG:
	  if (mode&PRSF_UNION) {
	    tmpm->offset=union_base;
	    if (tmpc->size-union_base<8)
	      tmpc->size=8+union_base;
	  } else {
	    tmpm->offset=tmpc->size;
	    tmpc->size+=8;
	  }
	  tmpm->size=8;
	  if (cc->token=='=') {
	    Lex(cc);
	    if (PrsKeyWord(cc)==KW_LASTCLASS) {
	      tmpm->flags|=MLF_LASTCLASS;
	      Lex(cc);
	    } else if (PrsKeyWord(cc)==KW_FIRSTSIZE) {
	      tmpm->flags|=MLF_FIRSTSIZE;
	      Lex(cc);
	    } else {
	      old_flags2=cc->flags;
	      cc->flags&=~CCF_HAS_MISC_DATA;
	      machine_code=LexExpression2Bin(cc,&type);
	      if (!machine_code)
		throw('Compiler');
	      tmpm->dft_val=(*machine_code)();
	      tmpm->dft_val=PrsCastScalarBits(tmpm->dft_val,type,OptClassFwd(tmpc2)->raw_type);
	//Aiwnios LexEcpression doesnt preserve flags
	      /*
	      if (cc->flags & CCF_HAS_MISC_DATA) {
		tmpm->dft_val=StrNew(tmpm->dft_val);
		tmpm->flags|=MLF_STR_DFT_AVAILABLE;
	      }
	      Free(machine_code);
	      */
	      cc->flags|=old_flags2&CCF_HAS_MISC_DATA;
	    }
	    tmpm->flags|=MLF_DFT_AVAILABLE;
	  }
	  LexPopNoRestore(cc);
	  break;
	case PRS1B_CLASS:
	  if (mode&PRSF_UNION) {
	    tmpm->offset=union_base;
	    if (tmpc->size-union_base<i)
	      tmpc->size=i+union_base;
	  } else {
	    tmpm->offset=tmpc->size;
	    tmpc->size+=i;
	  }
          if (cc->token==':') {
            bf_raw=OptClassFwd(tmpc2)->raw_type;
            if (!(RT_I8<=bf_raw<=RT_U64) || tmpc2->ptr_stars_cnt ||
                tmpm->dim.next || !i || tmpm->fun_ptr)
              LexExcept(cc,"Bitfields require scalar integer members at ");
            Lex(cc);
            bf_width=LexExpressionI64(cc);
            if (!(1<=bf_width<=8*i))
              LexExcept(cc,"Bitfield width exceeds its storage at ");
            if (mode&PRSF_UNION) {
              if (bf_used+bf_width>8*i)
                LexExcept(cc,"Union bitfields exceed their storage at ");
              bf_offset=bf_used;
              bf_used+=bf_width;
            } else {
              if (bf_size==i && bf_used+bf_width<=8*i) {
                tmpm->offset=bf_base;
                tmpc->size-=i;
              } else {
                bf_size=i;
                bf_used=0;
                bf_base=tmpm->offset;
              }
              bf_offset=bf_used;
              bf_used+=bf_width;
            }
            // Class members do not use the argument default slot.
            tmpm->flags|=MLF_BITFIELD;
            tmpm->dft_val=(bf_offset<<8)|bf_width;
          } else if (!(mode&PRSF_UNION))
            bf_used=bf_size=0;
	  tmpm->size=i;
	  cc->class_dol_offset = mode&PRSF_UNION ? union_base : tmpc->size;

	  while (cc->token==TK_IDENT) {
	    tmp_meta=MAlloc(sizeof(CMemberLstMeta));
	    tmp_meta->next=tmpm->meta;
	    tmpm->meta=tmp_meta;
	    tmp_meta->str=cc->cur_str;
	    tmp_meta->flags=0;
	    cc->cur_str=NULL;
	    if (Lex(cc)==TK_STR) {
	      tmp_meta->user_data=LexExtStr(cc);
	      tmp_meta->flags|=MLMF_IS_STR;
	    } else
	      tmp_meta->user_data=LexExpression(cc);
	  }
	  LexPopNoRestore(cc);
	  break;
      }
      switch (cc->token) {
	case ',':
	  if (mode.u8[1]==PRS1B_FUN_ARG && !(mode&PRSF_UNION))
	    Lex(cc);
	  else {
	    first=FALSE;
	    goto pvl_restart2;
	  }
	  break;
	case ')':
	case '}':
	  Lex(cc);
	  goto pvl_done;
	case ';':
	  cc->flags=cc->flags&~CCF_DONT_MAKE_RES|
		old_flags&CCF_DONT_MAKE_RES;
	  Lex(cc);
	  cc->flags|=CCF_DONT_MAKE_RES;
	  if ((mode.u8[1]==PRS1B_LOCAL_VAR||mode.u8[1]==
		PRS1B_STATIC_LOCAL_VAR) && !(mode&PRSF_UNION))
	    goto pvl_done;
	  break;
	default:
	  LexExcept(cc,"Missing ';' at");
      }
    }
  }
pvl_done:
  cc->flags=cc->flags&~(CCF_CLASS_DOL_OFFSET|CCF_DONT_MAKE_RES)|
	old_flags&(CCF_CLASS_DOL_OFFSET|CCF_DONT_MAKE_RES);
}
