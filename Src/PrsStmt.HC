CHashClass *PrsClass(CCmpCtrl *cc,I64 keyword,I64 fsp_flags,Bool is_extern)
{
  CHashClass *tmpc,*base_class;
  if (cc->token!=TK_IDENT)
    LexExcept(cc,"Expecting identifier at ");
  if (is_extern) {
    tmpc=PrsClassNew;
    tmpc->str=cc->cur_str;
    cc->cur_str=NULL;
    HashAdd(tmpc,cc->htc.glbl_hash_table);
    LBts(&tmpc->flags,Cf_EXTERN);
    HashSrcFileSet(cc,tmpc);
    Lex(cc);
  } else {
    if (cc->flags&CCF_AOT_COMPILE)
      tmpc=HashFind(cc->cur_str,cc->htc.glbl_hash_table,HTT_CLASS);
    else
      tmpc=HashSingleTableFind(cc->cur_str,cc->htc.glbl_hash_table,HTT_CLASS);
    if (tmpc) {
      if (!(tmpc->flags&(1<<Cf_EXTERN)))
	tmpc=NULL;
      else if (tmpc->use_cnt<3)
	UnusedExternWarning(cc,tmpc);
    }
    if (tmpc) {
      Free(tmpc->src_link);
      tmpc->src_link=NULL;
      Free(tmpc->idx);
      tmpc->idx=NULL;
    } else {
      tmpc=PrsClassNew;
      tmpc->str=cc->cur_str;
      cc->cur_str=NULL;
      HashAdd(tmpc,cc->htc.glbl_hash_table);
    }
    LBtr(&tmpc->flags,Cf_EXTERN);
    if (fsp_flags&FSF_PUBLIC)
      tmpc->type|=HTF_PUBLIC;
    tmpc->use_cnt=0;
    if (cc->last_U16=='\n')
      HashSrcFileSet(cc,tmpc,-1);
    else
      HashSrcFileSet(cc,tmpc,0);
    if (Lex(cc)==':') {
      if (Lex(cc)!=TK_IDENT || !(base_class=cc->hash_entry) ||
	    !(base_class->type&HTT_CLASS))
	LexExcept(cc,"Invalid class at ");
      if (Lex(cc)==',')
	LexExcept(cc,"Only one base class allowed at this time at ");
      tmpc->base_class=base_class;
      tmpc->size+=base_class->size;
    }
    if (keyword==KW_UNION)
      PrsVarLst(cc,tmpc,PRS0_NULL|PRS1_CLASS|PRSF_UNION);
    else
      PrsVarLst(cc,tmpc,PRS0_NULL|PRS1_CLASS);
    tmpc->size+=tmpc->neg_offset;
  }
  return tmpc;
}

CHashFun *PrsFunJoin(CCmpCtrl *cc,CHashClass *tmp_return,
	U8 *name,I64 fsp_flags)
{
  CMemberLst *tmpm,*header_lst;
  CAOTCtrl *aotc=cc->aotc;
  CHashClass *header_return;
  CHashFun *tmpf;
  I64 header_arg_cnt;
  if (name) {//if not fun_ptr
    if (cc->flags&CCF_AOT_COMPILE) {
      if ((tmpf=HashFind(name,cc->htc.glbl_hash_table,HTT_FUN)) &&
	    tmpf->type & HTF_IMPORT)
	tmpf=NULL;
    } else
      if ((tmpf=HashSingleTableFind(name,cc->htc.glbl_hash_table,HTT_FUN)) &&
	    !(tmpf->flags&(1<<Cf_EXTERN)))
	tmpf=NULL;
    if (tmpf && tmpf->use_cnt<3)
      UnusedExternWarning(cc,tmpf);
  } else
    tmpf=NULL;
  if (tmpf) {
    tmpf->used_reg_mask=REGG_CLOBBERED+REGG_SAVED+REGG_STK_TMP;
    Free(tmpf->src_link);
    tmpf->src_link=NULL;
    Free(tmpf->idx);
    tmpf->idx=NULL;
    Free(name);
    header_arg_cnt=tmpf->arg_cnt;
    header_lst=tmpf->member_lst_and_root;
    header_return=tmpf->return_class;
    tmpf->member_lst_and_root=NULL;
    ClassMemberLstDel(tmpf);
  } else {
    tmpf=PrsFunNew;
    header_return=NULL;
    tmpf->used_reg_mask=REGG_CLOBBERED+REGG_SAVED+REGG_STK_TMP;
    tmpf->clobbered_reg_mask=REGG_CLOBBERED+REGG_STK_TMP;
    tmpf->str=name;
#ifdef TARGET_WASM
    /* Bundle functions have no build-process address; the image records their
       table index, and the running compiler must never call exe_addr. */
    tmpf->exe_addr=&UndefinedExtern;
#else
    if (cc->flags&CCF_AOT_COMPILE)
      tmpf->exe_addr=aotc->rip;
    else
      tmpf->exe_addr=&UndefinedExtern;
#endif
    LBts(&tmpf->flags,Cf_EXTERN);
    tmpf->flags|=fsp_flags&FSG_FUN_FLAGS1;
    if (name) //if not fun_ptr
      HashAdd(tmpf,cc->htc.glbl_hash_table);
  }
  if(fsp_flags&FSF_PUBLIC)
    LBts(&tmpf->type,HTf_PUBLIC);
  else
    LBtr(&tmpf->type,HTf_PUBLIC);
  tmpf->return_class=tmp_return;
  tmpf->use_cnt=0;
  HashSrcFileSet(cc,tmpf);
  PrsVarLst(cc,tmpf,PRS0_NULL|PRS1_FUN_ARG);
  tmpf->arg_cnt=tmpf->member_cnt;
  if (0<tmpf->arg_cnt<<3<=I16_MAX && !(tmpf->flags&(1<<Ff_DOT_DOT_DOT)))
    LBts(&tmpf->flags,Ff_RET1);
  tmpm=tmpf->member_lst_and_root;
  while (tmpm) {
    tmpm->offset+=16; //RBP+RETURN
    tmpm=tmpm->next;
  }
  tmpf->size=0;
  if (header_return) {
   if (GetOption(OPTf_WARN_HEADER_MISMATCH)) {
      if (tmpf->return_class!=header_return) {
	PrintWarn("Fun Header return mismatch '%s'\n",tmpf->str);
	cc->warning_cnt++;
      }
      if (tmpf->arg_cnt!=header_arg_cnt ||
	    !MemberLstCmp(tmpf->member_lst_and_root,header_lst,header_arg_cnt)) {
	PrintWarn("Fun header args mismatch '%s'\n",tmpf->str);
	cc->warning_cnt++;
      }
    }
    MemberLstDel(header_lst);
  }
  return tmpf;
}

