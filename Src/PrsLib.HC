U0 PrsPush(CPrsStk *ps,I64 val)
{
  ps->stk[++ps->ptr]=val;
}

I64 PrsPop(CPrsStk *ps)
{
  return ps->stk[ps->ptr--];
}

U0 PrsPush2(CPrsStk *ps,I64 val)
{
  ps->stk2[++ps->ptr2]=val;
}

I64 PrsPop2(CPrsStk *ps)
{
  return ps->stk2[ps->ptr2--];
}

U0 PrsPush3(CPrsStk *ps,I64 val)
{
  ps->stk3[++ps->ptr3]=val;
}

I64 PrsPop3(CPrsStk *ps)
{
  return ps->stk3[ps->ptr3--];
}

I64 PrsKeyWord(CCmpCtrl *cc)
{//Cvt cur token to $LK,"KEYWORD",A="FF:::/Compiler/OpCodes.DD,KEYWORD"$ or -1.
  CHashGeneric *tmph;
  if (cc->token!=TK_IDENT||!cc->hash_entry)
    return -1;
  if ((tmph=cc->hash_entry) && tmph->type&HTT_KEYWORD)
    return tmph->user_data0;
  else
    return -1;
}

CHashClass *PrsClassNew()
{/*Ptrs to classes are handled by
allocating 5 structures for each
new class and representing a pointer
to a class by advancing 1 struct fwd
for one * and two fwd for two **.
*/
  I64 i;
  CHashClass *res=CAlloc(sizeof(CHashClass)*(PTR_STARS_NUM+1),Fs),
	*tmpc=res;
  for (i=0;i<=PTR_STARS_NUM;i++) {
    tmpc->type=HTT_CLASS;
    tmpc->raw_type=RT_PTR;
    tmpc->size=sizeof(U8 *);
    tmpc->ptr_stars_cnt=i;
    tmpc++;
  }
  res->last_in_member_lst=&res->member_lst_and_root;
  res->size=0;
  return res;
}

CHashFun *PrsFunNew()
{
  I64 i;
  CHashFun *res=CAlloc(sizeof(CHashFun)*(PTR_STARS_NUM+1),Fs),
	*tmpf=res;
  for (i=0;i<=PTR_STARS_NUM;i++) {
    tmpf->type=HTT_FUN;
    tmpf->raw_type=RT_PTR;
    tmpf->size=sizeof(U8 *);
    tmpf->ptr_stars_cnt=i;
    tmpf++;
  }
  res->last_in_member_lst=&res->member_lst_and_root;
  res->size=0;
  return res;
}

U0 COCInit(CCmpCtrl *cc)
{
  CCodeCtrl *tmpcbh=&cc->coc;
  if(!cc->ir)
    CirInit(cc); //initialises the dense execution-order array
  tmpcbh->coc_ir_head=CirNewHead(cc);
  QueInit(&tmpcbh->coc_next_misc);
}

U0 COCPush(CCmpCtrl *cc)
{
  CCodeCtrl *tmpcbh=MAlloc(sizeof(CCodeCtrl));
  MemCpy(tmpcbh,&cc->coc,sizeof(CCodeCtrl));
  cc->coc.coc_next=tmpcbh;
}

CCmpCtrl *COCPopNoFree(CCmpCtrl *cc)
{
  CCodeCtrl *tmpcbh=cc->coc.coc_next;
  MemCpy(&cc->coc,tmpcbh,sizeof(CCodeCtrl));
  return tmpcbh;
}

U0 COCPop(CCmpCtrl *cc)
{
  Free(COCPopNoFree(cc));
}

U0 COCAppend(CCmpCtrl *cc, CCodeCtrl *tmpcbh)
{
  CIRNode *h1,*h2;
  CIRArray *a;
  I64 h1i,h2i,f1,l1,f2,l2;
  //
  // AIWNIOS is true REVERSE polish notation,so final elements come at the front.
  // Splice tmpcbh's flat CIR segment in front of the current segment:
  //   h1 -> [f2 .. l2] -> [f1 .. l1] -> h1
  //
  h1=cc->coc.coc_ir_head;
  h2=tmpcbh->coc_ir_head;
  if(h2 && h2->next!=h2->idx) {
    a=cc->ir;
    h1i=h1->idx;
    h2i=h2->idx;
    f1=h1->next;
    l1=h1->prev;
    f2=h2->next;
    l2=h2->prev;
    if(f1==h1i) {
      //Current segment is empty: adopt tmpcbh's whole circle.
      a->node[h1i]->next=f2;
      a->node[f2]->prev=h1i;
      a->node[l2]->next=h1i;
      a->node[h1i]->prev=l2;
    } else {
      a->node[h1i]->next=f2;
      a->node[f2]->prev=h1i;
      a->node[l2]->next=f1;
      a->node[f1]->prev=l2;
      a->node[l1]->next=h1i;
      a->node[h1i]->prev=l1;
    }
    //The spliced nodes now belong to h1's code context.  Re-tag them so a
    //later CirOrderRebuild(h1) keeps them in order[].
    CIRNode *r=a->node[f2];
    while(1) {
      r->pad=h1i;
      if(r->idx==l2)
	break;
      r=a->node[r->next];
    }
  }
  //The child's nodes are now in h1's physical chain, executing after h1's
  //existing nodes.  Rebuild the dense execution-order array to splice the
  //child's range in at the tail (the array is shared by all code contexts of
  //this CCmpCtrl, so a plain append would leave discarded contexts behind).
  CirOrderRebuild(cc,h1);
  if (tmpcbh->coc_next_misc!=&cc->coc.coc_next_misc) {
    cc->coc.coc_last_misc->next=tmpcbh->coc_next_misc;
    tmpcbh->coc_next_misc->last=cc->coc.coc_last_misc;
    cc->coc.coc_last_misc=tmpcbh->coc_last_misc;
    tmpcbh->coc_last_misc->next=&cc->coc.coc_next_misc;
  }
  Free(tmpcbh);
}

