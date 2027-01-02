// One wide instruction per {...}. AIR validates packet layout and returns
// exactly 64 words (vendor/air/src/e2k_decode.h); names, labels and display
// belong here, in the task whose symbols the user is inspecting.
class CE2kAl {
  U8 *mnemonic;
  I64 attr,dst,src1,src2,value,pred,raw;
};

class CE2kPacket {
  I64 hs,ss,cs0,cs1,wd,nops,ipd,channels,flags,prep,ct,cond,delta,bn,wbs,ales;
  CE2kAl al[6];
};

#define E2KD_WD       1
#define E2KD_BN       2
#define E2KD_DISP     4
#define E2KD_SDISP    8
#define E2KD_RETURN   16
#define E2KD_CT       64
#define E2KD_CALL     128
#define E2KD_IBRANCH  256
#define E2KD_MAS      512
#define E2KD_SS       1024
#define E2KD_UNKNOWN  2048
#define E2KD_PREF     4096
#define E2KD_LDISP    8192
#define E2KD_WAIT     16384
#define E2KD_PLS      32768
#define E2KD_APB      65536
#define E2KD_BAP      131072
#define E2KD_MOVA     262144

#define E2KA_LOAD     1
#define E2KA_STORE    2
#define E2KA_UNARY    8
#define E2KA_EXT      16
#define E2KA_CMP      32
#define E2KA_MERGE    64
#define E2KA_SM       128
#define E2KA_CTPR     256
#define E2KA_IP       512
#define E2KA_DST_QP   0x20000
#define E2KA_SRC1_D   0x40000
#define E2KA_SRC2_D   0x80000
#define E2KA_DST_D    0x100000
#define E2KA_SRC2_QP  0x200000
#define E2KA_SRC1_QP  0x400000

// Only intern addresses actually present in this listing. Never dereference
// a literal, or label an integer after the nearest *unrelated* export.
class CE2kRef {
  CE2kRef *next;
  U8 *addr,*name;
  Bool slot,local;
};

class CE2kListing {
  CDoc *doc;
  U8 *start,*end,*name,*base,*marks;
  CE2kRef **refs;
};

CE2kRef *E2kRefFind(CE2kListing *ls,U8 *addr,Bool insert=FALSE)
{
  I64 i=((addr(I64)>>3)^(addr(I64)>>12))&255;
  CE2kRef *r=ls->refs[i];
  while (r && r->addr!=addr)
    r=r->next;
  if (!r && insert) {
    r=CAlloc(sizeof(CE2kRef));
    r->addr=addr;
    r->next=ls->refs[i];
    ls->refs[i]=r;
  }
  return r;
}

U0 E2kBindRef(CE2kListing *ls,U8 *addr,U8 *name,Bool slot=FALSE)
{
  CE2kRef *r;
  if (addr && (r=E2kRefFind(ls,addr)) && !r->name) {
    r->name=name;
    r->slot=slot;
  }
}

// Import records outlive their resolved CHashImport. A slot identifies the
// *name* used by this module even if another task has rebound that name.
U0 E2kModuleRefs(CE2kListing *ls,CHashGeneric *mod)
{
  CBinFile *header=mod->user_data0;
  U8 *base,*src,*end,*name,*last=NULL;
  I64 kind,site;
  if (mod->user_data2!='E2K' || !header || mod->user_data1<sizeof(CBinFile))
    return;
  base=header(U8 *)+sizeof(CBinFile);
  end=header(U8 *)+mod->user_data1;
  if (ls->start<base || ls->start>=end || header->bin_signature!='E2K' ||
      header->patch_table_offset<sizeof(CBinFile) ||
      header->patch_table_offset>=mod->user_data1)
    return;
  src=header(U8 *)+header->patch_table_offset;
  while ((kind=E2kNextPatch(&src,end,&site,&name))>0) {
    if (kind>=IET_REL_I0 && kind<=IET_REL_RISCV) {
      if (*name)
        last=name;
      if (last && kind==IET_IMM_I64 && site+8<=header->patch_table_offset-sizeof(CBinFile))
        E2kBindRef(ls,base+site,last,TRUE);
    } else
      last=NULL;
  }
}

