#ifdef TARGET_WASM
/* WASM cmdline statement batching.  A top-level statement normally gets its
   own JIT compile (one MIR function, one late-linked wasm module, retained
   forever).  Files like Community/blazeitfgt/Obj/LL.HC are 5,622 assignment
   statements: per-statement modules take >20 minutes and gigabytes of RSS
   in the browser (native pays ~25us per statement).  Accumulate consecutive
   plain load/store/arithmetic statements into one CIR segment and
   compile+execute once -- flush at 512 statements, at any statement whose
   segment holds a call/jump/return/asm node, on parse error (discard), at
   EOF, and before a definition statement takes effect.  A flushing
   statement is compiled with the batch, so calls like Cd() still execute
   before later statements are parsed, and a throw mid-batch aborts the
   rest of the batch exactly as it aborts the cmdline loop today. */
I64 aiwn_batch_cnt=0,aiwn_batch_marker=0;
CIRNode *aiwn_batch_head=NULL;
Bool AiwnBatchSimple(CCmpCtrl *cc)
{//TRUE if every CIR node added since aiwn_batch_marker is a plain
 //load/store/arithmetic node (no call, jump, return or asm).
  CIRNode *head=cc->coc.coc_ir_head;
  I64 idx=head->next,guard=0;
  while(idx!=aiwn_batch_marker&&idx!=head->idx&&guard++<1000000) {
    switch(cc->ir->node[idx]->type) {
      case IC_IMM_I64: case IC_IMM_F64: case IC_STR_CONST:
      case IC_ABS_ADDR: case IC_ADDR_IMPORT: case HC_C_SHORT_ADDR:
      case IC_TO_I64: case IC_TO_F64: case IC_TO_BOOL: case IC_HOLYC_TYPECAST:
      case IC_COM: case IC_NOT: case IC_UNARY_MINUS: case IC_DEREF:
      case IC__PP: case IC__MM: case IC_PP_: case IC_MM_:
      case HC_C_POST_INC: case HC_C_POST_DEC:
      case IC_SHL: case IC_SHR: case IC_SHL_CONST: case IC_SHR_CONST:
      case IC_POWER: case IC_MUL: case IC_DIV: case IC_MOD:
      case IC_AND: case IC_OR: case IC_XOR:
      case IC_ADD: case IC_SUB: case IC_ADD_CONST: case IC_SUB_CONST:
      case IC_EQU_EQU: case IC_NOT_EQU: case IC_LESS: case IC_GREATER_EQU:
      case IC_GREATER: case IC_LESS_EQU: case IC_AND_AND: case IC_OR_OR:
      case IC_XOR_XOR: case IC_ASSIGN: case IC_ASSIGN_PP: case IC_ASSIGN_MM:
      case IC_SHL_EQU: case IC_SHR_EQU: case IC_MUL_EQU: case IC_DIV_EQU:
      case IC_MOD_EQU: case IC_AND_EQU: case IC_OR_EQU: case IC_XOR_EQU:
      case IC_ADD_EQU: case IC_SUB_EQU: case IC_SQR: case IC_COMMA:
	break;
      default:
	return FALSE;
    }
    idx=cc->ir->node[idx]->next;
  }
  return TRUE;
}
#endif

