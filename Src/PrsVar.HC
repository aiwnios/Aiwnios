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
    if (cc->token!='{')
      LexExcept(cc,"Expecting '{' at ");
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
    if (cc->token!='}')
      LexExcept(cc,"Missing '}' at ");
    Lex(cc);
  } else {
    if (tmpc->ptr_stars_cnt==1 &&
	  ((tmpc-1)->raw_type==RT_I8 || (tmpc-1)->raw_type==RT_U8) &&
	  !tmpad && cc->token==TK_STR)
      is_str=TRUE;
    else
      is_str=FALSE;
      {
      old_flags=cc->flags;
      cc->flags=CCF_NO_ABSS | cc->flags &
	    ~(CCF_AOT_COMPILE|CCF_HAS_MISC_DATA|CCF_NOT_CONST);
      machine_code=LexExpression2BinEx(cc,&type,&constant);
      if ((old_flags&CCF_AOT_COMPILE) && (cc->flags&CCF_JVM_MODULE) &&
          pass==2 && lex_fold_hit && to && (to->type&HTT_GLBL_VAR) &&
          !tmpc->ptr_stars_cnt &&
          ((RT_I8<=tmpc->raw_type<=RT_U64 && RT_I8<=type<=RT_U64) ||
           (tmpc->raw_type==RT_F64 && type==RT_F64))) {
        if (dst==*_base && to(CHashGlblVar *)->size==tmpc->size &&
            !(to(CHashGlblVar *)->flags&GVF_ARRAY))
          CL_JvmModuleGlobal(cc->htc.glbl_hash_table(U8 *),to,JVM_GLOBAL_CONSTANT,constant);
        else
          CL_JvmModuleGlobal(cc->htc.glbl_hash_table(U8 *),to,
              JVM_GLOBAL_ELEMENT+16*(dst-*_base)+tmpc->size,constant);
      }
// Pure constant initializers need no Cranelift JIT.  Generated tables such
// as X64Opcodes.HC have tens of thousands of these, and compiling each one
// dominates their parse time.  AOT mode needs the full compile path because
// it emits an assignment thunk instead of storing the constant directly.
      if (lex_fold_hit && !(old_flags&CCF_AOT_COMPILE)) {
        LexPopNoRestore(cc);
        r=constant;
        if (type==RT_F64 && tmpc->raw_type!=RT_F64)
          r=r(F64);
        else if (type!=RT_F64 && tmpc->raw_type==RT_F64)
          r(F64)=r;
        if (tmpc->size==1)      *dst(U8 *)=r;
        else if (tmpc->size==2) *dst(U16 *)=r;
        else if (tmpc->size==4) *dst(U32 *)=r;
        else if (tmpc->size==8) *dst(I64 *)=r;
        else                    MemCpy(dst,&r,tmpc->size);
        dst+=tmpc->size;
        cc->flags=cc->flags&~CCF_NO_ABSS|old_flags&
          (CCF_HAS_MISC_DATA|CCF_AOT_COMPILE);
        *_dst=dst;
        return;
      }
      if (old_flags&CCF_AOT_COMPILE
	    /*cc->flags&CCF_NOT_CONST && */ //Const-folding is done in the C end
	//Nroot forces all AOT globals to go on the heap for Apple hardedned runtime
	    /*!Bt(&cc->opts,OPTf_GLBLS_ON_DATA_HEAP)*/
	) {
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
	   if(to) {
	     cm=CodeMiscHashNew(cc,to);
	     cm->offset=dst-*_base;
	     RPNAddNew(cc,IC_ADDR_IMPORT,cm,tmpc+1,FALSE);
	     RPNAddNew(cc,IC_DEREF,0,tmpc,FALSE);
           }
          if(cc->token==',') //DUMB FIX by nroot
            Lex(cc);
	  if (!PrsExpression(cc,NULL,PEF_NO_COMMA)) //Changed by nroot
	    throw('Compiler');
	  if(to) {RPNAddNew(cc,IC_ASSIGN,,tmpc,FALSE);
	  RPNAddNew(cc,IC_RET,0,tmpc,FALSE);
	  AOTSwitchSection(cc,1);
	  while(cc->aotc->rip&3)
	    AOTStoreCodeU8(cc,0);

	  machine_code=COCCompile(cc,&size,NULL,NULL);
	  if (machine_code) {
	    tmpie=CAlloc(sizeof(CAOTImportExport));
	    tmpie->type=IET_MAIN;
	    QueIns(tmpie,cc->aot->last_ie);
#ifdef TARGET_WASM
	    tmpie->rip=machine_code(I64); /* table index; blob already queued */
#else
      tmpie->rip=cc->aotc->rip;
	    AOTStoreCodeBuf(cc,machine_code(U8 *),size);
	    Free(machine_code);
#endif
	    }
	  }
	  COCPop(cc);
	} else
	  LexPopNoRestore(cc);
      } else {
	LexPopNoRestore(cc);
	if (!machine_code)
	  throw('Compiler');
	r=(*machine_code)();
	if (!(cc->flags & CCF_HAS_MISC_DATA)||pass==1)
	  if(!is_str)
#ifndef TARGET_WASM
	    Free(machine_code); /* wasm machine_code is a table index, not a heap block */
#else
	    ;
#endif

	if (type==RT_F64 &&
	      tmpc->raw_type!=RT_F64)
	  r=r(F64);
	else if (type!=RT_F64 &&
	      tmpc->raw_type==RT_F64)
	  r(F64)=r;
	if (tmpc->size==1)      *dst(U8 *)=r;
	else if (tmpc->size==2) *dst(U16 *)=r;
	else if (tmpc->size==4) *dst(U32 *)=r;
	else if (tmpc->size==8) *dst(I64 *)=r;
	else                    MemCpy(dst,&r,tmpc->size);
      }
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
	if (data_heap)
	  *_base=MAlloc(i);
	else
	  *_base=MAlloc(i /*,Fs->code_heap*/ );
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
	if (data_heap)
	  *_base=_b=MAlloc(i);
	else
	  *_base=_b=MAlloc(i /*,Fs->code_heap*/);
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
      AOTSwitchSection(cc,1);
//ARM likes 4byte align for instrcutions
      while(cc->aotc->rip%4)
        AOTStoreCodeU8(cc,0);
      machine_code=COCCompile(cc,&size,NULL,NULL);
      if (machine_code) {
#ifdef TARGET_WASM
        if (pass==2) {
	  tmpie=CAlloc(sizeof(CAOTImportExport));
	  tmpie->type=IET_MAIN;
	  tmpie->rip=machine_code(I64); /* table index; blob already queued */
	  QueIns(tmpie,cc->aot->last_ie);
        }
#else
        if (pass==2) {
	  tmpie=CAlloc(sizeof(CAOTImportExport));
	  tmpie->type=IET_MAIN;
	  tmpie->rip=cc->aotc->rip;
	  QueIns(tmpie,cc->aot->last_ie);
	  for (i=0;i<size;i++)
	    AOTStoreCodeU8(cc,machine_code(U8*)[i]);
        }
        Free(machine_code);
#endif
      }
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
      if (cc->token!=']')
	LexExcept(cc,"Missing ']' at ");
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
    if (cc->token!=')')
      LexExcept(cc,"Missing ')' at ");
    if (Lex(cc)!='(')
      LexExcept(cc,"Expecting '(' at ");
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

U0 PrsDotDotDot(CCmpCtrl *cc,CHashFun *tmpf,I64 _reg)
{
  CMemberLst *tmpm;

  LBts(&tmpf->flags,Ff_DOT_DOT_DOT);

  Lex(cc);
  tmpm=MemberLstNew(_reg);
  tmpm->flags=MLF_DOT_DOT_DOT;
  tmpm->member_class=cmp.internal_types[RT_I64-RT_I0];
  tmpm->str=StrNew("argc");
  tmpm->offset=tmpf->size;
  tmpm->size=8;
  tmpf->size+=8;
  tmpm->dim.total_cnt=1; //Added by nroot
  MemberAdd(cc,tmpm,tmpf,PRS1B_FUN_ARG);

  tmpm=MemberLstNew(_reg);
  tmpm->flags=MLF_DOT_DOT_DOT;
  tmpm->member_class=cmp.internal_types[RT_I64-RT_I0]; //Changed by nroot,argv is a pointer,not an array
  tmpm->member_class++;
  tmpm->str=StrNew("argv");
  tmpm->offset=tmpf->size;
  tmpm->size=1; //Close enough(1 count of an I8* ???)
  tmpf->size+=8;//Close enough
  tmpm->dim.total_cnt=1; //Added by nroot
  MemberAdd(cc,tmpm,tmpf,PRS1B_FUN_ARG);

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
    if (mode&PRSF_UNION)
      cc->class_dol_offset=union_base;
    else
      cc->class_dol_offset=tmpc->size;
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
      if (cc->token!=';')
	LexExcept(cc,"Missing ';' at");
      Lex(cc); //skip ;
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
    if (cc->token==TK_IDENT)
      tmph=cc->hash_entry;
    else
      tmph=NULL;
    if (!tmph)
      LexExcept(cc,"Expecting type at ");
    k=PrsKeyWord(cc);
    if (k==KW_UNION) {
      bf_used=bf_size=0;
      Lex(cc);
      if (mode&PRSF_UNION)
        PrsVarLst(cc,tmpc,mode|PRSF_UNION,union_base);
      else
        PrsVarLst(cc,tmpc,mode|PRSF_UNION,tmpc->size);
    } else if (k==KW_CLASS && mode.u8[1]==PRS1B_CLASS) {
      // Anonymous nested class inside a union/class (e.g., big-endian padding
      // so CDocEntryBase.type_u8 aliases the LSB of U32 type).
      bf_used=bf_size=0;
      Lex(cc);
      if (mode&PRSF_UNION) {
        i=tmpc->size;
        tmpc->size=union_base;
        PrsVarLst(cc,tmpc,mode&~PRSF_UNION,union_base);
        if (tmpc->size<i)
          tmpc->size=i;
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
      if (first)
	MemberAdd(cc,tmpm,tmpc,mode.u8[1]);
      else
	MemberAdd(cc,tmpm,tmpc,PRS1B_NULL);
      tmpc->member_cnt++;
      if(mode.u8[1]==PRS1B_LOCAL_VAR &&
         (tmpm->dim.next || (tmpm->member_class && tmpm->member_class->member_cnt)))
        Bts(&tmpc->flags,Cf_FRAME_ADDR_TAKEN);
      // Source identity only; no allocation, sorting or register scoring.
      if(mode.u8[1]==PRS1B_LOCAL_VAR && !(mode&PRSF_UNION) &&
         tmpc->member_cnt<=127 && tmpm->reg!=REG_NONE &&
         !(0<=tmpm->reg<REG_NONE) && !tmpm->dim.next &&
         !(cc->opts&(1<<OPTf_NO_REG_VAR)) &&
         (tmpm->fun_ptr || tmpm->member_class->ptr_stars_cnt ||
          (tmpm->member_class->size==8 &&
           (RT_I64<=OptClassFwd(tmpm->member_class)->raw_type<=RT_U64 ||
            OptClassFwd(tmpm->member_class)->raw_type==RT_F64))))
        tmpm->cir_local_id=tmpc->member_cnt;
      if(mode.u8[1]==PRS1B_FUN_ARG && !(mode&PRSF_UNION) &&
         tmpc->member_cnt<=CIR_VALUE_ARG_LIMIT && cc->token!='=' &&
         tmpm->reg!=REG_NONE && !(0<=tmpm->reg<REG_NONE) &&
         !tmpm->dim.next && !(cc->opts&(1<<OPTf_NO_REG_VAR)) &&
         (tmpm->fun_ptr || tmpm->member_class->ptr_stars_cnt ||
          (tmpm->member_class->size==8 &&
           (RT_I64<=OptClassFwd(tmpm->member_class)->raw_type<=RT_U64 ||
            OptClassFwd(tmpm->member_class)->raw_type==RT_F64))))
        tmpm->cir_local_id=CIR_VALUE_ARG_BIAS+tmpc->member_cnt-1;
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
	  if (cc->flags&CCF_AOT_COMPILE)
	    tmpm->static_data=MAlloc(k);
	  else
	    tmpm->static_data=MAlloc(k /*,Fs->code_heap*/);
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
	  if (i>=8)
	    tmpc->size=(tmpc->size-i)&~7;
	  else if (i>=4)
	    tmpc->size=(tmpc->size-i)&~3;
	  else if (i>=2)
	    tmpc->size=(tmpc->size-i)&~1;
	  else
	    tmpc->size-=i;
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
	      tmpc2=OptClassFwd(tmpc2);
	      if (tmpc2->raw_type==RT_F64) {
		if (type!=RT_F64)
		  tmpm->dft_val(F64)=tmpm->dft_val;
	      } else {
		if (type==RT_F64)
		  tmpm->dft_val=tmpm->dft_val(F64);
	      }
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
	  if (mode&PRSF_UNION)
	    cc->class_dol_offset=union_base;
	  else
	    cc->class_dol_offset=tmpc->size;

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
