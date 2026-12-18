// Inline assembler for Linux-on-Z (s390x, 64-bit big-endian z/Architecture).
// z/Architecture instructions are big-endian streams of 1, 2, or 3 halfwords
// (2, 4, or 6 bytes).  All multi-byte instructions and DU16/DU32/DU64 values
// are emitted MSB-first so the byte stream matches hardware fetch order.

#define S390X_FMT_RR     1   // op8 r1, r2
#define S390X_FMT_BR     2   // op8 (m1=fixed), r2
#define S390X_FMT_NOPR   3   // op8 (m1=0), optional r2
#define S390X_FMT_BCR    4   // op8 m1, r2
#define S390X_FMT_SVC    5   // op8 imm8
#define S390X_FMT_RRE    6   // op16 r1, r2
#define S390X_FMT_RRF    7   // op16 r1, r2, r3  (MGRK)
#define S390X_FMT_RI     8   // op8 r1, op2_4, imm16
#define S390X_FMT_BRC    9   // op8 m1, op2_4, rel16/2
#define S390X_FMT_RX    10   // op8 r1, d12(x2,b2)
#define S390X_FMT_RXY   11   // op8 r1, d20(x2,b2), op2_8
#define S390X_FMT_RSY   12   // op8 r1, r3, d20(b2), op2_8
#define S390X_FMT_RIL_I 13   // op8 r1, op2_4, imm32
#define S390X_FMT_RIL_R 14   // op8 r1, op2_4, rel32/2
#define S390X_FMT_BRCL  15   // op8 m1, op2_4, rel32/2
#define S390X_FMT_JREL  16   // op8 (m1=fixed), op2_4, rel32/2
#define S390X_FMT_NOP   17   // op8 (m1=0), r2=0 (zero-operand NOPR 0 / PAUSE)

class CS390XOpc:CHashOpcode {
  U32 op1,op2,fmt,mask;
  Bool is_fp;
};

class CS390XAddrMode {
  I64 value;
  I64 reg;
  I64 idx_reg;
  I64 base_reg;
  Bool has_imm;
  Bool resolved;
  CAsmUndefHash *local_asm_undef_hash;
  CAsmUndefHash *glbl_asm_undef_hash;
  I64 (*machine_code)();
};

class CS390XPatch:CQue {
  CS390XOpc *opc;
  CS390XAddrMode *imm;
  I64 r1,r2,r3;
  I64 addr,sz;
  Bool is_rel;
};

class CS390XToFill:CQue {
  CHashExport *h;
};

U0 S390XAddBytes(U8 **_buf,I64 *len,I64 cnt,U8 *bytes) {
  U8 *buf2,*buf=*_buf;
  if (MSize(buf)<*len+cnt+16) {
    buf2=MAlloc(*len+64+cnt);
    MemCpy(buf2,buf,*len);
    Free(buf);
    buf=buf2;
  }
  MemCpy(buf+*len,bytes,cnt);
  *len+=cnt;
  *_buf=buf;
}

U0 S390XStoreBE16(U8 *p,U64 v) {
  p[0]=(v>>8)&0xFF;
  p[1]=v&0xFF;
}

U0 S390XStoreBE32(U8 *p,U64 v) {
  p[0]=(v>>24)&0xFF;
  p[1]=(v>>16)&0xFF;
  p[2]=(v>>8)&0xFF;
  p[3]=v&0xFF;
}

U0 S390XStoreBE48(U8 *p,U64 v) {
  p[0]=(v>>40)&0xFF;
  p[1]=(v>>32)&0xFF;
  p[2]=(v>>24)&0xFF;
  p[3]=(v>>16)&0xFF;
  p[4]=(v>>8)&0xFF;
  p[5]=v&0xFF;
}

U0 S390XStoreBE64(U8 *p,U64 v) {
  p[0]=(v>>56)&0xFF;
  p[1]=(v>>48)&0xFF;
  p[2]=(v>>40)&0xFF;
  p[3]=(v>>32)&0xFF;
  p[4]=(v>>24)&0xFF;
  p[5]=(v>>16)&0xFF;
  p[6]=(v>>8)&0xFF;
  p[7]=v&0xFF;
}

U0 S390XStoreBE(U8 *p,U64 v,I64 sz) {
  if (sz==1)
    p[0]=v&0xFF;
  else if (sz==2)
    S390XStoreBE16(p,v);
  else if (sz==4)
    S390XStoreBE32(p,v);
  else if (sz==6)
    S390XStoreBE48(p,v);
  else if (sz==8)
    S390XStoreBE64(p,v);
}