U8 *LexStmt2Bin(CCmpCtrl *cc,I64 *_type,I64 cmp_flags=0)
{//Compile one cc stmt to bin code.
  I64 size,i,j,k,*res=INVALID_PTR,prs_ret;
  CCodeCtrl *tmpcbh;
  CIRNode *rpn;
  Bool force=FALSE;
#ifdef TARGET_WASM
  I64 err0=cc->error_cnt,
      save_cnt=aiwn_batch_cnt,save_marker=aiwn_batch_marker;
  CIRNode *save_head=aiwn_batch_head;
  Bool batch_ok=!(cc->flags&(CCF_AOT_COMPILE|CCF_JUST_LOAD))&&!cc->aot_depth,
       cont=batch_ok&&save_head!=NULL&&cc->coc.coc_ir_head==save_head&&save_cnt>0;
#endif
  LBtr(&cc->flags,CCf_PASS_TRACE_PRESENT);
  if (cc->aot_depth==2)
    COCPush(cc);
#ifdef TARGET_WASM
  if(cont)
    aiwn_batch_marker=cc->coc.coc_ir_head->next;
  else {
    COCInit(cc);
    aiwn_batch_marker=cc->coc.coc_ir_head->idx;
    aiwn_batch_cnt=0;
    aiwn_batch_head=cc->coc.coc_ir_head;
  }
#else
  COCInit(cc);
#endif
  prs_ret=PrsStmt(cc,,,cmp_flags);
#ifdef TARGET_WASM
  if(aiwn_batch_head!=cc->coc.coc_ir_head) {
    /* A nested compile on another CCmpCtrl claimed the batch globals during
       PrsStmt; restore this call's saved state and its segment marker.  The
       nested batch's unflushed segment is discarded -- nested parses during
       a statement are #exe-style, whose call statements flush normally. */
    aiwn_batch_cnt=save_cnt;
    aiwn_batch_marker=save_marker;
    aiwn_batch_head=save_head;
    cont=batch_ok&&save_head!=NULL&&cc->coc.coc_ir_head==save_head&&save_cnt>0;
    if(cont)
      aiwn_batch_marker=save_marker;
  }
  if(batch_ok) {
    if(cc->error_cnt!=err0) {
      aiwn_batch_cnt=0;
    } else if(!prs_ret&&cc->token&&aiwn_batch_cnt<512&&AiwnBatchSimple(cc)) {
      aiwn_batch_cnt++;
      aiwn_batch_head=cc->coc.coc_ir_head;
      return INVALID_PTR;
    } else {
      if(prs_ret&&aiwn_batch_cnt>0&&
	  cc->coc.coc_ir_head->next!=cc->coc.coc_ir_head->idx)
	force=TRUE;
      aiwn_batch_cnt=0;
    }
  }
#endif
  if (!prs_ret||force) {
    if (cc->coc.coc_ir_head->next!=cc->coc.coc_ir_head->idx) {
      rpn=cc->ir->node[cc->coc.coc_ir_head->next];
      switch(rpn->type) {
        case IC_IMM_I64:
        case IC_IMM_F64:
        case IC_STR_CONST:
        case IC_ABS_ADDR:
        case IC_ADDR_IMPORT:
        case HC_C_SHORT_ADDR:
        case IC_TO_I64:
        case IC_TO_F64:
        case IC_TO_BOOL:
        case IC_HOLYC_TYPECAST:
        case IC_COM:
        case IC_NOT:
        case IC_UNARY_MINUS:
        case IC_DEREF:
        case IC__PP:
        case IC__MM:
        case IC_PP_:
        case IC_MM_:
        case HC_C_POST_INC:
        case HC_C_POST_DEC:
        case IC_SHL:
        case IC_SHR:
        case IC_SHL_CONST:
        case IC_SHR_CONST:
        case IC_POWER:
        case IC_MUL:
        case IC_DIV:
        case IC_MOD:
        case IC_AND:
        case IC_OR:
        case IC_XOR:
        case IC_ADD:
        case IC_SUB:
        case IC_ADD_CONST:
        case IC_SUB_CONST:
        case IC_EQU_EQU:
        case IC_NOT_EQU:
        case IC_LESS:
        case IC_GREATER_EQU:
        case IC_GREATER:
        case IC_LESS_EQU:
        case IC_AND_AND:
        case IC_OR_OR:
        case IC_XOR_XOR:
        case IC_ASSIGN:
        case IC_ASSIGN_PP:
        case IC_ASSIGN_MM:
        case IC_SHL_EQU:
        case IC_SHR_EQU:
        case IC_MUL_EQU:
        case IC_DIV_EQU:
        case IC_MOD_EQU:
        case IC_AND_EQU:
        case IC_OR_EQU:
        case IC_XOR_EQU:
        case IC_ADD_EQU:
        case IC_SUB_EQU:
        case IC_CALL:
        case IC_CALL_INDIRECT:
        case IC_CALL_INDIRECT2:
        case IC_CALL_IMPORT:
        case IC_CALL_EXTERN:
        case IC_SQR:
        case IC_COMMA:
        case HC_C_SCOPE_END:
        case HC_C_SELECT:
	  RPNAddNew(cc,IC_RET,0,AssignRawTypeToNode(cc,rpn),FALSE);
	  break;default:
	  RPNAddNew(cc,IC_IMM_I64,0,cmp.internal_types[RT_I64-RT_I0],FALSE);
	  RPNAddNew(cc,IC_RET,0,cmp.internal_types[RT_I64-RT_I0],FALSE);
      }
      if(cc->flags&CCF_AOT_COMPILE) {
        AOTSwitchSection(cc,1);
//ARM likes 4byte align for instrcutions
        while(cc->aotc->rip%4)
	  AOTStoreCodeU8(cc,0);
      }
        res=COCCompile(cc,&size,NULL,_type);
      if (res) {
        if (cc->flags&CCF_AOT_COMPILE) {
	  j=cc->aotc->rip;
#ifdef TARGET_WASM
	  /* MIR appended the body to the image bundle. res is its table index. */
#else
	  AOTStoreCodeBuf(cc,res(U8 *),size);
	  Free(res);
	  res=j;
#endif
        }
      }
    } //TODO: else del misc?
  } else //TODO: too dangerous to del Misc?
    //Arena-owned CIR nodes are reclaimed by CirFreeAll.
  if (cc->aot_depth==2) {
    tmpcbh=COCPopNoFree(cc);
    COCAppend(cc,tmpcbh);
  }
  return res;
}

