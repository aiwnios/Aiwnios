#help_index "Debugging/Dump"
#ifdef TARGET_WASM
//DbgInfoRead() only attaches source links to HTT_FUN entries.  In a WASM
//image every compiled function is a CHashExport instead, so Man() would have
//no src_link to open.  Walk the same compressed map once more and copy just
//the name/src_link/help-index fields onto the exported symbols.
U0 WasmDbgInfoFix() {
  I64 len,type,min,max,cnt,i;
  U8 *body,*ptr,*name,*link,*ident;
  CHashSrcSym *tmpf;
  if(!FileFind("/HCRT2.DBG.Z")) return;
  body=FileRead("/HCRT2.DBG.Z",&len);
  if(!body) return;
  ptr=body;
  while(ptr<body+len) {
    type=ptr(I64*)[0];
    ptr+=sizeof(I64);
    if(type&HTT_FUN) {
      name=ptr;
      ptr+=StrLen(ptr)+1;
      link=ptr;
      ptr+=StrLen(ptr)+1;
      ident=ptr;
      ptr+=StrLen(ptr)+1;
      min=ptr(U32*)[0];
      max=ptr(U32*)[1];
      ptr+=2*sizeof(U32)+sizeof(U32)*(max-min+2);
      ptr+=sizeof(U32); //function size
      cnt=ptr(U32*)[0];
      ptr+=sizeof(U32);
      for(i=0;i<cnt;i++) {
	ptr+=StrLen(ptr)+1; //local name
	ptr+=StrLen(ptr)+1; //local class
	ptr+=16;	    //reg, offset, ptr stars, dimension
      }
      tmpf=HashFind(name,Fs->hash_table,HTT_EXPORT_SYS_SYM);
      if(tmpf && !tmpf->src_link && link[0]) {
	tmpf->src_link=MStrPrint("FL:%s,%d",link,min);
	if(ident[0]) tmpf->idx=StrNew(ident);
	tmpf->type|=HTF_PUBLIC;
      }
    } else if(type&HTT_HELP_FILE) {
      ptr+=StrLen(ptr)+1;
      ptr+=StrLen(ptr)+1;
    }
  }
  Free(body);
}
#endif
I64 *TaskRegAddr(CTask *t,I64 r,I64 raw_type=RT_U64) {
#ifdef TARGET_AARCH64
  //See swapctxAARCH64.s: [0..12]=x18..x30, [13..20]=d8..d15, [21]=sp
  if(raw_type==RT_F64) {
    if(8<=r<=15)
      return &t->context_save_area[13+r-8];
  } else {
    if(18<=r<=30)
      return &t->context_save_area[r-18];
  }
#endif
#ifdef TARGET_X86
  //See swapctxX86.s / swapctxWIN.s:
  //  0 rip, 1 rsp, 2 rbp, 3 r11, 4..7 r12..r15, 8 rbx,
  //  9..17 xmm6..xmm14, 19 xmm15 (Win64 callee-saved), 20 r10, 21 rdi, 22 rsi
  if(raw_type==RT_F64) {
    if(HOST_ABI=='Win') {
      if(6<=r<=14)
        return &t->context_save_area[9+r-6];
      if(r==15)
        return &t->context_save_area[19];
    }
  } else {
    switch(r) {
      case REG_RSP: return &t->context_save_area[1];
      case REG_RBP: return &t->context_save_area[2];
      case REG_RBX: return &t->context_save_area[8];
      case REG_RSI: return &t->context_save_area[22];
      case REG_RDI: return &t->context_save_area[21];
      case 10: return &t->context_save_area[20];
      case 11: return &t->context_save_area[3];
      case 12...15: return &t->context_save_area[4+r-12];
    }
  }
#endif
#ifdef TARGET_RISCV
  //See swapctxRISCV.s: [0]=ra(x1), [1]=sp(x2), [2]=fp(x8), [3]=s1(x9),
  //  [4..13]=s2..s11(x18..x27), [14..15]=fs0..fs1(f8..f9), [16..25]=fs2..fs11(f18..f27)
  if(raw_type==RT_F64) {
    if(r==8||r==9)
      return &t->context_save_area[14+r-8];
    if(18<=r<=27)
      return &t->context_save_area[16+r-18];
  } else {
    if(r==1)
      return &t->context_save_area[0];
    if(r==2)
      return &t->context_save_area[1];
    if(r==8)
      return &t->context_save_area[2];
    if(r==9)
      return &t->context_save_area[3];
    if(18<=r<=27)
      return &t->context_save_area[4+r-18];
  }
#endif
#ifdef TARGET_S390X
  if(raw_type==RT_F64) {
    if(8<=r<=15)
      return &t->context_save_area[10+r-8];
  } else {
    if(6<=r<=10)
      return &t->context_save_area[3+r-6];
    if(r==11)
      return &t->context_save_area[2];
    if(r==12||r==13)
      return &t->context_save_area[8+r-12];
    if(r==14)
      return &t->context_save_area[0];
    if(r==15)
      return &t->context_save_area[1];
  }
#endif
  return NULL;
}