U0 S390XEmit16(CAiwniosAOTBlob *blob,U64 w) {
  U8 b[2];
  S390XStoreBE16(b,w);
  S390XAddBytes(&blob->data,&blob->len,2,b);
}

U0 S390XEmit32(CAiwniosAOTBlob *blob,U64 w) {
  U8 b[4];
  S390XStoreBE32(b,w);
  S390XAddBytes(&blob->data,&blob->len,4,b);
}

U0 S390XEmit48(CAiwniosAOTBlob *blob,U64 w) {
  U8 b[6];
  S390XStoreBE48(b,w);
  S390XAddBytes(&blob->data,&blob->len,6,b);
}

U64 S390XEncRXY(U32 op1,U32 op2,I64 r1,I64 x2,I64 b2,I64 disp20) {
  U64 d=disp20&0xFFFFF;
  U64 dl=d&0xFFF;
  U64 dh=(d>>12)&0xFF;
  return ((op1&0xFF)<<40)|((r1&15)<<36)|((x2&15)<<32)|((b2&15)<<28)|
         (dl<<16)|(dh<<8)|(op2&0xFF);
}

U64 S390XEncRIL(U32 op1,I64 r1,U32 op2,U64 imm32) {
  return ((op1&0xFF)<<40)|((r1&15)<<36)|((op2&15)<<32)|(imm32&0xFFFFFFFF);
}

U64 S390XEncInst(CS390XOpc *o,I64 r1,I64 r2,I64 r3,I64 imm) {
  U64 w=0;
  switch (o->fmt) {
    case S390X_FMT_RR:
      w=((o->op1&0xFF)<<8)|((r1&15)<<4)|(r2&15);
      break;
    case S390X_FMT_BR:
      w=((o->op1&0xFF)<<8)|((o->mask&15)<<4)|(r2&15);
      break;
    case S390X_FMT_NOPR:
      w=((o->op1&0xFF)<<8)|(r2&15);
      break;
    case S390X_FMT_NOP:
      w=(o->op1&0xFF)<<8;
      break;
    case S390X_FMT_BCR:
      w=((o->op1&0xFF)<<8)|((r1&15)<<4)|(r2&15);
      break;
    case S390X_FMT_SVC:
      w=((o->op1&0xFF)<<8)|(imm&0xFF);
      break;
    case S390X_FMT_RRE:
      w=((o->op1&0xFFFF)<<16)|((r1&15)<<4)|(r2&15);
      break;
    case S390X_FMT_RRF:
      w=((o->op1&0xFFFF)<<16)|((r3&15)<<12)|((r1&15)<<4)|(r2&15);
      break;
    case S390X_FMT_RI:
      w=((o->op1&0xFF)<<24)|((r1&15)<<20)|((o->op2&15)<<16)|(imm&0xFFFF);
      break;
    case S390X_FMT_BRC:
      w=((o->op1&0xFF)<<24)|((r1&15)<<20)|((o->op2&15)<<16)|((imm>>1)&0xFFFF);
      break;
    case S390X_FMT_RX:
      w=((o->op1&0xFF)<<24)|((r1&15)<<20)|((r2&15)<<16)|((r3&15)<<12)|(imm&0xFFF);
      break;
    case S390X_FMT_RXY:
    case S390X_FMT_RSY:
      w=S390XEncRXY(o->op1,o->op2,r1,r2,r3,imm);
      break;
    case S390X_FMT_RIL_I:
      w=S390XEncRIL(o->op1,r1,o->op2,imm);
      break;
    case S390X_FMT_RIL_R:
    case S390X_FMT_BRCL:
      w=S390XEncRIL(o->op1,r1,o->op2,(imm>>1)&0xFFFFFFFF);
      break;
    case S390X_FMT_JREL:
      w=S390XEncRIL(o->op1,o->mask,o->op2,(imm>>1)&0xFFFFFFFF);
      break;
  }
  return w;
}

I64 S390XOpcLen(CS390XOpc *o) {
  switch (o->fmt) {
    case S390X_FMT_RR:
    case S390X_FMT_BR:
    case S390X_FMT_NOPR:
    case S390X_FMT_NOP:
    case S390X_FMT_BCR:
    case S390X_FMT_SVC:
      return 2;
    case S390X_FMT_RRE:
    case S390X_FMT_RRF:
    case S390X_FMT_RI:
    case S390X_FMT_BRC:
    case S390X_FMT_RX:
      return 4;
  }
  return 6;
}