CAOT *CmpJoin(CCmpCtrl *cc,I64 cmp_flags,U8 *map_name=NULL,U8 mapfile_drv_let=0)
{
  CAOTCtrl *aotc,*old_aot=cc->aotc;
  I64 i,j,l;
  U8 *buf;
  CAOTBinBlk *tmpbin;
  CAOTImportExport *tmpie;
  Bool okay=TRUE;
  CLexHashTableContext *htc=MAlloc(sizeof(CLexHashTableContext));
  CAOT *res=CAlloc(sizeof(CAOT)),*parent;
  if (parent=cc->aot) {
    res->parent_aot=parent;
    QueIns(res,parent->last);
  } else
    QueInit(res);
  cc->aot=res;

  res->next_ie=res->last_ie=&res->next_ie;
  cc->aotc=aotc=CAlloc(sizeof(CAOTCtrl));
  cc->aot_depth++;

  aotc->bin=CAlloc(sizeof(CAOTBinBlk));
#ifdef TARGET_E2K
  aotc->max_align_bits=12;
#else
  aotc->max_align_bits=0;
#endif
  aotc->org=INVALID_PTR;

  MemCpy(htc,&cc->htc,sizeof(CLexHashTableContext));
  if (cc->htc.fun)
    cc->htc.glbl_hash_table=HashTableNew(128);
  else
    cc->htc.glbl_hash_table=HashTableNew(1024);
  if (cc->flags&CCF_AOT_COMPILE) {
    cc->htc.define_hash_table=cc->htc.glbl_hash_table;
    if (cc->aot_depth<=1)
      cc->htc.glbl_hash_table->next=cmp.asm_hash;
    else
      cc->htc.glbl_hash_table->next=htc->glbl_hash_table;
  } else
    cc->htc.glbl_hash_table->next=Fs->hash_table;
  cc->htc.hash_table_lst=cc->htc.local_hash_table=HashTableNew(16);
  cc->htc.local_hash_table->next=cc->htc.glbl_hash_table;
  cc->htc.local_var_lst=cc->htc.fun; //HolyC local vars
  cc->htc.fun=NULL;
#ifndef TARGET_WASM
  Bool air_inline_root=(cc->flags&CCF_AOT_COMPILE)&&cc->aot_depth==1;
  if(air_inline_root)
    CL_AirInlineScope(cc->htc.glbl_hash_table(U8 *),0);
#ifndef TARGET_E2K
  if(air_inline_root)
    CL_AotNativeBatchBegin();
#endif
#endif
  try {
    if (cmp_flags&CMPF_LEX_FIRST)
      Lex(cc);
    if (!(cmp_flags&CMPF_ONE_ASM_INS))
      cmp_flags|=CMPF_PRS_SEMICOLON;
    if (cc->flags&CCF_AOT_COMPILE) {
      while (cc->token!=TK_EOF) {
	buf=LexStmt2Bin(cc,NULL,cmp_flags);
  if (buf!=INVALID_PTR) {
	  tmpie=CAlloc(sizeof(CAOTImportExport));
	  tmpie->type=IET_MAIN;
	  tmpie->rip=buf;
	  QueIns(tmpie,res->last_ie);
	}
	if (cmp_flags&CMPF_ASM_BLK)
	  break;
      }
    } else
      PrsStmt(cc,,,cmp_flags);
#ifndef TARGET_WASM
#ifndef TARGET_E2K
    if (air_inline_root)
      AOTNativeBatchFlush(cc);
#endif
#endif
    AOTGlblsResolve(cc,res);
  } catch {
#ifndef TARGET_WASM
#ifndef TARGET_E2K
    if (air_inline_root)
      AOTNativeBatchDiscard();
#endif
#endif
    if (Fs->except_ch=='Compiler' && !(cmp_flags&CMPF_ASM_BLK)) {
      PutExcept; //Added by nroot
      LexPutPos(cc);
      Fs->catch_except=TRUE;
    }
    okay=FALSE;
  }
#ifndef TARGET_WASM
  if(air_inline_root) {
#ifndef TARGET_E2K
    if (okay)
      AOTNativeBatchFlush(cc);
    else
      AOTNativeBatchDiscard();
    CL_AotNativeBatchDiscard();
#endif
    I64 air_inline_op=-1;
    if(okay) air_inline_op=1;
    if(!CL_AirInlineScope(cc->htc.glbl_hash_table(U8 *),air_inline_op)) {
      PrintErr("AIR inlining: a same-module target changed binding. Retry without AIWN_BLOCK_AOT_INLINE.\n");
      okay=FALSE;
    }
  }
#endif
  if (!okay) {
    if (cc->error_cnt<1)
      cc->error_cnt=1;
    cc->aot=res->parent_aot;
    Free(res);
    LinkedLstDel(aotc->bin);
    res=NULL;
  } else {
    if (map_name)
      DbgInfoWrite(cc->htc.glbl_hash_table,map_name);
    FillInShortCalls(cc);
    HashTableDel(cc->htc.local_hash_table);
    HashTableDel(cc->htc.glbl_hash_table);

    if (!aotc->num_bin_U8s)
      res->buf=NULL;
    else {
      if (cc->flags&CCF_AOT_COMPILE)
	res->buf=MAlloc(aotc->num_bin_U8s);
      else {
	if (aotc->org==INVALID_PTR)
	  res->buf=MAlloc(aotc->num_bin_U8s,Fs->code_heap);
	else
	  res->buf=aotc->org;
      }
      res->aot_U8s=aotc->num_bin_U8s;
      tmpbin=aotc->bin;
      j=0;
      l=aotc->num_bin_U8s;
      while (tmpbin) {
	i=l;
	if (i>AOT_BIN_BLK_SIZE)
	  i=AOT_BIN_BLK_SIZE;
	MemCpy(res->buf+j,tmpbin->body,i);
	j+=i;
	l-=i;
	tmpbin=tmpbin->next;
      }
    }
    LinkedLstDel(aotc->bin);
    res->abss=aotc->abss;
    res->heap_glbls=aotc->heap_glbls;
    res->max_align_bits=aotc->max_align_bits;
    res->org=aotc->org;
  }
  cc->aot=parent;
  MemCpy(&cc->htc,htc,sizeof(CLexHashTableContext));
  Free(htc);
  Free(aotc);
  cc->aotc=old_aot;
  cc->aot_depth--;
  return res;
}