Bool ClassRep2(CDoc *doc,U8 *_d,U8 *class_name=lastclass,
	I64 depth,I64 max_depth,Bool dynamic,I64 types=HTT_CLASS,I64 offset=0)
{//See $LK,"::/Demo/LastClass.HC"$.
  I64 i,j,stars,*ptr;
  CMemberLst *ml;
  CDocEntry *doc_e;
  Bool unlock;
  CHashClass *tmpc,*tmpc2;
  if (depth>=max_depth) return TRUE;
  if (!(tmpc=HashFind(class_name,Fs->hash_table,types))) {
    DocPrint(doc,"Class Not Found.\n");
    return FALSE;
  }
  if (!IsValidPtr(_d) || (tmpc->size && !IsValidPtr(_d(U8 *)+tmpc->size-1))) {
    DocPrint(doc,"Bad Ptr:%016X\n",_d);
    return FALSE;
  }
  if (tmpc->base_class && !ClassRep2(doc,_d,tmpc->base_class->str,
	depth,max_depth,dynamic,types,offset))
    return FALSE;
  unlock=DocLock(doc);
  DocPrint(doc,"Class:\"%s\"\n",class_name);
  ml=tmpc->member_lst_and_root;
  while (ml) {
    tmpc2=ml->member_class;
    ptr=_d(U8 *)+ml->offset;
    DocPrint(doc,"%08X ",ptr(U8 *)+offset);
    if (ml->flags&MLF_BITFIELD) {
      I64 raw=OptClassFwd(ml->member_class)->raw_type;
      I64 width=ml->dft_val&255,first=ml->dft_val>>8;
      I64 value=AiwnBitMember(ptr,ml->dft_val|((raw&1)<<16)|(ml->size<<24),0,0);
      DocPrint(doc,"$$GREEN$$%-20ts:$$FG$$",ml->str);
      if (raw&1)
        DocPrint(doc,"%d",value);
      else
        DocPrint(doc,"0x%X",value);
      DocPrint(doc," [bit %d, width %d]\n",first,width);
      goto class_rep_next;
    }
    stars=tmpc2->ptr_stars_cnt;
    tmpc2=OptClassFwd(tmpc2);
    tmpc2-=tmpc2->ptr_stars_cnt;
    if (tmpc2->type & HTT_INTERNAL_TYPE) {
      DocPrint(doc,"$$GREEN$$%-20ts:$$FG$$",ml->str);
      if (stars==1 && (tmpc2->raw_type==RT_I8 || tmpc2->raw_type==RT_U8)) {
	ptr=*ptr;
	if (IsValidPtr(ptr)) {
	  if (dynamic) {
	    doc_e=DocPrint(doc,"$$DA-TRM-P+RD,LEN=64,A=\"%%40ts\"$$\n");
	    doc_e->data=ptr;
	    DocDataFmt(doc,doc_e);
	  } else
	    DocPrint(doc,"%40ts\n",ptr);
	}
      } else if (!stars) {
	j=MinI64(ml->dim.total_cnt,32);
	if (tmpc2->raw_type==RT_I8 || tmpc2->raw_type==RT_U8) {
	  if (j==1) {
	    if (dynamic) {
	      doc_e=DocPrint(doc,"$$DA-TRM+RD+UD,RT=U8,A=\"%%c\"$$\n");
	      doc_e->data=ptr;
	    } else
	      DocPrint(doc,"%c\n",*ptr(U8 *));
	  } else {
	    if (dynamic) {
	      doc_e=DocPrint(doc,"$$DA-TRM-P+RD,LEN=64,A=\"%%40ts\"$$\n");
	      doc_e->data=ptr;
	      DocDataFmt(doc,doc_e);
	    } else
	      DocPrint(doc,"%40ts\n",ptr);
	  }
	}
	for (i=0;i<j;i++) {
	  switch (tmpc2->raw_type) {
	    case RT_I0:
	    case RT_U0:
	      break;
	    case RT_I8:
	      if (dynamic) {
		doc_e=DocPrint(doc,"$$DA-TRM+RD+UD,RT=I8,A=\"%%02X\"$$ ");
		doc_e->data=ptr(I8 *)++;
	      } else
		DocPrint(doc,"%02X ",*ptr(I8 *)++);
	      break;
	    case RT_U8:
	      if (dynamic) {
		doc_e=DocPrint(doc,"$$DA-TRM+RD+UD,RT=U8,A=\"%%02X\"$$ ");
		doc_e->data=ptr(U8 *)++;
	      } else
		DocPrint(doc,"%02X ",*ptr(U8 *)++);
	      break;
	    case RT_I16:
	      if (dynamic) {
		doc_e=DocPrint(doc,"$$DA-TRM+RD+UD,RT=I16,A=\"%%04X\"$$ ");
		doc_e->data=ptr(I16 *)++;
	      } else
		DocPrint(doc,"%04X ",*ptr(I16 *)++);
	      break;
	    case RT_U16:
	      if (dynamic) {
		doc_e=DocPrint(doc,"$$DA-TRM+RD+UD,RT=U16,A=\"%%04X\"$$ ");
		doc_e->data=ptr(U16 *)++;
	      } else
		DocPrint(doc,"%04X ",*ptr(U16 *)++);
	      break;
	    case RT_I32:
	      if (dynamic) {
		doc_e=DocPrint(doc,"$$DA-TRM+RD+UD,RT=I32,A=\"%%08X\"$$ ");
		doc_e->data=ptr(I32 *)++;
	      } else
		DocPrint(doc,"%08X ",*ptr(I32 *)++);
	      break;
	    case RT_U32:
	      if (dynamic) {
		doc_e=DocPrint(doc,"$$DA-TRM+RD+UD,RT=U32,A=\"%%08X\"$$ ");
		doc_e->data=ptr(U32 *)++;
	      } else
		DocPrint(doc,"%08X ",*ptr(U32 *)++);
	      break;
	    case RT_U64:
	      if (dynamic) {
		doc_e=DocPrint(doc,"$$DA-TRM+RD+UD,RT=U64,A=\"%%08X\"$$ ");
		doc_e->data=ptr(U64 *)++;
	      } else
		DocPrint(doc,"%08X ",*ptr(U64 *)++);
	      break;
	    case RT_F64:
	      if (dynamic) {
		doc_e=DocPrint(doc,"$$DA-TRM+RD+UD,RT=F64,A=\"%%16g\"$$ ");
		doc_e->data=ptr(F64 *)++;
	      } else
		DocPrint(doc,"%16g ",*ptr(I64 *)++);
	      break;
	    default:
	      if (dynamic) {
		doc_e=DocPrint(doc,"$$DA-TRM+RD+UD,A=\"%%016X\"$$ ");
		doc_e->data=ptr(I64 *)++;
	      } else
		DocPrint(doc,"%016X ",*ptr(I64 *)++);
	  }
	  if (dynamic)
	    DocDataFmt(doc,doc_e);
	}
	if (j<ml->dim.total_cnt)
	  DocPrint(doc,"...");
      } else
	DocPrint(doc,"%016X",*ptr);
      DocPrint(doc,"\n");
    } else {
      if (depth<2) {
	if (stars==1 && !IsValidPtr(*ptr))
	  DocPrint(doc,"%-20ts:%016X\n",ml->str,*ptr);
	else {
	  DocPrint(doc,"$$TR,\"%s\"$$\n",ml->str);
	  DocPrint(doc,"$$ID,2$$");
	  if (!stars)
	    ClassRep2(doc,ptr,tmpc2->str,depth+1,max_depth,dynamic);
	  else if (stars==1)
	    ClassRep2(doc,*ptr,tmpc2->str,depth+1,max_depth,dynamic);
	  DocPrint(doc,"$$ID,-2$$");
	}
      } else
	DocPrint(doc,"%-20ts\n",ml->str);
    }
class_rep_next:
    ml=ml->next;
  }
  if (unlock)
    DocUnlock(doc);
  return TRUE;
}