Bool S390XPrsImm(CCmpCtrl *cc,CS390XAddrMode *arg) {
  I64 old_flags=cc->flags;
  arg->local_asm_undef_hash=NULL;
  arg->glbl_asm_undef_hash=NULL;
  arg->machine_code=NULL;
  arg->resolved=FALSE;
  arg->value=0;
  cc->asm_undef_hash=NULL;
  cc->abs_cnts=0;
  cc->flags&=~(CCF_UNRESOLVED+CCF_LOCAL);
  cc->flags|=CCF_ASM_EXPRESSIONS;
  if (!IsLexExpression2Bin(cc,&arg->machine_code)) {
    cc->flags=old_flags;
    return FALSE;
  }
  if (cc->abs_cnts.externs)
    LexExcept(cc,"Extern Not Allowed at ");
  if (cc->flags&CCF_UNRESOLVED) {
    if (cc->flags&CCF_LOCAL) {
      arg->local_asm_undef_hash=cc->asm_undef_hash;
      cc->asm_undef_hash=NULL;
    } else {
      arg->glbl_asm_undef_hash=cc->asm_undef_hash;
      cc->asm_undef_hash=NULL;
    }
  } else {
    arg->resolved=TRUE;
    arg->value=(*arg->machine_code)();
    arg->glbl_asm_undef_hash=cc->asm_undef_hash;
    cc->asm_undef_hash=NULL;
    Free(arg->machine_code);
    arg->machine_code=NULL;
  }
  cc->flags=old_flags;
  return TRUE;
}

I64 S390XParseRegName(U8 *s,Bool want_fp) {
  I64 n=0,i=1;
  U8 c;
  if (!s || !s[0]) return -1;
  if (s[0]=='%') s++;
  c=ToUpper(s[0]);
  if (want_fp) {
    if (c!='F') return -1;
  } else {
    if (c!='R') return -1;
  }
  if (!s[1]) return -1;
  while (s[i]) {
    if (s[i]<'0' || s[i]>'9') return -1;
    n=n*10+(s[i]-'0');
    i++;
  }
  if (n<0 || n>15) return -1;
  return n;
}

I64 S390XPrsReg(CCmpCtrl *cc,Bool want_fp) {
  I64 r;
  if (cc->token=='%')
    Lex(cc);
  if (cc->token!=TK_IDENT)
    LexExcept(cc,"Expected s390x register at ");
  r=S390XParseRegName(cc->cur_str,want_fp);
  if (r<0)
    LexExcept(cc,"Invalid s390x register at ");
  Lex(cc);
  return r;
}

// Parse s390x memory operand: D(B), D(X,B), (B), (X,B), D[B], [B], or plain D.
U0 S390XPrsMem(CCmpCtrl *cc,CS390XAddrMode *am,Bool allow_idx) {
  I64 r1=0,r2=0;
  am->value=0;
  am->idx_reg=0;
  am->base_reg=0;
  am->has_imm=FALSE;
  am->resolved=TRUE;
  am->machine_code=NULL;
  am->local_asm_undef_hash=NULL;
  am->glbl_asm_undef_hash=NULL;
  if (cc->token!='(' && cc->token!='[') {
    if (!S390XPrsImm(cc,am))
      LexExcept(cc,"Expected displacement at ");
    am->has_imm=TRUE;
  }
  if (cc->token=='(') {
    Lex(cc);
    r1=S390XPrsReg(cc,FALSE);
    if (cc->token==',') {
      if (!allow_idx)
        LexExcept(cc,"Index register not allowed in RSY operand at ");
      Lex(cc);
      r2=S390XPrsReg(cc,FALSE);
      am->idx_reg=r1;
      am->base_reg=r2;
    } else {
      am->idx_reg=0;
      am->base_reg=r1;
    }
    if (cc->token!=')')
      LexExcept(cc,"Expected ')' at ");
    Lex(cc);
  } else if (cc->token=='[') {
    Lex(cc);
    r1=S390XPrsReg(cc,FALSE);
    if (cc->token==',') {
      if (!allow_idx)
        LexExcept(cc,"Index register not allowed in RSY operand at ");
      Lex(cc);
      r2=S390XPrsReg(cc,FALSE);
      am->idx_reg=r1;
      am->base_reg=r2;
    } else {
      am->idx_reg=0;
      am->base_reg=r1;
    }
    if (cc->token!=']')
      LexExcept(cc,"Expected ']' at ");
    Lex(cc);
  }
}