CAOT *CmpBuf(U8 *buf,U8 *map_name=NULL,
  I64 *error_cnt=NULL, I64 *warning_cnt=NULL,U8 mapfile_drv_let=0)
{
  CCmpCtrl *cc;
  CAOT *res=NULL;
  cc=CmpCtrlNew(buf,CCF_DONT_FREE_BUF);
  cc->flags|=CCF_AOT_COMPILE;
  #ifdef TARGET_AARCH64_APPLE
  // For MacOS RWX protections only.  Linux/AArch64 has a RWX code heap, so
  // globals stay in their normal location (see c/main.c's bootstrap text).
  cc->opts|=1<<OPTf_GLBLS_ON_DATA_HEAP;
  #endif
  #ifdef TARGET_X86
  #ifdef __OpenBSD__
  //For OpenBSD/NetBSD
  cc->opts|=1<<OPTf_GLBLS_ON_DATA_HEAP;
  #endif
  #endif
  QueIns(cc,Fs->last_cc);
#ifdef TARGET_WASM
  /* One AOT image = one stable data arena region + one bundle module. */
  CL_AotBundleBegin();
#endif
  res=CmpJoin(cc,CMPF_LEX_FIRST,map_name,mapfile_drv_let);
  if (error_cnt)   *error_cnt=cc->error_cnt;
  if (warning_cnt) *warning_cnt=cc->warning_cnt;
  QueRem(cc);
  if (res)
    CmpCtrlDel(cc);
  return res;
}

#ifdef TARGET_WASM
I64 WasmPatchTableSize(CAOT *aot,I64 bundle_len)
{//Bundle header, module bytes, and IET_END.
  I64 n=1+4+1+5*sizeof(I64)+bundle_len,k,refs;
  CAOTAbsAddr *a;
  CAOTHeapGlbl *g;
  CAOTHeapGlblRef *r;
  CAOTImportExport *ie;
  for (k=0;k<CL_AotFuncCount();k++)
    n+=6+StrLen(CL_AotFuncName(k));

  refs=0;
  for (a=aot->abss;a;a=a->next)
    if (!(a->type&IEF_IMM_NOT_REL))
      refs++;
  if (refs)
    n+=6+4*refs;

  for (g=aot->heap_glbls;g;g=g->next) {
    refs=0;
    for (r=g->references;r;r=r->next)
      refs++;
    if (refs) {
      n+=6+sizeof(I64)+g->size+8*refs;
      if (g->str)
	n+=StrLen(g->str);
    }
  }

  for (ie=aot->next_ie;ie!=&aot->next_ie;ie=ie->next) {
    n+=6;
    if (ie->str)
      n+=StrLen(ie->str);
    if (IET_REL_I0<=ie->type && ie->type<=IET_REL_RISCV)
      n+=4;
  }
  return n+1;
}
#endif