U0 PrsFun(CCmpCtrl *cc,CHashClass *tmp_return,U8 *name,I64 fsp_flags)
{
  CMemberLst *tmpm;
  CCodeMisc *saved_leave_label;
  CAOTImportExport *tmpaotie,*tmpaotie1;
  CHashFun *fun;
  I64 i,j,size,*r;
  Bool old_trace;

  cc->fun_lex_file=cc->lex_include_stk;
  cc->min_line=cc->max_line=cc->lex_include_stk->line_num;

  cc->flags&=~CCF_NO_REG_OPT;
  cc->htc.local_var_lst=cc->htc.fun=PrsFunJoin(cc,tmp_return,name,fsp_flags);

  COCPush(cc);
  LBtr(&cc->flags,CCf_PASS_TRACE_PRESENT);
  COCInit(cc);
  saved_leave_label=cc->lb_leave;
  cc->lb_leave=COCMiscNew(cc,CMT_LABEL);
  cc->flags&=~CCF_HAS_RETURN;
  cc->stmt_lvl=0;
  cc->fun_last_exp=0;
  PrsStmt(cc,,,0);

  if (cc->max_line<cc->min_line)
    cc->max_line=cc->min_line;

  if (cc->htc.fun->return_class->size && !(cc->flags&CCF_HAS_RETURN))
    LexWarn(cc,"Function should return val ");
// TempleOS leaves the value of the last expression statement in
// RAX even for U0 functions.  Make it explicit: the backend zeroes RAX
// on a bare fallthrough and constant-folds away an unused expression.
  if (!(cc->flags&CCF_HAS_RETURN) && cc->fun_last_exp)
    RPNAddNew(cc,IC_RET,,AssignRawTypeToNode(cc,cc->ir->node[cc->fun_last_exp]),FALSE);
  RPNAddNew(cc,IC_LABEL,cc->lb_leave,0,FALSE);
  cc->lb_leave=saved_leave_label;
  cc->htc.fun->size&=~7;
  if (cc->flags&CCF_AOT_COMPILE) {
    AOTSwitchSection(cc,1);
//ARM likes 4byte align for instrcutions
    while(cc->aotc->rip%4)
      AOTStoreCodeU8(cc,0);
#ifndef TARGET_WASM
    /* The bundle records each function's table index separately.  exe_addr is
       shared with the compiler that is still running: overwriting it with a
       build-time offset makes HashVal() calls land in the wrong place. */
    cc->htc.fun->exe_addr=cc->aotc->rip;
#endif
    cc->htc.fun->type|=HTF_EXPORT|HTF_RESOLVE;
#ifdef TARGET_WASM
    /* AOT body compiles run with no cur_fun in the backend's view; hand the
       stable symbol name over so the image can register name->table-index. */
    if (cc->flags&CCF_AOT_COMPILE && cc->htc.fun)
      CL_AotSetFunName(cc->aiwn_acc,cc->htc.fun->str);
#endif
      r=COCCompile(cc,&size,&cc->htc.fun->dbg_info,NULL);
#ifdef TARGET_WASM
    /* The body is in the image's bundle; `r` is its stable table index
       (bundle base + ordinal).  Do NOT store it in exe_addr: the compiler
       itself reads exe_addr through HashVal() while it is still running. */
#else
    if (r) {
      AOTStoreCodeBuf(cc,r(U8 *),size);
      Free(r);
    }
#endif
// Short calls are resolved once at the end of CmpBuf (FillInShortCalls
    // there), not after every function: the per-function call rescanned the
    // whole growing next_ie list and was O(n^2) across the bootstrap.
  } else {
    old_trace=LBtr(&cc->opts,OPTf_TRACE);
      cc->htc.fun->exe_addr=COCCompile(
	    cc,&size,&cc->htc.fun->dbg_info,NULL);
    if (old_trace) {
      LBts(&cc->opts,OPTf_TRACE);
      Un(cc->htc.fun->exe_addr,size,64);
    }
    SysSymImportsResolve(cc->htc.fun->str,0);
  }
  LBtr(&cc->htc.fun->flags,Cf_EXTERN);
  COCPop(cc);
  tmpm=cc->htc.fun->member_lst_and_root;
  while (tmpm) {
    if (tmpm->flags & MLF_NO_UNUSED_WARN) {
      if (tmpm->use_cnt>1&&StrCmp(tmpm->str,"_anon_")) {
        if (!IsCmdLineMode) PrintWarn("Unneeded no_warn\n $$LK,\"FL:%s,%d\"$$ '%s' in '%s'\n",
	        cc->lex_include_stk->full_name,cc->lex_include_stk->line_num,
	        tmpm->str,cc->htc.fun->str);
        else PrintWarn("Unneeded no_warn '%s' in '%s' at %s\n",tmpm->str,cc->htc.fun->str,cc->lex_include_stk->full_name);
      }
    } else if (!tmpm->use_cnt && GetOption(OPTf_WARN_UNUSED_VAR)) {
      if (!IsCmdLineMode) PrintWarn("Unused var $$LK,\"FL:%s,%d\"$$ '%s' in '%s'\n",
	      cc->lex_include_stk->full_name,cc->lex_include_stk->line_num,
	      tmpm->str,cc->htc.fun->str);
      else PrintWarn("Unused var '%s' in '%s' at %s\n",tmpm->str,cc->htc.fun->str,cc->lex_include_stk->full_name);
    }
    tmpm=tmpm->next;
  }
  cc->htc.local_var_lst=cc->htc.fun=cc->fun_lex_file=NULL;
}