U0 S390XExpectComma(CCmpCtrl *cc) {
  if (cc->token!=',')
    LexExcept(cc,"Expected ',' at ");
  Lex(cc);
}

U0 S390XAddPatch(CAiwniosAOTBlob *blob,CS390XOpc *o,CS390XAddrMode *imm,
                 I64 r1,I64 r2,I64 r3,I64 addr,I64 sz,Bool is_rel) {
  CS390XPatch *p=CAlloc(sizeof(CS390XPatch));
  p->opc=o;
  p->imm=imm;
  p->r1=r1;
  p->r2=r2;
  p->r3=r3;
  p->addr=addr;
  p->sz=sz;
  p->is_rel=is_rel;
  QueIns(p,blob->asm_patches);
}

I64 S390XAsmOpcode(CCmpCtrl *cc,CAiwniosAOTBlob *blob) {
  CS390XOpc *o;
  CS390XAddrMode *am;
  I64 r1=0,r2=0,r3=0,imm=0,addr,sz;
  U64 w;
  Bool is_rel=FALSE;
  if (cc->token!=TK_IDENT || !cc->hash_entry || !(cc->hash_entry->type&HTT_OPCODE))
    return -1;
  o=cc->hash_entry;
  Lex(cc);
  addr=blob->len;
  sz=S390XOpcLen(o);
  am=NULL;
  switch (o->fmt) {
    case S390X_FMT_RR:
    case S390X_FMT_RRE:
      r1=S390XPrsReg(cc,o->is_fp);
      S390XExpectComma(cc);
      r2=S390XPrsReg(cc,o->is_fp);
      break;
    case S390X_FMT_RRF:
      r1=S390XPrsReg(cc,o->is_fp);
      S390XExpectComma(cc);
      r2=S390XPrsReg(cc,o->is_fp);
      S390XExpectComma(cc);
      r3=S390XPrsReg(cc,o->is_fp);
      break;
    case S390X_FMT_BR:
      r2=S390XPrsReg(cc,FALSE);
      break;
    case S390X_FMT_NOPR:
      if (cc->token==TK_IDENT || cc->token=='%')
        r2=S390XPrsReg(cc,FALSE);
      else
        r2=0;
      break;
    case S390X_FMT_NOP:
      break;
    case S390X_FMT_BCR:
      am=CAlloc(sizeof(CS390XAddrMode));
      if (!S390XPrsImm(cc,am))
        LexExcept(cc,"Expected mask at ");
      r1=am->value;
      Free(am);
      am=NULL;
      S390XExpectComma(cc);
      r2=S390XPrsReg(cc,FALSE);
      break;
    case S390X_FMT_SVC:
      am=CAlloc(sizeof(CS390XAddrMode));
      if (!S390XPrsImm(cc,am))
        LexExcept(cc,"Expected SVC number at ");
      imm=am->value;
      break;
    case S390X_FMT_RI:
    case S390X_FMT_RIL_I:
      r1=S390XPrsReg(cc,FALSE);
      S390XExpectComma(cc);
      am=CAlloc(sizeof(CS390XAddrMode));
      if (!S390XPrsImm(cc,am))
        LexExcept(cc,"Expected immediate at ");
      imm=am->value;
      break;
    case S390X_FMT_BRC:
    case S390X_FMT_BRCL:
      am=CAlloc(sizeof(CS390XAddrMode));
      if (!S390XPrsImm(cc,am))
        LexExcept(cc,"Expected condition mask at ");
      r1=am->value;
      Free(am);
      S390XExpectComma(cc);
      am=CAlloc(sizeof(CS390XAddrMode));
      if (!S390XPrsImm(cc,am))
        LexExcept(cc,"Expected branch target at ");
      imm=am->value;
      is_rel=TRUE;
      break;
    case S390X_FMT_RIL_R:
      r1=S390XPrsReg(cc,FALSE);
      S390XExpectComma(cc);
      am=CAlloc(sizeof(CS390XAddrMode));
      if (!S390XPrsImm(cc,am))
        LexExcept(cc,"Expected relative target at ");
      imm=am->value;
      is_rel=TRUE;
      break;
    case S390X_FMT_JREL:
      am=CAlloc(sizeof(CS390XAddrMode));
      if (!S390XPrsImm(cc,am))
        LexExcept(cc,"Expected branch target at ");
      imm=am->value;
      is_rel=TRUE;
      break;
    case S390X_FMT_RX:
    case S390X_FMT_RXY:
      r1=S390XPrsReg(cc,o->is_fp);
      S390XExpectComma(cc);
      am=CAlloc(sizeof(CS390XAddrMode));
      S390XPrsMem(cc,am,TRUE);
      r2=am->idx_reg;
      r3=am->base_reg;
      imm=am->value;
      break;
    case S390X_FMT_RSY:
      r1=S390XPrsReg(cc,FALSE);
      S390XExpectComma(cc);
      r2=S390XPrsReg(cc,FALSE);
      S390XExpectComma(cc);
      am=CAlloc(sizeof(CS390XAddrMode));
      S390XPrsMem(cc,am,FALSE);
      r3=am->base_reg;
      imm=am->value;
      break;
  }
  w=S390XEncInst(o,r1,r2,r3,imm);
  if (sz==2)
    S390XEmit16(blob,w);
  else if (sz==4)
    S390XEmit32(blob,w);
  else
    S390XEmit48(blob,w);
  if (am) {
    if (!am->resolved || is_rel)
      S390XAddPatch(blob,o,am,r1,r2,r3,addr,sz,is_rel);
    else
      Free(am);
  }
  return sz;
}