I64 Cmp(U8 *filename,U8 *map_name=NULL,U8 *out_name=NULL,U8 mapfile_drv_let=0)
{//AOT Compile HC or PRJ file a and output BIN file. Returns err_cnt.
  U8 *ptr,*fbuf=NULL,*fbuf2=NULL,*fbuf3=NULL,
	*patch_table=NULL;
  CAOT *tmpaot;
  I64 i,cnt,size=0,error_cnt=0,warning_cnt=0,aot_U8s=0;
  CBinFile *bfh;
  CAOTImportExport *tmpie,*tmpie1;
  CAOTAbsAddr *tmpa,*tmpa1;
  CAOTHeapGlblRef *tmphgr,*tmphgr1;
  CAOTHeapGlbl *tmphg,*tmphg1;
#ifdef TARGET_WASM
  I64 blen=0,bn=0,dsz,fk,fi,fl;
  U8 *bbytes,*fn;
#endif

  fbuf=ExtDft(filename,"PRJ.Z");
  if (!FileFind(fbuf)) {
    PrintErr("File not found: \"%s\".\n",fbuf);
    Free(fbuf);
    return 1;
  }
  fbuf2=MStrPrint("#include \"%s\"",fbuf);
  if (map_name)
    fbuf3=ExtDft(map_name,"MAP.Z");

  if (tmpaot=CmpBuf(fbuf2,fbuf3,&error_cnt,&warning_cnt,mapfile_drv_let)) {
    aot_U8s=tmpaot->aot_U8s;
#ifdef TARGET_WASM
    //Write directly into the output. The module alone can exceed the
    //native 8 MiB patch-table reservation.
    dsz=AiwnWasmDataUsed()-AiwnWasmDataStart();
    bbytes=CL_AotBundleFinish(&blen,&bn);
    if (!bbytes) {
      PrintErr("AOT bundle emission failed\n");
      Free(tmpaot->buf);
      QueDel(tmpaot);
      Free(tmpaot);
      Free(fbuf);
      Free(fbuf2);
      Free(fbuf3);
      return error_cnt+1;
    }
    size=sizeof(CBinFile)+aot_U8s+WasmPatchTableSize(tmpaot,blen)+31;
    bfh=MAlloc(size);
    ptr=bfh(U8 *)+sizeof(CBinFile)+aot_U8s;

    *ptr++=IET_WASM_BUNDLE;
    *ptr(U32 *)++=0;
    *ptr++=0;
    *ptr(I64 *)++=CL_AotBundleBase();
    *ptr(I64 *)++=bn;
    *ptr(I64 *)++=dsz;
    *ptr(I64 *)++=AiwnWasmDataBase()+AiwnWasmDataStart();
    *ptr(I64 *)++=blen;
    MemCpy(ptr,bbytes,blen);
    ptr+=blen;
    for (fk=0;fk<CL_AotFuncCount();fk++) {
      fn=CL_AotFuncName(fk);
      fi=CL_AotFuncIndex(fk);
      fl=StrLen(fn);
      *ptr++=IET_WASM_FUNC;
      *ptr(U32 *)++=fi;
      MemCpy(ptr,fn,fl+1);
      ptr+=fl+1;
    }
#else
#ifdef TARGET_E2K
    // Keep the normal patch budget independent of optional debug records.
    I64 patch_size=0x800000;
    for (tmpie=tmpaot->next_ie;tmpie!=&tmpaot->next_ie;tmpie=tmpie->next)
      if (tmpie->type==IET_E2K_LABELLED_EXPORT)
        patch_size+=4+(tmpie+1)(U32 *)[0];
    patch_table=MAlloc(patch_size);
#else
    patch_table=MAlloc(0x800000);
#endif
    ptr=patch_table;
#endif
    cnt=0;
    tmpa=tmpaot->abss;
    while (tmpa) {
      if (!(tmpa->type&IEF_IMM_NOT_REL))
	cnt++;
      tmpa=tmpa->next;
    }
    if (cnt) {
      *ptr++=IET_ABS_ADDR;
      *ptr(U32 *)++=cnt;
      *ptr++=0;
      tmpa=tmpaot->abss;
      while (tmpa) {
	tmpa1=tmpa->next;
	if (!(tmpa->type&IEF_IMM_NOT_REL))
	  *ptr(U32 *)++ =tmpa->rip;
	Free(tmpa);
	tmpa=tmpa1;
      }
    }
    tmphg=tmpaot->heap_glbls;
    while (tmphg) {
      tmphg1=tmphg->next;
      cnt=0;
      tmphgr=tmphg->references;
      while (tmphgr) {
	cnt++;
	tmphgr=tmphgr->next;
      }
      if (cnt) {
	*ptr++=IET_DATA_HEAP;
	*ptr(U32 *)++=cnt;
	if (tmphg->str) {
	  i=StrLen(tmphg->str);
	  MemCpy(ptr,tmphg->str,i+1);
	  Free(tmphg->str);
	  ptr+=i+1;
	} else
	  *ptr++=0;
	*ptr(I64 *)++=tmphg->size;
	if(!tmphg->data) {
#ifdef TARGET_WASM
	  tmphg->data=AiwnWasmDataAlloc(tmphg->size);
#else
	  tmphg->data=CAlloc(tmphg->size);
#endif
	}
	MemCpy(ptr,tmphg->data,tmphg->size);
	ptr+=tmphg->size;
#ifndef TARGET_WASM
	Free(tmphg->data); /* on wasm this lives in the stable AOT data arena */
#endif
	tmphgr=tmphg->references;
	while (tmphgr) {
	  tmphgr1=tmphgr->next;
	  *ptr(U32 *)++=tmphgr->rip;
	  *ptr(U32 *)++=tmphgr->offset; //Added by nroot
	  Free(tmphgr);
	  tmphgr=tmphgr1;
	}
      }
      Free(tmphg);
      tmphg=tmphg1;
    }

    //Do exports first
    tmpie=tmpaot->next_ie;
    while (tmpie!=&tmpaot->next_ie) {
      tmpie1=tmpie->next;
      //use an explicit range.  HolyC's chained comparison evaluated
      //(16<=type)<=19, which also matched IET_REL_AARCH64_CALL (28), writing
      //it without its offset word.
      if (!tmpie->type ||
#ifdef TARGET_E2K
          tmpie->type==IET_E2K_TEXT_EXPORT || tmpie->type==IET_E2K_LABELLED_EXPORT ||
#endif
	(IET_REL32_EXPORT<=tmpie->type && tmpie->type<=IET_IMM64_EXPORT)) {
	QueRem(tmpie);
	*ptr++=tmpie->type;
	*ptr(U32 *)++=tmpie->rip;
#ifdef TARGET_E2K
        if (tmpie->type==IET_E2K_TEXT_EXPORT || tmpie->type==IET_E2K_LABELLED_EXPORT) {
          if (tmpie->rip<0 || tmpie->rip>I32_MAX || (tmpie->rip&7) ||
              tmpie->offset<8 || (tmpie->offset&7) ||
              tmpie->offset>aot_U8s-tmpie->rip)
            throw('BinModul');
          *ptr(U32 *)++=tmpie->offset;
        }
#endif
	if (tmpie->str) {
	  i=StrLen(tmpie->str);
	  MemCpy(ptr,tmpie->str,i+1);
	  Free(tmpie->str);
	  ptr+=i+1;
	} else
	  *ptr++=0;
#ifdef TARGET_E2K
        if (tmpie->type==IET_E2K_LABELLED_EXPORT) {
          i=4+(tmpie+1)(U32 *)[0];
          MemCpy(ptr,tmpie+1,i);
          ptr+=i;
        }
#endif
	Free(tmpie->src_link);
	Free(tmpie);
      }
      tmpie=tmpie1;
    }

    //Do imports second
    tmpie=tmpaot->next_ie;
    while (tmpie!=&tmpaot->next_ie) {
      tmpie1=tmpie->next;
      QueRem(tmpie);
      *ptr++=tmpie->type;
      if (tmpie->aot)
	tmpie->rip+=tmpie->aot->rip2;
#ifdef TARGET_E2K
      if (tmpie->type==IET_E2K_LITERAL64 || tmpie->type==IET_E2K_MODULE64) {
        if (tmpie->rip<0 || tmpie->rip>I32_MAX || tmpie->rip+8>aot_U8s ||
            tmpie->offset<I32_MIN || tmpie->offset>I32_MAX)
          throw('BinModul');
        if (tmpie->type==IET_E2K_MODULE64 &&
            (tmpie->offset<0 || tmpie->offset>=aot_U8s))
          throw('BinModul');
      }
#endif
      *ptr(U32 *)++=tmpie->rip;
      switch(tmpie->type) {
#ifdef TARGET_E2K
      case IET_E2K_LITERAL64:
      case IET_E2K_MODULE64:
#endif
      case IET_REL_I0 ... IET_REL_RISCV:
		*ptr(I32 *)++=tmpie->offset;
		break;
      }
      if (tmpie->str) {
	i=StrLen(tmpie->str);
	MemCpy(ptr,tmpie->str,i+1);
	Free(tmpie->str);
	ptr+=i+1;
      } else
	*ptr++=0;
      Free(tmpie->src_link);
      Free(tmpie);
      tmpie=tmpie1;
    }

    *ptr++=IET_END;
#ifdef TARGET_WASM
    MemSet(ptr,0,bfh(U8 *)+size-ptr);
#else
    MemSet(ptr,0,16);
    i=ptr-patch_table;
//Needs 16 ALIGN
    size=(sizeof(CBinFile)+aot_U8s+i+15)+16;
    //Zero-filled: the 31 bytes after the module hold the patch table (i bytes)
    //plus padding, and the padding must not be uninitialized heap garbage or
    //HCRT2.BIN differs from run to run.
    bfh=CAlloc(size);
#endif
    bfh->jmp=0xEB+256*(sizeof(CBinFile)-2);
    bfh->reserved=0;
    bfh->org=tmpaot->org;
    bfh->module_align_bits=tmpaot->max_align_bits;
    bfh->patch_table_offset=sizeof(CBinFile)+aot_U8s;
    bfh->file_size=size;
#ifdef TARGET_X86
    bfh->bin_signature='X86';
    if(HOST_ABI=='OpenBSD')
      bfh->bin_signature='OX86';
#endif
#ifdef TARGET_AARCH64
    bfh->bin_signature='ARM';
#endif
#ifdef TARGET_RISCV
    bfh->bin_signature='RV64';
#endif
#ifdef TARGET_E2K
    bfh->bin_signature='E2K';
#endif
#ifdef TARGET_WASM
    bfh->bin_signature='WASM';
#endif
#ifdef TARGET_S390X
    bfh->bin_signature=0x53333930;
#endif
    MemCpy(bfh(U8 *)+sizeof(CBinFile),tmpaot->buf,aot_U8s);
#ifndef TARGET_WASM
    MemCpy(bfh(U8 *)+sizeof(CBinFile)+aot_U8s,patch_table,i);
#endif
	Free(fbuf2);
    if (out_name)
      fbuf2=ExtDft(out_name,"BIN.Z");
    else
      fbuf2=ExtChg(fbuf,"BIN.Z");
    FileWrite(fbuf2,bfh,size);
    Free(bfh);
    Free(tmpaot->buf);
    QueDel(tmpaot);
    Free(tmpaot);
  }
  Free(patch_table);
  Free(fbuf);
  Free(fbuf2);
  Free(fbuf3);
  Print("Errs:%d Warns:%d Code:%X Size:%X\n",
	error_cnt,warning_cnt,aot_U8s,size);
  return error_cnt;
}

