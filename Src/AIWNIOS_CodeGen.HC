//
// Binds the silly sauce from parser.c to HolyC. AIWNIOS is built so when
//  you write a backend,HolyC will use it too,that way you dont have to re-port
//  your backend again when you port to another arch
//
#ifdef IMPORT_AIWNIOS_SYMS
import I64 CL_BackendOwnsOptimizations(I64 is_aot);
import U0 __HC_SetAOTRelocBeforeRIP(U8 *,I64); //See aiwn.h(TAKES number of bytes before current RIP the symbol is located at)
import U8 *__HC_CmpCtrlDel(U8 *);
import U0 __HC_ICSetLine(U8*,I64);
import U0 __HC_ICSetLock(U8*);
import U8 *__HC_CodeMiscJmpTableNew(U8 *,U8 **cmts,I64 lo,I64 hi);
import U8 *__HC_CodeMiscStrNew(U8*,U8*,I64 sz);
import U8 *__HC_CodeMiscLabelNew(U8*,U8**patch_addr=NULL);
import U8 *__HC_CmpCtrlNew();
import U8 *__HC_CodeCtrlPush(U8*);
import U0 __HC_CodeCtrlPop(U8*);
import U8 *__HC_Compile(U8*,I64 *sz=NULL,U8 **dbg_info=NULL,CHeapCtrl *);
import I64 CL_AotAsmRelocCount();
import U0 CL_AotAsmRelocAt(I64 i,U8 **site,U8 **name,I64 *offset,I64 *type);
// AOT bodies are compiled into a fresh CCmpCtrl with no cur_fun.  Tag
// it with the enclosing function's stable name so the backend can register
// the body as an inline candidate in the AOT namespace (never a code address).
import U0 CL_AotSetFunName(U8 *ccmp,U8 *fun_name);
import I64 CL_AirInlineScope(U8 *table,I64 op);
import U8 *__HC_CodeMiscStrNew(U8 *,U8*,I64);
import U8 *__HC_CodeMiscJmpTableNew(U8*,U8**,I64,I64);
import U0 __HC_CmpCtrlSetRip(U8*,I64);
import U0 __HC_CodeMiscInterateThroughRefs(U8 *,U0(*fptr)(U8*addr,U8*ud),U8*user_data);
// Stage 0 IR handoff.  One crossing replaces the per-node loop below.
import I64 __HC_DirectHandoff(U8 *meta);
#else
extern U0 __HC_CodeMiscInterateThroughRefs(U8 *,U0(*fptr)(U8*addr,U8*ud),U8*user_data);
extern U0 __HC_ICSetLine(U8*,I64);
extern U8 *__HC_CodeMiscJmpTableNew(U8 *,U8 **cmts,I64 lo,I64 hi);
extern U8 *__HC_CodeMiscStrNew(U8*,U8*,I64 sz);
extern U8 *__HC_CodeMiscLabelNew(U8*,U8**);
extern U8 *__HC_CmpCtrlNew();
extern U8 *__HC_CodeCtrlPush(U8*);
extern U0 __HC_CodeCtrlPop(U8*);
extern I64 CL_BackendOwnsOptimizations(I64 is_aot);
extern U8 *__HC_Compile(U8*,I64 *sz=NULL,U8 **dbg_info=NULL,CHeapCtrl *c);
extern I64 CL_AotAsmRelocCount();
extern U0 CL_AotAsmRelocAt(I64 i,U8 **site,U8 **name,I64 *offset,I64 *type);
extern U0 CL_AotSetFunName(U8 *ccmp,U8 *fun_name);
extern I64 CL_AirInlineScope(U8 *table,I64 op);
extern U8 *__HC_CodeMiscLabelNew(U8 *,U8 **patch_addr=NULL);
extern U8 *__HC_CodeMiscStrNew(U8 *,U8*,I64);
extern U8 *__HC_CodeMiscJmpTableNew(U8*,U8**,I64,I64);
extern U0 __HC_CmpCtrlSetRip(U8*,I64);
extern I64 __HC_DirectHandoff(U8 *meta);
#endif
//
// the handoff descriptor must match c/hc_ir_mirror.h's HcHandoffMeta
// field-for-field.  It carries only pointers and values already available in
// AiwniosCompile -- no HolyC layout is reinterpreted on the C side.
//
class CHandoffMeta {
  U8 *acc,*cc2;
  CIRArray *arr;
  CIRNode *head;
  CCodeMisc *misc_head,*misc_last;
  CHashTable *glbl_ht,*fs_ht;
  CHash **cache_whine_oob,**cache_fs_load,**cache_gs_load;
  CHash **cache_fs_sym,**cache_gs_sym;
  I64 cc_flags,aot_rip,dbg_min_line,dbg_max_line;
  U8 *stat_nam;
  I64 internal_i64;
  CHashFun *fun;
  CMemberLst *mlst;
  I64 member_cnt,argc,fun_size;
  I64 *statics_sz,*reported_min_ln,*reported_max_ln;
  U8 **undef_label;
  I64 is_aot;
};
//
// See arm_backend.c
//
#ifdef TARGET_AARCH64
#define AIWNIOS_IREG_START 19
#define AIWNIOS_IREG_CNT (27 - 19 + 1)
#define AIWNIOS_FREG_START 8
#define AIWNIOS_FREG_CNT (15 - 8 + 1)
I64 VarIRegToReg(I64 r) {return r+AIWNIOS_IREG_START;}
I64 VarFRegToReg(I64 r) {return r+AIWNIOS_FREG_START;}
#endif



#ifdef TARGET_E2K
// No exposed physical registers: AIR places every value in the guest window.
#define AIWNIOS_IREG_START 0
#define AIWNIOS_IREG_CNT 0
#define AIWNIOS_FREG_START 0
#define AIWNIOS_FREG_CNT 0
#endif

#ifdef TARGET_WASM
// WASM owns MIR pseudos directly; there are no physical HolyC register banks.
#define AIWNIOS_IREG_START 0
#define AIWNIOS_IREG_CNT 0
#define AIWNIOS_REG_FP 0
#define AIWNIOS_REG_SP 0
#define AIWNIOS_TMP_IREG_POOP 0
#define AIWNIOS_TMP_IREG_POOP2 0
#define AIWNIOS_TMP_IREG_START 0
#define AIWNIOS_TMP_IREG_CNT 0
#define AIWNIOS_FREG_START 0
#define AIWNIOS_FREG_CNT 0
#define AIWNIOS_TMP_FREG_START 0
#define AIWNIOS_TMP_FREG_CNT 0
#endif

#ifdef TARGET_RISCV
#define AIWNIOS_IREG_START 0
#define AIWNIOS_FREG_START 0
#define AIWNIOS_IREG_CNT (27-18+1+1)
#define AIWNIOS_FREG_CNT (27-18+1+2)
I64 VarFRegToReg(I64 r)  {
  switch(r) {
     case 0:
       return 9;
     case 1:
       return 8;
     case 2:
       return 18;
     case 3:
       return 19;
     case 4:
       return 20;
     case 5:
       return 21;
     case 6:
       return 22;
     case 7:
       return 23;
     case 8:
       return 24;
     case 9:
       return 25;
     case 10:
       return 26;
     case 11:
       return 27;
   }
   throw('Compiler');
}
I64 VarIRegToReg(I64 r)  {
  switch(r) {
     case 0:
       return 9;
     case 1:
       return 18;
     case 2:
       return 19;
     case 3:
       return 20;
     case 4:
       return 21;
     case 5:
       return 22;
     case 6:
       return 23;
     case 7:
       return 24;
     case 8:
       return 25;
     case 9:
       return 26;
     case 10:
       return 27;
   }
   throw('Compiler');
}

#endif


#ifdef TARGET_S390X
#define AIWNIOS_IREG_START 0
#define AIWNIOS_IREG_CNT 5
#define AIWNIOS_FREG_START 8
#define AIWNIOS_FREG_CNT 8
I64 VarIRegToReg(I64 r) {return 6+r;}
I64 VarFRegToReg(I64 r) {return AIWNIOS_FREG_START+r;}
#endif

#ifdef TARGET_X86
#define	REG_RAX 0
#define	REG_RCX 1
#define	REG_RDX 2
#define	REG_RBX 3
#define	REG_RSP 4
#define	REG_RBP 5
#define	REG_RSI 6
#define	REG_RDI 7
#define	REG_R8 8
#define	REG_R9 9
#define	REG_R10 10
#define	REG_R11 11
#define	REG_R12 12
#define	REG_R13 13
#define	REG_R14 14
#define	REG_R15 15
#define	REG_RIP 16
#define AIWNIOS_IREG_START 9
#define AIWNIOS_IREG_CNT 7
#define AIWNIOS_TMP_IREG_CNT 3
#define AIWNIOS_REG_FP REG_RBP
#define AIWNIOS_REG_SP REG_RSP
#define AIWNIOS_TMP_IREG_START 0
#define AIWNIOS_FREG_START 6
#define AIWNIOS_FREG_CNT (15-6+1)
#define AIWNIOS_TMP_FREG_START 2
#define AIWNIOS_TMP_FREG_CNT 14
I64 VarFRegToReg(I64 r)  {
  return AIWNIOS_FREG_START+r;
}