public U0 ClassRep(U8 *_d,U8 *class_name=lastclass,
	I64 max_depth=2,Bool fun=FALSE,I64 offset=0)
{//Displays members of a record by using the compiler's info.
  CDoc *doc;
  if (IsRaw)
    doc=DocNew;
  else {
    DocMax;
    doc=DocPut;
  }
  if (fun)
    ClassRep2(doc,_d,class_name,0,max_depth,FALSE,HTT_FUN,offset);
  else
    ClassRep2(doc,_d,class_name,0,max_depth,FALSE,HTT_CLASS,offset);
  DocPrint(doc,"\n");
  DocRecalc(doc);
  if (IsRaw) {
    DocDump(doc,100000);
    DocDel(doc);
  }
}

public U0 ClassRepD(U8 *_d,U8 *class_name=lastclass,
	I64 max_depth=2,Bool fun=FALSE,I64 offset=0)
{//Dynamic ClassRep. Uses hex_ed widgit for live changes.
  CDoc *doc;
  if (IsRaw)
    doc=DocNew;
  else {
    DocMax;
    doc=DocPut;
  }
  if (fun)
    ClassRep2(doc,_d,class_name,0,max_depth,TRUE,HTT_FUN,offset);
  else
    ClassRep2(doc,_d,class_name,0,max_depth,TRUE,HTT_CLASS,offset);
  DocPrint(doc,"\n");
  DocRecalc(doc);
  if (IsRaw) {
    DocDump(doc,100000);
    DocDel(doc);
  }
}

