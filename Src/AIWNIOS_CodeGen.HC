//
// Binds the silly sauce from parser.c to HolyC. AIWNIOS is built so when
//  you write a backend,HolyC will use it too,that way you dont have to re-port
//  your backend again when you port to another arch
//
#ifdef IMPORT_AIWNIOS_SYMS
import U0 __HC_SetAOTRelocBeforeRIP(U8 *,I64); //See aiwn.h(TAKES number of bytes before current RIP the symbol is located at)
import U8 *__HC_CmpCtrlDel(U8 *);
import U8 *__HC_ICAdd_Sqr(U8 *);
import U8 *__HC_ICAdd_RawBytes(U8*,U8*,I64);
import U8 *__HC_ICAdd_GetVargsPtr(U8*);
import U8 *__HC_ICAdd_ToF64(U8 *);
import U8 *__HC_ICAdd_ToI64(U8 *);
import U0 __HC_ICSetLine(U8*,I64);
import U8 *__HC_ICAdd_Sqrt(U8 *);
import U8 *__HC_ICAdd_Max_I64(U8 *);
import U8 *__HC_ICAdd_Min_I64(U8 *);
import U8 *__HC_ICAdd_Max_U64(U8 *);
import U8 *__HC_ICAdd_Min_U64(U8 *);
import U8 *__HC_ICAdd_Max_F64(U8 *);
import U8 *__HC_ICAdd_Min_F64(U8 *);
import U8 *__HC_ICAdd_Typecast(U8 *,I64,I64);
import U8 *__HC_ICAdd_SubCall(U8 *,U8 *);
import U8 *__HC_ICAdd_SubProlog(U8 *);
import U8 *__HC_ICAdd_SubRet(U8 *);
import U8 *__HC_ICAdd_BoundedSwitch(U8*,U8*,U8*);
import U8 *__HC_ICAdd_UnboundedSwitch(U8 *,U8 *);
import U8 *__HC_ICAdd_PreInc(U8 *,I64);
import U8 *__HC_ICAdd_Call(U8*,I64,I64 rt,I64 ptrs);
import U8 *__HC_ICAdd_F64(U8*,F64);
import U8 *__HC_ICAdd_I64(U8*,I64);
import U8 * __HC_ICAdd_PreDec(U8*,I64);
import U8 * __HC_ICAdd_PostDec(U8*,I64);
import U8 * __HC_ICAdd_PostInc(U8*,I64);
import U8 * __HC_ICAdd_Pow(U8 *);
import U8 * __HC_ICAdd_Lock(U8 *);
import U8 * __HC_ICAdd_Eq(U8*);
import U8 * __HC_ICAdd_Div(U8*);
import U8 * __HC_ICAdd_Sub(U8*);
import U8 * __HC_ICAdd_Mul(U8*);
import U8 * __HC_ICAdd_Add(U8*);
import U8 * __HC_ICAdd_Deref(U8*,I64 rt,I64 ptrs);
import U8 * __HC_ICAdd_Comma(U8*);
import U0 __HC_ICSetLock(U8*);
import U8 * __HC_ICAdd_ToBool(U8*);
import U8 * __HC_ICAdd_Addr(U8*);
import U8 * __HC_ICAdd_Xor(U8*);
import U8 * __HC_ICAdd_Mod(U8*);
import U8 * __HC_ICAdd_Or(U8*);
import U8 * __HC_ICAdd_Lt(U8*);
import U8 * __HC_ICAdd_Gt(U8*);
import U8 * __HC_ICAdd_Le(U8*);
import U8 * __HC_ICAdd_Ge(U8*);
import U8 * __HC_ICAdd_LNot(U8*);
import U8 * __HC_ICAdd_BNot(U8*);
import U8 * __HC_ICAdd_AndAnd(U8*);
import U8 * __HC_ICAdd_And(U8*);
import U8 * __HC_ICAdd_OrOr(U8*);
import U8 * __HC_ICAdd_XorXor(U8*);
import U8 * __HC_ICAdd_Ne(U8*);
import U8 * __HC_ICAdd_EqEq(U8*);
import U8 * __HC_ICAdd_Lsh(U8*);
import U8 * __HC_ICAdd_Rsh(U8*);
import U8 * __HC_ICAdd_AddEq(U8*);
import U8 * __HC_ICAdd_SubEq(U8*);
import U8 * __HC_ICAdd_MulEq(U8*);
import U8 * __HC_ICAdd_DivEq(U8*);
import U8 * __HC_ICAdd_LshEq(U8*);
import U8 * __HC_ICAdd_RshEq(U8*);
import U8 * __HC_ICAdd_AndEq(U8*);
import U8 * __HC_ICAdd_OrEq(U8*);
import U8 * __HC_ICAdd_XorEq(U8*);
import U8 * __HC_ICAdd_ModEq(U8*);
import U8 * __HC_ICAdd_FReg(U8*,I64);
import U8 * __HC_ICAdd_Vargs(U8 *,I64);
import U8 * __HC_ICAdd_IReg(U8*,I64 r,I64 rt,I64 ptrs);
import U8 * __HC_ICAdd_Frame(U8*,I64 off,I64 rt,I64 ptrs);
import U8 *__HC_CodeMiscJmpTableNew(U8 *,U8 **cmts,I64 lo,I64 hi);
import U8 *__HC_CodeMiscStrNew(U8*,U8*,I64 sz);
import U8 *__HC_CodeMiscLabelNew(U8*,U8**patch_addr=NULL);
import U8 *__HC_CmpCtrlNew();
import U8 *__HC_CodeCtrlPush(U8*);
import U0 __HC_CodeCtrlPop(U8*);
import U8 *__HC_Compile(U8*,I64 *sz=NULL,U8 **dbg_info=NULL,CHeapCtrl *);
import I64 CL_AotAsmRelocCount();
import U0 CL_AotAsmRelocAt(I64 i,U8 **site,U8 **name,I64 *offset,I64 *type);
import U8 *__HC_CodeMiscStrNew(U8 *,U8*,I64);
import U8 *__HC_CodeMiscJmpTableNew(U8*,U8**,I64,I64);
import U8 *__HC_ICAdd_Label(U8*,U8*);
import U8 *__HC_ICAdd_Goto(U8*,U8*);
import U8 *__HC_ICAdd_GotoIf(U8*,U8*)
import U8 *__HC_ICAdd_Str(U8*,U8*); //Takes a AIWNIOS code misc
import U8 *__HC_ICAdd_Neg(U8*);
import U8 *__HC_ICAdd_Ret(U8*);
import U8 *__HC_ICAdd_Arg(U8*,I64);
import U8 *__HC_ICAdd_SetFrameSize(U8*,I64);
import U8 *__HC_ICAdd_Reloc(U8 *ccmp,U8 *cc,U64*,U8 *sym,I64 rt,I64 ptrsctrl);
import U8 *__HC_ICAdd_RelocUnique(U8 *ccmp,U8 *cc,U64*,U8 *sym,I64 rt,I64 ptrsctrl);
import U8 *__HC_ICAdd_StaticData(U8 *ccmp,U8 *cc,I64 at,U8 *d,I64 lctrl);
import U8 *__HC_ICAdd_SetStaticsSize(U8 *,I64 szctrl);
import U8 *__HC_ICAdd_StaticRef(U8 *,I64 off,I64 rt,I64 ptrsctrl);
import U8 *__HC_ICAdd_ShortAddr(U8 *cc,U8*cctrl,U8*,U8**);
import U0 __HC_CmpCtrlSetRip(U8*,I64);
import U8 * __HC_ICAdd_BT(U8*);
import U8 * __HC_ICAdd_BTC(U8*);
import U8 * __HC_ICAdd_BTR(U8*);
import U8 * __HC_ICAdd_BTS(U8*);
import U8 * __HC_ICAdd_LBTC(U8*);
import U8 * __HC_ICAdd_LBTR(U8*);
import U8 * __HC_ICAdd_LBTS(U8*);
import U0 __HC_CodeMiscInterateThroughRefs(U8 *,U0(*fptr)(U8*addr,U8*ud),U8*user_data);
import U8 * __HC_ICAdd_Fs(U8*);
import U8 * __HC_ICAdd_Gs(U8*);
#else
extern  U8 *__HC_ICAdd_Max_I64(U8 *);
extern U8 *__HC_ICAdd_Min_I64(U8 *);
extern U8 *__HC_ICAdd_Max_U64(U8 *);
extern U8 *__HC_ICAdd_Min_U64(U8 *);
extern U8 *__HC_ICAdd_Max_F64(U8 *);
extern U8 *__HC_ICAdd_Min_F64(U8 *);
extern U8 *__HC_ICAdd_GetVargsPtr(U8*);
extern U8 *__HC_ICAdd_RawBytes(U8*,U8*,I64);
extern U0 __HC_CodeMiscInterateThroughRefs(U8 *,U0(*fptr)(U8*addr,U8*ud),U8*user_data);
extern U8 * __HC_ICAdd_ToF64(U8 *);
extern U8 * __HC_ICAdd_ToI64(U8 *);
extern U0 __HC_ICSetLine(U8*,I64);
extern U8 * __HC_ICAdd_Typecast(U8 *,I64,I64);
extern U8 * __HC_ICAdd_SubCall(U8 *,U8 *);
extern U8 * __HC_ICAdd_SubProlog(U8 *);
extern U8 * __HC_ICAdd_SubRet(U8 *);
extern U8 * __HC_ICAdd_BoundedSwitch(U8*,U8*,U8*);
extern U8 * __HC_ICAdd_UnboundedSwitch(U8 *,U8 *);
extern U8 * __HC_ICAdd_PreInc(U8 *,I64);
extern U8 * __HC_ICAdd_Call(U8*,I64,I64 rt,I64 ptrs);
extern U8 * __HC_ICAdd_F64(U8*,F64);
extern U8 * __HC_ICAdd_I64(U8*,I64);
extern U8 * __HC_ICAdd_PreDec(U8*,I64);
extern U8 * __HC_ICAdd_PostDec(U8*,I64);
extern U8 * __HC_ICAdd_PostInc(U8*,I64);
extern U8 * __HC_ICAdd_Pow(U8 *);
extern U8 * __HC_ICAdd_Eq(U8*);
extern U8 * __HC_ICAdd_Div(U8*);
extern U8 * __HC_ICAdd_Sub(U8*);
extern U8 * __HC_ICAdd_Mul(U8*);
extern U8 * __HC_ICAdd_Add(U8*);
extern U8 * __HC_ICAdd_Deref(U8*,I64 rt,I64 ptrs);
extern U8 * __HC_ICAdd_Comma(U8*);
extern U8 * __HC_ICAdd_Addr(U8*);
extern U8 * __HC_ICAdd_Xor(U8*);
extern U8 * __HC_ICAdd_Mod(U8*);
extern U8 * __HC_ICAdd_Or(U8*);
extern U8 * __HC_ICAdd_Lt(U8*);
extern U8 * __HC_ICAdd_Gt(U8*);
extern U8 * __HC_ICAdd_Le(U8*);
extern U8 * __HC_ICAdd_Ge(U8*);
extern U8 * __HC_ICAdd_LNot(U8*);
extern U8 * __HC_ICAdd_BNot(U8*);
extern U8 * __HC_ICAdd_AndAnd(U8*);
extern U8 * __HC_ICAdd_And(U8*);
extern U8 * __HC_ICAdd_OrOr(U8*);
extern U8 * __HC_ICAdd_XorXor(U8*);
extern U8 * __HC_ICAdd_Ne(U8*);
extern U8 * __HC_ICAdd_EqEq(U8*);
extern U8 * __HC_ICAdd_Lsh(U8*);
extern U8 * __HC_ICAdd_Rsh(U8*);
extern U8 * __HC_ICAdd_AddEq(U8*);
extern U8 * __HC_ICAdd_SubEq(U8*);
extern U8 * __HC_ICAdd_MulEq(U8*);
extern U8 * __HC_ICAdd_DivEq(U8*);
extern U8 * __HC_ICAdd_LshEq(U8*);
extern U8 * __HC_ICAdd_RshEq(U8*);
extern U8 * __HC_ICAdd_AndEq(U8*);
extern U8 * __HC_ICAdd_OrEq(U8*);
extern U8 * __HC_ICAdd_XorEq(U8*);
extern U8 * __HC_ICAdd_ModEq(U8*);
extern U8 * __HC_ICAdd_FReg(U8*,I64);
extern U8 * __HC_ICAdd_Ds(U8 *,I64);
extern U8 * __HC_ICAdd_IReg(U8*,I64 r,I64 rt,I64 ptrs);
extern U8 * __HC_ICAdd_Frame(U8*,I64 off,I64 rt,I64 ptrs);
extern U8 *__HC_CodeMiscJmpTableNew(U8 *,U8 **cmts,I64 lo,I64 hi);
extern U8 *__HC_CodeMiscStrNew(U8*,U8*,I64 sz);
extern U8 *__HC_CodeMiscLabelNew(U8*,U8**);
extern U8 *__HC_CmpCtrlNew();
extern U8 *__HC_CodeCtrlPush(U8*);
extern U0 __HC_CodeCtrlPop(U8*);
extern U8 *__HC_Compile(U8*,I64 *sz=NULL,U8 **dbg_info=NULL,CHeapCtrl *c);
extern I64 CL_AotAsmRelocCount();
extern U0 CL_AotAsmRelocAt(I64 i,U8 **site,U8 **name,I64 *offset,I64 *type);
extern U8 *__HC_CodeMiscLabelNew(U8 *,U8 **patch_addr=NULL);
extern U8 *__HC_CodeMiscStrNew(U8 *,U8*,I64);
extern U8 *__HC_CodeMiscJmpTableNew(U8*,U8**,I64,I64);
extern U8 *__HC_ICAdd_Label(U8*,U8*);
extern U8 *__HC_ICAdd_Goto(U8*,U8*);
extern U8 *__HC_ICAdd_GotoIf(U8*,U8*)
extern U8 *__HC_ICAdd_Str(U8*,U8*); //Takes a AIWNIOS code misc
extern U8 *__HC_ICAdd_Neg(U8*);
extern U8 *__HC_ICAdd_Ret(U8*);
extern U8 *__HC_ICAdd_Arg(U8*,I64);
extern U8 *__HC_ICAdd_SetFrameSize(U8*,I64);
extern U8 *__HC_ICAdd_Reloc(U8 *ccmp,U8 *cc,U64*,U8 *sym,I64 rt,I64 ptrsctrl);
extern U8 *__HC_ICAdd_StaticData(U8 *ccmp,U8 *cc,I64 at,U8 *d,I64 lctrl);
extern U8 *__HC_ICAdd_SetStaticsSize(U8 *,I64 szctrl);
extern U8 *__HC_ICAdd_StaticRef(U8 *,I64 off,I64 rt,I64 ptrsctrl);
extern U8 *__HC_ICAdd_ShortAddr(U8 *cc,U8*cctrl,U8*,U8**);
extern U0 __HC_CmpCtrlSetRip(U8*,I64);
extern U8 * __HC_ICAdd_BT(U8*);
extern U8 * __HC_ICAdd_BTC(U8*);
extern U8 * __HC_ICAdd_BTR(U8*);
extern U8 * __HC_ICAdd_BTS(U8*);
extern U8 * __HC_ICAdd_LBTC(U8*);
extern U8 * __HC_ICAdd_LBTR(U8*);
extern U8 * __HC_ICAdd_LBTS(U8*);
extern U8 * __HC_ICAdd_Fs(U8*);
extern U8 * __HC_ICAdd_Gs(U8*)
#endif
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