#endif
// Record a local AOT symbol's short relocation kind and original addend.
// AIR chooses the actual instruction; this preserves the loader contract.
U0 AiwniosMakeShortJmps(CCmpCtrl *cc,U8 *cc2) {
  CIRNode *head=cc->coc.coc_ir_head,*cur;
  CCodeMisc *misc,*lbl;
  CIRArray *arr=cc->ir;
  I64 oi;
  // AOT short calls are emitted directly as C's IC_SHORT_ADDR.  The label
  // misc is the C-contract patch slot; its name is the callee symbol.
  for(oi=arr->n_order-1;oi>=1;oi--) {
    cur=arr->node[arr->order[oi]];
    if(cur->type==IC_ADDR_IMPORT) {
      misc=cur->ic_data;
      if(misc&&misc->h) {
      if(!(misc->h->type&HTF_IMPORT)
      #ifdef TARGET_RISCV
	    &&(misc->h->type&(HTF_EXPORT|HTF_RESOLVE))
      #endif
	    &&(misc->flags&CMF_SHORT_ADDR)) {
        lbl=__HC_CodeMiscLabelNew(cc2);
        // The old misc stays in the chain: the post-compile CMF_SHORT_ADDR
        // walk keys off its ->addr to find the label whose slots need patching.
        misc->addr=lbl;
        lbl->type=CMT_SHORT_ADDR;
        // Preserve the addend, including where the inliner checks x64 calls.
        lbl->lo=misc->offset;
        if(!lbl->str)
          lbl->str=StrNew(misc->h->str);
        cur->type=HC_C_SHORT_ADDR;
        cur->misc=lbl;
        cur->ic_class=cmp.internal_types[RT_U8-RT_I0]+1;
        cur->raw=RT_PTR;
      } else
        misc->flags&=~CMF_SHORT_ADDR; // never use imports as short addresses
      }
    }
  }
}




class CBitSet {
  union {
    U8 *body;
    U64 *body_u64;
  }
  I64 cnt,body_sz;
};

U0 BitSetRem(CBitSet *bs,I64 b) {
  I64 *new;
  if(0x10000<b) throw('Compiler');
  if(bs->body_sz<=b>>3)
    return;
  Btr(bs->body,b);
}

#ifdef TARGET_X86
I64 VarIRegToReg(I64 r)  {
  switch(r) {
      break;case 0: return REG_R10;
      break;case 1: return REG_R11;
      break;case 2: return REG_R12;
      break;case 3: return REG_R14;
      break;case 4: return REG_R15;
      break;case 5: return REG_RDI;
//AIWNIOS_IREG_CNT ends at 6,NOT 7,$BK,1$SEE BELOW NOTE$BK,0$
      break;case 6: return REG_RSI;
//DO NOT USE THIS WITH ANYTHING RELATED TO IC_DEREF
      break;case 7: return REG_R13;
  }
  throw('Compile');
}
#endif
class CAddShortRelocData {
	CCmpCtrl *cc;
	CCodeMisc *cm;
	U8 *machine_code;
	Bool is_fun_call;
};
Bool Globalify(U8 *addr,CAddShortRelocData *data) {
  CCodeMisc *cm=data->cm;
  CCmpCtrl *cc=data->cc;
  if(!(cm->h->type&HTT_GLBL_VAR))
    return FALSE;
  CAOTHeapGlbl *glbl_gh=cc->aotc->heap_glbls;
  CAOTHeapGlblRef *tmpghr;
  while(glbl_gh&&StrCmp(glbl_gh->str,cm->h->str)) {
    glbl_gh=glbl_gh->next;
  }
  if(glbl_gh) {
    tmpghr=CAlloc(sizeof CAOTHeapGlblRef);
    tmpghr->next=glbl_gh->references;
    glbl_gh->references=tmpghr;
    tmpghr->offset=cm->offset;
    tmpghr->rip=cc->aotc->rip+(addr-data->machine_code);
    return TRUE;
  }
  return FALSE;
}
U0 AddShortReloc(U8 *addr,CAddShortRelocData *data) {
  #ifdef TARGET_RISCV
  I64 ie_type=IET_REL_RISCV;
  #else
   #ifdef TARGET_AARCH64
  // AArch64 short addresses are materialized by ADR to an 8-byte slot plus
  // LDR from that slot (the ADR range of +/-1 MiB cannot encode arbitrary
  // function addresses).  Patch the SLOT with the absolute symbol address,
  // just like a DK_RELOC slot; IET_IMM_I64 does exactly that.
  I64 ie_type=IET_IMM_I64;
   #else
  I64 ie_type=IET_REL_I32;
   #endif
  #endif
  AOTAddIE(data->cc,ie_type,data->cm->h->str,
           data->cc->aotc->rip+(addr-data->machine_code),
           data->cm->offset,TRUE);
}
static Bool IsTLSReloc(CCodeMisc *misc) {
  return misc->h && (!StrCmp(misc->h->str,"__Fs") || !StrCmp(misc->h->str,"__Gs"));
}
static U0 CopyStaticData(U8 *dst,CMemberLst *mlst,I64 member_cnt) {
  I64 idx;
  for(idx=0;idx!=member_cnt&&mlst;idx++,mlst=mlst->next) {
    if((mlst->flags&MLF_STATIC)&&mlst->static_data)
      MemCpy(dst+mlst->offset,mlst->static_data,mlst->member_class->size*mlst->dim.total_cnt);
  }
}
static I64 AlignUp8(I64 n) {
  return (n+7)&~7;
}
static U8 *DbgGetStr(U8 **_ptr) {
  U8 *s=*_ptr;
  *_ptr=s+StrLen(s)+1;
  return s;
}
static U32 DbgGetU32(U8 **_ptr) {
  U32 v=(*_ptr)(U32*)[0];
  *_ptr+=sizeof(U32);
  return v;
}
static U0 EmitAbsAddr(CCmpCtrl *cc,U8 *addr,U8 *machine_code) {
  CAOTAbsAddr *tmpabs=CAlloc(sizeof(CAOTAbsAddr));
  tmpabs->next=cc->aotc->abss;
  tmpabs->type=AAT_ADD_U64;
  tmpabs->rip=cc->aotc->rip+(addr-machine_code);
  cc->aotc->abss=tmpabs;
}
// Return the argument index of lst in fun, or -1.  Doubles as the old
// IsFunArg() test (>=0) so the member list is walked only once per local.
static I64 FunArgIdx(CHashFun *fun,CMemberLst *lst) {
  if(!fun) return -1;
  CMemberLst *mlst=fun->member_lst_and_root;
  I64 idx,off=0;
  if(fun->flags&(1<<Ff_DOT_DOT_DOT))
    off+=2;
  for(idx=0;idx!=fun->arg_cnt+off;idx++) {
    if(lst==mlst) return idx;
    mlst=mlst->next;
  }
  return -1;
}
// Cached lookups for fixed well-known symbols.  These are resolved once
// instead of re-hashing the same name for every IC_FS/IC_GS node or function.
CHash *cg_whine_oob,*cg_fs_load,*cg_gs_load,*cg_fs_sym,*cg_gs_sym;