U0 E2kResolve(CE2kListing *ls)
{
  CHashTable *h;
  CHash *sym;
  CHashFun *fun;
  CHashGlblVar *glbl;
  CE2kRef *r;
  I64 i,len;
  for (h=Fs->hash_table;h;h=h->next)
    for (i=0;i<=h->mask;i++)
      for (sym=h->body[i];sym;sym=sym->next)
        if (sym->str && !(sym->type&HTF_UNRESOLVED)) {
          if (sym->type&HTT_FUN) {
            fun=sym;
            if (!Bt(&fun->flags,Ff_INTERNAL)) {
              E2kBindRef(ls,fun->exe_addr,sym->str);
              E2kBindRef(ls,&fun->exe_addr,sym->str,TRUE);
            }
          } else if (sym->type&HTT_MODULE)
            E2kModuleRefs(ls,sym);
          else if (sym->type&HTT_EXPORT_SYS_SYM)
            E2kBindRef(ls,sym(CHashExport *)->val,sym->str);
          else if (sym->type&HTT_GLBL_VAR) {
            glbl=sym;
            E2kBindRef(ls,glbl->data_addr,sym->str);
            E2kBindRef(ls,&glbl->data_addr,sym->str,TRUE);
          }
        }
  for (i=0;i<256;i++)
    for (r=ls->refs[i];r;r=r->next)
      if (!r->name) {
        if (r->name=AiwnE2kSlotName(r->addr))
          r->slot=TRUE;
        else
          r->name=AiwnE2kNativeName(r->addr,&len);
      }
}

#define E2KM_PACKET  1
#define E2KM_LABEL   2
// A displacement can point backwards. Mark its destination now and check
// for a real packet start only after the whole text span has been walked.
U0 E2kTarget(CE2kListing *ls,U8 *addr)
{
  I64 off=addr-ls->start;
  if (addr>=ls->start && addr<ls->end && !(off&7))
    ls->marks[off>>3]|=E2KM_LABEL;
  else
    E2kRefFind(ls,addr,TRUE);
}

Bool E2kLabel(CE2kListing *ls,U8 *addr)
{
  I64 off=addr-ls->start;
  return addr>=ls->start && addr<ls->end && !(off&7) &&
        ls->marks[off>>3]==(E2KM_PACKET|E2KM_LABEL);
}

// Local names are per function. Even a well-formed record cannot turn
// an aligned literal inside a wide instruction into a branch target.
U0 E2kSourceLabels(CE2kListing *ls,U8 *labels,I64 len)
{
  U8 *name,*addr;
  CE2kRef *r;
  I64 i=0,off;
  while (labels && i+6<=len) {
    off=labels[i](U32);
    i+=4;
    name=labels+i;
    while (i<len && labels[i])
      i++;
    if (i>=len || !*name)
      return;
    i++;
    if (!(off&7) && off<ls->end-ls->start && (ls->marks[off>>3]&E2KM_PACKET)) {
      addr=ls->start+off;
      ls->marks[off>>3]|=E2KM_LABEL;
      r=E2kRefFind(ls,addr,TRUE);
      r->local=TRUE;
      r->name=name;
    }
  }
}

U0 E2kAddress(CE2kListing *ls,U8 *addr)
{
  CE2kRef *r;
  if (E2kLabel(ls,addr)) {
    DocPrint(ls->doc,".L%04X",addr-ls->base);
    if ((r=E2kRefFind(ls,addr)) && r->local)
      DocPrint(ls->doc," <%s::%s>",ls->name,r->name);
    else if (ls->name)
      DocPrint(ls->doc," <%s+0x%X>",ls->name,addr-ls->base);
  } else {
    DocPrint(ls->doc,"0x%X",addr);
    if ((r=E2kRefFind(ls,addr)) && r->name) {
      if (r->slot)
        DocPrint(ls->doc," <%s@slot>",r->name);
      else
        DocPrint(ls->doc," <%s>",r->name);
    }
  }
}