I64 ExePutS(U8 *buf,U8 *filename=NULL,
	I64 ccf_flags=0,CLexHashTableContext *htc=NULL)
{//JIT Compile and execute text from a puts("").
  I64 res;
  Bool okay=TRUE;
  CCmpCtrl *cc;
  if (!filename)
    filename=blkdev.tmp_filename;
  cc=CmpCtrlNew(buf,ccf_flags|CCF_DONT_FREE_BUF,filename);
  if (Fs->last_cc!=&(Fs->next_cc)) {
    cc->opts=Fs->last_cc->opts;
    if (htc) {
      cc->flags=cc->flags &~CCF_ASM_EXPRESSIONS |
	    htc->old_flags&CCF_ASM_EXPRESSIONS;
      MemCpy(&cc->htc,htc,sizeof(CLexHashTableContext));
    }
  }
  QueIns(cc,Fs->last_cc);
  try {
    Lex(cc);
    res=ExeCmdLine(cc);
  } catch {
    if (Fs->except_ch=='Compiler' || Fs->except_ch=='Break') {
      Fs->catch_except=TRUE;
      okay=FALSE;
      res=0;
    }
  }
  QueRem(cc);
  if (okay)
    CmpCtrlDel(cc); //TODO: can crash
  return res;
}

I64 ExePrint(U8 *fmt,...)
{//JIT Compile and execute text from a printf().
  I64 res;
  U8 *buf=StrPrintJoin(NULL,fmt,argc,argv);
  res=ExePutS(buf);
  Free(buf);
  return res;
}