U0 PrsGlblVarLst(CCmpCtrl *cc,I64 saved_mode,CHashClass *saved_tmpc,
  I64 saved_val,I64 fsp_flags)
{
  I64 i,j,mode,k,val;
  U8 *st;
  CHashExport *tmpex;
  CHashGlblVar *tmpg;
  CAOTCtrl *aotc=cc->aotc;
  CAOTHeapGlbl *tmphg;
  CHashClass *tmpc;
  CHashFun *tmpf,*tmpf_fun_ptr;
  CArrayDim tmpad;
  Bool has_alias,undef_array_size,is_array;
  while (TRUE) {
    tmpc=PrsType(cc,&saved_tmpc,&saved_mode,NULL,&st,
	  &tmpf_fun_ptr,&tmpex,&tmpad,fsp_flags);
    
    if (!st) return;
    if (tmpad.next)
      is_array=TRUE;
    else if (tmpad.total_cnt<0) {
      is_array=TRUE;
      tmpc--;
    } else
      is_array=FALSE;

    val=saved_val;
    mode=saved_mode;
    if (tmpex && mode&255==PRS0_EXTERN && !(cc->flags&CCF_AOT_COMPILE) &&
	  tmpex->type&HTT_EXPORT_SYS_SYM) {
      val=tmpex->val;
      mode=PRS0__EXTERN|PRS1_NOT_REALLY__EXTERN;
    }
    if (cc->token=='(') {
      switch (mode&255) {
 	case PRS0__INTERN:
	  tmpf=PrsFunJoin(cc,tmpc,st,fsp_flags);
	  tmpf->exe_addr=val;
	  Bts(&tmpf->flags,Ff_INTERNAL);
	  LBtr(&tmpf->flags,Cf_EXTERN);
	  return;
	case PRS0__EXTERN:
	  if (!(fsp_flags&FSF__) && !(mode&PRS1_NOT_REALLY__EXTERN))
	    LexExcept(cc,"Expecting label with underscore at ");
	  tmpf=PrsFunJoin(cc,tmpc,st,fsp_flags);
	  tmpf->exe_addr=val;
	  SysSymImportsResolve(tmpf->str,0);
	  LBtr(&tmpf->flags,Cf_EXTERN);
	  if (saved_mode&255==PRS0__EXTERN)
	    LBts(&tmpf->flags,Ff__EXTERN);
	  if (cc->flags&CCF_AOT_COMPILE)
	    tmpf->type|=HTF_RESOLVE;
	  return;
	case PRS0_EXTERN:
	  PrsFunJoin(cc,tmpc,st,fsp_flags);
	  return;
	case PRS0__IMPORT:
	  if (!(fsp_flags&FSF__))
	    LexExcept(cc,"Expecting label with underscore at ");
	case PRS0_IMPORT:
	  if (!(cc->flags&CCF_AOT_COMPILE))
	    LexExcept(cc,"import not needed at ");
	  else {
	    tmpf=PrsFunJoin(cc,tmpc,st,fsp_flags);
	    tmpf->type|=HTF_IMPORT;
	    if (mode&255==PRS0__IMPORT)
	      tmpf->import_nameim=StrNew(val);
	    else
	      tmpf->import_name=StrNew(st);
	  }
	  return;
	default:
	  PrsFun(cc,tmpc,st,fsp_flags);
	  return;
      }
    } else {
      if (tmpad.total_cnt<0) {
	i=0;
	undef_array_size=TRUE;
      } else {
	i=tmpad.total_cnt;
	undef_array_size=FALSE;
      }
      if (tmpf_fun_ptr)
	j=sizeof(U8 *);
      else
	j=tmpc->size;
      j*=i;
      has_alias=FALSE;
      tmphg=NULL;
      switch (mode&255) {
	case PRS0__EXTERN:
	  if (cc->flags&CCF_AOT_COMPILE) {
	    tmpg=CAlloc(sizeof(CHashGlblVar));
	    tmpg->data_addr_rip=val;
	    tmpg->type=HTT_GLBL_VAR | HTF_EXPORT;
	  } else {
	    tmpg=CAlloc(sizeof(CHashGlblVar) /*,Fs->code_heap*/ );
	    tmpg->data_addr=val;
	    tmpg->type=HTT_GLBL_VAR;
	  }
	  tmpg->flags|=GVF_ALIAS;
	  break;
	case PRS0__IMPORT:
	case PRS0_IMPORT:
	  if (!(cc->flags&CCF_AOT_COMPILE))
	    LexExcept(cc,"import not needed at ");
	  else {
	    tmpg=CAlloc(sizeof(CHashGlblVar));
	    tmpg->type=HTT_GLBL_VAR | HTF_IMPORT;
	    if (mode&255==PRS0__IMPORT)
	      tmpg->import_name=StrNew(val);
	    else
	      tmpg->import_name=StrNew(st);
	  }
	  break;
	case PRS0_EXTERN:
	  if (cc->flags&CCF_AOT_COMPILE) {
	    tmpg=CAlloc(sizeof(CHashGlblVar));
	    tmpg->type=HTT_GLBL_VAR;
	  } else {
	    tmpg=CAlloc(sizeof(CHashGlblVar) /*,Fs->code_heap*/ );
	    tmpg->type=HTT_GLBL_VAR|HTF_UNRESOLVED;
	  }
	  break;
	default:
	  if (cc->flags&CCF_AOT_COMPILE) {
	    if (cc->opts&(1<<OPTf_GLBLS_ON_DATA_HEAP)) {
//	      if (cc->token=='=')
//		LexExcept(cc,"Can't init glbl var on data heap in AOT module ");
	      tmpg=CAlloc(sizeof(CHashGlblVar));
	      tmphg=tmpg->heap_glbl=CAlloc(sizeof(CAOTHeapGlbl));
	      tmpg->data_addr=CAlloc(j);
	      tmphg->size=j;
	      tmphg->str=StrNew(st);
	      tmphg->next=aotc->heap_glbls;
	      aotc->heap_glbls=tmphg;
	      tmpg->flags=GVF_DATA_HEAP;
	      tmpg->type=HTT_GLBL_VAR; //TODO: HTF_EXPORT
//	      if (tmpex && tmpex->type & HTT_GLBL_VAR) //TODO!! extern
//		LexExcept(cc,"Feature not implemented ");
	    } else {
	      AOTSwitchSection(cc,2);
	      tmpg=CAlloc(sizeof(CHashGlblVar));
	      if (cc->token=='=')
		tmpg->data_addr=CAlloc(j);
	      if (tmpc->size>=8) //align
		while (aotc->rip&7)
		  AOTStoreCodeU8(cc,0);
	      else if (tmpc->size==4)
		while (aotc->rip&3)
		  AOTStoreCodeU8(cc,0);
	      else if (tmpc->size==2)
		while (aotc->rip&1)
		  AOTStoreCodeU8(cc,0);
	      tmpg->data_addr_rip=aotc->rip;
	      tmpg->type=HTT_GLBL_VAR | HTF_EXPORT;
        tmpg->data_addr=CAlloc(j);
	      if (tmpex && tmpex->type & HTT_GLBL_VAR)
		has_alias=TRUE;
	      for (k=0;k<j;k++)
		AOTStoreCodeU8(cc,0); //Init AOT glbl to zero.
	    }
	  } else {
	    if (cc->opts&(1<<OPTf_GLBLS_ON_DATA_HEAP)) {
	      tmpg=CAlloc(sizeof(CHashGlblVar),Fs);
	      tmpg->data_addr=MAlloc(j);
	      tmpg->flags=GVF_DATA_HEAP;
	    } else {
	      tmpg=CAlloc(sizeof(CHashGlblVar),Fs);
	      tmpg->data_addr=MAlloc(j,Fs);
	    }
	    tmpg->type=HTT_GLBL_VAR;
	    if (tmpex && tmpex->type&HTT_GLBL_VAR &&
		  tmpex->type&HTF_UNRESOLVED)
	      has_alias=TRUE;
	    //if (sys_var_init_flag) Tee hee
	      MemSet(tmpg->data_addr,0,j);
	  }
      }
      tmpg->dim.next=tmpad.next;
      if (fsp_flags&FSF_PUBLIC)
	tmpg->type|=HTF_PUBLIC;
      tmpg->var_class=tmpc;
      tmpg->str=st;
      tmpg->size=j;
      tmpg->dim.total_cnt=i;
      tmpg->use_cnt=0;
      if (cc->last_U16=='\n')
	HashSrcFileSet(cc,tmpg,-1);
      else
	HashSrcFileSet(cc,tmpg,0);
      if (mode&255==PRS0_IMPORT || mode&255==PRS0__IMPORT)
	tmpg->flags|=GVF_IMPORT;
      if (mode&255==PRS0_EXTERN)
	tmpg->flags|=GVF_EXTERN;
      if (tmpf_fun_ptr) {
	tmpg->fun_ptr=tmpf_fun_ptr;
	tmpg->flags|=GVF_FUN;
      }
      if (is_array)
	tmpg->flags|=GVF_ARRAY;
      HashAdd(tmpg,cc->htc.glbl_hash_table);
      if (cc->flags&CCF_JVM_MODULE &&
          !(tmpg->flags&(GVF_IMPORT|GVF_EXTERN|GVF_ALIAS))) {
        I64 kind=JVM_GLOBAL_BAD_TYPE,scalar=OptClassFwd(tmpc)->raw_type;
        if(j==8 && !tmpc->ptr_stars_cnt &&
           !(tmpg->flags&(GVF_FUN|GVF_ARRAY)) && RT_I64<=scalar<=RT_U64) {
          kind=JVM_GLOBAL_ZERO;
          if(cc->token=='=') kind=JVM_GLOBAL_INITIALIZER;
        } else if (!(tmpg->flags&GVF_FUN)) {
          if (cc->token!='=') kind=JVM_GLOBAL_TYPED_ZERO;
          else if (!(tmpg->flags&GVF_ARRAY) && !tmpc->ptr_stars_cnt &&
                   (RT_I8<=scalar<=RT_U64 || scalar==RT_F64))
            kind=JVM_GLOBAL_TYPED_INIT;
        }
        CL_JvmModuleGlobal(cc->htc.glbl_hash_table(U8 *),tmpg,kind,0);
      }
      if (!(cc->flags&CCF_AOT_COMPILE) && !(tmpg->flags&GVF_EXTERN))
	SysSymImportsResolve(tmpg->str,0);
      if (cc->token=='=') {
	if (undef_array_size) {
	  LexPush(cc);
	  LexPush(cc);
	  Lex(cc);
	  PrsGlblInit(cc,tmpg,1);
	  LexPopNoRestore(cc);
	  tmpg->size=tmpg->dim.total_cnt*tmpc->size;
	  if (tmphg)
	    tmphg->size=tmpg->size;
	  if (cc->flags&CCF_AOT_COMPILE)
	    for (k=0;k<tmpg->size;k++)
	      AOTStoreCodeU8(cc,0);
	  else
	    //if (sys_var_init_flag) TODO tee hee hee
	      MemSet(tmpg->data_addr,0,k);
	  LexPopRestore(cc);
	}
	LexPush(cc);
	Lex(cc);
	PrsGlblInit(cc,tmpg,2);
	if (cc->flags&CCF_AOT_COMPILE) {
	  if (!(cc->opts&(1<<OPTf_GLBLS_ON_DATA_HEAP))) {
	  } else
//Nroot is modifing Load to include the ->data_addr in the IET_DATA_HEAP and in loader.c
	    tmpg->heap_glbl->data=MAllocIdent(tmpg->data_addr);
	}
	LexPopNoRestore(cc);
      }
      if (has_alias) {
	if (tmpex(CHashGlblVar *)->use_cnt<2) {
	  PrintWarn("Unused extern '%s'\n",tmpex(CHashGlblVar *)->str);
	  cc->warning_cnt++;
	}
	tmpex(CHashGlblVar *)->flags|=GVF_ALIAS;
	tmpex(CHashGlblVar *)->data_addr=tmpg->data_addr;
	tmpex(CHashGlblVar *)->data_addr_rip=tmpg->data_addr_rip;
      }
      if (cc->token==',')
	Lex(cc);
      else {
	if (cc->token!=';')
	  LexExcept(cc,"Missing ';' at");
	Lex(cc);
	return;
      }
    }
  }
}

U0 PrsIf(CCmpCtrl *cc,I64 try_cnt,CCodeMisc *lb_break)
{
  CCodeMisc *lb,*lb1;
  CPrsStk stk,*old; //IC_BR_ZERO consumes an item
  stk.ptr=0,stk.ptr2=0,stk.ptr3=0;
  I64 k;
  if (cc->token!='(')
    LexExcept(cc,"Expecting '(' at ");
  Lex(cc);
  if (!PrsExpression(cc,NULL,FALSE,&stk))
    throw('Compiler');
  if (cc->token!=')')
    LexExcept(cc,"Missing ')' at ");
  Lex(cc);
  old=cc->ps;
  lb=COCMiscNew(cc,CMT_LABEL);
  cc->ps=&stk;
  //emit C shape directly: LNOT then GOTO_IF.
  RPNAddNew(cc,IC_NOT,lb);
  RPNAddNew(cc,HC_C_GOTO_IF,lb,,FALSE);
  cc->ps=old;
  PrsStmt(cc,try_cnt,lb_break);
  k=PrsKeyWord(cc);
  if (k==KW_ELSE) {
    Lex(cc);
    lb1=COCMiscNew(cc,CMT_LABEL);
    RPNAddNew(cc,IC_JMP,lb1,,FALSE);
    RPNAddNew(cc,IC_LABEL,lb,,FALSE);
    PrsStmt(cc,try_cnt,lb_break);
    RPNAddNew(cc,IC_LABEL,lb1,,FALSE);
  } else
    RPNAddNew(cc,IC_LABEL,lb,,FALSE);
}