U0 E2kReg(CDoc *doc,I64 r,I64 width)
{
  U8 *prefix="";
  if (width&(E2KA_DST_QP|E2KA_SRC2_QP|E2KA_SRC1_QP))
    prefix="qp";
  else if (width)
    prefix="d";
  if (r<0x80)
    DocPrint(doc,"%%%sb[%d]",prefix,r);
  else if (r<0xC0)
    DocPrint(doc,"%%%sr%d",prefix,r-0x80);
  else if (r>=0xE0)
    DocPrint(doc,"%%%sg%d",prefix,r-0xE0);
  else {
    // These are destinations. The same bytes denote immediate sources.
    switch (r) {
      case 0xC3: DocPrint(doc,"%%lsr1"); break;
      case 0xCD: DocPrint(doc,"%%tst"); break;
      case 0xCE: DocPrint(doc,"%%tc"); break;
      case 0xCF: DocPrint(doc,"%%tcd"); break;
      case 0xDE: DocPrint(doc,"%%empty.lo"); break;
      case 0xDF: DocPrint(doc,"%%empty.hi"); break;
      default: DocPrint(doc,"<reg=0x%X>",r);
    }
  }
}

U0 E2kCondition(CDoc *doc,I64 cond,Bool merge=FALSE)
{
  if (!cond || cond==0x20)
    return;
  if (merge)
    DocPrint(doc,", ");
  else
    DocPrint(doc," ? ");
  if (cond>=0x40 && cond<0x60)
    DocPrint(doc,"%%pred%d",cond&31);
  else if (cond>=0x60 && cond<0x80)
    DocPrint(doc,"~%%pred%d",cond&31);
  else if (cond==0x80)
    DocPrint(doc,"%%LOOP_END");
  else if (cond==0xA0)
    DocPrint(doc,"%%NOT_LOOP_END");
  else if (cond==0x100)
    DocPrint(doc,"%%MLOCK");
  else if (cond>=0x120 && cond<0x128) {
    I64 ci=(cond>>1)&3, ch=ci+(ci>=2);
    DocPrint(doc,"%%MLOCK || %s%%cmp%d",(cond&1)?"~":"",ch);
  } else
    DocPrint(doc,"<cond=0x%X>",cond);
}

U0 E2kSource2(CE2kListing *ls,CE2kAl *a)
{
  I64 x=a->src2;
  if (x<0xC0 || x>=0xE0)
    E2kReg(ls->doc,x,a->attr&(E2KA_SRC2_D|E2KA_SRC2_QP));
  else if (x<0xD0)
    DocPrint(ls->doc,"0x%X",a->value);
  else if (x<0xD8) {
    if (x&4)
      DocPrint(ls->doc,"_f16s,_lts%dhi 0x%04X",x&3,a->value&0xFFFF);
    else
      DocPrint(ls->doc,"_f16s,_lts%dlo 0x%04X",x&3,a->value&0xFFFF);
  } else {
    if (x<0xDC)
      DocPrint(ls->doc,"_f32s,_lts%d ",x&3);
    else
      DocPrint(ls->doc,"_f64,_lts%d ",x&3);
    E2kAddress(ls,a->value);
  }
}

U0 E2kAlPrint(CE2kListing *ls,I64 ch,CE2kAl *a)
{
  CDoc *doc=ls->doc;
  I64 f=a->attr,mas=(f>>10)&127;
  if (!a->mnemonic)
    DocPrint(doc,"    .word 0x%08X ; ALS%d",a->raw,ch);
  else {
    DocPrint(doc,"    %s,%d",a->mnemonic,ch);
    if (f&E2KA_SM)
      DocPrint(doc,",sm");
    DocPrint(doc," ");
    if (f&E2KA_STORE) {
      E2kReg(doc,a->dst,f&(E2KA_DST_D|E2KA_DST_QP));
      DocPrint(doc,", ");
    }
    if (f&(E2KA_LOAD|E2KA_STORE))
      DocPrint(doc,"[");
    if (f&E2KA_IP)
      DocPrint(doc,"%%ip");
    else {
      if (!(f&E2KA_UNARY)) {
        if (a->src1>=0xC0 && a->src1<0xE0)
          DocPrint(doc,"0x%X",a->src1-0xC0);
        else
          E2kReg(doc,a->src1,f&(E2KA_SRC1_D|E2KA_SRC1_QP));
        if (f&(E2KA_LOAD|E2KA_STORE))
          DocPrint(doc," + ");
        else
          DocPrint(doc,", ");
      }
      E2kSource2(ls,a);
    }
    if (f&(E2KA_LOAD|E2KA_STORE))
      DocPrint(doc,"]");
    if (mas)
      DocPrint(doc,", mas=0x%X",mas);
    if (!(f&E2KA_STORE)) {
      DocPrint(doc,", ");
      if (f&E2KA_CMP)
        DocPrint(doc,"%%pred%d",a->dst);
      else if (f&E2KA_CTPR)
        DocPrint(doc,"%%ctpr%d",a->dst);
      else
        E2kReg(doc,a->dst,f&(E2KA_DST_D|E2KA_DST_QP));
    }
    E2kCondition(doc,a->pred,ToBool(f&E2KA_MERGE));
    DocPrint(doc," ; ALS%d=%08X",ch,a->raw);
  }
  if (f&E2KA_EXT)
    DocPrint(doc," ALES%d=%04X",ch,(f>>32)&0xFFFF);
  DocPrint(doc,"\n");
}