#ifdef TARGET_BYTECODE
#define AIWNIOS_IREG_START 0
#define AIWNIOS_IREG_CNT 0
#define AIWNIOS_REG_FP 0
#define AIWNIOS_REG_SP 0
#define AIWNIOS_TMP_IREG_POOP 0 //Platform register,I use it as a poo poo
#define AIWNIOS_TMP_IREG_POOP2 0 //I use it as a second poo poo ALWAYS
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
//
// Replaces IC_CALL_INDIRECT(IC_ADDR_IMPORT) with Short jumps if not import
//
U0 AiwniosMakeShortJmps(CCmpCtrl *cc,U8 *cc2) {
  CIRNode *head=cc->coc.coc_ir_head,*cur,*new;
  CCodeMisc *misc;
  CIRArray *arr=head->ir;
  I64 oi;
  //order[] is execution order; walk it backward for the old reverse-order
  //physical walk.  This pass only touches per-node flags, so order is benign.
  for(oi=arr->n_order-1;oi>=1;oi--) {
    cur=arr->node[arr->order[oi]];
    if(cur->type==IC_ADDR_IMPORT) {
      misc=cur->ic_data;
      if(!(misc->h->type&HTF_IMPORT)&&(misc->flags&CMF_SHORT_ADDR)) {
force:
        misc->addr=__HC_CodeMiscLabelNew(cc2);
        cur->ic_flags|=ICF_SHORT_JMP;
      } else {
      //No use imports as short addresses
        misc->flags&=~CMF_SHORT_ADDR;
/* Nroot removed this as not all platforms have easy access to lower 32bits
#ifdef TARGET_X86
//In X86_64,i will put all functions in low 32bits to avoid viener wfunctions.
goto force;
#endif
*/
      }
    }
next:;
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
#ifdef TARGET_BYTECODE
I64 VarIRegToReg(I64 r)  {
  throw('Compile');
}
I64 VarFRegToReg(I64 r)  {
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
  CAOTImportExport *tmpaie=CAlloc(sizeof(CAOTImportExport));
  #ifdef TARGET_RISCV
  tmpaie->type=IET_REL_RISCV;
  #else
  tmpaie->type=IET_REL_I32;
  #endif
  tmpaie->str=StrNew(data->cm->h->str);
  tmpaie->rip=data->cc->aotc->rip+(addr-data->machine_code);
  
  tmpaie->offset=data->cm->offset;
  tmpaie->short_jmp=TRUE;
  QueIns(tmpaie,data->cc->aot->last_ie);
}
static Bool IsTLSReloc(CCodeMisc *misc) {
  if(misc->h&&(!StrCmp(misc->h->str,"__Fs")||!StrCmp(misc->h->str,"__Gs")))
	return TRUE;
  return FALSE;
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

// Turns my CIRNode from the parser into the IC for the C side
//
U8 *AiwniosCompile(CCmpCtrl *cc,I64 *res_sz=NULL,CDbgInfo **info,Bool byte_code=FALSE) {
  CIRNode *head=cc->coc.coc_ir_head,*cur,*newn;
  CIRArray *arr=head->ir;
  I64 oi,farg_idx;
  U8 *new;
  CCodeMisc *misc,**table;
  CMemberLst *mlst,*mlst2;
  COptMemberVar *mv=NULL;
  CHashImport *h;
  CAOTImportExport *tmpaie;
  CAOTAbsAddr *tmpabs;
  CAOTHeapGlbl *tmpgh,*glbl_gh;
  CAOTHeapGlblRef *tmpghr;
  CAddShortRelocData fill_user_data;
  I64 idx,argc,member_cnt=0,ir=AIWNIOS_IREG_START,fr=AIWNIOS_FREG_START,foff,*foff_lookup=NULL,align,idx2;
  I64 reported_min_ln=I16_MAX,reported_max_ln=I16_MIN;
  U8 **aiwnios_dbg_info=NULL;
  U8 *acc=__HC_CmpCtrlNew(),*machine_code,*stat_nam,*dumb_crap_apple;
  I64 *table_ptr;
  U8 *cc2=__HC_CodeCtrlPush(acc);
  U8 *dumb_static;
  U8 name[STR_LEN],name2[STR_LEN];
  U8 *name_ptr=name,*name2_ptr=name2;
  Bool force_segment=FALSE;
  I64 statics_sz=0;
  static I64 static_cnt=0;
  stat_nam=MStrPrint(".STATIC_%d",static_cnt++);
  //Code contexts share one CIRArray per CCmpCtrl: restrict order[] to the
  //active context before any of the walks below use it.
  CirOrderRebuild(cc,head);
//Turn all IC_IMM_I64s that are used as F64's to IC_IMM_I64
  for(oi=arr->n_order-1;oi>=1;oi--) {
    cur=arr->node[arr->order[oi]];
    if(cur->ic_class&&cur->type!=IC_HOLYC_TYPECAST) {
      if(!cur->ic_dim&&!cur->ic_class->ptr_stars_cnt&&OptClassFwd(cur->ic_class)->raw_type==RT_F64) {
        idx=intermediate_code_table[cur->type].arg_cnt;
        switch(idx) {
	  case IS_V_ARG:
	    idx=cur->length;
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
	if(oi>1)
	  newn=arr->node[arr->order[oi-1]];
	else
	  newn=head;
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
	    newn->ic_class=cmp.internal_types[RT_F64];
	  }
	  newn=ICNext(newn);
	}
skip_convert:;
      }
    }
  }
  if(!cg_whine_oob)
    cg_whine_oob=HashFind("WhineOOB",cc->htc.glbl_hash_table,HTT_FUN);
  if(GetOption(OPTf_BOUNDS_CHECK)&&cg_whine_oob) {
    //Snapshot reverse-execution order: CirInsBefore/After below grow order[].
    I64 snap_n=arr->n_order,oi2;
    CIRNode **snap=MAlloc(snap_n*sizeof(CIRNode *));
    for(oi2=0;oi2<snap_n;oi2++)
      snap[oi2]=arr->node[arr->order[oi2]];
    for(oi=snap_n-1;oi>=1;oi--) {
      cur=snap[oi];
      if(cur->type==IC_DEREF) {
        newn=RpnAlloc(cc);
        newn->type=IC_ADDR_IMPORT;
        newn->ic_class=cmp.internal_types[RT_I64];
        newn->ic_data=CodeMiscHashNew(cc,cg_whine_oob);
        CirInsBefore(RPNNext(cur),newn);
        newn=RpnAlloc(cc);
        newn->type=IC_CALL_INDIRECT;
        newn->length=2;
        newn->ic_class=cmp.internal_types[RT_I64];
        CirInsAfter(cur,newn);
      }
    }
    Free(snap);
  }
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
  if(cc->flags&CCF_AOT_COMPILE)
    __HC_CmpCtrl_SetAOT(acc);
  if(info) {
    idx=cc->max_line-cc->min_line;
    *info=MAlloc((idx+2)*8+sizeof(CDbgInfo));
    info[0]->min_line=cc->min_line;
    info[0]->max_line=cc->max_line;
  }
  //
  // Step 1,do register allocation stuff by counting the occuraces of IC_FRAME,and making
  //  sure arent getting the address of said location
  //
  if(cc->htc.fun) {
  // Keep named hardware register locals (reg R15): the Rust backend pins
  // them to Cranelift's pinned register with no save/restore, matching the
  // TempleOS -ffixed-r15 semantics.  Unnamed `reg` and address-taken locals
  // still use ordinary SSA/frame slots.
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
    mv=CAlloc(member_cnt*sizeof(COptMemberVar));
    foff_lookup=CAlloc(member_cnt*sizeof I64);
    for(idx=0;idx!=member_cnt;idx++) {
      mv[idx].m=mlst;
      mlst=mlst->next;
    }
    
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
    for(idx=0;idx!=member_cnt;idx++) {
      if(mv[idx].m->reg!=REG_NONE) {
        mv[idx].m->offset=foff;
        foff+=8;
      }
    }
    //Assign offsets
    for(idx=0;idx!=member_cnt;idx++) {
      mlst=mv[idx].m;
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
        foff_lookup[idx].i32[1]=foff;
        foff_lookup[idx].i32[0]=mlst->offset;
        mlst->offset=foff;
        foff+=mlst->member_class->size*mlst->dim.total_cnt;  
        if(foff&(align-1))
          foff+=align-(foff&(align-1)); //Align to 8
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
	  #ifdef TARGET_BYTECODE
	  //RISCV now uses a native SysV ABI srot of
	  goto no_farg;
	  #else
	  mlst->offset=-16-8*farg_idx;
	  #endif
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
          foff+=mlst->member_class->size*mlst->dim.total_cnt;  
          if(foff&(align-1))
            foff+=align-(foff&(align-1)); //Align to 8
          mlst->offset=foff;
          foff_lookup[idx].i32[1]=foff;
	}
#endif
      } else {
//Assign  them a spot on the stack for debugging purposes
	foff+=8;
        if(foff&7)
          foff+=8-(foff&7); //Align to 8
	mlst->offset=foff;
found_offset:;;
      }
    }
    if(foff&7)
      foff+=8-(foff&7); //Align to 8    
    cc->htc.fun->size=foff+16;
  }

  //Replace the old frame address with the new one 
  for(oi=1;oi<arr->n_order;oi++) {
    cur=arr->node[arr->order[oi]];
    if(cur->type==IC_FRAME)
      for(idx=0;idx!=member_cnt;idx++) {
        foff=foff_lookup[idx].i32[0];
        if(foff==cur->ic_data) {
          cur->ic_data=foff_lookup[idx].i32[1];
          break;
        }
      }
  }
  Free(foff_lookup);
  
  //
  // Step 1.5,Assign the variables from the arguments
  //
  if(cc->htc.fun) {
    __HC_ICAdd_SetFrameSize(cc2,cc->htc.fun->size);
    mlst=cc->htc.fun->member_lst_and_root;
    argc=cc->htc.fun->arg_cnt;
   if(cc->htc.fun->flags&(1<<Ff_DOT_DOT_DOT))
      argc+=2;
    for(idx=0;idx!=argc;idx++) {
      if(mlst->reg==REG_NONE)
        __HC_ICAdd_Frame(cc2,mlst->offset,mlst->member_class->raw_type,0);
      else {
        // Encode `reg Rn` parameters the same way PrsExp encodes locals:
        // R15 -> AIWN_PINNED_R15_ID, other GPRs -> AIWN_REGVAR_BASE-n.  Raw
        // physical register ids here would be mistaken for direct hardware
        // register references, leaving the incoming argument un-loaded into
        // the physical register.
        I64 reg_id=mlst->reg;
        if(reg_id==15)
          reg_id=AIWN_PINNED_R15_ID;
        else if(0<reg_id&&reg_id<REG_NONE&&reg_id!=4&&reg_id!=5)
          reg_id=AIWN_REGVAR_BASE-reg_id;
        if(mlst->member_class->raw_type!=RT_F64)
          __HC_ICAdd_IReg(cc2,reg_id,mlst->member_class->raw_type,0);
        else
          __HC_ICAdd_FReg(cc2,reg_id);
      }

//Not yet implemented for AARCH64
      #ifdef TARGET_X86
      #define AIWN_VA_ARGS_BINDING 1
      #endif
      #ifdef TARGET_RISCV
      #define AIWN_VA_ARGS_BINDING 1
      #endif
      #ifdef TARGET_BYTECODE
      #define AIWN_VA_ARGS_BINDING 1
      #endif
      #ifdef AIWN_VA_ARGS_BINDING
      if(mlst->flags&MLF_DOT_DOT_DOT&&!StrCmp(mlst->str,"argv")) {
        __HC_ICAdd_GetVargsPtr(cc2);
      } else
        __HC_ICAdd_Arg(cc2,idx);
      #endif

#ifdef TARGET_AARCH64
        __HC_ICAdd_Arg(cc2,idx);
#endif
      mlst=mlst->next;
    }
    Free(mv);
  } else {
    #ifdef TARGET_X86
    __HC_ICAdd_SetFrameSize(cc2,0);
    #endif
    #ifdef TARGET_AARCH64
    __HC_ICAdd_SetFrameSize(cc2,16);
    #endif
    #ifdef TARGET_RISCV
    __HC_ICAdd_SetFrameSize(cc2,16);
    #endif
    
  }
  //
  //
  // Step 2,convert CCodeMisc's to AIWNIOS codegen CCodeMiscs
  //
  for(misc=cc->coc.coc_next_misc;misc!=&cc->coc.coc_next_misc;misc=misc->next) {
    switch(misc->type) {
    break;case CMT_HASH_ENTRY:
      //See spider thing for more notes 
    break;case CMT_LABEL:
    misc->addr=__HC_CodeMiscLabelNew(acc,&misc->addr2);
    break;case CMT_GOTO_LABEL:
      if(!(misc->flags&CMF_DEFINED)&&misc->str) {
	PrintErr("Undefined reference to label \"%s\".\n",misc->str);
	LexExcept(cc,"Undefined label reference");
      }
      misc->addr=__HC_CodeMiscLabelNew(acc,&misc->addr2);
    break;case CMT_STR_CONST:
      misc->addr=__HC_CodeMiscStrNew(acc,misc->str,misc->st_len);
    //
    // Skip this for now,we want to assign the labels AIWNIOS codegen CCodeMiscs to
    //  the labels and we will pass the labels'->addr to __HC_CodeMiscJmpTableNew
    //break;case CMT_JMP_TABLE:
    //  misc->addr=__HC_CodeMiscJmpTableNew(cc2);
    //
    }
  }
  //See above note
  for(misc=cc->coc.coc_next_misc;misc!=&cc->coc.coc_next_misc;misc=misc->next) {
    if(misc->type==CMT_JMP_TABLE) {
      table=CAlloc(misc->range*8);
      for(idx=0;idx!=misc->range;idx++)
        table[idx]=misc->jmp_table[idx]->addr;
      misc->addr=__HC_CodeMiscJmpTableNew(acc,table,&misc->addr2,misc->range);
      Free(table);
    }
  }
  //
  // Step 3,Convert static addresses to static offsets and compute statics size
  //
  if(cc->htc.fun) {
    //
    // foff_lookup will have form [orig_static_data1,offset1,...,orig_static_dataN,offsetN]
    //
    foff=0;
    mlst=cc->htc.fun->member_lst_and_root;
    for(idx=0;idx!=member_cnt;idx++) {
      if(mlst->flags&MLF_STATIC) {
//TODO
//        __HC_ICAdd_StaticData(acc,cc2,foff,mlst->static_data,mlst->member_class->size*mlst->dim.total_cnt);
		mlst->offset=foff;
        foff+=mlst->member_class->size*mlst->dim.total_cnt;
        if(foff%8)
          foff+=8-foff%8;
      }
      mlst=mlst->next;
    }
    if(foff) {
      statics_sz=foff;
    }
  }
  //
  // Step 4,OptClassFwd the ic_class'es to reduce to I64 to I64i's etc
  //
  // Classes with base type's need to be OptClassFwd'ed to reduce down to thier base type,otherwise
  //   it is probably an RT_I64
  for(oi=1;oi<arr->n_order;oi++) {
    cur=arr->node[arr->order[oi]];
    if(cur->ic_class)
      cur->ic_class=OptClassFwd(cur->ic_class);
  }
  //
  // Step 6,convert the CIRNode's into AIWNIOS rpns
  //
  for(oi=1;oi<arr->n_order;oi++) {
    cur=arr->node[arr->order[oi]];
    switch(cur->type) {
    break;case IC_MAX_I64:
      new=__HC_ICAdd_Max_I64(cc2);
    break;case IC_MAX_U64:
      new=__HC_ICAdd_Max_U64(cc2);
    break;case IC_MIN_I64:
      new=__HC_ICAdd_Min_I64(cc2);
    break;case IC_MIN_U64:
      new=__HC_ICAdd_Min_U64(cc2);
    break;case IC_FS:
    //
    // HolyC TLS model (x86_64): Fs->x compiles to "load fixed offset from
    // %gs, then deref".  Cranelift cannot address segments directly, so we
    // call the raw asm helper CL_FsLoad(off) which does the exact load the
    // old backend emitted inline (mov reg,gs:[off]).  The offset comes from
    // the __Fs symbol (= GetHolyFsPtr()); the helper import goes through the
    // standard CMT_HASH_ENTRY+IC_RELOC linkage so the AOT writer registers
    // it for the module loader.
    //
    if(!cur->ic_data) {
      misc=cur->ic_data=COCMiscNew(cc,CMT_HASH_ENTRY);
      if(!cg_fs_load) {
        cg_fs_load=HashFind("CL_FsLoad",cc->htc.glbl_hash_table,HTT_FUN|HTT_EXPORT_SYS_SYM);
        if(!cg_fs_load)
          cg_fs_load=HashFind("CL_FsLoad",Fs->hash_table,HTT_FUN|HTT_EXPORT_SYS_SYM);
      }
      misc->h=cg_fs_load;
    }
    misc=cur->ic_data;
    misc->addr=INVALID_PTR;
    misc->flags&=~CMF_SHORT_ADDR;
    new=__HC_ICAdd_RelocUnique(acc,cc2,&misc->addr,"CL_FsLoad",RT_I64,0);
    if(!cg_fs_sym) cg_fs_sym=HashFind("__Fs",Fs->hash_table,HTT_FUN);
    new=__HC_ICAdd_I64(cc2,cg_fs_sym(CHashFun*)->exe_addr);
    new=__HC_ICAdd_Call(cc2,1,RT_I64,0);
    break;case IC_GS:
    if(!cur->ic_data) {
      misc=cur->ic_data=COCMiscNew(cc,CMT_HASH_ENTRY);
      if(!cg_gs_load) {
        cg_gs_load=HashFind("CL_GsLoad",cc->htc.glbl_hash_table,HTT_FUN|HTT_EXPORT_SYS_SYM);
        if(!cg_gs_load)
          cg_gs_load=HashFind("CL_GsLoad",Fs->hash_table,HTT_FUN|HTT_EXPORT_SYS_SYM);
      }
      misc->h=cg_gs_load;
    }
    misc=cur->ic_data;
    misc->addr=INVALID_PTR;
    misc->flags&=~CMF_SHORT_ADDR;
    new=__HC_ICAdd_RelocUnique(acc,cc2,&misc->addr,"CL_GsLoad",RT_I64,0);
    if(!cg_gs_sym) cg_gs_sym=HashFind("__Gs",Fs->hash_table,HTT_FUN);
    new=__HC_ICAdd_I64(cc2,cg_gs_sym(CHashFun*)->exe_addr);
    new=__HC_ICAdd_Call(cc2,1,RT_I64,0);
	    break;case IC_LOCK:
    new=__HC_ICAdd_Lock(cc2);    
    break;case IC_FRAME:
    if(oi+1<arr->n_order&&arr->node[arr->order[oi+1]]->type==IC_ADDR) {
      //Our HolyC part accounts for the pointers for us
      new=__HC_ICAdd_Frame(cc2,cur->ic_data,RT_U8,0);
    } else if(cur->ic_class->ptr_stars_cnt)
      //All pointer arithmetic is pre-computed
      new=__HC_ICAdd_Frame(cc2,cur->ic_data,RT_PTR,0);
    else if(!cur->ic_dim)
      new=__HC_ICAdd_Frame(cc2,cur->ic_data,cur->ic_class->raw_type,0);
    else
      new=__HC_ICAdd_Frame(cc2,cur->ic_data,RT_I64,0);
    break;case IC_BR_ZERO:
    new=__HC_ICAdd_LNot(cc2);
    new=__HC_ICAdd_GotoIf(cc2,cur->ic_data(CCodeMisc*)->addr);
    break;case IC_BR_NOT_ZERO:
    new=__HC_ICAdd_GotoIf(cc2,cur->ic_data(CCodeMisc*)->addr);
    //break;case IC_BR_CARRY: ???
    //break;case IC_BR_NOT_CARRY: ???
    break;case IC_BR_EQU_EQU:
    new=__HC_ICAdd_EqEq(cc2);
    new=__HC_ICAdd_GotoIf(cc2,cur->ic_data(CCodeMisc*)->addr);
    break;case IC_BR_NOT_EQU:
    new=__HC_ICAdd_Ne(cc2);
    new=__HC_ICAdd_GotoIf(cc2,cur->ic_data(CCodeMisc*)->addr);
    break;case IC_BR_LESS:
    new=__HC_ICAdd_Lt(cc2);
    new=__HC_ICAdd_GotoIf(cc2,cur->ic_data(CCodeMisc*)->addr);
    break;case IC_BR_GREATER_EQU:
    new=__HC_ICAdd_Ge(cc2);
    new=__HC_ICAdd_GotoIf(cc2,cur->ic_data(CCodeMisc*)->addr);
    break;case IC_BR_GREATER:
    new=__HC_ICAdd_Gt(cc2);
    new=__HC_ICAdd_GotoIf(cc2,cur->ic_data(CCodeMisc*)->addr);
    break;case IC_BR_LESS_EQU:
    new=__HC_ICAdd_Le(cc2);
    new=__HC_ICAdd_GotoIf(cc2,cur->ic_data(CCodeMisc*)->addr);
    //break;case IC_BR_EQU_EQU2: ???
    //break;case IC_BR_NOT_EQU2:  ???
    //break;case IC_BR_LESS2 ???
    //break;case IC_BR_GREATER_EQU2 ???
    //break;case IC_BR_GREATER2 ???
    //break;case IC_BR_LESS_EQU2 ???
    //break;case IC_BR_AND_ZERO ???
    //break;case IC_BR_AND_NOT_ZERO ???
    //break;case IC_BR_MM_ZERO ???
    //break;case IC_BR_MM_NOT_ZERO ???
    //break;case IC_BR_AND_AND_ZERO ???
    //break;case IC_BR_AND_AND_NOT_ZERO ???
    //break;case IC_BR_OR_OR_ZERO ???
    //break;case IC_BR_OR_OR_NOT_ZERO ???
    break;case IC_END: //This is symbolic 
    break;case IC_NOP1:
    break;case IC_END_EXP:
    break;case IC_NOP2:
    break;case IC_LABEL:
      new=__HC_ICAdd_Label(cc2,cur->ic_data(CCodeMisc*)->addr);
break;case IC_ASM:
  __HC_ICAdd_Label(cc2,__HC_CodeMiscLabelNew(acc,&cur->ic_data(CAiwniosAOTBlob*)->final_start_addr));
   new=__HC_ICAdd_RawBytes(cc2,cur->ic_data(CAiwniosAOTBlob*)->data,cur->ic_data(CAiwniosAOTBlob*)->len);
            
//break;case IC_CALL_START: AIWNIOS DOESNT USE THESE
    //break;case IC_CALL_END:
    //break;case IC_CALL_END2:
    //break;case IC_RETURN_VAL:
    //break;case IC_RETURN_VAL2:
    break;case IC_IMM_I64:
    new=__HC_ICAdd_I64(cc2,cur->imm_i64);
    break;case IC_IMM_F64:
    new=__HC_ICAdd_F64(cc2,cur->imm_f64);
    break;case IC_STR_CONST:
    new=__HC_ICAdd_Str(cc2,cur->ic_data(CCodeMisc*)->addr);
    break;case IC_ABS_ADDR:
    misc=COCMiscNew(cc,CMT_LABEL);
    misc->str=MStrPrint("0x%x",cur->imm_i64);
    misc->flags&=~CMF_SHORT_ADDR;
    misc->addr=INVALID_PTR;
    new=__HC_ICAdd_Reloc(
          acc,
          cc2,
          &misc->addr,
          misc->str,
          RT_U8,
          1
        );
    break;case IC_ADDR_IMPORT:
    //
    //Aiwnios ALWAYS takes 1 import misc for each IMPORTED symbol(which can
    //  be looked up multiple times by the function)
    //          _____
    // ________/     \________
    // | |   /( ^___^ )\   | |
    // | |  | /( \_/ )\ |  | |
    // | |  | | \___/ | |  | |
    //_/_| _|_|       |_|_ |_ \_
    //
    h=cur->ic_data(CCodeMisc*)->h;
    if(cur->ic_flags&ICF_SHORT_JMP) {
      new=__HC_ICAdd_ShortAddr(acc,cc2,h->str,cur->ic_data(CCodeMisc*)->addr);
      break;
    }
    if(h->type&HTT_GLBL_VAR) {
      if((h(CHashGlblVar*)->flags&GVF_EXTERN)||cc->flags&CCF_AOT_COMPILE) {
        new=__HC_ICAdd_RelocUnique( //Unique because of ->offset
          acc,
          cc2,
          &cur->ic_data(CCodeMisc*)->addr,
          h->str,
          RT_U8,
          1
        );
      } else {
        new=__HC_ICAdd_I64(
          cc2,
          h(CHashGlblVar*)->data_addr
        );
      }
    } else if(h->type&HTT_FUN) {
      if((h(CHashFun*)->flags&(1<<Cf_EXTERN))||cc->flags&CCF_AOT_COMPILE) {
        new=__HC_ICAdd_Reloc(
            acc,
            cc2,
            &cur ->ic_data(CCodeMisc*)->addr,
            h->str,
            RT_U8,
            1
          );
      } else {
        new=__HC_ICAdd_I64(
          cc2,
          h(CHashFun*)->exe_addr
        );
      }
    } else if(!(h->type&HTF_RESOLVE)) {
        new=__HC_ICAdd_Reloc(
            acc,
            cc2,
            &cur ->ic_data(CCodeMisc*)->addr,
            h->str,
            RT_U8,
            1
          );
    } else {
        new=__HC_ICAdd_I64(
          cc2,
          h(CHashExport*)->val
	);
    }
    if(cc->flags&CCF_AOT_COMPILE) {
      if(h->type&HTT_GLBL_VAR&&h->type&HTF_EXPORT) {
        __HC_SetAOTRelocBeforeRIP(new,h(CHashGlblVar*)->data_addr_rip-cc->aotc->rip);
      } else if(h->type&HTT_FUN&&!Bt(&(h(CHashFun*)->flags),Cf_EXTERN)) {
        __HC_SetAOTRelocBeforeRIP(new,h(CHashFun*)->exe_addr-cc->aotc->rip);
      }
    }
    break;case IC_REG:
    if(cur->ic_dim) {
        new=__HC_ICAdd_IReg(cc2,cur->imm_i64,cmp.internal_types[RT_I64],0);
    } else {
      if(cur->ic_class->raw_type==RT_F64) {
        new=__HC_ICAdd_FReg(cc2,cur->imm_i64);
      } else {
        new=__HC_ICAdd_IReg(cc2,cur->imm_i64,cur->ic_class->raw_type,0);
      }
    }
    break;case IC_TO_I64:
    new=__HC_ICAdd_ToI64(cc2);
    break;case IC_TO_F64:
    new=__HC_ICAdd_ToF64(cc2);
    break;case IC_TO_BOOL:
    new=__HC_ICAdd_ToBool(cc2);
    break;case IC_TOUPPER:  //TODO
    break;case IC_HOLYC_TYPECAST:
    new=__HC_ICAdd_Typecast(cc2,cur->ic_class->raw_type,0);
    break;case IC_ADDR:
//Change of plans,I am making statics Relocations to be filled on the heap
    if(oi<2||arr->node[arr->order[oi-1]]->type!=IC_STATIC)
      new=__HC_ICAdd_Addr(cc2);
    break;case IC_COMMA:
    new=__HC_ICAdd_Comma(cc2);
    break;case IC_COM:
    new=__HC_ICAdd_BNot(cc2);
    break;case IC_NOT:
    new=__HC_ICAdd_LNot(cc2);
    break;case IC_UNARY_MINUS:
    new=__HC_ICAdd_Neg(cc2);
    break;case IC_SQRT:
    new=__HC_ICAdd_Sqrt(cc2);
    break;case IC_DEREF:
    new=__HC_ICAdd_Deref(cc2,cur->ic_class->raw_type,0);
    //break;case IC_DEREF_PP //NOT USED BY AIWINIOS
    //break;case IC_DEREF_MM //DITTO
    break;case IC__PP:
    new=__HC_ICAdd_PostInc(cc2,cur->ic_data);
    break;case IC__MM:
    new=__HC_ICAdd_PostDec(cc2,cur->ic_data);
    break;case IC_PP_:
    new=__HC_ICAdd_PreInc(cc2,cur->ic_data);
    break;case IC_MM_:
    new=__HC_ICAdd_PreDec(cc2,cur->ic_data);
    break;case IC_SHL:
    new=__HC_ICAdd_Lsh(cc2);
    break;case IC_SHR:
    new=__HC_ICAdd_Rsh(cc2);
    //break;case IC_SHL_CONST: NOT USED BY AIWNIOS
    //break;case IC_SHR_CONST: NOT USED BY AIWNIOS
    break;case IC_POWER:
    throw("Compiler");
    break;case IC_MUL:
    new=__HC_ICAdd_Mul(cc2);
    break;case IC_DIV:
    new=__HC_ICAdd_Div(cc2);
    break;case IC_MOD:
    new=__HC_ICAdd_Mod(cc2);
    break;case IC_AND:
    new=__HC_ICAdd_And(cc2);
    break;case IC_OR:
    new=__HC_ICAdd_Or(cc2);
    break;case IC_XOR:
    new=__HC_ICAdd_Xor(cc2);
    break;case IC_BT:
    new=__HC_ICAdd_BT(cc2);
    break;case IC_BTS:
    new=__HC_ICAdd_BTS(cc2);
    break;case IC_BTC:
    new=__HC_ICAdd_BTC(cc2);
    break;case IC_BTR:
    new=__HC_ICAdd_BTR(cc2);
    break;case IC_LBTS:
    new=__HC_ICAdd_LBTS(cc2);
    break;case IC_LBTC:
    new=__HC_ICAdd_LBTC(cc2);
    break;case IC_LBTR:
    new=__HC_ICAdd_LBTR(cc2);
    break;
    case IC_SQR:
	  new=__HC_ICAdd_Sqr(cc2);
	  break;
	break;case IC_ADD:
    new=__HC_ICAdd_Add(cc2);
    break;case IC_SUB:
    new=__HC_ICAdd_Sub(cc2);
    //break;case IC_ADD_CONST NOT USED BY AIWNIOS
    //break;case IC_SUB_CONST NOT USED BY AIWNIOS
    break;case IC_EQU_EQU:
    new=__HC_ICAdd_EqEq(cc2);
    break;case IC_NOT_EQU:
    new=__HC_ICAdd_Ne(cc2);
    break;case IC_LESS:
    new=__HC_ICAdd_Lt(cc2);
    break;case IC_GREATER_EQU:
    new=__HC_ICAdd_Ge(cc2);
    break;case IC_GREATER:
    new=__HC_ICAdd_Gt(cc2);
    break;case IC_LESS_EQU:
    new=__HC_ICAdd_Le(cc2);
    //break;case IC_PUSH_CMP NOT USED BY AIWNIOS
    break;case IC_AND_AND:
    new=__HC_ICAdd_AndAnd(cc2);
    break;case IC_OR_OR:
    new=__HC_ICAdd_OrOr(cc2);
    break;case IC_XOR_XOR:
    new=__HC_ICAdd_XorXor(cc2);
    break;case IC_ASSIGN:
    new=__HC_ICAdd_Eq(cc2);
    //break;case IC_ASSIGN_PP //NOT USED BY AIWNIOS
    //break;case IC_ASSIGN_MM //DITTO
    break;case IC_SHL_EQU:
    new=__HC_ICAdd_LshEq(cc2);
    break;case IC_SHR_EQU:
    new=__HC_ICAdd_RshEq(cc2);
    break;case IC_MUL_EQU:
    new=__HC_ICAdd_MulEq(cc2);
    break;case IC_DIV_EQU:
    new=__HC_ICAdd_DivEq(cc2);
    break;case IC_MOD_EQU:
    new=__HC_ICAdd_ModEq(cc2);
    break;case IC_AND_EQU:
    new=__HC_ICAdd_AndEq(cc2);
    break;case IC_OR_EQU:
    new=__HC_ICAdd_OrEq(cc2);
    break;case IC_XOR_EQU:
    new=__HC_ICAdd_XorEq(cc2);
    break;case IC_ADD_EQU:
    new=__HC_ICAdd_AddEq(cc2);
    break;case IC_SUB_EQU:
    new=__HC_ICAdd_SubEq(cc2);
    break;case IC_JMP:
    new=__HC_ICAdd_Goto(cc2,cur->ic_data(CCodeMisc*)->addr);
    break;case IC_SUB_RET:
    new=__HC_ICAdd_SubRet(cc2);
    break;case IC_SUB_CALL:
    new=__HC_ICAdd_SubCall(cc2,cur->ic_data(CCodeMisc*)->addr);
    break;case IC_SWITCH:
    misc=cur->ic_data(CCodeMisc*);
    __HC_ICAdd_BoundedSwitch(cc2,misc->addr,misc->dft->addr);
    break;case IC_NOBOUND_SWITCH:
    __HC_ICAdd_UnboundedSwitch(cc2,cur->ic_data(CCodeMisc*)->addr);
    break;case IC_RET:
    new=__HC_ICAdd_Ret(cc2);
    break;case IC_CALL_INDIRECT:
    new=__HC_ICAdd_Call(
      cc2,
      cur->length-1,
      cur->ic_class->raw_type,
      0);
    /*TODO 
    IC_CALL
    IC_CALL_INDIRECT2
    IC_CALL_IMPORT
    IC_CALL_EXTERN
    */
    break;case IC_VARGS:
    new=__HC_ICAdd_Vargs(cc2,cur->ic_data);
    break;case IC_STATIC:   
    //HolyC side accounts for the ptr arithmetic for us
    new=__HC_ICAdd_Reloc(
          acc,
          cc2,
          &cur->ic_data(CCodeMisc*)->addr,
          stat_nam,
          RT_I64,
          0
    );
    if(cur->ic_data(CCodeMisc*)->offset) {
      misc=cur->ic_data;
      mlst=misc->offset; //See AIWNIOS_PrsExp.HC
      __HC_ICAdd_I64(cc2,mlst->offset);
      __HC_ICAdd_Add(cc2);
    }
    if(oi+1>=arr->n_order||arr->node[arr->order[oi+1]]->type!=IC_ADDR) {
      __HC_ICAdd_Deref(cc2,cur->ic_class->raw_type,0);
    }
  }
  if(cur->ic_line&&cur->ic_line>=cc->min_line) { //check for oddities(maybe includes accross a file boundary)
      reported_max_ln=MaxI64(reported_max_ln,cur->ic_line);
      reported_min_ln=MinI64(reported_min_ln,cur->ic_line);
      __HC_ICSetLine(new,cur->ic_line);
    }
    if(cur->ic_flags&ICF_LOCK)
	__HC_ICSetLock(new);
}
  if(reported_min_ln!=I16_MAX) {
    aiwnios_dbg_info=CAlloc(8*(reported_max_ln-reported_min_ln+2));
  } else 
	aiwnios_dbg_info=NULL;
#ifdef TARGET_BYTECODE
  if (byte_code)
    machine_code=BCCompile(acc,&idx,aiwnios_dbg_info,Fs->data_heap);
  else
#endif
    machine_code=__HC_Compile(acc,&idx,aiwnios_dbg_info,Fs->code_heap);

  //AOT inline-asm symbol relocations: Rust zeroed the sites and recorded
  //(exec site, name, IET type).  Convert to CAOTImportExport for the loader.
  if(cc->flags&CCF_AOT_COMPILE) {
    I64 nasm=CL_AotAsmRelocCount(),k;
    for(k=0;k<nasm;k++) {
      U8 *site,*nm;
      I64 aoff,typ;
      CL_AotAsmRelocAt(k,&site,&nm,&aoff,&typ);
      tmpaie=CAlloc(sizeof(CAOTImportExport));
      tmpaie->type=typ;
      //An ABS asm immediate naming a GLOBAL var must write the VALUE held at
      //the symbol's slot, not the slot address.  The slot is filled by an
      //IET_MAIN thunk in LoadPass2, so defer the deref to LoadPass3.
      if(typ==IET_ASM_IMM32||typ==IET_ASM_IMM64) {
        CHash *gh=HashFind(nm,cc->htc.glbl_hash_table,HTT_GLBL_VAR,1);
        if(gh) {
          if(typ==IET_ASM_IMM32) tmpaie->type=IET_ASM_IMM_DEREF32;
          else tmpaie->type=IET_ASM_IMM_DEREF64;
        }
      }
      tmpaie->str=StrNew(nm);
      tmpaie->rip=cc->aotc->rip+(site-machine_code);
      tmpaie->offset=aoff;
      QueIns(tmpaie,cc->aot->last_ie);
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
  if(info&&aiwnios_dbg_info) {
    if(reported_min_ln!=I16_MAX&&reported_min_ln>=cc->min_line) {
      foff=reported_min_ln-cc->min_line+1;
      MemCpy(info[0]->body+foff,aiwnios_dbg_info,8*ClampI64(reported_max_ln-reported_min_ln-foff+1,0,MaxI64(cc->max_line-cc->min_line-foff-1,0)));
    }
    info[0]->body[0]=machine_code;
    info[0]->body[cc->max_line-cc->min_line+1]=idx+machine_code;
  }
  Free(aiwnios_dbg_info);
  
  //
  //Turn the CMT_HASH_ENTRY to CMT_LABEL to avoid freeing the CHash.
  //Things work different in AIWNIOS
  //
  // Also be sure to turn the relocations to CHashImport's
  //
  if(statics_sz&&!(cc->flags&CCF_AOT_COMPILE)) {
     dumb_static=CAlloc(statics_sz);
     mlst=cc->htc.fun->member_lst_and_root;
     for(idx=0;idx!=member_cnt;idx++) {
       if(mlst->flags&MLF_STATIC) {
	     if(mlst->static_data) {
		    MemCpy(dumb_static+mlst->offset,mlst->static_data,mlst->member_class->size*mlst->dim.total_cnt);
	     }
       }
       mlst=mlst->next;
     }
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
            tmpgh->data=CAlloc(statics_sz);
            cc->aotc->heap_glbls=tmpgh;
            mlst=cc->htc.fun->member_lst_and_root;
			for(idx=0;idx!=member_cnt;idx++) {
			   if(mlst->flags&MLF_STATIC) {
				 if(mlst->static_data) {
					MemCpy(tmpgh->data+mlst->offset,mlst->static_data,mlst->member_class->size*mlst->dim.total_cnt);
				 }
			   }
			   mlst=mlst->next;
			 }
          }
          tmpghr=CAlloc(sizeof CAOTHeapGlblRef);
          tmpghr->next=tmpgh->references;
          tmpgh->references=tmpghr;
	      //tmpghr->offset=misc->offset;
          tmpghr->rip=cc->aotc->rip+(misc->addr(U8*)-machine_code);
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
		if(misc->addr!=INVALID_PTR) {
          //All non-imported functions are short calls
          if(misc->flags&CMF_SHORT_ADDR) {
            fill_user_data.cc=cc;
	    fill_user_data.cm=misc;
	    fill_user_data.machine_code=machine_code;
	    __HC_CodeMiscInterateThroughRefs(misc->addr,&AddShortReloc,&fill_user_data);
          }else if(IsTLSReloc(misc)) {
            tmpaie=CAlloc(sizeof(CAOTImportExport));
            tmpaie->type=IET_IMM_I64;
            tmpaie->str=StrNew(misc->h->str);
            tmpaie->rip=cc->aotc->rip+(misc->addr(U8*)-machine_code);
            tmpaie->offset=misc->offset;
            QueIns(tmpaie,cc->aot->last_ie);
          } else if(misc->h->type&HTT_GLBL_VAR){
            fill_user_data.cc=cc;
	    fill_user_data.cm=misc;
	    fill_user_data.machine_code=machine_code;
	    if(!Globalify(misc->addr,&fill_user_data))
		  goto norm_reloc;
	  } else {
	  norm_reloc:
	    tmpaie=CAlloc(sizeof(CAOTImportExport));
            tmpaie->type=IET_IMM_I64;
            tmpaie->str=StrNew(misc->h->str);
            tmpaie->rip=cc->aotc->rip+(misc->addr(U8*)-machine_code);
            tmpaie->offset=misc->offset;
            QueIns(tmpaie,cc->aot->last_ie);
	  }
        }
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
    } else if(misc->addr!=INVALID_PTR&&misc->type==CMT_LABEL&&misc->str&&!StrNCmp("0x",misc->str,2)) {
      tmpabs=CAlloc(sizeof(CAOTAbsAddr));
      tmpabs->next=cc->aotc->abss;
      tmpabs->type=AAT_ADD_U64;
      tmpabs->rip=cc->aotc->rip+(misc->addr(U8*)-machine_code);
      cc->aotc->abss=tmpabs;	
      misc->addr(U64*)[0]=Str2I64(misc->str);
    } else if(misc->addr!=INVALID_PTR&&misc->type==CMT_JMP_TABLE&&cc->flags&CCF_AOT_COMPILE) {
      for(idx=0;idx<misc->range;idx++) {
        tmpabs=CAlloc(sizeof(CAOTAbsAddr));
        tmpabs->next=cc->aotc->abss;
        tmpabs->type=AAT_ADD_U64;
        table_ptr=misc->addr2(U8*)+8*idx;
        foff=cc->aotc->rip+(*table_ptr-machine_code(I64));
        WriteProtectMemCpy(table_ptr,&foff,8);
        tmpabs->rip=cc->aotc->rip+((misc->addr2(U8*)+8*idx)-machine_code);
        cc->aotc->abss=tmpabs;	
      }
    }
  }
  
  Free(stat_nam);
  __HC_CodeCtrlPop(acc);
  
  //
  // For CAiwniosAOTBlob,Fill in the relocations
  //
  for(oi=1;oi<arr->n_order;oi++)  {
    cur=arr->node[arr->order[oi]];
    if(cur->type==IC_ASM) {
//TODO AOT(?)
      if(cur->ic_data(CAiwniosAOTBlob*)->final_start_addr) {
        JITFixupAiwniosAOTBlob(cc,cur->ic_data,cur->ic_data(CAiwniosAOTBlob*)->final_start_addr);
//__HC_ICAdd_RawBytes (above) copied the unpatched bytes into the C IR
//before the final address was known (used by rip relative disp32)
// label is emitted right before the bytes,so bytes start exactly at final_start_addr
        WriteProtectMemCpy(cur->ic_data(CAiwniosAOTBlob*)->final_start_addr,
          cur->ic_data(CAiwniosAOTBlob*)->data,
          cur->ic_data(CAiwniosAOTBlob*)->len);
      }

      AiwniosAOTBlobDel(cur->ic_data);
    }
  }
  __HC_CmpCtrlDel(acc);
  COCDel(cc,&cc->coc);
  return machine_code;
}