U0 PrsWhile(CCmpCtrl *cc,I64 try_cnt)
{
  CCodeMisc *lb,*lb_done;
  if (cc->token!='(')
    LexExcept(cc,"Expecting '(' at ");
  Lex(cc);
  lb=COCMiscNew(cc,CMT_LABEL);
  RPNAddNew(cc,IC_LABEL,lb,,FALSE);
  if (!PrsExpression(cc,NULL,FALSE))
    throw('Compiler');
  if (cc->token!=')')
    LexExcept(cc,"Missing ')' at ");
  Lex(cc);
  lb_done=COCMiscNew(cc,CMT_LABEL);
  RPNAddNew(cc,IC_NOT,lb_done,,FALSE);
  RPNAddNew(cc,HC_C_GOTO_IF,lb_done,,FALSE);
  PrsStmt(cc,try_cnt,lb_done);
  RPNAddNew(cc,IC_JMP,lb,,FALSE);
  RPNAddNew(cc,IC_LABEL,lb_done,,FALSE);
}

U0 PrsDoWhile(CCmpCtrl *cc,I64 try_cnt)
{
  CCodeMisc *lb,*lb_done;
  lb=COCMiscNew(cc,CMT_LABEL);
  lb_done=COCMiscNew(cc,CMT_LABEL);
  RPNAddNew(cc,IC_LABEL,lb,,FALSE);
  PrsStmt(cc,try_cnt,lb_done);
  if (PrsKeyWord(cc)!=KW_WHILE)
    LexExcept(cc,"Missing 'while' at");
  if (Lex(cc)!='(')
    LexExcept(cc,"Expecting '(' at ");
  Lex(cc);
  if (!PrsExpression(cc,NULL,FALSE))
    throw('Compiler');
  if (cc->token!=')')
    LexExcept(cc,"Missing ')' at ");
  RPNAddNew(cc,HC_C_GOTO_IF,lb,,FALSE);
  RPNAddNew(cc,IC_LABEL,lb_done,,FALSE);
  if (Lex(cc)!=';')
    LexExcept(cc,"Missing ';' at");
  Lex(cc);
}

U0 PrsFor(CCmpCtrl *cc,I64 try_cnt)
{
  CCodeCtrl *tmpcbh;
  CCodeMisc *lb,*lb_done;

  if (cc->token!='(')
    LexExcept(cc,"Expecting '(' at ");
  Lex(cc);
  PrsStmt(cc,try_cnt);

  lb=COCMiscNew(cc,CMT_LABEL);
  RPNAddNew(cc,IC_LABEL,lb,,FALSE);
  if (!PrsExpression(cc,NULL,FALSE))
    throw('Compiler');
  lb_done=COCMiscNew(cc,CMT_LABEL);
  RPNAddNew(cc,IC_NOT,lb_done,,FALSE);
  RPNAddNew(cc,HC_C_GOTO_IF,lb_done,,FALSE);

  if (cc->token!=';')
    LexExcept(cc,"Missing ';' at");
  Lex(cc);

  COCPush(cc);
  COCInit(cc);
  if (cc->token!=')')
    PrsStmt(cc,try_cnt,NULL,0);
  COCPush(cc);
  tmpcbh=COCPopNoFree(cc);
  COCPop(cc);
  if (cc->token!=')')
    LexExcept(cc,"Missing ')' at ");
  Lex(cc);

  PrsStmt(cc,try_cnt,lb_done);
  COCAppend(cc,tmpcbh);
  RPNAddNew(cc,IC_JMP,lb,,FALSE);
  RPNAddNew(cc,IC_LABEL,lb_done,,FALSE);
}

class CSubSwitch {
  CSubSwitch *next,*last;
  CCodeMisc *lb_start,*lb_break;
};

class CSwitchCase {
  CSwitchCase *next;
  CCodeMisc *label;
  I64 lo,hi;
};

class CSwitchRange {
  I64 lo,hi;
  CCodeMisc *label;
};

CSwitchCase *PrsSwitchSort(CSwitchCase *head,I64 count)
{
  CSwitchCase *left,*right,*tail,anchor;
  I64 n=count>>1,i;
  if (count<2)
    return head;
  tail=head;
  for (i=1;i<n;i++)
    tail=tail->next;
  right=tail->next;
  tail->next=NULL;
  left=PrsSwitchSort(head,n);
  right=PrsSwitchSort(right,count-n);
  tail=&anchor;
  while (left && right) {
    if (left->lo<=right->lo) {
      tail->next=left;
      left=left->next;
    } else {
      tail->next=right;
      right=right->next;
    }
    tail=tail->next;
  }
  if (left)
    tail->next=left;
  else
    tail->next=right;
  return anchor.next;
}

U0 PrsSwitch(CCmpCtrl *cc,I64 try_cnt)
{
  CSwitchCase *header=NULL,*tmps,*tmps1;	//Leaks on except
  CSubSwitch head,*tmpss;			//Leaks on except
  CCodeMisc *lb_dft,*lb_fwd_case,*mc_jt,*lb_entry;
  CIRNode *tmpi_cmp,*tmpi_jmp,*tmpi_start;
  CSwitchRange *ranges;
  I64 *table;
  Bool dft_found=FALSE,nobound,exhausted=FALSE;
  I64 i,k_start,k_end,next_key=0,count=0;

  if (cc->token=='(')
    nobound=FALSE;
  else if (cc->token=='[')
    nobound=TRUE;
  else
    LexExcept(cc,"Expecting '(' or '[' at ");
  Lex(cc);
  QueInit(&head);

  head.last->lb_break=COCMiscNew(cc,CMT_LABEL);
  head.last->lb_break->use_cnt++;
  lb_dft=COCMiscNew(cc,CMT_LABEL);
  lb_dft->use_cnt++;
  mc_jt=COCMiscNew(cc,CMT_JMP_TABLE);
  mc_jt->begin=COCMiscNew(cc,CMT_LABEL);
  mc_jt->begin->use_cnt++;
  if (!PrsExpression(cc,NULL,FALSE))
    throw('Compiler');
  if (nobound) {
    RPNAddNew(cc,IC_NOBOUND_SWITCH,mc_jt,,FALSE);
    if (cc->token!=']')
      LexExcept(cc,"Missing ']' at ");
  } else {
    RPNAddNew(cc,IC_SWITCH,mc_jt,,FALSE);
    if (cc->token!=')')
      LexExcept(cc,"Missing ')' at ");
  }
  if (Lex(cc)!='{')
    LexExcept(cc,"Expecting '{' at ");
  Lex(cc);
  RPNAddNew(cc,IC_LABEL,mc_jt->begin,,FALSE);
  while (TRUE) {
    while (cc->token && cc->token!='}') {
sw_cont:
      switch (PrsKeyWord(cc)) {
	case KW_END:
	  goto sw_sub_end;
	case KW_START:
	  if (Lex(cc)==':')
	    Lex(cc);
	  else
	    LexExcept(cc,"Expecting ':' at ");
	  tmpss=MAlloc(sizeof(CSubSwitch));
	  QueIns(tmpss,head.last);
	  head.last->lb_break=COCMiscNew(cc,CMT_LABEL);
	  head.last->lb_break->use_cnt++;
	  lb_fwd_case=COCMiscNew(cc,CMT_LABEL);
	  tmpi_jmp=RPNAddNew(cc,IC_JMP,lb_fwd_case,,FALSE);

	  tmpss->lb_start=COCMiscNew(cc,CMT_LABEL);
	  tmpi_start=RPNAddNew(cc,IC_LABEL,tmpss->lb_start,,FALSE);
	  while (cc->token && cc->token!='}') {
	    switch (PrsKeyWord(cc)) {
	      case KW_END:
		RPNDel(cc,tmpi_jmp);
		goto sw_sub_end;
	      case KW_START:
	      case KW_CASE:
	      case KW_DFT:
		if (cc->ir->node[cc->coc.coc_ir_head->prev]==tmpi_start) {
		  RPNDel(cc,tmpi_jmp);
		  tmpss->lb_start=NULL;
		} else {
//Whose start am I returning too(Nroot was here)Used for live vairable anaylsis
		  RPNAddNew(cc,IC_SUB_RET,tmpss->lb_start,,FALSE);
		  RPNAddNew(cc,IC_LABEL,lb_fwd_case,0,FALSE);
		  RPNAddNew(cc,IC_SUB_CALL,tmpss->lb_start,0,FALSE);//In case fall-thru
		}
		goto sw_cont;
	      default:
		PrsStmt(cc,try_cnt);
	    }
	  }
	  break;
	case KW_CASE:
	  if (head.next!=&head) {
	    lb_fwd_case=COCMiscNew(cc,CMT_LABEL);
	    tmpi_jmp=RPNAddNew(cc,IC_JMP,lb_fwd_case,0,FALSE);//In case fall-thru
	  }
	  Lex(cc);
	  lb_entry=COCMiscNew(cc,CMT_LABEL);
	  RPNAddNew(cc,IC_LABEL,lb_entry,0,FALSE);
	  lb_entry->use_cnt++;
	  if (head.next!=&head) {
	    tmpss=head.next;
	    while (tmpss!=&head) {
	      if (tmpss->lb_start)
		RPNAddNew(cc,IC_SUB_CALL,tmpss->lb_start,0,FALSE);
	      tmpss=tmpss->next;
	    }
	    RPNAddNew(cc,IC_LABEL,lb_fwd_case,0,FALSE);
	  }
	  if (cc->token==':') {
	    if (exhausted)
	      LexExcept(cc,"Implicit switch case overflows I64 at ");
	    k_start=k_end=next_key;
	  } else {
	    k_start=k_end=LexExpressionI64(cc);
	    if (cc->token==TK_ELLIPSIS) {
	      Lex(cc);
	      k_end=LexExpressionI64(cc);
	      if (k_start>k_end)
		SwapI64(&k_start,&k_end);
	    }
	  }
	  if (cc->token!=':')
	    LexExcept(cc,"Expecting ':' at ");
	  Lex(cc);
	  exhausted=k_end==I64_MAX;
	  if (!exhausted)
	    next_key=k_end+1;
	  tmps=MAlloc(sizeof(CSwitchCase));
	  tmps->label=lb_entry;
	  tmps->lo=k_start;
	  tmps->hi=k_end;
	  tmps->next=header;
	  header=tmps;
	  count++;
	  break;
	case KW_DFT:
	  if (head.next!=&head) {
	    lb_fwd_case=COCMiscNew(cc,CMT_LABEL);
	    tmpi_jmp=RPNAddNew(cc,IC_JMP,lb_fwd_case,0,FALSE);//In case fall-thru
	  }
	  Lex(cc);
	  RPNAddNew(cc,IC_LABEL,lb_dft,0,FALSE);
	  if (cc->token==':')
	    Lex(cc);
	  else
	    LexExcept(cc,"Expecting ':' at ");
	  if (head.next!=&head) {
	    tmpss=head.next;
	    while (tmpss!=&head) {
	      if (tmpss->lb_start)
		RPNAddNew(cc,IC_SUB_CALL,tmpss->lb_start,0,FALSE);
	      tmpss=tmpss->next;
	    }
	    RPNAddNew(cc,IC_LABEL,lb_fwd_case,0,FALSE);
	  }
	  dft_found=TRUE;
	  break;
	default:
	  PrsStmt(cc,try_cnt,head.last->lb_break);
      }
    }
sw_sub_end:
    tmpss=head.last;
    RPNAddNew(cc,IC_LABEL,tmpss->lb_break,0,FALSE);
    if (tmpss==&head) {
      if (cc->token!='}')
	LexExcept(cc,"Missing '}' at ");
      Lex(cc);
      break;
    } else {
      QueRem(tmpss);
      Free(tmpss);
      if (PrsKeyWord(cc)!=KW_END)
	LexExcept(cc,"Missing 'end' at ");
      if (Lex(cc)==':')
	Lex(cc);
      else
	LexExcept(cc,"Expecting ':' at ");
    }
  }
  if (!dft_found)
    RPNAddNew(cc,IC_LABEL,lb_dft,0,FALSE);

  // Byte layout shared with CSwitchRangeTable in the C backend.
  table=MAlloc(sizeof(I64)+count*sizeof(CSwitchRange));
  *table=count;
  ranges=table+1;
  header=PrsSwitchSort(header,count);
  i=0;
  while (header) {
    tmps1=header->next;
    ranges[i].lo=header->lo;
    ranges[i].hi=header->hi;
    ranges[i++].label=header->label;
    Free(header);
    header=tmps1;
  }
  for (i=1;i<count;i++)
    if (ranges[i-1].hi>=ranges[i].lo) {
      Free(table);
      LexExcept(cc,"Overlapping switch cases at ");
    }
  mc_jt->dft=lb_dft;
  mc_jt->flags|=CMF_SWITCH_RANGES;
  mc_jt->jmp_table=table;

}