U0 E2kPrintPacket(CE2kListing *ls,CE2kPacket *p,U8 *pc,I64 n)
{
  CDoc *doc=ls->doc;
  I64 ch,f=p->flags;
  CE2kRef *r;
  if (E2kLabel(ls,pc)) {
    if ((r=E2kRefFind(ls,pc)) && r->local)
      DocPrint(doc,"%s:\n",r->name);
    DocPrint(doc,".L%04X:\n",pc-ls->base);
  }
  if (f&E2KD_APB) {
    DocPrint(doc,"  +0x%04X 0x%X { ; 16 bytes APB program\n",pc-ls->base,pc);
    DocPrint(doc,"    fapb ct=%d, fmt=%d, mrng=%d, d=%d, incr=%d, ind=%d, asz=%d, abs=%d, disp=0x%X\n",
             (p->hs>>31)&1,(p->hs>>25)&7,(p->hs>>20)&31,(p->hs>>15)&31,
             (p->hs>>12)&7,(p->hs>>8)&15,(p->hs>>5)&7,p->hs&31,p->cs0);
    if (p->cs1)
      DocPrint(doc,"    fapb dpl=%d, fmt=%d, mrng=%d, d=%d, incr=%d, ind=%d, asz=%d, abs=%d, disp=0x%X\n",
               (p->cs1>>31)&1,(p->cs1>>25)&7,(p->cs1>>20)&31,(p->cs1>>15)&31,
               (p->cs1>>12)&7,(p->cs1>>8)&15,(p->cs1>>5)&7,p->cs1&31,p->wd);
    DocPrint(doc,"  }\n");
    return;
  }
  DocPrint(doc,"  +0x%04X 0x%X { ; %d bytes HS=%08X ALS=%02X",
           pc-ls->base,pc,n,p->hs,p->channels);
  if (p->hs&0x400)
    DocPrint(doc," loop_mode");
  if (p->hs&0x2000)
    DocPrint(doc," set_mark");
  if (p->ales)
    DocPrint(doc," ALES=%02X",p->ales);
  if (f&E2KD_SS)
    DocPrint(doc," SS=%08X",p->ss);
  if (p->hs&0x4000)
    DocPrint(doc," CS0=%08X",p->cs0);
  if (p->hs&0x8000)
    DocPrint(doc," CS1=%08X",p->cs1);
  if (p->hs&0xF0000)
    DocPrint(doc," CDS=%d PLS=%d",(p->hs>>16)&3,(p->hs>>18)&3);
  DocPrint(doc,"\n");
  if (p->nops)
    DocPrint(doc,"    nop %d\n",p->nops);
  else if (!(p->hs&~0x70))
    DocPrint(doc,"    nop\n");
  if (f&E2KD_SS) {
    DocPrint(doc,"    ipd %d\n",p->ipd);
    if (f&E2KD_BAP)
      DocPrint(doc,"    bap\n");
    if (p->ss&0x30000)
      DocPrint(doc,"    alc alcf=%d, alct=%d\n",(p->ss>>17)&1,(p->ss>>16)&1);
    if (f&E2KD_MOVA)
      DocPrint(doc,"    mova mask=0x%X\n",(p->ss>>12)&15);
  }
  if (f&E2KD_WD)
    DocPrint(doc,"    setwd wsz=%d, nfx=%d, dbl=%d\n",
             (p->wd>>5)&127,(p->wd>>4)&1,(p->wd>>3)&1);
  if (f&E2KD_BN)
    DocPrint(doc,"    setbn rbs=%d, rsz=%d, rcur=%d\n",
             p->bn&63,(p->bn>>6)&63,(p->bn>>12)&63);
  if (f&E2KD_WAIT)
    DocPrint(doc,"    wait 0x%X\n",p->cs1&0xFFFFFFF);
  if (f&(E2KD_DISP|E2KD_LDISP)) {
    if (f&E2KD_LDISP)
      DocPrint(doc,"    ldisp %%ctpr%d, ",p->prep);
    else
      DocPrint(doc,"    disp %%ctpr%d, ",p->prep);
    E2kAddress(ls,pc+p->delta);
    DocPrint(doc,"\n");
  }
  if (f&E2KD_SDISP)
    DocPrint(doc,"    sdisp %%ctpr%d, 0x%X\n",p->prep,p->delta);
  if (f&E2KD_RETURN)
    DocPrint(doc,"    return %%ctpr3\n");
  if (f&E2KD_PREF) {
    DocPrint(doc,"    pref %%ipr%d, disp=0x%X, ipd=%d ; ",
             p->cs0&7,(p->cs0>>4)&0xFFFFFF,(p->cs0>>3)&1);
    E2kAddress(ls,(pc(I64)&~127)+p->delta);
    DocPrint(doc,"\n");
  }
  for (ch=0;ch<6;ch++)
    if (p->channels&(1<<ch))
      E2kAlPrint(ls,ch,&p->al[ch]);
  if (f&E2KD_PLS) {
    I64 cds=(p->hs>>16)&3;
    U32 pls0=pc[n-4*(cds+1)](U32);
    I64 p0=(pls0>>24)&31,p1=(pls0>>16)&31,pd=pls0&31;
    I64 n0=(pls0>>13)&1,n1=(pls0>>9)&1;
    U8 *op="andp",*s0="",*s1="";
    if (((pls0>>14)&3)==1)
      op="landp";
    if (n0)
      s0="~";
    if (n1)
      s1="~";
    DocPrint(doc,"    %s %s%%pred%d, %s%%pred%d, %%pred%d\n",
             op,s0,p0,s1,p1,pd);
  }
  if (f&(E2KD_IBRANCH|E2KD_CT|E2KD_CALL)) {
    if (f&E2KD_IBRANCH) {
      DocPrint(doc,"    ibranch ");
      E2kAddress(ls,pc+p->delta);
    } else if (f&E2KD_CALL)
      DocPrint(doc,"    call %%ctpr%d, wbs=%d",p->ct,p->wbs);
    else
      DocPrint(doc,"    ct %%ctpr%d",p->ct);
    E2kCondition(doc,p->cond);
    DocPrint(doc,"\n");
  }
  if (f&E2KD_UNKNOWN) {
    DocPrint(doc,"    ; unrecognized control, raw");
    for (ch=0;ch<n;ch+=4)
      DocPrint(doc," %08X",pc[ch](U32));
    DocPrint(doc,"\n");
  }
  DocPrint(doc,"  }\n");
}