U0 S390XResolvePatches(CCmpCtrl *cc,CQue *patches) {
  CS390XPatch *patch;
  I64 i;
  CAsmUndefHash *tab,*cur;
  CHashExport *exp;
  CCodeMisc *cm;
  patch=patches->next;
  while (patch!=patches) {
    if (!patch->imm) goto nxt;
    if (!patch->imm->machine_code) goto nxt;
    if (tab=patch->imm->local_asm_undef_hash) {
    } else {
      tab=patch->imm->glbl_asm_undef_hash;
    }
    if (!tab) goto nxt;
    cur=tab;
    while (cur) {
      if (cc->coc.coc_next_misc) {
        for (cm=cc->coc.coc_next_misc;cm!=&cc->coc.coc_next_misc;cm=cm->next) {
          if (cm->addr2!=INVALID_PTR &&
              cm->type==CMT_GOTO_LABEL && cm->str &&
              !StrCmp(cm->str,cur->hash->str)) {
            exp=CAlloc(sizeof(CHashExport));
            exp->type=HTT_EXPORT_SYS_SYM|HTF_RESOLVE;
            exp->str=StrNew(cm->str);
            exp->val=cm->addr2;
            HashAdd(exp,Fs->hash_table);
            SysSymImportsResolve(cur->hash->str,0);
            HashRemDel(exp,Fs->hash_table);
            goto resolved;
          }
        }
      }
      if (cc->htc.fun) {
        i=StrLen(cc->htc.fun->str);
        if (!StrNCmp(cur->hash->str,cc->htc.fun->str,i)) {
          if (cur->hash->str[i]=='.' &&
              MemberFind(cur->hash->str+i+1,cc->htc.fun)) {
            exp=CAlloc(sizeof(CHashExport));
            exp->type=HTT_EXPORT_SYS_SYM|HTF_RESOLVE;
            exp->str=StrNew(cur->hash->str);
            exp->val=-MemberFind(cur->hash->str+i+1,cc->htc.fun)->offset;
            HashAdd(exp,Fs->hash_table);
            SysSymImportsResolve(cur->hash->str,0);
            HashRemDel(exp,Fs->hash_table);
            goto resolved;
          }
        }
      }
      SysSymImportsResolve(cur->hash->str,0);
resolved:
      cur=cur->next;
    }
    patch->imm->value=(*patch->imm->machine_code)();
    Free(patch->imm->machine_code);
    patch->imm->machine_code=NULL;
    LinkedLstDel(tab);
nxt:
    patch=patch->next;
  }
}