// AIWN Stage 3: emit the prologue directly into the shared C-layout IR.
U0 AiwniosPrologue(CCmpCtrl *cc,I64 fun_size,CMemberLst *mlst,I64 argc) {
  CIRNode *n,*dest,*head=cc->coc.coc_ir_head;
  CMemberLst **args;
  I64 idx,mraw;
  // CirInsBefore(head,...) appends to the physical tail, which is the FIRST
  // node in execution order after CirOrderRebuild().  Emit the prologue in
  // reverse parameter order (ARG then dest per parameter, frame size last)
  // so execution order is SET_FRAME_SIZE, dest0, ARG0, dest1, ARG1, ...
  // -- exactly what the old C-side handoff built in its fresh C IR array.
  args=CAlloc(argc*sizeof(CMemberLst *));
  for(idx=0;mlst&&idx<argc;idx++,mlst=mlst->next)
    args[idx]=mlst;
  for(idx=argc-1;idx>=0;idx--) {
    mlst=args[idx];
    if(mlst) {
    n=CirNew(cc);
    if((mlst->flags&MLF_DOT_DOT_DOT)&&mlst->str&&!StrCmp(mlst->str,"argv"))
      n->type=HC_C_GET_VARGS_PTR;
    else {
      n->type=HC_C_ARG;
      n->ic_data=idx;
    }
    CirInsBefore(cc,head,n);
    // Forward scalar union classes (I64/U64/I32/U32/I16/U16) so dest->raw
    // matches the slot width read in the body (critical on big-endian).
    mraw=OptClassFwd(mlst->member_class)->raw_type;
    if(mlst->member_class->ptr_stars_cnt || mlst->fun_ptr) mraw=RT_PTR;
    if(mlst->reg==REG_NONE) {
      dest=CirNew(cc); dest->type=HC_C_BASE_PTR; dest->ic_data=mlst->offset;
      dest->ic_class=cmp.internal_types[mraw-RT_I0];
      dest->raw=mraw;
      // Preserve eligibility only for the ordinary fixed-argument ABI.
      // The C bridge cross-checks these prologue declarations against uses.
      if(mlst->cir_local_id==CIR_VALUE_ARG_BIAS+idx &&
         !(mlst->flags&(MLF_DFT_AVAILABLE|MLF_LASTCLASS|MLF_STR_DFT_AVAILABLE|MLF_DOT_DOT_DOT)) &&
         !(cc->htc.fun->flags&((1<<Ff_INTERRUPT)|(1<<Ff_HASERRCODE)|(1<<Ff_ARGPOP)|
                            (1<<Ff_NOARGPOP)|(1<<Ff_INTERNAL)|(1<<Ff__EXTERN)|(1<<Ff_DOT_DOT_DOT)))) {
        if(RT_I64<=mraw<=RT_F64 && RT_I64<=dest->raw<=RT_F64)
          dest->local_id=-((mlst->cir_local_id<<4)|mraw);
      }
    } else {
      I64 rid=mlst->reg;
      if(rid==15) rid=-1001;
      else if(0<rid&&rid<REG_NONE&&rid!=4&&rid!=5) rid=-2000-rid;
      dest=CirNew(cc); dest->integer=rid;
      if(mraw!=RT_F64) {
        dest->type=HC_C_IREG;
        dest->ic_class=cmp.internal_types[mraw-RT_I0];
        dest->raw=mraw;
      } else {
        dest->type=HC_C_FREG;
        dest->ic_class=cmp.internal_types[RT_F64-RT_I0];
        dest->raw=RT_F64;
      }
    }
    CirInsBefore(cc,head,dest);
    }
  }
  Free(args);
  n=CirNew(cc); n->type=HC_C_SET_FRAME_SIZE; n->ic_data=fun_size;
  CirInsBefore(cc,head,n);
  CirOrderRebuild(cc,head);
}

#ifdef TARGET_E2K
// Copy only labels that survived optimization, before the compiler frees
// its misc queue. Keep the payload in the debug allocation, never in text.
U0 E2kSaveLabels(CCmpCtrl *cc,CDbgInfo **info,U8 *start,U8 *end,I64 bytes,CQue *head=NULL)
{
  CCodeMisc *m;
  CDbgInfo *dbg=*info,*larger;
  I64 old_size,n;
  U8 *p;
  if (!head) head=&cc->coc.coc_next_misc;
  if (bytes>I32_MAX)
    LexExcept(cc,"E2K label table too large");
  old_size=sizeof(CDbgInfo)+8*(dbg->max_line-dbg->min_line+1);
  larger=MAlloc(old_size+bytes);
  MemCpy(larger,dbg,old_size);
  Free(dbg);
  *info=larger;
  p=larger(U8 *)+old_size;
  larger->e2k_labels=p;
  larger->e2k_label_bytes=bytes;
  for (m=head->next;m!=head;m=m->next)
    if (m->type==CMT_GOTO_LABEL && m->str && *m->str &&
        m->addr>=start && m->addr<end) {
      *p(U32 *)++=m->addr-start;
      n=StrLen(m->str)+1;
      MemCpy(p,m->str,n);
      p+=n;
    }
}
#endif

//
// Batched Native AOT Compilation Queue (matches WASM CL_AotBundle* model).
//
#ifndef TARGET_WASM
class CAOTNativeBatchItem {
  CAOTNativeBatchItem *next;
  CHashFun *fun;
  U8 *acc;
  I64 slot;
  I64 statics_sz,member_cnt;
  U8 *stat_nam;
  I64 reported_min_ln,reported_max_ln,min_ln,max_ln;
  CDbgInfo **info;
  U8 *dbg_buf;
  CQue misc_head;
};
CAOTNativeBatchItem *g_aot_nb_head=NULL,*g_aot_nb_tail=NULL;
Bool g_aot_nb_staged=FALSE;

U0 AOTNativeBatchDiscard() {
  CAOTNativeBatchItem *it,*nxt;
  it=g_aot_nb_head;
  while (it) {
    nxt=it->next;
    Free(it->stat_nam);
    Free(it->dbg_buf);
    Free(it);
    it=nxt;
  }
  g_aot_nb_head=NULL;
  g_aot_nb_tail=NULL;
  g_aot_nb_staged=FALSE;
  CL_AotNativeBatchDiscard();
}

U0 AOTNativeBatchFlush(CCmpCtrl *cc) {
  CAOTNativeBatchItem *it,*nxt;
  CHashFun *saved_fun;
  CCodeCtrl tmp_coc;
  CCodeMisc *misc;
  CAOTHeapGlbl *tmpgh;
  CAOTHeapGlblRef *tmpghr;
  I64 idx,foff,tmpimm,*table_ptr,nasm,k,aoff,typ;
  U8 *machine_code,*site,*nm;
  CAddShortRelocData fill_user_data;

  if (!g_aot_nb_head)
    return;
  CL_AotNativeBatchCompileAll();
  saved_fun=cc->htc.fun;
  it=g_aot_nb_head;
  g_aot_nb_head=NULL;
  g_aot_nb_tail=NULL;
  while (it) {
    nxt=it->next;
    cc->htc.fun=it->fun;
    PrsAlignAOTCode4(cc);
#ifdef TARGET_E2K
    I64 e2k_pad=CL_AotNativeBatchPad(it->slot,cc->aotc->rip);
    while (e2k_pad>=8) {
      AOTStoreCodeU64(cc,0);
      e2k_pad-=8;
    }
#endif
    it->fun->exe_addr=cc->aotc->rip;
    idx=0;
#ifdef TARGET_E2K
    U8 *e2k_text_end=NULL;
    I64 e2k_label_bytes=0;
    machine_code=CL_AotNativeBatchPublish(it->acc,it->slot,cc->aotc->rip,&idx,
                                          it->info ? (&e2k_text_end)(U8 *) : NULL,Fs->code_heap);
#else
    machine_code=CL_AotNativeBatchPublish(it->acc,it->slot,cc->aotc->rip,&idx,it->dbg_buf,Fs->code_heap);
#endif
    if (machine_code) {
      nasm=CL_AotAsmRelocCount();
      for (k=0;k<nasm;k++) {
        CL_AotAsmRelocAt(k,&site,&nm,&aoff,&typ);
        if ((typ==IET_ASM_IMM32||typ==IET_ASM_IMM64)&&
            HashFind(nm,cc->htc.glbl_hash_table,HTT_GLBL_VAR,1)) {
          if (typ==IET_ASM_IMM32)
            typ=IET_ASM_IMM_DEREF32;
          else
            typ=IET_ASM_IMM_DEREF64;
        }
#ifdef TARGET_RISCV
        CAOT *root_aot=cc->aot;
        while (root_aot->parent_aot)
          root_aot=root_aot->parent_aot;
        AOTAddIE(cc,typ,nm,cc->aotc->rip+(site-machine_code),aoff,FALSE,root_aot);
#else
        AOTAddIE(cc,typ,nm,cc->aotc->rip+(site-machine_code),aoff);
#endif
      }
      if (it->info) {
#ifdef TARGET_E2K
        if (e2k_text_end<=machine_code || e2k_text_end>machine_code+idx ||
            ((e2k_text_end-machine_code)&7))
          LexExcept(cc,"Missing e2k text extent; rebuild the native backend");
        it->info[0]->body[0]=machine_code;
        it->info[0]->body[it->max_ln-it->min_ln+1]=e2k_text_end;
#else
        if (it->dbg_buf && it->reported_min_ln!=I64_MAX && it->reported_min_ln>=it->min_ln) {
          foff=it->reported_min_ln-it->min_ln;
          I64 dbg_src_cnt=it->reported_max_ln-it->reported_min_ln+1;
          I64 dbg_dst_avail=(it->max_ln-it->min_ln+1)-foff;
          I64 dbg_copy_cnt=ClampI64(dbg_src_cnt,0,MaxI64(dbg_dst_avail,0));
          if (dbg_copy_cnt>0)
            MemCpy(it->info[0]->body+foff,it->dbg_buf,8*dbg_copy_cnt);
        }
        it->info[0]->body[0]=machine_code;
        it->info[0]->body[it->max_ln-it->min_ln+1]=idx+machine_code;
#endif
      }
      tmpgh=NULL;
      for (misc=it->misc_head.next;misc!=&it->misc_head;misc=misc->next) {
        if (misc->flags&CMF_STATIC) {
          if (misc->addr!=INVALID_PTR) {
            if (!tmpgh) {
              tmpgh=CAlloc(sizeof CAOTHeapGlbl);
              tmpgh->size=it->statics_sz;
              tmpgh->str=StrNew(it->stat_nam);
              tmpgh->next=cc->aotc->heap_glbls;
              tmpgh->data=CAlloc(it->statics_sz);
              cc->aotc->heap_glbls=tmpgh;
              CopyStaticData(tmpgh->data,it->fun->member_lst_and_root,it->member_cnt);
            }
            tmpghr=CAlloc(sizeof CAOTHeapGlblRef);
            tmpghr->next=tmpgh->references;
            tmpgh->references=tmpghr;
            tmpghr->rip=cc->aotc->rip+(misc->addr(U8*)-machine_code);
          }
        } else if (misc->type==CMT_HASH_ENTRY) {
          misc->type=CMT_LABEL;
          if (misc->addr!=INVALID_PTR) {
            if (misc->flags&CMF_SHORT_ADDR) {
              fill_user_data.cc=cc;
              fill_user_data.cm=misc;
              fill_user_data.machine_code=machine_code;
              __HC_CodeMiscInterateThroughRefs(misc->addr,&AddShortReloc,&fill_user_data);
            } else if (!(misc->h->type&HTT_GLBL_VAR)||IsTLSReloc(misc)||
                       !Globalify(misc->addr,({
                         fill_user_data.cc=cc;
                         fill_user_data.cm=misc;
                         fill_user_data.machine_code=machine_code;
                         &fill_user_data;
                       }))) {
              AOTAddIE(cc,IET_IMM_I64,misc->h->str,
                       cc->aotc->rip+(misc->addr(U8*)-machine_code),misc->offset);
            }
          }
#ifdef TARGET_E2K
        } else if (misc->type==CMT_GOTO_LABEL && it->info && misc->str && *misc->str &&
                   misc->addr>=machine_code && misc->addr<e2k_text_end) {
          e2k_label_bytes+=5+StrLen(misc->str);
#endif
        } else if (misc->addr!=INVALID_PTR && misc->type==CMT_LABEL && misc->str && !StrNCmp("0x",misc->str,2)) {
          EmitAbsAddr(cc,misc->addr,machine_code);
          tmpimm=Str2I64(misc->str);
          WriteProtectMemCpy(misc->addr,&tmpimm,8);
        } else if (misc->addr!=INVALID_PTR && misc->type==CMT_JMP_TABLE) {
          for (k=0;k<misc->range;k++) {
            table_ptr=misc->addr2(U8*)+8*k;
            foff=cc->aotc->rip+(*table_ptr-machine_code(I64));
            WriteProtectMemCpy(table_ptr,&foff,8);
            EmitAbsAddr(cc,table_ptr,machine_code);
          }
        }
      }
#ifdef TARGET_E2K
      if (e2k_label_bytes)
        E2kSaveLabels(cc,it->info,machine_code,e2k_text_end,e2k_label_bytes,&it->misc_head);
#endif
      AOTStoreCodeBuf(cc,machine_code,idx);
      Free(machine_code);
    }
#ifndef TARGET_E2K
    Free(it->dbg_buf);
#endif
    Free(it->stat_nam);
    QueInit(&tmp_coc.coc_next_misc);
    if (it->misc_head.next!=&it->misc_head) {
      tmp_coc.coc_next_misc=it->misc_head.next;
      tmp_coc.coc_last_misc=it->misc_head.last;
      it->misc_head.next->last=&tmp_coc.coc_next_misc;
      it->misc_head.last->next=&tmp_coc.coc_next_misc;
    }
    COCDel(cc,&tmp_coc);
    Free(it);
    it=nxt;
  }
  cc->htc.fun=saved_fun;
  CL_AotNativeBatchBegin();
}
#endif