I64 ExeFile(U8 *name,I64 ccf_flags=0)
{//JIT Compile and execute a file.
  I64 res;
  U8 *name2=ExtDft(name,"HC.Z"),
	*st=MStrPrint("#include \"%s\";",name2);
  res=ExePutS(st,name,ccf_flags);
  Free(st);
  Free(name2);
  return res;
}

I64 RunFile(U8 *name,I64 ccf_flags=0,...)
{//$LK,"ExeFile",A="MN:ExeFile"$() with args using $LK,"LastFun",A="MN:LastFun"$().
  ExeFile(name,ccf_flags);
  return 0;
  //return LastFun(argc,argv); TODO RESTORE
}

I64 ExePutS2(U8 *buf,U8 *filename=NULL,I64 ccf_flags=0)
{//throws exceptions
  I64 res;
  CCmpCtrl *cc;
  if (!filename)
    filename=blkdev.tmp_filename;
  cc=CmpCtrlNew(buf,ccf_flags|CCF_DONT_FREE_BUF,filename);
  if (Fs->last_cc!=&(Fs->next_cc))
    cc->opts=Fs->last_cc->opts;
  QueIns(cc,Fs->last_cc);
  Lex(cc);
  res=ExeCmdLine(cc);
  QueRem(cc);
  CmpCtrlDel(cc);
  return res;
}

I64 ExePrint2(U8 *fmt,...)
{//throws exceptions
  I64 res;
  U8 *buf=StrPrintJoin(NULL,fmt,argc,argv);
  res=ExePutS2(buf);
  Free(buf);
  return res;
}

I64 ExeFile2(U8 *name,I64 ccf_flags=0)
{//throws exceptions
  I64 res;
  U8 *name2=ExtDft(name,"HC.Z"),*st=MStrPrint("#include \"%s\";",name2);
  res=ExePutS2(st,name,ccf_flags);
  Free(st);
  Free(name2);
  return res;
}