U0 JITFixupAiwniosAOTBlob(CCmpCtrl *cc,CAiwniosAOTBlob *blob,U8 *buf) {
  CS390XToFill *to_fill=blob->to_fill,*tmp_to_fill;
  CS390XPatch *patch,*next_patch;
  I64 val;
  U64 w;
  tmp_to_fill=to_fill->next;
  while (tmp_to_fill!=to_fill) {
    tmp_to_fill->h->type&=~HTF_UNRESOLVED;
    tmp_to_fill->h->type|=HTF_RESOLVE;
    tmp_to_fill->h->val+=buf;
    tmp_to_fill=tmp_to_fill->next;
  }
  S390XResolvePatches(cc,blob->asm_patches);
  patch=blob->asm_patches->next;
  if (cc->flags&CCF_AOT_COMPILE) {
    if (patch!=blob->asm_patches)
      LexExcept(cc,"AOT assembler not implemented yet for relocs");
    return;
  }
  while (patch!=blob->asm_patches) {
    next_patch=patch->next;
    if (patch->imm) {
      val=patch->imm->value;
      if (patch->is_rel)
        val-=ToI64(&buf[patch->addr]);
      if (patch->opc) {
        w=S390XEncInst(patch->opc,patch->r1,patch->r2,patch->r3,val);
        S390XStoreBE(&buf[patch->addr],w,patch->sz);
      } else {
        S390XStoreBE(&buf[patch->addr],val,patch->sz);
      }
      Free(patch->imm);
      patch->imm=NULL;
    }
    patch=next_patch;
  }
  tmp_to_fill=to_fill->next;
  while (tmp_to_fill!=to_fill) {
    if (!(tmp_to_fill->h->type&HTF_EXPORT))
      HashRemDel(tmp_to_fill->h,Fs->hash_table);
    tmp_to_fill=tmp_to_fill->next;
  }
}

U0 AiwniosAOTBlobDel(CAiwniosAOTBlob *b) {
  QueDel(b->asm_patches);
  QueDel(b->to_fill);
  Free(b->asm_patches);
  Free(b->to_fill);
  Free(b->data);
  Free(b);
}

CAiwniosAOTBlob *PrsAsmBlk(CCmpCtrl *cc,I64 flags=0) {
  Bool one_ins=FALSE;
  if (flags&CMPF_ONE_ASM_INS) {
    one_ins=TRUE;
    goto enter0;
  }
  if (cc->token==TK_IDENT && cc->hash_entry && !StrCmp(cc->hash_entry->str,"asm")) {
    if (Lex(cc)!='{')
      LexExcept(cc,"Expected a '{' at");
    Lex(cc);
    goto enter0;
  } else if (cc->token==TK_IDENT) {
    one_ins=TRUE;
    if (cc->hash_entry && (cc->hash_entry->type&HTT_OPCODE))
      goto enter0;
  }
  return NULL;
enter0:
  CAiwniosAOTBlob *ret_blob;
  CQue *asm_patches=MAlloc(sizeof(CQue)),*to_fill=MAlloc(sizeof(CQue));
  I64 sz,tmp,idx;
  U8 *buf=MAlloc(64),dummy[STR_LEN],*fbuf,zb[8];
  CHashExport *exp;
  CS390XToFill *tmp_to_fill;
  CS390XAddrMode *tmp_mode;
  QueInit(asm_patches);
  QueInit(to_fill);
  ret_blob=CAlloc(sizeof(CAiwniosAOTBlob));
  ret_blob->to_fill=to_fill;
  ret_blob->asm_patches=asm_patches;
  ret_blob->len=0;
  ret_blob->data=buf;
  MemSet(zb,0,8);
enter:
  if (S390XAsmOpcode(cc,ret_blob)>=0) {
  } else if (cc->token==TK_IDENT && cc->hash_entry &&
             (cc->hash_entry->type&(HTT_ASM_KEYWORD|HTT_KEYWORD))) {
    if (!StrCmp(cc->hash_entry->str,"IMPORT")) {
      Lex(cc);
    } else if (!StrCmp(cc->hash_entry->str,"BINFILE")) {
      if (Lex(cc)!=TK_STR)
        LexExcept(cc,"Expected a filename.");
      if (!FileFind(cc->cur_str))
        LexExcept(cc,"File not found");
      fbuf=FileRead(cc->cur_str,&sz);
      S390XAddBytes(&ret_blob->data,&ret_blob->len,sz,fbuf);
      Free(fbuf);
      Lex(cc);
    } else if (!StrCmp(cc->hash_entry->str,"DU8")) {
      sz=1;
duxx:
      Lex(cc);
      while (TRUE) {
        if (cc->token==TK_STR) {
          idx=0;
          while (tmp=cc->cur_str[idx++]) {
            S390XStoreBE(zb,tmp,sz);
            S390XAddBytes(&ret_blob->data,&ret_blob->len,sz,zb);
          }
          Lex(cc);
        } else {
          tmp_mode=CAlloc(sizeof(CS390XAddrMode));
          S390XPrsImm(cc,tmp_mode);
          if (tmp_mode->resolved) {
            S390XStoreBE(zb,tmp_mode->value,sz);
            S390XAddBytes(&ret_blob->data,&ret_blob->len,sz,zb);
            Free(tmp_mode);
          } else {
            S390XAddPatch(ret_blob,NULL,tmp_mode,0,0,0,ret_blob->len,sz,FALSE);
            MemSet(zb,0,8);
            S390XAddBytes(&ret_blob->data,&ret_blob->len,sz,zb);
          }
        }
        if (cc->token==',') {
          Lex(cc);
        } else if (cc->token==';') {
          Lex(cc);
          break;
        } else {
          LexExcept(cc,"Expected a ',' or ';'.");
        }
      }
    } else if (!StrCmp(cc->hash_entry->str,"DU16")) {
      sz=2;
      goto duxx;
    } else if (!StrCmp(cc->hash_entry->str,"DU32")) {
      sz=4;
      goto duxx;
    } else if (!StrCmp(cc->hash_entry->str,"DU64")) {
      sz=8;
      goto duxx;
    }
  } else if (cc->token==TK_IDENT) {
    StrCpy(dummy,cc->cur_str);
    switch (Lex(cc)) {
      start:
        exp=CAlloc(sizeof(CHashExport));
        HashSrcFileSet(cc,exp);
        exp->type=HTT_EXPORT_SYS_SYM;
        exp->val=ret_blob->len;
        exp->str=StrNew(dummy);
        tmp_to_fill=CAlloc(sizeof(CS390XToFill));
        tmp_to_fill->h=exp;
        QueIns(tmp_to_fill,to_fill);
        case ':':
          break;
        case TK_DBL_COLON:
          exp->type|=HTF_EXPORT;
          break;
        default:
          LexExcept(cc,"Expected a ':'");
      end:;
        Lex(cc);
        if (StrNCmp("@@",dummy,2)) {
          cc->asm_local_scope++;
        } else {
          tmp=exp->str;
          exp->str=MStrPrint("%d.%s",cc->asm_local_scope,tmp);
          Free(tmp);
        }
        HashAdd(exp,cc->htc.glbl_hash_table);
    }
  } else if (cc->token==';') {
    Lex(cc);
  } else {
    QueDel(to_fill);
    Free(buf);
    LexExcept(cc,"Expected a '}' at ");
  }
  if (!one_ins) {
    if (cc->token!='}')
      goto enter;
    if (Lex(cc)!=';') {
      Lex(cc);
      QueDel(to_fill);
      Free(buf);
      LexExcept(cc,"Expected a ';'.");
    }
  }
  return ret_blob;
}