CCodeMisc *COCMiscNew(CCmpCtrl *cc,I64 ty)
{
  CCodeMisc *res=CAlloc(sizeof(CCodeMisc));
  res->addr=INVALID_PTR;
  res->type=ty;
  // Labels and jump tables are consumed directly by the C backend, which
  // writes their final address through patch_addr.  Set it at construction
  // instead of patching every misc in a later translation pass.
  if(ty==CMT_LABEL||ty==CMT_GOTO_LABEL||ty==CMT_ASM_LABEL)
    res->patch_addr=&res->addr;
  QueIns(res,cc->coc.coc_last_misc);
  return res;
}

CCodeMisc *COCGoToLabelFind(CCmpCtrl *cc,U8 *name)
{
  CCodeMisc *cm=cc->coc.coc_next_misc;
  while (cm!=&cc->coc.coc_next_misc) {
    if ((cm->type==CMT_GOTO_LABEL||cm->type==CMT_ASM_LABEL) &&
	  !StrCmp(cm->str,name))
      return cm;
    cm=cm->next;
  }
  return NULL;
}

I64 COCFloatConstFind(CCmpCtrl *cc,F64 d)
{
  I64 i;
  CCodeMisc *cm=cc->coc.coc_next_misc;
  while (cm!=&cc->coc.coc_next_misc) {
    if (cm->type==CMT_FLOAT_CONSTS) {
      for (i=0;i<cm->num_consts;i++)
	if (cm->float_consts[i]==d)
	  return cm->addr+i*sizeof(F64);
      if (cm->num_consts<CM_CONSTS_NUM)  {
	cm->float_consts[cm->num_consts++]=d;
	return cm->addr+i*sizeof(F64);
      }
    }
    cm=cm->next;
  }
  cm=COCMiscNew(cc,CMT_FLOAT_CONSTS);
  cm->float_consts=MAlloc(CM_CONSTS_NUM*sizeof(F64));
  cm->float_consts[cm->num_consts++]=d;
  return cm->addr;
}

U0 COCDel(CCmpCtrl *cc,CCodeCtrl *coc)
{
  CCodeMisc *cm,*cm1;
  U8 *undef=NULL;
  //Arena-owned CIR nodes: freed by CirFreeAll when the CCmpCtrl dies.
  cm=coc->coc_next_misc;
  while (cm!=&coc->coc_next_misc) {
    cm1=cm->next;
    switch (cm->type) {
      case CMT_GOTO_LABEL:
      case CMT_ASM_LABEL:
	if (!(cm->flags&CMF_DEFINED)) {
	  undef=cm->str;
	  cm->str=NULL;
	} else if (!cm->use_cnt) {
//	  PrintWarn("Unused label %s\n",cm->str);
//	  LexWarn(cc,"Unused label at ");
	}
	break;
      case CMT_JMP_TABLE:
	Free(cm->jmp_table);
	break;
      case CMT_FLOAT_CONSTS:
//	Free(cm->float_consts);
	break;
      case CMT_ARRAY_DIM:
	LinkedLstDel(cm->dim);
	break;
      case CMT_HASH_ENTRY:
//	HashDel(cm->h);
	break;
    }
    if (!(cm->flags&0x400)) // CMF_STR_STOLEN: ownership transferred to JIT code
      Free(cm->str);
    Free(cm);
    cm=cm1;
  }
  if (undef) {
    PrintErr("Undefined goto label %s\n",undef);
    Free(undef);
    LexExcept(cc,"Undefined goto label at ");
  }
}

U0 COCHeaderPut(CCmpCtrl *cc,I64 pass,Bool put)
{
  if (Bt(&cc->flags,CCf_PASS_TRACE_PRESENT)) {
    if (put) {
      if (Bt(&cc->saved_pass_trace,pass-1)) {
	"$$IV,1$$Pass %d:$$IV,0$$\n",pass-1;
  //Obsolete CIntermediateCode pass-trace walk (CIR replaced it).
      }
    } else if (Bt(&cc->saved_pass_trace,pass))
      "$$IV,1$$Pass %d:$$IV,0$$\n",pass;
  }
  cc->pass=pass;
}
//TODO INCOMPLETE