U8 *COCCompile(CCmpCtrl *cc,I64 *_code_size,CDbgInfo **_dbg,I64 *_type) {
  CIRArray *arr=cc->ir;
  CIRNode *rpn;
  CirOrderRebuild(cc,cc->coc.coc_ir_head);
  rpn=arr->node[arr->order[arr->n_order-1]]; //last in execution order
  if(rpn->type==IC_RET&&_type)
    *_type=AssignRawTypeToNode(rpn->ir->node[rpn->next])->raw_type;
  U8 *mc=AiwniosCompile(cc,_code_size,_dbg,FALSE);
  return mc;
}
#ifdef TARGET_BYTECODE
U8 *COCBCCompile(CCmpCtrl *cc,I64 *_code_size,CDbgInfo **_dbg,I64 *_type) {
  CIRArray *arr=cc->ir;
  CIRNode *rpn;
  CirOrderRebuild(cc,cc->coc.coc_ir_head);
  rpn=arr->node[arr->order[arr->n_order-1]]; //last in execution order
  if(rpn->type==IC_RET&&_type)
    *_type=AssignRawTypeToNode(rpn->ir->node[rpn->next])->raw_type;
  U8 *mc=AiwniosCompile(cc,_code_size,_dbg,TRUE);
  return mc;
}
#endif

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
I64 __DbgInfoWrite(CHashTable *h,U8 *to) {
  I64 i,ln,size=0,min,max;
  CHashSrcSym *tmph;
  CHashFun *,*pub_tmph;
  CHashClass *tmpc;
  CMemberLst *fun_mem;
  CDbgInfo *dbg_info;
  U32 start_ptr,cnt;
  U8 *src_link,buffer[1024],*bptr=&buffer;
  for (i=0;i<=h->mask;i++) {
    for(tmph=h->body[i];tmph;tmph=tmph->next) {
      if (tmph->src_link && !(tmph->type & (HTF_IMPORT | HTF_PRIVATE)) && (dbg_info=tmph->dbg_info)) {
        if((tmph->type&HTT_FUN)&&!(tmph(CHashFun*)->flags&(1<<Cf_EXTERN))) {
	  if(to) (to+size)(I64*)[0]=tmph->type&(HTT_FUN|HTF_PUBLIC);
	  size+=sizeof(I64);
	  StrScan(tmph->src_link,"FL:%s,%d",&bptr,&ln);
	  if(to) StrCpy(to+size,tmph->str);
	  size+=StrLen(tmph->str)+1;
	  if(to) StrCpy(to+size,buffer);
	  size+=StrLen(buffer)+1;
	  pub_tmph=HashFind(tmph->str,h,HTF_PUBLIC);
          if(pub_tmph) {
	    if(pub_tmph->idx) {
	      if(to) StrCpy(to+size,pub_tmph->idx);
	      size+=StrLen(pub_tmph->idx)+1;
	      goto wrote_help_idx;
	    }
	  }
	  if(tmph->idx) {
	    if(to) StrCpy(to+size,tmph->idx);
	    size+=StrLen(tmph->idx)+1;
	  } else {
	    if(to) StrCpy(to+size,"");
	    size+=StrLen("")+1;
	  }
wrote_help_idx:
	  min=dbg_info->min_line;
	  max=dbg_info->max_line;
	  if(to) (to+size)(U32*)[0]=min;
	  if(to) (to+size)(U32*)[1]=max;
	  size+=2*sizeof(U32);
	  max-=min;
	  min-=min;
	  start_ptr=dbg_info->body[0];
	  for(ln=0;ln<=max+1;ln++) {
      if(dbg_info->body[ln]) {
	      if(to) (to+size)(U32*)[0]=dbg_info->body[ln]-start_ptr;
	  } else {
	      if(to) (to+size)(U32*)[0]=0;
	  }
      size+=4;      
	  }
	  if(to) (to+size)(U32*)[0]=tmph(CHashFun*)->size;
	  size+=4;
	  fun_mem=tmph(CHashFun*)->member_lst_and_root;
	  for(cnt=0;fun_mem;fun_mem=fun_mem->next)
	    cnt++;
	  if(to) (to+size)(U32*)[0]=cnt;
	  size+=4;
	  fun_mem=tmph(CHashFun*)->member_lst_and_root;
	  for(;fun_mem;fun_mem=fun_mem->next) {
	    if(to) StrCpy(to+size,fun_mem->str);
	    size+=StrLen(fun_mem->str)+1;
            tmpc=fun_mem->member_class;
            tmpc-=tmpc->ptr_stars_cnt;
            if(tmpc->str) {
	      if(to) StrCpy(to+size,tmpc->str);
	      size+=StrLen(tmpc->str)+1;
            } else {
              if(to) to[size]=0;
              size++;
            }
	    if(to) (to+size)(U32*)[0]=fun_mem->reg;
	    size+=4;
	    if(to) (to+size)(U32*)[0]=fun_mem->offset;
	    size+=4;
            if(to) (to+size)(U32*)[0]=fun_mem->member_class->ptr_stars_cnt;
            size+=4;
            if(to) (to+size)(U32*)[0]=fun_mem->dim.total_cnt;
            size+=4;
	  }
        }
      } else if(tmph->type&HTT_HELP_FILE){
        if(to) (to+size)(I64*)[0]=HTT_HELP_FILE;
        size+=sizeof(I64);
        if(to) StrCpy(to+size,tmph->str);
        size+=StrLen(tmph->str)+1;
        if(to) StrCpy(to+size,tmph->idx);
        size+=StrLen(tmph->idx)+1;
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
  while(ptr<body+len) {
    type=ptr(I64*)[0];
    ptr+=8;
    if(type&HTT_FUN) {
      tmph=HashFind(ptr,Fs->hash_table,HTT_FUN);
      ptr+=StrLen(ptr)+1;
      fn=ptr;
      ptr+=StrLen(ptr)+1;
      idx=ptr;
      ptr+=StrLen(ptr)+1;
      min=ptr(U32*)[0];
      max=ptr(U32*)[1];
      ptr+=2*sizeof(U32);
      if(tmph&&tmph->type&HTT_FUN) {
        tmph->type|=type; //type may include HTF_PUBLIC
        Free(tmph->src_link);
        Free(tmph->idx);
        if(StrLen(idx))
	  tmph->idx=StrNew(idx);
        else
	  tmph->idx=NULL;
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
      ptr+=sizeof(U32)*(max-min+1+1);
      if(tmph) tmph(CHashFun*)->size=ptr(I32*)[0];
      ptr+=sizeof(U32);
      max=ptr(U32*)[0];
      ptr+=sizeof(U32);
      tmpm=NULL;
      tmpm2=NULL;
      tmpm_start=NULL;
      for(min=0;min!=max;min++) {
        if(tmph) tmpm=CAlloc(sizeof(CMemberLst));
        if(tmph) tmpm->str=StrNew(ptr);
        ptr+=StrLen(ptr)+1;
        tmpc=HashFind(ptr,Fs->hash_table,HTT_CLASS|HTT_INTERNAL_TYPE);
        if(tmph) tmpm->member_class=tmpc;
        ptr+=StrLen(ptr)+1;
        //If we couldn't find a class,continue
        if(!tmpc) {
          if(tmpm) Free(tmpm->str);
          Free(tmpm);
          ptr+=16;
          goto next;
        } 
	if(tmph) tmpm->reg=ptr(U32*)[0];
	ptr+=4;
        if(tmph) tmpm->offset=ptr(I32*)[0];
        ptr+=4;
        if(tmpm) tmpm->member_class+=ptr(U32*)[0]; //In TempleOS,the next class is a "pointer star"
        ptr+=4;
        if(tmpm) tmpm->dim.total_cnt=tmpm->dim.cnt=ptr(U32*)[0];
        ptr+=4;
        if(!tmpm_start) tmpm_start=tmpm;
        if(tmpm2) tmpm2->next=tmpm;
        tmpm2=tmpm;
        next:;
      }
      if(tmph) {
        tmpm=tmph(CHashFun*)->member_lst_and_root;
        for(;tmpm&&tmpm->next;tmpm=tmpm->next);
        if(tmpm)
	  tmpm->next=tmpm_start;
        else
	  tmph(CHashFun*)->member_lst_and_root=tmpm_start;
      }
    } else if(type&HTT_HELP_FILE) {
      tmph=CAlloc(sizeof(CHashSrcSym));
      tmph->type=HTF_PUBLIC|HTT_HELP_FILE;
      tmph->str=StrNew(ptr);
      ptr+=StrLen(ptr)+1;
      tmph->idx=StrNew(ptr);
      ptr+=StrLen(ptr)+1;
      HashAdd(tmph,Fs->hash_table);
    }
  }
}