U0 UpdateRegVarImg(CHashFun *tmpf,U8 *_b,CTask *task)
{
  CMemberLst *ml;
  CHashClass *tmpc;
  U8 *ptr;
  ml=tmpf->member_lst_and_root;
  while (ml) {
    if (ml->reg!=REG_NONE) {
      tmpc=OptClassFwd(ml->member_class);
      if(ptr=TaskRegAddr(task,ml->reg,tmpc->raw_type))
        MemCpy(_b+ml->offset,ptr,tmpc->size);
    }
    ml=ml->next;
  }
}

public U0 FunRep(U8 *st,U8 *rbp=NULL,I64 max_depth=2,CTask *task=NULL)
{//Shows names and vals of a fun's local vars using compiler's info.
  I64 size;
  U8 *img;
  CHashFun *tmpf=HashFind(st,Fs->hash_table,HTT_FUN);
  CMemberLst *tmpm;
  if (tmpf) {
    if (rbp) {
      if (task) {
	size=tmpf->size;

	img=MAlloc(size);
	MemCpy(img,rbp+tmpf->size,size);
	UpdateRegVarImg(tmpf,img,task);
	ClassRep(img,st,max_depth,TRUE,size);
	Free(img);
      } else
	ClassRep(rbp,st,max_depth,TRUE);
    } else {
      tmpm=tmpf->member_lst_and_root;
      while (tmpm) {
	if (0<=tmpm->reg<REG_REGS_NUM) {
    if(OptClassFwd(tmpm->member_class)->raw_type!=RT_F64)
	    "%08Z %s\n",tmpm->reg,"ST_U64_REGS",tmpm->str;
    else
	    "%08Z %s\n",tmpm->reg,"ST_F64_REGS",tmpm->str;
	} else
	  "%08tX %s\n",tmpm->offset,tmpm->str;
	tmpm=tmpm->next;
      }
      "%08tX Stk Size\n",tmpf->size;
    }
  }
}