U0 PrsNoWarn(CCmpCtrl *cc)
{
  CMemberLst *tmpm;
  while (cc->token==TK_IDENT) {
    if (!(tmpm=cc->local_var_entry))
      LexExcept(cc,"Expecting local var at ");
    tmpm->flags|=MLF_NO_UNUSED_WARN;
    if (Lex(cc)==',')
      Lex(cc);
    else if (cc->token!=';')
      LexExcept(cc,"Expecting ',' at ");
  }
}

U0 PrsPutStr(CCmpCtrl *cc)
{
  I64 argc_cnt;
  CIRNode *argc;
  Bool is_print,is_putchars,needs_var=FALSE;
  CHashFun *tmpf;
#ifdef TARGET_WASM
  CHashExport *newex;
#endif
  CCodeMisc *cm;
  I64 st_len;

//WASM RUN mode loads the image's functions as late-linked exports,
//not as HTT_FUN symbols in the HolyC hash chain.  A string/char statement
//must resolve Print()/PutChars() the same way an ordinary identifier does:
//prefer a real function symbol (bootstrap/AOT behaviour unchanged), then
//fall back to an image export or a global alias installed by
//ImportSymbolsCB().  AiwnAddrImportFinish() turns a resolved export into an
//immediate table index in JIT mode, so the indirect call works.
    if (cc->token==TK_CHAR_CONST) {
      if (!(tmpf=HashFind("PutChars",cc->htc.hash_table_lst,HTT_FUN)) &&
	  !(cc->flags&CCF_AOT_COMPILE)) {
	if (!(tmpf=HashFind("PutChars",cc->htc.hash_table_lst,HTT_EXPORT_SYS_SYM)))
	  tmpf=HashFind("PutChars",cc->htc.hash_table_lst,HTT_GLBL_VAR);
      }
#ifdef TARGET_WASM
      if (!tmpf) {
	newex=CAlloc(sizeof(CHashExport));
	newex->str=StrNew("PutChars");
	newex->type=HTT_EXPORT_SYS_SYM|HTF_UNRESOLVED;
	HashAdd(newex,cc->htc.glbl_hash_table);
	tmpf=newex;
      }
#endif
      if (!tmpf)
	LexExcept(cc,"Missing header for Print() and PutChars() at ");
      if (!cc->cur_i64) {//empty char signals PutChars with variable
  needs_var=TRUE;
	Lex(cc);
      }
      is_print=FALSE;
      is_putchars=TRUE;
    } else {
      if (!(tmpf=HashFind("Print",cc->htc.hash_table_lst,HTT_FUN)) &&
	  !(cc->flags&CCF_AOT_COMPILE)) {
	if (!(tmpf=HashFind("Print",cc->htc.hash_table_lst,HTT_EXPORT_SYS_SYM)))
	  tmpf=HashFind("Print",cc->htc.hash_table_lst,HTT_GLBL_VAR);
      }
#ifdef TARGET_WASM
      if (!tmpf) {
	newex=CAlloc(sizeof(CHashExport));
	newex->str=StrNew("Print");
	newex->type=HTT_EXPORT_SYS_SYM|HTF_UNRESOLVED;
	HashAdd(newex,cc->htc.glbl_hash_table);
	tmpf=newex;
      }
#endif
      if (!tmpf)
	LexExcept(cc,"Missing header for Print() and PutChars() at ");
      if (!*cc->cur_str) { //empty string signals Print with variable fmt_str
	Lex(cc);
  needs_var=TRUE;
      }
      is_putchars=FALSE;
      is_print=TRUE;
    }
  
  tmpf=CodeMiscHashNew(cc,tmpf);
  
  argc_cnt=0; //Include the function
  if(is_print) {
    RPNAddNew(cc,IC_ADDR_IMPORT,tmpf,cmp.internal_types[RT_PTR-RT_I0],FALSE);
    if(!needs_var) {
      cm=COCMiscNew(cc,CMT_STR_CONST);
      cm->str=LexExtStr(cc,&st_len);
      cm->st_len=st_len;
      RPNAddNew(cc,IC_STR_CONST,cm,cmp.internal_types[RT_PTR-RT_I0],FALSE);
    } else {
      if(!PrsExpression(cc,,PEF_NO_COMMA))
        LexExcept(cc,"Expected an expression at ");
    }
    argc_cnt++;
    //Will be filled in later
    argc=RPNAddNew(cc,IC_IMM_I64,-1,cmp.internal_types[RT_I64-RT_I0],FALSE);
    while(cc->token==',') {
      Lex(cc);
      argc_cnt++;
      if(!PrsExpression(cc,,PEF_NO_COMMA))
        LexExcept(cc,"Expected an expression at ");
    }
    if(cc->token!=';')
      LexExcept(cc,"Expected an ';' at ");
    //Fill in argc RPN
    argc->ic_data=argc_cnt-1; //-1 ignores fmt string
    argc=RPNAddNew(cc,IC_VARGS,argc_cnt-1,,FALSE); //-1 ignores fmt string
    //3 is for func,str,argc,argv
    RPNAddNew(cc,IC_CALL_INDIRECT,4,cmp.internal_types[RT_PTR-RT_I0],FALSE);
  } else if(is_putchars) {
    RPNAddNew(cc,IC_ADDR_IMPORT,tmpf,cmp.internal_types[RT_PTR-RT_I0],FALSE);
    if(!needs_var) {
      RPNAddNew(cc,IC_IMM_I64,cc->cur_i64,cmp.internal_types[RT_PTR-RT_I0],FALSE);
      Lex(cc);
    } else {
      if(!PrsExpression(cc,,PEF_NO_COMMA))
        LexExcept(cc,"Expected an expression at ");
    }
    argc_cnt++;
    RPNAddNew(cc,IC_CALL_INDIRECT,argc_cnt+1,cmp.internal_types[RT_PTR-RT_I0],FALSE); //+1 for function
  } else {
    LexExcept(cc,"Poodles: Internal compiler error,ask nroot ");
  }
}