U8 *AiwniosCompile(CCmpCtrl *cc,I64 *res_sz=NULL,CDbgInfo **info=NULL,Bool byte_code=FALSE) {
  CIRNode *head=cc->coc.coc_ir_head,*cur,*newn;
  CIRArray *arr=cc->ir;
  I64 oi,farg_idx;
  U8 *new;
  CCodeMisc *misc,**table;
  CMemberLst *mlst,*mlst2;
  CHashImport *h;
  CAOTImportExport *tmpaie;
  CAOTAbsAddr *tmpabs;
  CAOTHeapGlbl *tmpgh,*glbl_gh;
  CAOTHeapGlblRef *tmpghr;
  CAddShortRelocData fill_user_data;
  I64 idx,argc,member_cnt=0,ir=AIWNIOS_IREG_START,fr=AIWNIOS_FREG_START,foff,*foff_lookup=NULL,align,idx2,tmpimm;
  I64 reported_min_ln=I64_MAX,reported_max_ln=I64_MIN;
  U8 **aiwnios_dbg_info=NULL;
  U8 *acc=cc->aiwn_acc,*machine_code,*stat_nam,*dumb_crap_apple;
  I64 *table_ptr;
  U8 *cc2=__HC_CodeCtrlPush(acc);
  U8 *dumb_static;
  U8 name[STR_LEN],name2[STR_LEN];
  U8 *name_ptr=name,*name2_ptr=name2;
  Bool force_segment=FALSE;
  Bool backend_owns_opt=CL_BackendOwnsOptimizations(!!(cc->flags&CCF_AOT_COMPILE));
  I64 statics_sz=0;
  stat_nam=cc->aiwn_stat_nam;
  //Code contexts share one CIRArray per CCmpCtrl: restrict order[] to the
  //active context before any of the walks below use it.
  CirOrderRebuild(cc,head);
  // Preserve the legacy literal rewrite only for backends that need it.
  // AIR and Cranelift lower typed integer-to-float conversion themselves.
  if(!backend_owns_opt)
  for(oi=arr->n_order-1;oi>=1;oi--) {
    cur=arr->node[arr->order[oi]];
    if(cur->ic_class&&cur->type!=IC_HOLYC_TYPECAST) {
      if(!cur->ic_dim&&!cur->ic_class->ptr_stars_cnt&&OptClassFwd(cur->ic_class)->raw_type==RT_F64) {
        idx=intermediate_code_table[cur->type].arg_cnt;
        switch(idx) {
	  case IS_V_ARG:
	    idx=cur->ic_data;
	    break;
	  case IS_2_ARG:
	    idx=2;
	    break;
	  case IS_1_ARG:
	    idx=1;
	    break;
	  default:
	    idx=0;
        }
	//Physical next == previous execution node in order[] (guard the head).
	newn = oi>1 ? arr->node[arr->order[oi-1]] : head;
	switch(cur->type) {
	  case IC_CALL:
	  case IC_CALL_INDIRECT:
	  case IC_CALL_INDIRECT2:
	  case IC_CALL_EXTERN:
	  case IC_CALL_IMPORT:
	    //Dont convert function address(I64) into a F64
	    goto skip_convert;
	}
        while(--idx>=0) {
	  //NOTE(nroot): The operands of DEREF/ARRAY_ACC are ADDRESSES,never
	  // float values. Converting them to F64 loses the low bits of the
	  // pointer (a latent stock bug that only survived when MAlloc
	  // happened to return F64-exact addresses).
	  if(newn->type==IC_IMM_I64&&cur->type!=IC_DEREF) {
	    newn->type=IC_IMM_F64;
	    newn->imm_f64=newn->imm_i64;
	    newn->ic_class=cmp.internal_types[RT_F64-RT_I0];
	  }
	  newn=ICNext(cc,newn);
	}
skip_convert:;
      }
    }
  }
  //segment offsets must stay IC_I64 constants.  Stock emits this
  //node in the C handoff, after the I64->F64 pass above.  Emitting it in
  //the parser instead let that pass rewrite the offset of an Fs/Gs load
  //nested in a floating-point expression into an F64 literal, which the
  //backend correctly rejects.  Build it here in the compile's context.
  // Single forward pass for inline-asm blobs + IC_FS/IC_GS segment offsets.
  Bool order_dirty=FALSE;
  Bool has_raw_bytes=FALSE;
  for(oi=1;oi<arr->n_order;oi++) {
    CIRNode *ci;
    CHash *fsh;
    cur=arr->node[arr->order[oi]];
#ifndef TARGET_E2K
    if(cur->type==IC_LABEL&&cur->ic_dim)
      AiwnAsmBlobAdd(cur->ic_dim(CAiwniosAOTBlob *));
#endif
    if(cur->type==HC_C_RAW_BYTES)
      has_raw_bytes=TRUE;
    if(cur->type==IC_FS||cur->type==IC_GS) {
      fsh=HashFind(cur->type==IC_GS ? "__Gs" : "__Fs",Fs->hash_table,HTT_FUN);
      ci=CirNew(cc);
      ci->type=IC_IMM_I64;
      ci->imm_i64 = fsh ? fsh(CHashFun*)->exe_addr : 0;
      ci->ic_class=cmp.internal_types[RT_I64-RT_I0];
      ci->raw=RT_I64;
      CirInsAfter(cc,cur,ci);
      order_dirty=TRUE;
    }
  }
  if(!cg_whine_oob)
    cg_whine_oob=HashFind("WhineOOB",cc->htc.glbl_hash_table,HTT_FUN);
  if(GetOption(OPTf_BOUNDS_CHECK)&&cg_whine_oob) {
    for(oi=arr->n_order-1;oi>=1;oi--) {
      cur=arr->node[arr->order[oi]];
      if(cur->type==IC_DEREF) {
        newn=RpnAlloc(cc);
        newn->type=IC_ADDR_IMPORT;
        newn->ic_class=cmp.internal_types[RT_I64-RT_I0];
        newn->ic_data=CodeMiscHashNew(cc,cg_whine_oob);
        AiwnAddrImportFinish(cc,newn);
        CirInsBefore(cc,RPNNext(cc,cur),newn);
        newn=RpnAlloc(cc);
        newn->type=IC_CALL_INDIRECT;
        newn->ic_data=2;
        newn->ic_class=cmp.internal_types[RT_I64-RT_I0];
        CirInsAfter(cc,cur,newn);
        order_dirty=TRUE;
      }
    }
  }
  if(order_dirty)
    CirOrderRebuild(cc,head);
  #ifdef TARGET_X86
  #define AIWN_AOT_SHORT_JMPS 1
  #endif
  #ifdef TARGET_RISCV
  #define AIWN_AOT_SHORT_JMPS 1
  #endif
  #ifdef AIWN_AOT_SHORT_JMPS
  if(cc->flags&CCF_AOT_COMPILE)
    AiwniosMakeShortJmps(cc,acc);
  #endif
  /* the C-side CCmpCtrl is process-persistent; a latched AOT bit would
     make later JIT compile-time evaluation return an image bundle index. */
  if(cc->flags&CCF_AOT_COMPILE)
    __HC_CmpCtrl_SetAOT(acc);
  else
    __HC_CmpCtrl_ClearAOT(acc);
  if(info) {
    idx=cc->max_line-cc->min_line;
    if(idx<0) idx=0;
    // Zero-initialize all line slots so untouched lines never carry heap garbage.
    *info=CAlloc((idx+2)*8+sizeof(CDbgInfo));
    info[0]->min_line=cc->min_line;
    info[0]->max_line=cc->max_line;
  }
  // Assign declared frame homes and preserve explicit register bindings.
  // This is ABI/debug metadata, not automatic register allocation.
  if(cc->htc.fun) {
  mlst=cc->htc.fun->member_lst_and_root;
  while(mlst) {
    if(!(0<=mlst->reg<REG_NONE))
      mlst->reg=REG_NONE;
    mlst=mlst->next;
  }
    member_cnt=cc->htc.fun->member_cnt;
    mlst=cc->htc.fun->member_lst_and_root;
    if(cc->htc.fun->flags&(1<<Ff_DOT_DOT_DOT)) {
      member_cnt+=2;
    }
    foff_lookup=CAlloc(member_cnt*sizeof I64);
    
    //In FunRep,the function is assumes to store registers somewhere
    //So i "store" them at the start of the function
#ifdef TARGET_RISCV
    //In RiscV
    // s0    -> TOP
    // s0-8  -> return_address
    // s0-16 -> old s0
    foff=16;
#else
    foff=0;
#endif
    for(mlst=cc->htc.fun->member_lst_and_root;mlst;mlst=mlst->next) {
      if(mlst->reg!=REG_NONE) {
        mlst->offset=foff;
        foff+=8;
      }
    }
    // Assign offsets and retain the old offsets for CIR frame references.
    mlst=cc->htc.fun->member_lst_and_root;
    for(idx=0;idx!=member_cnt;idx++,mlst=mlst->next) {
      // Static references already contain their declaration-time data offset.
      // A frame home would overwrite it and put initializers in the wrong slot.
      if(mlst->flags&MLF_STATIC) {
        foff_lookup[idx].i32[0]=I32_MIN;
        goto found_offset;
      }
//If spilled(to stack REG_NONE) reuse location  for same vairable
      if(mlst->reg==REG_NONE&&StrOcc(mlst->str,'.')) {
	StrScan(mlst->str,"%s.",&name_ptr);
	  mlst2=MemberFind(name,cc->htc.fun);
	  if(mlst2) {
              foff_lookup[idx].i32[1]=mlst2->offset;
              foff_lookup[idx].i32[0]=mlst->offset;              
	      mlst->offset=mlst2->offset;
	      goto found_offset;
	  }
      }
//idx here is the alignment
      align=8;
      if(mlst->reg==REG_NONE) {
        #ifdef TARGET_AARCH64
        #define AIWN_FRAME_ARG_HOMES 1
        #endif
        #ifdef TARGET_E2K
        // The guest passes initial words in registers, not at [FP+16].
        #define AIWN_FRAME_ARG_HOMES 1
        #endif
        #ifdef TARGET_S390X
        // s390x passes initial args in r2..r6 / f0..f6; AIR homes all args in the frame.
        #define AIWN_FRAME_ARG_HOMES 1
        #endif
        #ifdef AIWN_FRAME_ARG_HOMES
        //reserve the slot before naming it (same order as x86).  Arrays
        //grow toward the frame base, so naming the slot first made tmp_buf[256]
        //overlap _dst and formatted bytes overwrote the pointer.
        foff_lookup[idx].i32[0]=mlst->offset;
        foff=AlignUp8(foff+mlst->member_class->size*mlst->dim.total_cnt); //Align to 8
        mlst->offset=foff;
        foff_lookup[idx].i32[1]=foff;
        #else 
	farg_idx=FunArgIdx(cc->htc.fun,mlst);
	if(farg_idx>=0&&!(mlst->flags&MLF_DOT_DOT_DOT&&!StrCmp(mlst->str,"argv"))) {
	  //Arguments are passed on stack so no need to mode
	  foff_lookup[idx].i32[0]=mlst->offset;
	  //16 to offset [PC,RBP] pair at base 
	  #ifdef TARGET_RISCV
	  //RISCV now uses a native SysV ABI srot of
	  goto no_farg;
	  #endif
	  mlst->offset=-16-8*farg_idx;
          foff_lookup[idx].i32[1]=mlst->offset;
	} else {
	no_farg:
          foff_lookup[idx].i32[0]=mlst->offset;
          //In X86_64 the stack grows down and the RBP is above the stack pointer,
          //SO MOVE THE OFFSETS DOWN TO THE BOTTOM
          //RBP
          //x0
          //x1
          //....
          //x8 <<=offset
          foff=AlignUp8(foff+mlst->member_class->size*mlst->dim.total_cnt); //Align to 8
          mlst->offset=foff;
          foff_lookup[idx].i32[1]=foff;
	}
#endif
      } else {
//Assign  them a spot on the stack for debugging purposes
	foff=AlignUp8(foff+8); //Align to 8
	mlst->offset=foff;
found_offset:;;
      }
    }
    foff=AlignUp8(foff); //Align to 8
    cc->htc.fun->size=foff+16;
  }

  // Fused single pass over arr->order[]: remap frame addresses, resolve
  // forwarded types + C-contract RT_*, and compute source-line span.
  for(oi=1;oi<arr->n_order;oi++) {
    cur=arr->node[arr->order[oi]];
    if(cur->ic_line&&cur->ic_line>=cc->min_line) {
      if(cur->ic_line>reported_max_ln)
        reported_max_ln=cur->ic_line;
      if(cur->ic_line<reported_min_ln)
        reported_min_ln=cur->ic_line;
    }
    if(cur->ic_class)
      cur->ic_class=OptClassFwd(cur->ic_class);
    if(cur->type==IC_ADD&&cur->length==CIR_ADDR_INDEX) {
      cur->raw=RT_PTR;
      goto next_raw;
    }
    if(cur->type==HC_C_BASE_PTR) {
      for(idx=0;idx!=member_cnt;idx++) {
        foff=foff_lookup[idx].i32[0];
        if(foff==cur->ic_data) {
          cur->ic_data=foff_lookup[idx].i32[1];
          break;
        }
      }
      // Finalize the frame-slot raw type here, where the execution successor
      // is known: address-of and pointer slots are generic pointers.
      CIRNode *aft=NULL;
      CHashClass *fc=cur->ic_class;
      if(oi+1<arr->n_order)
        aft=arr->node[arr->order[oi+1]];
      if(aft&&aft->type==IC_ADDR)
        cur->raw=RT_PTR;
      else if(fc&&fc->ptr_stars_cnt)
        cur->raw=RT_PTR;
      else if(!cur->ic_dim&&fc)
        cur->raw=fc->raw_type;
      else
        cur->raw=RT_I64;
      goto next_raw;
    }
    if(cur->type==HC_C_IREG||cur->type==HC_C_FREG) {
      cur->raw=RT_I64;
      if(cur->ic_class)
        cur->raw=cur->ic_class->raw_type;
      goto next_raw;
    }
    if(cur->type==HC_C_RELOC&&cur->ic_data) {
      CCodeMisc *rm=cur->ic_data;
      if(rm->flags&CMF_STATIC) {
        cur->raw=RT_PTR;
        goto next_raw;
      }
    }
    if((cur->type==HC_C_NOP&&(cur->ic_flags&ICF_SCOPE_MASK))||cur->type==HC_C_SCOPE_END||cur->type==HC_C_SELECT)
      goto next_raw;
    if(cur->ic_class)
      cur->raw=cur->ic_class->raw_type;
    else
      cur->raw=RT_I64;
    if(cur->ic_class&&cur->ic_class->ptr_stars_cnt&&
	  cur->raw==RT_I64)
      cur->raw=RT_PTR;
next_raw:;
  }
  Free(foff_lookup);
  //
  // The old C-side handoff assigned static locals their offsets in a separate
  // statics census (after the frame-offset remap above).  Keep that here: the
  // IC_STATIC conversion below needs each member's offset in the statics slot,
  // and the post-compile initializer copy uses the same numbers.
  if(cc->htc.fun) {
    // Offsets are assigned when each static local is declared.  Only the
    // total slot size is still needed here (initializer copy / AOT heap).
    mlst=cc->htc.fun->member_lst_and_root;
    for(idx=0;idx!=member_cnt&&mlst;idx++,mlst=mlst->next) {
      if(mlst->flags&MLF_STATIC) {
        I64 send=mlst->offset+mlst->member_class->size*mlst->dim.total_cnt;
        if(send>statics_sz)
          statics_sz=send;
      }
    }
    statics_sz=AlignUp8(statics_sz);
  }
  // Reinterpret the few HolyC-specific opcodes in place; no C IR graph is
  // built and no per-node FFI call is made.
  // Step 5,hand the whole HolyC IR to C in ONE crossing.  The C handoff
  // reproduces the old per-node __HC_ICAdd_* loop together with the
  // prologue synthesis, CCodeMisc conversion and statics census.  All
  // pre-passes above and all post-passes below stay in HolyC.
  //
  CHandoffMeta hm;
  hm.acc=acc;
  hm.cc2=cc2;
  hm.arr=cc->ir;
  hm.head=head;
  hm.misc_head=&cc->coc.coc_next_misc;
  hm.misc_last=cc->coc.coc_last_misc;
  hm.glbl_ht=cc->htc.glbl_hash_table;
  hm.fs_ht=Fs->hash_table;
  hm.cache_whine_oob=&cg_whine_oob;
  hm.cache_fs_load=&cg_fs_load;
  hm.cache_gs_load=&cg_gs_load;
  hm.cache_fs_sym=&cg_fs_sym;
  hm.cache_gs_sym=&cg_gs_sym;
  hm.cc_flags=cc->flags;
  hm.aot_rip = cc->flags&CCF_AOT_COMPILE ? cc->aotc->rip : 0;
  hm.dbg_min_line=cc->min_line;
  hm.dbg_max_line=cc->max_line;
  hm.stat_nam=stat_nam;
  hm.internal_i64=RT_I64;
  hm.fun=cc->htc.fun;
  if(hm.fun) {
    hm.mlst=cc->htc.fun->member_lst_and_root;
    hm.member_cnt=member_cnt;
    argc=cc->htc.fun->arg_cnt;
    if(cc->htc.fun->flags&(1<<Ff_DOT_DOT_DOT))
      argc+=2;
    hm.argc=argc;
    hm.fun_size=cc->htc.fun->size;
  } else {
    hm.mlst=NULL;
    hm.member_cnt=0;
    hm.argc=0;
    hm.fun_size=0;
    #ifdef TARGET_AARCH64
    hm.fun_size=16;
    #endif
    #ifdef TARGET_RISCV
    hm.fun_size=16;
    #endif
    #ifdef TARGET_E2K
    hm.fun_size=16;
    #endif
    #ifdef TARGET_S390X
    hm.fun_size=16;
    #endif
  }
  hm.statics_sz=&statics_sz;
  hm.reported_min_ln=&reported_min_ln;
  hm.reported_max_ln=&reported_max_ln;
  hm.undef_label=&dumb_crap_apple;
  hm.is_aot = (cc->flags&CCF_AOT_COMPILE ? 1 : 0) | (has_raw_bytes ? 2 : 0);
  // The offset pass leaves mlst on the LAST member; the prologue always
  // starts from the head of the function's argument list.
  AiwniosPrologue(cc,hm.fun_size,hm.mlst,hm.argc);
  I64 handoff_res=__HC_DirectHandoff(&hm);
  if(handoff_res==2) {
    PrintErr("Undefined reference to label \"%s\".\n",dumb_crap_apple);
    LexExcept(cc,"Undefined label reference");
  } else if(handoff_res==1)
    throw("Compiler");
#ifdef TARGET_E2K
  // The backend writes one exclusive text-end pointer, even for a
  // function with no line records. idx still includes any data pool.
  U8 *e2k_text_end=NULL;
  I64 e2k_label_bytes=0;
  aiwnios_dbg_info=&e2k_text_end;
#else
  if(reported_min_ln!=I64_MAX&&reported_max_ln>=reported_min_ln) {
    aiwnios_dbg_info=CAlloc(8*(reported_max_ln-reported_min_ln+2));
  } else 
	aiwnios_dbg_info=NULL;
#endif
  // AOT statement compiles use a fresh CCmpCtrl (no cur_fun).  Hand the
  // enclosing function's stable name to the backend before compiling so the
  // finished body can be registered as an AOT inline candidate.  Non-function
  // AOT statements (global initializers, asm blocks) must CLEAR it: the C
  // side keeps backend_user_data0 across compiles, so a stale function name
  // would let the Cranelift inliner register a 3-node initializer thunk as
  // that function's body and replace the real call with `return 1`.
  if (cc->flags&CCF_AOT_COMPILE)
    CL_AotSetFunName(acc,cc->htc.fun ? cc->htc.fun->str : NULL);
#ifdef TARGET_WASM
  if (cc->flags&CCF_AOT_COMPILE)
    CL_AotSlotReset();
#endif
#ifndef TARGET_WASM
  if ((cc->flags&CCF_AOT_COMPILE) && cc->htc.fun && cc->aot_depth==1 &&
      !aiwn_asm_blobs_n && !cc->pass_trace && !byte_code &&
      CL_AotNativeBatchActive()) {
    I64 nb_slot=CL_AotNativeBatchStage(acc,cc->min_line,cc->max_line);
    if (nb_slot>=0) {
      CAOTNativeBatchItem *nbi=CAlloc(sizeof(CAOTNativeBatchItem));
      nbi->fun=cc->htc.fun;
      nbi->acc=acc;
      nbi->slot=nb_slot;
      nbi->statics_sz=statics_sz;
      nbi->member_cnt=member_cnt;
      if (stat_nam)
        nbi->stat_nam=StrNew(stat_nam);
      nbi->reported_min_ln=reported_min_ln;
      nbi->reported_max_ln=reported_max_ln;
      nbi->min_ln=cc->min_line;
      nbi->max_ln=cc->max_line;
      nbi->info=info;
#ifndef TARGET_E2K
      nbi->dbg_buf=aiwnios_dbg_info;
#endif
      QueInit(&nbi->misc_head);
      if (cc->coc.coc_next_misc!=&cc->coc.coc_next_misc) {
        nbi->misc_head.next=cc->coc.coc_next_misc;
        nbi->misc_head.last=cc->coc.coc_last_misc;
        cc->coc.coc_next_misc->last=&nbi->misc_head;
        cc->coc.coc_last_misc->next=&nbi->misc_head;
        QueInit(&cc->coc.coc_next_misc);
      }
      if (g_aot_nb_tail)
        g_aot_nb_tail->next=nbi;
      else
        g_aot_nb_head=nbi;
      g_aot_nb_tail=nbi;
      g_aot_nb_staged=TRUE;
      COCDel(cc,&cc->coc);
      if (res_sz) *res_sz=0;
      return NULL;
    }
  }
#endif
    machine_code=__HC_Compile(acc,&idx,aiwnios_dbg_info,Fs->code_heap);

#ifdef TARGET_WASM
  /* The body was appended to the image's single AOT bundle module.  Record
     this compile's named relocation slots: at load every slot is re-resolved
     against the loading process's symbol values (table indices and data
     addresses are process-local). */
  if (cc->flags&CCF_AOT_COMPILE) {
    I64 nslot=CL_AotSlotCount(),sk;
    for(sk=0;sk<nslot;sk++)
      AOTAddIE(cc,IET_WASM_SYM,CL_AotSlotName(sk),CL_AotSlotAddress(sk)(I64));
    if (res_sz)
      *res_sz=0;
  }
#endif
  //AOT inline-asm symbol relocations: Rust zeroed the sites and recorded
  //(exec site, name, IET type).  Convert to CAOTImportExport for the loader.
  if(cc->flags&CCF_AOT_COMPILE) {
    I64 nasm=CL_AotAsmRelocCount(),k;
    for(k=0;k<nasm;k++) {
      U8 *site,*nm;
      I64 aoff,typ;
      CL_AotAsmRelocAt(k,&site,&nm,&aoff,&typ);
      //An ABS asm immediate naming a GLOBAL var must write the VALUE held at
      //the symbol's slot, not the slot address.  The slot is filled by an
      //IET_MAIN thunk in LoadPass2, so defer the deref to LoadPass3.
      if((typ==IET_ASM_IMM32||typ==IET_ASM_IMM64)&&
         HashFind(nm,cc->htc.glbl_hash_table,HTT_GLBL_VAR,1))
        typ = typ==IET_ASM_IMM32 ? IET_ASM_IMM_DEREF32 : IET_ASM_IMM_DEREF64;
#ifdef TARGET_RISCV
      //nested CmpJoin contexts each have their own CAOT, but only the
      //root CAOT's next_ie list is written into the module patch table by
      //CMain.HC.  Attach all relocations there; the root's FillInShortCalls
      //resolves them after the module is complete.
      CAOT *root_aot=cc->aot;
      while(root_aot->parent_aot)
	root_aot=root_aot->parent_aot;
      AOTAddIE(cc,typ,nm,cc->aotc->rip+(site-machine_code),aoff,FALSE,root_aot);
#else
      AOTAddIE(cc,typ,nm,cc->aotc->rip+(site-machine_code),aoff);
#endif
    }
  }

  if(cc->pass_trace&&cc->htc.fun) {
     U8 *dumb_dump=NULL;
     I64 dump_len=DolDocDumpIR(NULL,0,acc);
     dumb_dump=CAlloc(dump_len);
     DocPrint(DocPut,"$$GREEN$$FUNC::%s$$FD$$\n$$ID,2$$",cc->htc.fun->str);
     dump_len=DolDocDumpIR(dumb_dump,0,acc);
     DocPutS(DocPut,dumb_dump);
     DocPrint(DocPut,"$$ID,-2$$\n");
     Free(dumb_dump);
  }



  if(res_sz) *res_sz=idx;
#ifdef TARGET_E2K
  if(info) {
    // A stale native backend returns the entry here. Never substitute
    // idx: even a multiple of eight can include strings and jump data.
    if(e2k_text_end<=machine_code || e2k_text_end>machine_code+idx ||
       ((e2k_text_end-machine_code)&7))
      LexExcept(cc,"Missing e2k text extent; rebuild the native backend");
    info[0]->body[0]=machine_code;
    info[0]->body[cc->max_line-cc->min_line+1]=e2k_text_end;
  }
#else
  if(info) {
    if(aiwnios_dbg_info&&reported_min_ln!=I64_MAX&&reported_min_ln>=cc->min_line) {
      foff=reported_min_ln-cc->min_line;
      I64 dbg_src_cnt=reported_max_ln-reported_min_ln+1;
      I64 dbg_dst_avail=(cc->max_line-cc->min_line+1)-foff;
      I64 dbg_copy_cnt=ClampI64(dbg_src_cnt,0,MaxI64(dbg_dst_avail,0));
      if(dbg_copy_cnt>0)
        MemCpy(info[0]->body+foff,aiwnios_dbg_info,8*dbg_copy_cnt);
    }
    info[0]->body[0]=machine_code;
    info[0]->body[cc->max_line-cc->min_line+1]=idx+machine_code;
  }
  Free(aiwnios_dbg_info);
#endif
  
  //
  //Turn the CMT_HASH_ENTRY to CMT_LABEL to avoid freeing the CHash.
  //Things work different in AIWNIOS
  //
  // Also be sure to turn the relocations to CHashImport's
  //
  if(statics_sz&&!(cc->flags&CCF_AOT_COMPILE)) {
     dumb_static=CAlloc(statics_sz);
     CopyStaticData(dumb_static,cc->htc.fun->member_lst_and_root,member_cnt);
  }
  tmpgh=NULL;
  for(misc=cc->coc.coc_next_misc;misc!=&cc->coc.coc_next_misc;misc=misc->next) {
    if(misc->flags&CMF_STATIC) {
      if(misc->addr!=INVALID_PTR) {
	if(cc->flags&CCF_AOT_COMPILE) {
          if(!tmpgh) {
            tmpgh=CAlloc(sizeof CAOTHeapGlbl);
            tmpgh->size=statics_sz;
            tmpgh->str=StrNew(stat_nam);
            tmpgh->next=cc->aotc->heap_glbls;
#ifdef TARGET_WASM
            /* Absolute addresses are baked into generated code, so this data
               must live at an address the image-loading process reproduces. */
            tmpgh->data=AiwnWasmDataAlloc(statics_sz);
#else
            tmpgh->data=CAlloc(statics_sz);
#endif
            cc->aotc->heap_glbls=tmpgh;
            CopyStaticData(tmpgh->data,cc->htc.fun->member_lst_and_root,member_cnt);
          }
#ifndef TARGET_WASM
          tmpghr=CAlloc(sizeof CAOTHeapGlblRef);
          tmpghr->next=tmpgh->references;
          tmpgh->references=tmpghr;
	      //tmpghr->offset=misc->offset;
          tmpghr->rip=cc->aotc->rip+(misc->addr(U8*)-machine_code);
#endif
	} else {
	      WriteProtectMemCpy(misc->addr,&dumb_static,8);
	}
      }
    } else if(misc->type==CMT_HASH_ENTRY) {
      misc->type=CMT_LABEL;
      //
      // AIWNIOS will always use IC_ADDR_IMPORT,but if we find a existing symbol
      //   to bind we use it's address (instead of a relocation).
      // So if we have relocations that aren't used (have an ->addr of INVALID_PTR)
      // dont add a "fill-in-later" for it
      //
      if(cc->flags&CCF_AOT_COMPILE) {
#ifdef TARGET_WASM
		/* Named slots already carry absolute addresses (recorded by the
		   backend); these entries describe native code offsets. */
#else
		if(misc->addr!=INVALID_PTR) {
          //All non-imported functions are short calls
          if(misc->flags&CMF_SHORT_ADDR) {
            fill_user_data.cc=cc;
	    fill_user_data.cm=misc;
	    fill_user_data.machine_code=machine_code;
	    __HC_CodeMiscInterateThroughRefs(misc->addr,&AddShortReloc,&fill_user_data);
          } else if(!(misc->h->type&HTT_GLBL_VAR)||IsTLSReloc(misc)||
                    !Globalify(misc->addr,({
                      fill_user_data.cc=cc;
                      fill_user_data.cm=misc;
                      fill_user_data.machine_code=machine_code;
                      &fill_user_data;
                    }))) {
            AOTAddIE(cc,IET_IMM_I64,misc->h->str,
                     cc->aotc->rip+(misc->addr(U8*)-machine_code),misc->offset);
          }
        }
#endif
      } else {
        if(misc->addr!=INVALID_PTR) {
          h=CAlloc(sizeof CHashImport);
          h->type=HTT_IMPORT_SYS_SYM;
          h->str=StrNew(misc->h->str);
          h->module_base=machine_code;
          //[reloc type 1][reloc offset 4][target-offset 4][name?]NULL]
          //Nroot adds an aditional byte to specify NULL after we load the silly sauce 
          h->module_header_entry=CAlloc(StrLen(h->str)+8+1+1);
          h->module_header_entry[0]=IET_IMM_I64;
          h->module_header_entry[1](U32)=misc->addr(U8*)-machine_code;
          h->module_header_entry[5](U32)=0;
          StrCpy(h->module_header_entry+8+1,h->str);
          HashAdd(h,Fs->hash_table);
        }
      }
#ifdef TARGET_E2K
    } else if (misc->type==CMT_GOTO_LABEL && info && misc->str && *misc->str &&
               misc->addr>=machine_code && misc->addr<e2k_text_end) {
      // Count during relocation processing. Avoid an extra walk of every
      // function when this compile has no source labels to preserve.
      e2k_label_bytes+=5+StrLen(misc->str);
#endif
    } else if(misc->addr!=INVALID_PTR&&misc->type==CMT_LABEL&&misc->str&&!StrNCmp("0x",misc->str,2)) {
#ifndef TARGET_WASM
      EmitAbsAddr(cc,misc->addr,machine_code);
#endif
      //W^X: misc->addr is the exec alias on OpenBSD/NetBSD,so write the
      //absolute value through the runtime helper (maps to the RW alias).
      tmpimm=Str2I64(misc->str);
      WriteProtectMemCpy(misc->addr,&tmpimm,8);
    } else if(misc->addr!=INVALID_PTR&&misc->type==CMT_JMP_TABLE&&cc->flags&CCF_AOT_COMPILE) {
      for(idx=0;idx<misc->range;idx++) {
        table_ptr=misc->addr2(U8*)+8*idx;
        foff=cc->aotc->rip+(*table_ptr-machine_code(I64));
        WriteProtectMemCpy(table_ptr,&foff,8);
        EmitAbsAddr(cc,table_ptr,machine_code);
      }
    }
  }
  
#ifdef TARGET_E2K
  if (e2k_label_bytes)
    E2kSaveLabels(cc,info,machine_code,e2k_text_end,e2k_label_bytes);
#else
  // For CAiwniosAOTBlob,Fill in the relocations
  //
  for(oi=0;oi<aiwn_asm_blobs_n;oi++) {
    CAiwniosAOTBlob *blob=aiwn_asm_blobs[oi];
    if(blob->final_start_addr) {
      JITFixupAiwniosAOTBlob(cc,blob,blob->final_start_addr);
      // The label is emitted right before the bytes, so bytes start exactly
      // at final_start_addr (used by rip-relative disp32 patching).
      WriteProtectMemCpy(blob->final_start_addr,blob->data,blob->len);
    }
    AiwniosAOTBlobDel(blob);
  }
  aiwn_asm_blobs_n=0;
#endif
  __HC_CodeCtrlPop(acc); // borrowed array stays owned by HolyC
  COCDel(cc,&cc->coc);
  return machine_code;
}