U0 E2kDumpBundles(CDoc *doc,U8 *start,U8 *end,U8 *name=NULL,U8 *base=NULL,
                   U8 *labels=NULL,I64 label_bytes=0)
{
  CE2kPacket p;
  CE2kListing ls;
  CE2kAl *a;
  U8 *pc,*limit;
  I64 ch,n,i;
  if (!start || end<=start)
    return;
  ls.doc=doc;
  ls.start=start;
  ls.end=end;
  ls.name=name;
  if (!base)
    base=start;
  ls.base=base;
  ls.marks=CAlloc((end-start+7)>>3);
  ls.refs=CAlloc(256*sizeof(CE2kRef *));
  ls.marks[0]=E2KM_LABEL;
  for (pc=start;pc<end;pc+=n) {
    n=AiwnE2kDecode(pc,end-pc,&p);
    if (!n)
      break;
    ls.marks[(pc-start)>>3]|=E2KM_PACKET;
    // DISP/LDISP prepare a destination; only an actual transfer ends
    // this block. A PREF references a cache line, never a branch edge.
    if (p.flags&(E2KD_DISP|E2KD_IBRANCH))
      E2kTarget(&ls,pc+p.delta);
    if (p.flags&E2KD_LDISP)
      E2kRefFind(&ls,pc+p.delta,TRUE);
    if (p.flags&E2KD_PREF)
      E2kRefFind(&ls,(pc(I64)&~127)+p.delta,TRUE);
    if ((p.flags&(E2KD_IBRANCH|E2KD_CALL|E2KD_CT)) && pc+n<end)
      E2kTarget(&ls,pc+n);
    for (ch=0;ch<6;ch++)
      if (p.channels&(1<<ch)) {
        a=&p.al[ch];
        if (a->mnemonic && a->src2>=0xD8 && a->src2<0xE0)
          E2kRefFind(&ls,a->value,TRUE);
      }
  }
  limit=pc;
  if (name && label_bytes)
    E2kSourceLabels(&ls,labels,label_bytes);
  E2kResolve(&ls);
  if (name)
    DocPrint(doc,"%s:\n",name);
  for (pc=start;pc<limit;pc+=n) {
    n=AiwnE2kDecode(pc,limit-pc,&p);
    if (!n)
      break;
    E2kPrintPacket(&ls,&p,pc,n);
  }
  if (pc<end)
    DocPrint(doc,"  +0x%04X ; malformed or truncated packet (%d bytes left)\n",
             pc-base,end-pc);
  for (i=0;i<256;i++)
    LinkedLstDel(ls.refs[i]);
  Free(ls.refs);
  Free(ls.marks);
}