#help_index "Debugging/Unassemble"
U0 PrintTierTag(I64 tier,I64 pgo_src)
{
  if (tier<0)
    return;
  "Tier: ";
  if (tier==3) {
    "[AOT]\n";
    return;
  }
  if (tier==0)
    "[T0/baseline]";
  else if (tier==1)
    "[T1/opt]";
  else
    "[T2/full]";
  if (tier==2 && pgo_src==1)
    " (pgo=live)";
  else if (tier==2 && pgo_src==2)
    " (pgo=profile)";
  else if (tier==2 && pgo_src==0)
    " (pgo=static)";
  else if (pgo_src==3)
    " (tiered)";
  "\n";
}
#ifdef TARGET_E2K
#include "UAsmE2K.HC"
#endif
#ifdef TARGET_S390X
#include "UAsmS390X.HC"
#endif
public U0 Uf(U8 *st)
{//Unassembles a named fun
#ifdef TARGET_E2K
  E2kUf(st);
#else
#ifdef TARGET_WASM
  CHashSrcSym *sym=HashFind(st,Fs->hash_table,HTT_FUN|HTT_EXPORT_SYS_SYM);
  I64 index=0;
  U8 *body;
  // Task-local definitions take precedence over the C-side image symbols.
  if (sym && !(sym->type&HTF_UNRESOLVED)) {
    if (sym->type&HTT_FUN)
      index=sym(CHashFun*)->exe_addr(I64);
    else
      index=sym(CHashExport*)->val;
  }
  if (!index)
    index=AiwnWasmSymVal(st);
  if (body=AiwnWasmUfIndex(index)) {
    DocMax;
    DocPutS(DocPut,body);
    Free(body);
  } else
    DocPrint(DocPut,"; wasm: no disassembly for '%s'\n",st);
#else
  U8 *ptr=NULL,*i=NULL,*start=NULL,*active_code=NULL,*sym_addr=NULL;
  U32 *rv_ptr;
  I64 tier=-1,active_sz=0,pgo_src=-1;
  CHashSrcSym *tmpf;
  CDbgInfo *dbg_info;
  if (tmpf=HashFind(st,Fs->hash_table,HTT_FUN|HTT_EXPORT_SYS_SYM)) {
    if (tmpf->type&HTT_FUN) {
      FunRep(st);
      sym_addr=tmpf(CHashFun*)->exe_addr;
    } else
      sym_addr=tmpf(CHashExport*)->val;
    dbg_info=tmpf->dbg_info;
    if (!sym_addr && dbg_info)
      sym_addr=dbg_info->body[0];
    if (sym_addr) {
      tier=CL_TierLookup(sym_addr,&active_code,&active_sz,&pgo_src);
      PrintTierTag(tier,pgo_src);
    }
    if (active_code && active_sz>0) {
      start=active_code;
      ptr=active_code;
      i=active_code+active_sz;
    } else if (dbg_info) {
      start=dbg_info->body[0];
      ptr=start;
      i=dbg_info->body[dbg_info->max_line+1-dbg_info->min_line];
    }
    if (ptr && i>ptr) {
//Cranelift pads code chunks with zeros.  The last source line's extent can
//include that padding, so trim it: otherwise Uf() prints bogus instructions
//(typically ADD U8 0[rax]) after the final RET.
      while(i>ptr&&!i[-1]) i--;
      if (IsCmdLineMode) {
//Write directly to DocPut: in command-line mode DocPutS short-circuits to
//PutS2, so no CDoc entries are allocated at all.  DocMax stops the output
//document from trimming earlier lines as the disassembly grows.
        DocMax;
	while(ptr<i) {
#ifdef TARGET_RISCV
// the RISC-V disassembler only takes (doc, data) and walks U32 words;
// the x86 version adds symbol-name/base arguments for label formatting.
	  rv_ptr=ptr;
	  ptr=(U8 *)DisasOpc(DocPut,rv_ptr);
#else
	  ptr=DisasOpc(DocPut,ptr,st,start);
#endif
	}
      } else {
	while(ptr<i) {
#ifdef TARGET_RISCV
	  rv_ptr=ptr;
	  ptr=(U8 *)DisasOpc(DocPut,rv_ptr);
#else
	  ptr=DisasOpc(DocPut,ptr,st,start);
#endif
	}
      }
      "Code Size:%04X\n",i-start;
    } else
      ;//U(HashVal(tmpf));
  }
#endif
#endif
}
public U0 Un(U8 *st,I64 len,U64 seg=64) {
  U8 *en=st+len;
#ifdef TARGET_E2K
  DisasmBuf(DocPut,st,len);
#else
  while(st<en)  {
    st=DisasOpc(DocPut,st);
  }
#endif
}