U0 S390XRegOpc(U8 *name,U32 op1,U32 op2,U32 fmt,U32 mask=0,Bool is_fp=FALSE) {
  CS390XOpc *o=CAlloc(sizeof(CS390XOpc));
  o->type=HTT_OPCODE;
  o->str=StrNew(name);
  o->op1=op1;
  o->op2=op2;
  o->fmt=fmt;
  o->mask=mask;
  o->is_fp=is_fp;
  HashAdd(o,cmp.asm_hash);
}

U0 S390XAsmInit() {
  // 2-byte RR / I instructions
  S390XRegOpc("BR",    0x07,0,S390X_FMT_BR,15);
  S390XRegOpc("BCR",   0x07,0,S390X_FMT_BCR);
  S390XRegOpc("NOPR",  0x07,0,S390X_FMT_NOPR,0);
  S390XRegOpc("PAUSE", 0x07,0,S390X_FMT_NOP,0);
  S390XRegOpc("LR",    0x18,0,S390X_FMT_RR);
  S390XRegOpc("BASR",  0x0D,0,S390X_FMT_RR);
  S390XRegOpc("SVC",   0x0A,0,S390X_FMT_SVC);
  S390XRegOpc("LDR",   0x28,0,S390X_FMT_RR,0,TRUE);

  // 4-byte RRE / RRF instructions
  S390XRegOpc("LGR",   0xB904,0,S390X_FMT_RRE);
  S390XRegOpc("AGR",   0xB908,0,S390X_FMT_RRE);
  S390XRegOpc("SGR",   0xB909,0,S390X_FMT_RRE);
  S390XRegOpc("MSGR",  0xB90C,0,S390X_FMT_RRE);
  S390XRegOpc("MGRK",  0xB9EC,0,S390X_FMT_RRF);
  S390XRegOpc("NGR",   0xB980,0,S390X_FMT_RRE);
  S390XRegOpc("OGR",   0xB981,0,S390X_FMT_RRE);
  S390XRegOpc("XGR",   0xB982,0,S390X_FMT_RRE);
  S390XRegOpc("CGR",   0xB920,0,S390X_FMT_RRE);
  S390XRegOpc("CLGR",  0xB921,0,S390X_FMT_RRE);
  S390XRegOpc("LTGR",  0xB902,0,S390X_FMT_RRE);
  S390XRegOpc("LCGR",  0xB903,0,S390X_FMT_RRE);
  S390XRegOpc("DSGR",  0xB90D,0,S390X_FMT_RRE);
  S390XRegOpc("DLGR",  0xB987,0,S390X_FMT_RRE);
  S390XRegOpc("ADBR",  0xB31A,0,S390X_FMT_RRE,0,TRUE);
  S390XRegOpc("SDBR",  0xB31B,0,S390X_FMT_RRE,0,TRUE);
  S390XRegOpc("MDBR",  0xB31C,0,S390X_FMT_RRE,0,TRUE);
  S390XRegOpc("DDBR",  0xB31D,0,S390X_FMT_RRE,0,TRUE);
  S390XRegOpc("CDBR",  0xB319,0,S390X_FMT_RRE,0,TRUE);

  // 4-byte RI / RX instructions
  S390XRegOpc("LHI",   0xA7,0x8,S390X_FMT_RI);
  S390XRegOpc("LGHI",  0xA7,0x9,S390X_FMT_RI);
  S390XRegOpc("AHI",   0xA7,0xA,S390X_FMT_RI);
  S390XRegOpc("AGHI",  0xA7,0xB,S390X_FMT_RI);
  S390XRegOpc("BRC",   0xA7,0x4,S390X_FMT_BRC);
  S390XRegOpc("LA",    0x41,0,S390X_FMT_RX);
  S390XRegOpc("L",     0x58,0,S390X_FMT_RX);
  S390XRegOpc("ST",    0x50,0,S390X_FMT_RX);
  S390XRegOpc("LD",    0x68,0,S390X_FMT_RX,0,TRUE);
  S390XRegOpc("STD",   0x60,0,S390X_FMT_RX,0,TRUE);

  // 6-byte RXY / RSY instructions
  S390XRegOpc("LG",    0xE3,0x04,S390X_FMT_RXY);
  S390XRegOpc("STG",   0xE3,0x24,S390X_FMT_RXY);
  S390XRegOpc("LAY",   0xE3,0x71,S390X_FMT_RXY);
  S390XRegOpc("LGF",   0xE3,0x14,S390X_FMT_RXY);
  S390XRegOpc("LLGF",  0xE3,0x16,S390X_FMT_RXY);
  S390XRegOpc("LDY",   0xED,0x65,S390X_FMT_RXY,0,TRUE);
  S390XRegOpc("STDY",  0xED,0x67,S390X_FMT_RXY,0,TRUE);
  S390XRegOpc("SLLG",  0xEB,0x0D,S390X_FMT_RSY);
  S390XRegOpc("SRLG",  0xEB,0x0C,S390X_FMT_RSY);
  S390XRegOpc("SRAG",  0xEB,0x0A,S390X_FMT_RSY);
  S390XRegOpc("STMG",  0xEB,0x24,S390X_FMT_RSY);
  S390XRegOpc("LMG",   0xEB,0x04,S390X_FMT_RSY);

  // 6-byte RIL instructions & relative branch mnemonics
  S390XRegOpc("LARL",  0xC0,0x0,S390X_FMT_RIL_R);
  S390XRegOpc("LGFI",  0xC0,0x1,S390X_FMT_RIL_I);
  S390XRegOpc("BRCL",  0xC0,0x4,S390X_FMT_BRCL);
  S390XRegOpc("BRASL", 0xC0,0x5,S390X_FMT_RIL_R);
  S390XRegOpc("IIHF",  0xC0,0x8,S390X_FMT_RIL_I);
  S390XRegOpc("IILF",  0xC0,0x9,S390X_FMT_RIL_I);
  S390XRegOpc("J",     0xC0,0x4,S390X_FMT_JREL,15);
  S390XRegOpc("JG",    0xC0,0x4,S390X_FMT_JREL,15);
  S390XRegOpc("JE",    0xC0,0x4,S390X_FMT_JREL,8);
  S390XRegOpc("JNE",   0xC0,0x4,S390X_FMT_JREL,6);
  S390XRegOpc("JL",    0xC0,0x4,S390X_FMT_JREL,4);
  S390XRegOpc("JLE",   0xC0,0x4,S390X_FMT_JREL,12);
  S390XRegOpc("JH",    0xC0,0x4,S390X_FMT_JREL,2);
  S390XRegOpc("JHE",   0xC0,0x4,S390X_FMT_JREL,10);
}

S390XAsmInit;