U0 DisasmBuf(CDoc *doc,U8 *bytes,I64 len)
{
  if (bytes && len>0 && bytes+len>bytes)
    E2kDumpBundles(doc,bytes,bytes+len);
}

U8 *DisasOpc(CDoc *doc,U8 *data,U8 *sym_name=NULL,U8 *sym_base=NULL)
{
  // Legacy single-instruction interface: the caller supplies one readable
  // instruction. Uf/Un/DisasmBuf always pass an explicit exclusive bound.
  I64 n;
  if (!data || !IsValidPtr(data) || !IsValidPtr(data+3))
    return NULL;
  n=8*(((*data(U32 *)>>4)&7)+1);
  if (!IsValidPtr(data+n-1))
    return NULL;
  E2kDumpBundles(doc,data,data+n,sym_name,sym_base);
  return data+n;
}

U0 E2kUf(U8 *name)
{
  CHashSrcSym *sym=HashFind(name,Fs->hash_table,HTT_FUN|HTT_EXPORT_SYS_SYM);
  CDbgInfo *dbg;
  U8 *ptr=NULL,*native=NULL,*labels=NULL;
  I64 n=0,label_bytes=0,image_text;
  if (sym && !(sym->type&HTF_UNRESOLVED)) {
    if (sym->type&HTT_FUN) {
      if (!Bt(&sym(CHashFun *)->flags,Ff_INTERNAL)) {
        ptr=sym(CHashFun *)->exe_addr;
        FunRep(name);
      }
    } else
      ptr=sym(CHashExport *)->val;
    if (ptr && (dbg=sym->dbg_info) && dbg->body[0]==ptr &&
        dbg->max_line>=dbg->min_line) {
      n=dbg->body[dbg->max_line+1-dbg->min_line]-ptr;
      labels=dbg->e2k_labels;
      label_bytes=dbg->e2k_label_bytes;
    }
    // HCRT exports are loaded on the C side, even without HCRT2.DBG.Z.
    if (ptr && !labels &&
        (image_text=AiwnE2kTextInfo(name,ptr,&labels,&label_bytes)))
      n=image_text;
    if (ptr && n<=0)
      native=AiwnE2kNativeName(ptr,&n);
  }
  if (ptr) {
    U8 *tcode=NULL;
    I64 tsz=0,tpgo=-1;
    PrintTierTag(CL_TierLookup(ptr,&tcode,&tsz,&tpgo),tpgo);
  }
  if (native)
    DocPrint(DocPut,"; native %s at 0x%X\n",native,ptr);
  if (ptr && n>0 && ptr+n>ptr) {
    if (IsCmdLineMode)
      DocMax;
    E2kDumpBundles(DocPut,ptr,ptr+n,name,ptr,labels,label_bytes);
    DocPrint(DocPut,"Code Size:%04X\n",n);
  } else if (!native)
    DocPrint(DocPut,"; e2k: no text extent for '%s'\n",name);
}