U8 *COCCompile(CCmpCtrl *cc,I64 *_code_size,CDbgInfo **_dbg,I64 *_type) {
  CIRArray *arr=cc->ir;
  CIRNode *rpn;
  // Last node in execution order is head->next in O(1); AiwniosCompile owns CirOrderRebuild.
  rpn=arr->node[cc->coc.coc_ir_head->next];
  if(rpn->type==IC_RET&&_type)
    *_type=AssignRawTypeToNode(cc,cc->ir->node[rpn->next])->raw_type;
  U8 *mc=AiwniosCompile(cc,_code_size,_dbg,FALSE);
  return mc;
}

/**
 * Has format 
 * if(HTT_FUN)
 *     FUNC_NAME(U8[])
 *     FUNC_FILE(U8[])
 *     FUNC_HELP_IDX(U8[])
 *     U32 s,e;
 *     U32 line_offsets[]
 *     U32 stk_size
 *     U32 var_cnt
 *          VAR_NAME(U8[])
 *          VAR_TYPE(U8[])
 *          U32 reg
 *          U32 offset
 *          U32 star_cnt
 *          U32 total_dim //I64 array[3][4] would have total_dim of 12
 *
 * if(HTT_HELP_FILE)
 *     POINTS_TO_FILE(U8[])
 *     HELP_IDX(U8[])
 * ...
 */