U0 PrsStreamBlk(CCmpCtrl *cc)
{
  CLexHashTableContext *htc=MAlloc(sizeof(CLexHashTableContext));
  CStreamBlk *tmpe=MAlloc(sizeof(CStreamBlk));
  tmpe->body=StrNew("");
  QueIns(tmpe,cc->last_stream_blk);
  COCPush(cc);
  QueInit(&cc->coc.coc_next_misc);

  MemCpy(htc,&cc->htc,sizeof(CLexHashTableContext));
  htc->old_flags=cc->flags;
  cc->htc.next=htc;
  cc->htc.fun=cc->htc.local_var_lst=NULL;
  cc->htc.define_hash_table=cc->htc.hash_table_lst=
	cc->htc.glbl_hash_table=cc->htc.local_hash_table=Fs->hash_table;
  cc->flags=cc->flags & ~(CCF_ASM_EXPRESSIONS|CCF_AOT_COMPILE) | CCF_EXE_BLK;
  if (cc->token=='{')
    Lex(cc);
  else
    LexExcept(cc,"Missing '}' at ");
  while (cc->token && cc->token!='}')
    ExeCmdLine(cc);

  MemCpy(&cc->htc,htc,sizeof(CLexHashTableContext));
  cc->flags=cc->flags&~CCF_EXE_BLK |
	htc->old_flags & (CCF_ASM_EXPRESSIONS|CCF_EXE_BLK|CCF_AOT_COMPILE);
  Free(htc);
  COCPop(cc);
  QueRem(tmpe);
  if (tmpe->body)
    LexIncludeStr(cc,"StreamBlk",tmpe->body,FALSE);
  else
    Free(tmpe->body);
  Free(tmpe);
  Lex(cc); //Skip '}'
}

#ifdef TARGET_WASM
//Same symbol fallback as PrsPutStr(): image functions live in the image's
//export table, not in a JIT task's HolyC hash chain.  Emit unresolved-export
//relocs so the C backend resolves them by name at JIT time.
CHash *AiwnTrySym(CCmpCtrl *cc,U8 *name) {
  CHash *h=HashFind(name,cc->htc.hash_table_lst,HTT_FUN);
  CHashExport *e;
  if(h)
    return h;
  if(!(cc->flags&CCF_AOT_COMPILE)) {
    h=HashFind(name,cc->htc.hash_table_lst,HTT_EXPORT_SYS_SYM);
    if(!h)
      h=HashFind(name,cc->htc.hash_table_lst,HTT_GLBL_VAR);
    if(h)
      return h;
    e=CAlloc(sizeof(CHashExport));
    e->str=StrNew(name);
    e->type=HTT_EXPORT_SYS_SYM|HTF_UNRESOLVED;
    HashAdd(e,cc->htc.glbl_hash_table);
    return e;
  }
  return NULL;
}
#endif

U0 PrsTryBlk(CCmpCtrl *cc,I64 try_cnt)
{
  CCodeMisc	*lb_catch,*lb_done,*lb_untry;
  CHashClass	*tmpc=cmp.internal_types[RT_PTR-RT_I0];
  CHashFun	*tmp_try=HashFind("SysTry",cc->htc.hash_table_lst,HTT_FUN),
	*tmp_untry=HashFind("SysUntry",cc->htc.hash_table_lst,HTT_FUN),
  *tmp_a_ent=HashFind("AIWNIOS_SetJmp",cc->htc.hash_table_lst,HTT_FUN),
  *tmp_end_catch=HashFind("EndCatch",cc->htc.hash_table_lst,HTT_FUN);
#ifdef TARGET_WASM
  if(!tmp_try)
    tmp_try=AiwnTrySym(cc,"SysTry");
  if(!tmp_untry)
    tmp_untry=AiwnTrySym(cc,"SysUntry");
  if(!tmp_a_ent)
    tmp_a_ent=AiwnTrySym(cc,"AIWNIOS_SetJmp");
  if(!tmp_end_catch)
    tmp_end_catch=AiwnTrySym(cc,"EndCatch");
#endif

  if (!tmp_try || !tmp_untry || !tmp_a_ent)
    LexExcept(cc,"Missing header for SysTry(),EndCatch(),AIWNIOS_SetJmp() and SysUntry() at ");

  tmp_try=CodeMiscHashNew(cc,tmp_try);
  tmp_untry=CodeMiscHashNew(cc,tmp_untry);
  tmp_a_ent=CodeMiscHashNew(cc,tmp_a_ent);
  tmp_end_catch=CodeMiscHashNew(cc,tmp_end_catch);
  
  cc->flags|=CCF_NO_REG_OPT; //TODO:Currently no reg vars in funs with try/catch

  lb_catch=COCMiscNew(cc,CMT_LABEL);
  lb_done =COCMiscNew(cc,CMT_LABEL);
  lb_untry=COCMiscNew(cc,CMT_LABEL);

  //Changed by nroot
  RPNAddNew(cc,IC_ADDR_IMPORT,tmp_a_ent,tmpc,FALSE);
  RPNAddNew(cc,IC_ADDR_IMPORT,tmp_try,tmpc,FALSE);
  RPNAddNew(cc,IC_CALL_INDIRECT,1,tmpc,FALSE);
  RPNAddNew(cc,IC_CALL_INDIRECT,2,tmpc,FALSE);
  RPNAddNew(cc,HC_C_GOTO_IF,lb_catch,,FALSE);

  PrsStmt(cc,try_cnt+1);

  RPNAddNew(cc,IC_LABEL,lb_untry,0,FALSE);
  //Changed by nroot
  RPNAddNew(cc,IC_ADDR_IMPORT,tmp_untry,tmpc,FALSE);
  RPNAddNew(cc,IC_CALL_INDIRECT,1,tmpc,FALSE);
  
  RPNAddNew(cc,IC_JMP,lb_done,0,FALSE);

  if (PrsKeyWord(cc)!=KW_CATCH)
    LexExcept(cc,"Missing 'catch' at");

  Lex(cc);
  RPNAddNew(cc,IC_LABEL,lb_catch,0,FALSE);
  PrsStmt(cc,try_cnt+1);
  RPNAddNew(cc,IC_ADDR_IMPORT,tmp_end_catch,tmpc,FALSE);
  RPNAddNew(cc,IC_CALL_INDIRECT,1,tmpc,FALSE);
  RPNAddNew(cc,IC_LABEL,lb_done,0,FALSE);
}

I64 PrsStmtNext(CCmpCtrl *cc,I64 cmp_flags)
{//Finish compiling a complete statement before asking for the next command.
  I64 token;
  if (!(cmp_flags&CMPF_PMT_BOUNDARY) || !(cc->flags&CCF_PMT))
    return Lex(cc);
  cc->flags&=~CCF_PMT;
  token=Lex(cc);
  cc->flags|=CCF_PMT;
  return token;
}