I64 RunFile2(U8 *name,I64 ccf_flags=0,...)
{//$LK,"ExeFile2",A="MN:ExeFile2"$() with args using $LK,"LastFun",A="MN:LastFun"$(). throws exceptions.
  ExeFile2(name,ccf_flags);
  return 0;
  // TODO RESTORE
  //return LastFun(argc,argv);
}

I64 StreamExePrint(U8 *fmt,...)
{//Causes value from stream to be used in an #exe{} block.
  U8 *buf=StrPrintJoin(NULL,fmt,argc,argv);
  I64 res=0;
  CLexHashTableContext *htc;
  CCmpCtrl *cc=Fs->last_cc;
  if (cc==&(Fs->next_cc))
    PrintErr("Not Compiling\n");
  else {
    if (!(cc->flags&CCF_EXE_BLK))
      LexExcept(cc,"StreamExePrint only allowed in AOT compiled #exe{} mode.");
    if (htc=cc->htc.next)
      res=ExePutS(buf,,,htc);
  }
  Free(buf);
  return res;
}

//Added by nroot
U0 FillInShortCalls(CCmpCtrl *cc) {
  CAOTImportExport *tmpaotie,*tmpaotie1;
  CHashFun *fun;
  I64 i,ptr,low12;
  for(tmpaotie=cc->aot->next_ie;tmpaotie!=&cc->aot->next_ie;tmpaotie=tmpaotie1) {
    tmpaotie1=tmpaotie->next;
    if(tmpaotie->short_jmp) {		  
      fun=HashSingleTableFind(tmpaotie->str,cc->htc.glbl_hash_table,HTT_FUN|HTT_GLBL_VAR);
      if(fun&&fun->type&HTT_FUN) {
		if(fun->type&HTF_RESOLVE) {
		  #ifdef TARGET_RISCV
		  ptr=fun->exe_addr+tmpaotie->offset;
riscv_patch:
		  i=ptr-tmpaotie->rip;
	      low12=i-(i&~(1<<12-1));
	      //In riscv_backend,I use 1/2/etc to tell what kind of reloction it is,Use mask (0xfff) to presereve the low12 bits(used by opcode)
	      AOTAndBytesU8At(cc,tmpaotie->rip,0xff,0x0f,0,0);
		  if(-(1<<11)<=low12<(1<<11-1)) {/*Chekc for bit 12 being set*/
		    //AUIPC imm20
		    i=((ptr-tmpaotie->rip)>>12)<<12;
            AOTOrBytesU8At(cc,tmpaotie->rip,i.u8[0],i.u8[1],i.u8[2],i.u8[3]);
            //JALR imm12
		    i=low12<<20;
			AOTOrBytesU8At(cc,tmpaotie->rip(I64)+4,i.u8[0],i.u8[1],i.u8[2],i.u8[3]);
          } else {
			i=ptr-tmpaotie->rip;
			i=(i>>12+1)<<12;
            AOTOrBytesU8At(cc,tmpaotie->rip,i.u8[0],i.u8[1],i.u8[2],i.u8[3]);
		    i=low12<<20;
            AOTOrBytesU8At(cc,tmpaotie->rip(I64)+4,i.u8[0],i.u8[1],i.u8[2],i.u8[3]);
	      }
		  #endif
		  #ifdef TARGET_AARCH64
          i=((fun->exe_addr-tmpaotie->rip)>>2)&(1<<26-1);
          AOTOrBytesU8At(cc,tmpaotie->rip,i.u8[0],i.u8[1],i.u8[2],i.u8[3]);
          #endif
          #ifdef TARGET_X86
          i=fun->exe_addr-(tmpaotie->rip+4)+tmpaotie->offset;
          AOTStoreCodeU8At(cc,tmpaotie->rip,i.u8[0],i.u8[1],i.u8[2],i.u8[3]);
          #endif
          QueRem(tmpaotie);
          Free(tmpaotie->str);
          Free(tmpaotie);
        }
      } else if(fun&&fun->type&HTT_GLBL_VAR) {
			#ifdef TARGET_X86
		if(fun->type&HTF_EXPORT) {
			i=fun(CHashGlblVar*)->data_addr_rip-(tmpaotie->rip+4)+tmpaotie->offset;
			AOTStoreCodeU8At(cc,tmpaotie->rip,i.u8[0],i.u8[1],i.u8[2],i.u8[3]);
} else goto skip;
			#endif
			#ifdef TARGET_RISCV
		//if(fun->type&HTF_EXPORT) {
			if(fun(CHashGlblVar*)->data_addr_rip) {
				ptr=fun(CHashGlblVar*)->data_addr_rip+tmpaotie->offset;
				goto riscv_patch;
			} else goto skip;
//}
			#endif
			QueRem(tmpaotie);
			Free(tmpaotie->str);
			Free(tmpaotie);
skip:;
      }
    }
  }
}