static I64 DbgPutI64(U8 *to,I64 size,I64 v) {
  if (to) (to+size)(I64*)[0]=v;
  return size+sizeof(I64);
}
static I64 DbgPutU32(U8 *to,I64 size,U32 v) {
  if (to) (to+size)(U32*)[0]=v;
  return size+sizeof(U32);
}
static I64 DbgPutStr(U8 *to,I64 size,U8 *s) {
  if (!s) s="";
  if (to) StrCpy(to+size,s);
  return size+StrLen(s)+1;
}

I64 __DbgInfoWrite(CHashTable *h,U8 *to) {
  I64 i,ln,size=0,min,max;
  CHashSrcSym *tmph;
  CHashFun *pub_tmph;
  CHashClass *tmpc;
  CMemberLst *fun_mem;
  CDbgInfo *dbg_info;
  U8 *start_ptr,*help_idx,buffer[1024],*bptr=&buffer;
  U32 cnt;
  for (i=0;i<=h->mask;i++) {
    for(tmph=h->body[i];tmph;tmph=tmph->next) {
      if (tmph->src_link && !(tmph->type & (HTF_IMPORT | HTF_PRIVATE)) && (dbg_info=tmph->dbg_info)) {
        if((tmph->type&HTT_FUN)&&!(tmph(CHashFun*)->flags&(1<<Cf_EXTERN))) {
          size=DbgPutI64(to,size,tmph->type&(HTT_FUN|HTF_PUBLIC));
          StrScan(tmph->src_link,"FL:%s,%d",&bptr,&ln);
          size=DbgPutStr(to,size,tmph->str);
          size=DbgPutStr(to,size,buffer);
          pub_tmph=HashFind(tmph->str,h,HTF_PUBLIC);
          help_idx = (pub_tmph && pub_tmph->idx) ? pub_tmph->idx : tmph->idx;
          size=DbgPutStr(to,size,help_idx);
          min=dbg_info->min_line;
          max=dbg_info->max_line;
          size=DbgPutU32(to,size,min);
          size=DbgPutU32(to,size,max);
          max-=min;
          start_ptr=dbg_info->body[0];
          for(ln=0;ln<=max+1;ln++)
            size=DbgPutU32(to,size,(dbg_info->body[ln]&&dbg_info->body[ln]>=start_ptr) ?
              dbg_info->body[ln]-start_ptr : 0);
          size=DbgPutU32(to,size,tmph(CHashFun*)->size);
          fun_mem=tmph(CHashFun*)->member_lst_and_root;
          for(cnt=0;fun_mem;fun_mem=fun_mem->next) cnt++;
          size=DbgPutU32(to,size,cnt);
          for(fun_mem=tmph(CHashFun*)->member_lst_and_root;fun_mem;fun_mem=fun_mem->next) {
            size=DbgPutStr(to,size,fun_mem->str);
            tmpc=fun_mem->member_class-fun_mem->member_class->ptr_stars_cnt;
            size=DbgPutStr(to,size,tmpc->str);
            size=DbgPutU32(to,size,fun_mem->reg);
            size=DbgPutU32(to,size,fun_mem->offset);
            size=DbgPutU32(to,size,fun_mem->member_class->ptr_stars_cnt);
            size=DbgPutU32(to,size,fun_mem->dim.total_cnt);
          }
        }
      } else if(tmph->type&HTT_HELP_FILE){
        size=DbgPutI64(to,size,HTT_HELP_FILE);
        size=DbgPutStr(to,size,tmph->str);
        size=DbgPutStr(to,size,tmph->idx);
      }
    }
  }
  return size;
}
U0 DbgInfoWrite(CHashTable *h,U8 *name) {
	I64 len=__DbgInfoWrite(h,NULL);
	U8 *buf=MAlloc(len);
	__DbgInfoWrite(h,buf);
	FileWrite(name,buf,len);
	Free(buf);
}
U0 DbgInfoRead(U8 *file) {
  I64 min,max,ln,type,len;
  CHashSrcSym *tmph;
  CMemberLst *tmpm=NULL,*tmpm2=NULL,*tmpm_start;
  CDbgInfo *dbg_info;
  CHashClass *tmpc;
  U8 *body=FileRead(file,&len),*ptr=body,*fn,*idx;
  if(!body) return;
  while(ptr<body+len) {
    type=ptr(I64*)[0];
    ptr+=8;
    if(type&HTT_FUN) {
      tmph=HashFind(DbgGetStr(&ptr),Fs->hash_table,HTT_FUN);
      fn=DbgGetStr(&ptr);
      idx=DbgGetStr(&ptr);
      min=DbgGetU32(&ptr);
      max=DbgGetU32(&ptr);
      if(max<min) break;
      if(tmph&&tmph->type&HTT_FUN) {
        tmph->type|=type; //type may include HTF_PUBLIC
        Free(tmph->src_link);
        Free(tmph->idx);
        Free(tmph->dbg_info);
        tmph->idx = *idx ? StrNew(idx) : NULL;
        tmph->src_link=MStrPrint("FL:%s,%d",fn,min);
        tmph->dbg_info=CAlloc(sizeof(CDbgInfo)+sizeof(I64)*(max-min+1));
        tmph->dbg_info->min_line=min;
        tmph->dbg_info->max_line=max;
        for(ln=min;ln<=max+1;ln++) {
          tmph->dbg_info->body[ln-min]=tmph(CHashFun*)->exe_addr(U8*)+ptr(U32*)[ln-min];
          if(ln-min&&tmph->dbg_info->body[ln-min]==tmph(CHashFun*)->exe_addr)
            tmph->dbg_info->body[ln-min]=NULL;
        }
      }
      ptr+=sizeof(U32)*(max-min+2);
      I32 fsz=DbgGetU32(&ptr);
      if(tmph) tmph(CHashFun*)->size=fsz;
      max=DbgGetU32(&ptr);
      tmpm=tmpm2=tmpm_start=NULL;
      for(min=0;min!=max;min++) {
        U8 *mname=DbgGetStr(&ptr);
        tmpc=HashFind(DbgGetStr(&ptr),Fs->hash_table,HTT_CLASS|HTT_INTERNAL_TYPE);
        U32 mreg=DbgGetU32(&ptr);
        I32 moff=DbgGetU32(&ptr);
        U32 mstars=DbgGetU32(&ptr);
        U32 mdim=DbgGetU32(&ptr);
        if(tmpc&&tmph) {
          tmpm=CAlloc(sizeof(CMemberLst));
          tmpm->str=StrNew(mname);
          tmpm->member_class=tmpc+mstars; //In TempleOS,the next class is a "pointer star"
          tmpm->reg=mreg;
          tmpm->offset=moff;
          tmpm->dim.total_cnt=tmpm->dim.cnt=mdim;
          if(!tmpm_start) tmpm_start=tmpm;
          if(tmpm2) tmpm2->next=tmpm;
          tmpm2=tmpm;
        }
      }
      if(tmph) {
        tmpm=tmph(CHashFun*)->member_lst_and_root;
        for(;tmpm&&tmpm->next;tmpm=tmpm->next);
        if(tmpm) tmpm->next=tmpm_start;
        else tmph(CHashFun*)->member_lst_and_root=tmpm_start;
      }
    } else if(type&HTT_HELP_FILE){
      tmph=CAlloc(sizeof(CHashSrcSym));
      tmph->type=HTF_PUBLIC|HTT_HELP_FILE;
      tmph->str=StrNew(DbgGetStr(&ptr));
      tmph->idx=StrNew(DbgGetStr(&ptr));
      HashAdd(tmph,Fs->hash_table);
    }
  }
  Free(body);
}