Bool PrsStmt(CCmpCtrl *cc,I64 try_cnt=0,
  CCodeMisc *lb_break=NULL,I64 cmp_flags=CMPF_PRS_SEMICOLON)
{
  I64 i,fsp_flags=0;
  CHashExport *tmpex;
  CCodeMisc *g_lb;
  U8 *import_name;
  CHashFun *tmp_untry;
  CHashFun *tmp_log;
  CAOT *tmpaot;
  if (cmp_flags&CMPF_ONE_ASM_INS) {
/*if (cc->flags&CCF_AOT_COMPILE || cc->aot_depth) TODO NO-RESTORE?(ASM)
PrsAsmBlk(cc,CMPF_ONE_ASM_INS);
else if (tmpaot=CmpJoin(cc,CMPF_ASM_BLK|CMPF_ONE_ASM_INS))
CmpFixUpJITAsm(cc,tmpaot);
*/
    fsp_flags=FSF_ASM;
  } else {
    cc->stmt_lvl++;
    while (TRUE) {
      while (cc->token==',')
        Lex(cc);
      if (cc->stmt_lvl==2)
        cc->fun_last_exp=0;
      if (cc->token=='{') {
        Lex(cc);
        while (cc->token!='}' && cc->token!=TK_EOF)
	  PrsStmt(cc,try_cnt,lb_break);
        if (cc->lex_include_stk==cc->fun_lex_file)
	  cc->max_line=cc->lex_include_stk->line_num;
        if (PrsStmtNext(cc,cmp_flags)!=',') goto sm_done;
      } else if (cc->token==';') {
        if (cmp_flags&CMPF_PRS_SEMICOLON)
	  PrsStmtNext(cc,cmp_flags);
        if (cc->token!=',') goto sm_done;
      } else {
        if (cc->token==TK_IDENT) {
	  if (tmpex=cc->hash_entry) {
	    if (tmpex->type & HTT_KEYWORD) {
	      i=tmpex(CHashGeneric *)->user_data0;
	      switch (i) {
	        case KW_KWS_NUM-1: //nobound switch
	        default: //A keyword that is not valid here is just a symbol.
		  goto sm_not_keyword_afterall;
	        start:
#ifdef TARGET_E2K
		  case KW_REG:
		  case KW_NOREG:
		    LexExcept(cc,"Explicit reg/noreg variables are unavailable on e2k at ");
		    break;
#endif
		  case KW_ASM:
#ifdef TARGET_E2K
		    LexExcept(cc,"Inline assembly is unavailable on e2k at ");
#endif
#ifdef TARGET_WASM
		    LexExcept(cc,"Inline assembly is unavailable on wasm at ");
#endif
//TODO gutted by nrootconauto in favor of his own assembler,I will do some investigation here
#ifdef TARGET_RISCV
#define PRS_ASM_BLK 1
#endif
#ifdef TARGET_X86
#define PRS_ASM_BLK 1
#endif
#ifdef TARGET_AARCH64
#define PRS_ASM_BLK 1
#endif
#ifdef TARGET_S390X
#define PRS_ASM_BLK 1
#endif
#ifdef PRS_ASM_BLK
		    if (tmpaot=PrsAsmBlk(cc)) {
		      //If we are not in a function,we will jump past the assembly block
		      // to avoid running it
		      if(!cc->htc.fun) {
		        g_lb=COCMiscNew(cc,CMT_LABEL);
		        RPNAddNew(cc,IC_JMP,g_lb,NULL,FALSE);
		      }
		      RPNAddNew(cc,IC_ASM,tmpaot,NULL,FALSE);
		      cc->flags|=CCF_HAS_MISC_DATA;
		      if(!cc->htc.fun)
		        RPNAddNew(cc,IC_LABEL,g_lb,NULL,FALSE);
		    }
#endif
		    /*		    if (cc->htc.fun) {
if (tmpaot=CmpJoin(cc,CMPF_ASM_BLK))
ICAdd(cc,IC_ASM,tmpaot,0);
Lex(cc); //Skip '}' of asm{}
} else {
if (cc->flags&CCF_AOT_COMPILE || cc->aot_depth) {
Lex(cc);
PrsAsmBlk(cc,0);
if (cc->flags&CCF_AOT_COMPILE && cc->aot_depth==1)
Lex(cc); //Skip '}' of asm{}
} else {
if (tmpaot=CmpJoin(cc,CMPF_ASM_BLK))
CmpFixUpJITAsm(cc,tmpaot);
Lex(cc); //Skip '}' of asm{}
}
fsp_flags=FSF_ASM;
}*/
		    break;
		  start:
		    Lex(cc);
		    case KW_LOCK:
		      cc->lock_cnt++;
		      PrsStmt(cc,try_cnt);
		      cc->lock_cnt--;
		      break;
		    case KW_TRY:
		      PrsTryBlk(cc,try_cnt);
		      break;
		    case KW_IF:
		      PrsIf(cc,try_cnt,lb_break);
		      break;
		    case KW_FOR:
		      PrsFor(cc,try_cnt);
		      break;
		    case KW_WHILE:
		      PrsWhile(cc,try_cnt);
		      break;
		    case KW_DO:
		      PrsDoWhile(cc,try_cnt);
		      break;
		    case KW_SWITCH:
		      PrsSwitch(cc,try_cnt);
		      break;
		  end:
	        end:
		  if (cc->token!=',') goto sm_done;
		  break;
	        start:
		  if (cc->htc.fun)
		    LexExcept(cc,"Not allowed in fun");
		  Lex(cc);
		  case KW__EXTERN:
		    if (cc->opts&(1<<OPTf_EXTERNS_TO_IMPORTS))
		      goto sm_underscore_import;
		    if (cc->token!=TK_IDENT || !(tmpex=cc->hash_entry) ||
			  !(tmpex->type & HTT_EXPORT_SYS_SYM))
		      LexExcept(cc,"Expecting system sym at ");
		    if (*cc->cur_str=='_')
		      fsp_flags|=FSF__;
		    i=tmpex->val;
		    Lex(cc);
		    if (cc->token!=TK_IDENT || !(tmpex=cc->hash_entry) ||
			  !(tmpex->type & (HTT_CLASS|HTT_INTERNAL_TYPE)))
		      LexExcept(cc,"Expecting type at ");
		    Lex(cc);
		    PrsGlblVarLst(cc,PRS0__EXTERN|PRS1_NULL,tmpex,i,fsp_flags);
		    break;
		  case KW__IMPORT:
sm_underscore_import:
		    if (cc->token!=TK_IDENT)
		      LexExcept(cc,"Expecting system sym at ");
		    if (*cc->cur_str=='_')
		      fsp_flags|=FSF__;
		    import_name=cc->cur_str;
		    cc->cur_str=0;
		    if (Lex(cc)!=TK_IDENT || !(tmpex=cc->hash_entry) ||
			  !(tmpex->type & (HTT_CLASS|HTT_INTERNAL_TYPE)))
		      LexExcept(cc,"Expecting type at ");
		    Lex(cc);
		    PrsGlblVarLst(cc,PRS0__IMPORT|PRS1_NULL,tmpex,
			  import_name,fsp_flags);
		    Free(import_name);
		    break;
		  case KW_EXTERN:
		    if (cc->token!=TK_IDENT)
		      LexExcept(cc,"Expecting type at ");
		    tmpex=cc->hash_entry;
		    i=PrsKeyWord(cc);
		    if (i==KW_CLASS||i==KW_UNION) {
		      Lex(cc);
		      PrsClass(cc,i,fsp_flags,TRUE);
		      fsp_flags&=FSF_ASM;
		      goto sm_semicolon;
		    }
		    if (!tmpex ||
			  !(tmpex->type & (HTT_CLASS|HTT_INTERNAL_TYPE)))
		      LexExcept(cc,"Expecting type at ");
		    if (cc->opts&(1<<OPTf_EXTERNS_TO_IMPORTS))
		      goto sm_import;
		    Lex(cc);
		    PrsGlblVarLst(cc,PRS0_EXTERN|PRS1_NULL,tmpex,0,fsp_flags);
		    break;
		  case KW_IMPORT:
		    if (cc->token!=TK_IDENT || !(tmpex=cc->hash_entry) ||
			  !(tmpex->type & (HTT_CLASS|HTT_INTERNAL_TYPE)))
		      LexExcept(cc,"Expecting type at ");
sm_import:
		    Lex(cc);
		    PrsGlblVarLst(cc,PRS0_IMPORT|PRS1_NULL,tmpex,0,fsp_flags);
		    break;
		  case KW__INTERN:
		    i=LexExpressionI64(cc);
		    if (cc->token!=TK_IDENT || !(tmpex=cc->hash_entry) ||
			  !(tmpex->type & (HTT_CLASS|HTT_INTERNAL_TYPE)))
		      LexExcept(cc,"Expecting type at ");
		    Lex(cc);
		    PrsGlblVarLst(cc,PRS0__INTERN|PRS1_NULL,tmpex,i,fsp_flags);
		    break;
	        end:
		  fsp_flags&=FSF_ASM;
		  break;
	        start:
		  case KW_STATIC:
		    fsp_flags=FSF_STATIC|fsp_flags&FSF_ASM;
		    break;
		  case KW_INTERRUPT:
		    fsp_flags=FSF_INTERRUPT|FSF_NOARGPOP|
			  fsp_flags&(FSG_FUN_FLAGS2|FSF_ASM);
		    break;
		  case KW_HASERRCODE:
		    fsp_flags=FSF_HASERRCODE|fsp_flags&(FSG_FUN_FLAGS2|FSF_ASM);
		    break;
		  case KW_ARGPOP:
		    fsp_flags=FSF_ARGPOP|fsp_flags&(FSG_FUN_FLAGS2|FSF_ASM);
		    break;
		  case KW_NOARGPOP:
		    fsp_flags=FSF_NOARGPOP|fsp_flags&(FSG_FUN_FLAGS2|FSF_ASM);
		    break;
		  case KW_PUBLIC:
		    fsp_flags=FSF_PUBLIC|fsp_flags&(FSG_FUN_FLAGS2|FSF_ASM);
		    break;
	        end:
		  Lex(cc);
		  break;
	        case KW_RETURN:
		  if (cc->flags&CCF_IN_STMT_EXPR)
		    LexExcept(cc,"'return' not allowed inside statement expression at ");
		  if (!cc->htc.fun)
		    LexExcept(cc,"Not in fun.  Can't return a val ");
		  if (try_cnt) {
		    tmp_untry=HashFind("SysUntry",
			  cc->htc.hash_table_lst,HTT_FUN);
		    for (i=0;i<try_cnt;i++) {
		      if (tmp_untry->flags&(1<<Cf_EXTERN)) {
		        cc->abs_cnts.externs++;
		        if (cc->flags&CCF_AOT_COMPILE) {
			  RPNAddNew(cc,IC_ADDR_IMPORT,
			        tmp_untry,cmp.internal_types[RT_PTR-RT_I0],FALSE);
			  RPNAddNew(cc,IC_CALL_INDIRECT,1,
			        cmp.internal_types[RT_PTR-RT_I0],FALSE);
		        } else {
			  RPNAddNew(cc,IC_IMM_I64,&tmp_untry->exe_addr,,FALSE);
			  RPNAddNew(cc,IC_DEREF,,FALSE);
			  RPNAddNew(cc,IC_CALL_INDIRECT,1,
			        cmp.internal_types[RT_PTR-RT_I0],FALSE);
		        }
		      } else {
		        RPNAddNew(cc,IC_IMM_I64,tmp_untry->exe_addr,,FALSE);
		        RPNAddNew(cc,IC_CALL_INDIRECT,
			      1,cmp.internal_types[RT_PTR-RT_I0],FALSE);
		      }
		    }
		  }
		  if (Lex(cc)!=';') {
		    if (!cc->htc.fun->return_class->size)
		      LexWarn(cc,"Function should NOT return val ");
		    if (!PrsExpression(cc,NULL,FALSE))
		      LexExcept(cc,"Expected an expression at: ");
//Lunk added by nroot,we will convert the result to the return type(F64 or not F64)
		    if(cc->ir->node[cc->coc.coc_ir_head->next]->ic_class->raw_type==RT_F64) {
		      if(cc->htc.fun->return_class->raw_type==RT_F64) {
//No need to do anything
		      } else {
		        RPNAddNew(cc,IC_TO_I64,,cc->htc.fun->return_class,FALSE);
		      }
		    } else {
//Here is not F64
		      if(cc->htc.fun->return_class->raw_type==RT_F64) {
		        RPNAddNew(cc,IC_TO_F64,,cc->htc.fun->return_class,FALSE);
		      } else {
//No need to do anything
		      }
		    }
		    RPNAddNew(cc,IC_RET,,cc->htc.fun->return_class,FALSE);
		    cc->flags|=CCF_HAS_RETURN;
		  } else {
		    if (cc->htc.fun->return_class->size)
		      LexWarn(cc,"Function should return val ");
//ICAdd(cc,IC_JMP,cc->lb_leave,0); RETURN's  are handled by AIWNIOS as IC_RET,they do housekeeping for you
		    RPNAddNew(cc,IC_IMM_I64,0,cmp.internal_types[RT_I64-RT_I0],FALSE);
		    RPNAddNew(cc,IC_RET,,cc->htc.fun->return_class,FALSE);
		  }
		  goto sm_semicolon;
	        case KW_GOTO:
		  if (cc->flags&CCF_IN_STMT_EXPR)
		    LexExcept(cc,"'goto' not allowed inside statement expression at ");
		  if (Lex(cc)!=TK_IDENT)
		    LexExcept(cc,"Expecting identifier at ");
		  if (!(g_lb=COCGoToLabelFind(cc,cc->cur_str))) {
		    g_lb=COCMiscNew(cc,CMT_GOTO_LABEL);
		    g_lb->str=cc->cur_str;
		    cc->cur_str=NULL;
		  }
		  g_lb->use_cnt++;
		  RPNAddNew(cc,IC_JMP,g_lb,,FALSE);
		  Lex(cc);
		  goto sm_semicolon;
	        case KW_BREAK:
		  Lex(cc);
		  if (!lb_break)
		    LexExcept(cc,"'break' not allowed\n");
		  RPNAddNew(cc,IC_JMP,lb_break,0,FALSE);
		  goto sm_semicolon;
	        case KW_NO_WARN:
		  Lex(cc);
		  PrsNoWarn(cc);
		  goto sm_semicolon;
	        case KW_UNION:
	        case KW_CLASS:
		  Lex(cc);
		  tmpex=PrsClass(cc,i,fsp_flags,FALSE);
		  if (!cc->htc.fun && cc->token!=';') {
		    PrsGlblVarLst(cc,PRS0_NULL|PRS1_NULL,tmpex,0,fsp_flags);
		    fsp_flags&=FSF_ASM;
		    break;
		  } else {
		    fsp_flags&=FSF_ASM;
		    goto sm_semicolon;
		  }
	      }
	    } else {//Ident, found in hash table, not keyword
sm_not_keyword_afterall:
	      if(tmpex->type & (HTT_EXPORT_SYS_SYM|HTF_UNRESOLVED)==(HTT_EXPORT_SYS_SYM|HTF_UNRESOLVED)) {
//Nroot here,If we have an unresolved label(From AIWNIOS_PrsExp with 
	        // CCF_ASM_EXPRESSIONS),try a label
	        goto try_label;
	      }
	      if (tmpex->type & (HTT_CLASS|HTT_INTERNAL_TYPE)) {
	        if (cc->htc.fun) {
		  if (fsp_flags&FSF_STATIC)
		    PrsVarLst(cc,cc->htc.fun,PRS0_NULL|PRS1_STATIC_LOCAL_VAR);
		  else
		    PrsVarLst(cc,cc->htc.fun,PRS0_NULL|PRS1_LOCAL_VAR);
		  if (cc->token=='}') goto sm_done;
	        } else {
		  Lex(cc);
		  PrsGlblVarLst(cc,PRS0_NULL|PRS1_NULL,tmpex,0,fsp_flags);
	        }
	      } else {
	        if (tmpex->type & (HTT_OPCODE|HTT_ASM_KEYWORD)) {
#ifdef TARGET_E2K
		  LexExcept(cc,"Inline assembly is unavailable on e2k at ");
#else
#ifdef TARGET_WASM
		  LexExcept(cc,"Inline assembly is unavailable on wasm at ");
#else
		  if (cc->htc.fun) {
		    if (tmpaot=PrsAsmBlk(cc,CMPF_ONE_ASM_INS))
		      RPNAddNew(cc,IC_ASM,tmpaot,0,FALSE);
		  } else
		    LexExcept(cc,"Use Asm Blk at ");
		  if (cc->token!=',') goto sm_done;
#endif
#endif
	        } else
		  goto sm_prs_exp;
	      }
	      fsp_flags&=FSF_ASM;
	    }
	  } else {//Ident, not in hash table
	    if (cc->local_var_entry)
	      goto sm_prs_exp;
try_label:
	    if (!(g_lb=COCGoToLabelFind(cc,cc->cur_str))) {
	      g_lb=COCMiscNew(cc,CMT_GOTO_LABEL);
	      g_lb->str=cc->cur_str;
	      cc->cur_str=NULL;
	    } else if (g_lb->flags&CMF_DEFINED)
	      LexExcept(cc,"Duplicate goto label at ");
	    g_lb->flags|=CMF_DEFINED;
	    RPNAddNew(cc,IC_LABEL,g_lb,0,FALSE);
	    if (Lex(cc)==':') //skip cur_str
	      Lex(cc); //skip colon
	    else
	      LexExcept(cc,"Undefined identifier at ");
	    if (!cc->htc.fun)
	      LexExcept(cc,"No global labels at ");
	    if (cc->token!=',') goto sm_done;
	  }
        } else if (cc->token==TK_STR||cc->token==TK_CHAR_CONST) {
	  PrsPutStr(cc); //Changed by nroot
	  goto sm_semicolon;
        }  else if (cc->token!=TK_EOF) {//Non-cur_str symbol, num or something
sm_prs_exp:
	  if (!PrsExpression(cc,NULL,TRUE))
	      LexExcept(cc,"Expected an expression at: ");
	  if (cc->stmt_lvl==2 && cc->htc.fun)
	    cc->fun_last_exp=cc->coc.coc_ir_head->next;
sm_semicolon:
	  if (cmp_flags&CMPF_PRS_SEMICOLON) {
	    if (cc->token==';')
	      PrsStmtNext(cc,cmp_flags);
	    else if (cc->token!=',')
	      LexExcept(cc,"Missing ';' at");
	  }
	  if (cc->token!=',') goto sm_done;
        } else
	  goto sm_done; //TK_EOF
      }
    }
  }
sm_done:
  if (!(cmp_flags&CMPF_ONE_ASM_INS))
    cc->stmt_lvl--;
  return fsp_flags&FSF_ASM;
}
