 //Kanye West is lit

//http://ref.x86asm.net/coder64-abc.html
#define X86_OPCF_MODRM 0b01
#define X86_OPCF_ADD_REG 0b10
#define X86_OPCF_REXW 0b100
#define X86_OPCF_REX 0b1000
// Per-opcode architectural segment-size flags curated in the CSV `mode`
// column (Intel SDM semantics, not derived from operand widths).
#define X86_MODF_NOT64 4  // row invalid in 64-bit mode (e.g. INTO)
#define X86_MODF_OP16  5  // natural operand size 16: needs 0x66 unless USE16
#define X86_MODF_OP32  6  // natural operand size 32: needs 0x66 under USE16

#define X86_OPERAND_R8 1
#define X86_OPERAND_RM8 2
#define X86_OPERAND_R16 3
#define X86_OPERAND_RM16 4
#define X86_OPERAND_R32 5
#define X86_OPERAND_RM32 6
#define X86_OPERAND_R64 7
#define X86_OPERAND_RM64 8
#define X86_OPERAND_IMM16 10
#define X86_OPERAND_IMM32 11
#define X86_OPERAND_IMM64 12
//Upper 8 bits in register is the register number
#define X86_OPERAND_CONST_R8 13
#define X86_OPERAND_CONST_R16 14
#define X86_OPERAND_CONST_R32 15
#define X86_OPERAND_CONST_R64 16
#define X86_OPERAND_RMx 17
#define X86_OPERAND_Rx 18
#define X86_OPERAND_EXT 19
#define X86_OPERAND_CONST_IMM 20
#define X86_OPERAND_IMM8 21
#define X86_OPERAND_IMMx 22
#define X86_OPERAND_CONST_Rx 23
#define X86_OPERAND_RXMM 24
#define X86_OPERAND_RMXMM 25
#define X86_OPERAND_RMXMM128 26
#define X86_OPERAND_RMXMM64 27
#define X86_OPERAND_RMXMM32 28
#define X86_OPERAND_RMM 29
#define X86_OPERAND_RMMM 30
#define X86_OPERAND_REL8 32
#define X86_OPERAND_REL32 33
#define X86_OPERAND_M8 34
#define X86_OPERAND_M16 35
#define X86_OPERAND_M32 36
#define X86_OPERAND_M64 37
#define X86_OPERAND_ST0 38
#define X86_OPERAND_STi 39
#define X86_OPERAND_FRM32 40
#define X86_OPERAND_FRM64 41
#define X86_OPERAND_FR 42
#define X86_OPERAND_Mx 43
#define X86_OPERAND_SREG 44
#define X86_OPERAND_MOFF8 45
#define X86_OPERAND_MOFFx 47
#define X86_OPERAND_RMMM64 48
//TODO,Nroot is not implementeing vector types now.
#define X86_OPERAND_M128 49
#define X86_OPERAND_M80  50 // x87 80-bit memory operand
#define X86_OPERAND_VVVV 51 // VEX.vvvv source register

// Declarative opcode table generated from Src/X64_ops.csv.  Both the
// disassembler here and the assembler in AsmX64.HC consume the same rows.
#include "X64Opcodes.HC"

class CX86Opcode:CHash {
  //-1 for absent
  I16 pf,_0f,po,so;
  I32 flags;
  U8 mode; // X86_MODF_* from CSV `mode` column
//low 8 is type,high 8 is value(what register)
  U16 operands[4];
//private
  CQue asm_hash_que;
//addi reg is used in conjuntion to X86_OPCF_ADD_REG
//It is the added reg to the opcode
  I8 addi_reg,arity,pad[3];
  // VEX encoding: -1 for legacy rows; otherwise the opcode map (1=0F,
  // 2=0F38, 3=0F3A) with pp/W supplied below.  so is reused as the map
  // for the asm_hash[] bucket so VEX rows never collide with legacy ones.
  I8 vex,vex_pp,vex_w;
  U8 *op_disp_name; // canonical mnemonic to print (NULL means ->str)
};

CQue asm_hash[0x10000];
CQue vex_hash[0x800];
CHashReg *AR(U8 *name,I64 idx,I64 rt) {
  CHashReg *r=CAlloc(sizeof CHashReg);
  r->str=StrNew(name);
  r->type=HTT_REG;
  r->reg_num=idx;
  r->reg_type=rt;
  HashAdd(r,cmp.asm_hash);
  return r;
}
CX86Opcode *AO(U8 *name,I64 pf,I64 _0f,I64 po,I64 so,I64 flags,...) {
  I64 idx,op=0,at,idx2;
  CX86Opcode *opc=CAlloc(sizeof CX86Opcode),*opc2,*test;
  opc->type=HTT_OPCODE;
  if(pf!=-1)
    if(!(0<=pf<=U8_MAX))
      throw('UAsmInit');
  if(_0f!=-1)
    if(_0f!=0xf)
      throw('UAsmInit');
  if(po!=-1)
    if(!(0<=po<=U8_MAX))
      throw('UAsmInit');
  if(so!=-1)
    if(!(0<=so<=U8_MAX))
      throw('UAsmInit');
  opc->pf=pf;
  opc->_0f=_0f;
  opc->po=po;
  opc->so=so;
  opc->flags=flags;
  if(so==-1)
    at=po;
  else
    at=po|(so<<8);
  for(idx=0;idx!=argc;) {
    if(idx>argc) {
      throw('UAsmInit');
    }
    if(argv[idx]!=X86_OPERAND_EXT)
      opc->arity++;
    switch(argv[idx]) {
      start:
        opc->operands[op]=argv[idx];
        case X86_OPERAND_CONST_R8:
        case X86_OPERAND_CONST_R16:
        case X86_OPERAND_CONST_R32:
        case X86_OPERAND_CONST_R64:
        case X86_OPERAND_CONST_Rx:
        case X86_OPERAND_CONST_IMM:
        case X86_OPERAND_EXT:
	  opc->operands[op]|=argv[idx+1]<<8;
	  idx+=2;
	  break;
        default:
	  idx++;
      end:
        op++;
    }
  }
//"," seperates aliases 
  name=StrNew(name);
  idx=StrOcc(name,',')+1;
  for(op=0;idx-1!=op;op++)
    *StrLastOcc(name,",")=0;
  for(op=0;idx!=op;op++) {
    test=HashFind(LstSub(op,name),cmp.asm_hash,HTT_OPCODE);
    if(test) {
      if(test->arity!=opc->arity) {
	DbgPrint("ARITYMISSAMATCH:%s\n",LstSub(op,name));
	throw('AsmItrn');
      }
    }
    if(flags&X86_OPCF_ADD_REG) {
      idx2=8;
      while(--idx2>=0) {
        opc2=MAllocIdent(opc);
        opc2->addi_reg=idx2;
        opc2->str=StrNew(LstSub(op,name));
        HashAdd(opc2,cmp.asm_hash);
	//Move the ones without prefixes to the end as prefixes have higher precedence 
        if(pf==-1)
	  QueIns(&opc2->asm_hash_que,asm_hash[at+idx2].last);
        else
	  QueIns(&opc2->asm_hash_que,&asm_hash[at+idx2]);
      }
    } else {
      opc2=MAllocIdent(opc);
      opc2->str=StrNew(LstSub(op,name));
      HashAdd(opc2,cmp.asm_hash);
      //Move the ones without prefixes to the end as prefixes have higher precedence 
      if(pf==-1)
        QueIns(&opc2->asm_hash_que,asm_hash[at].last);
      else
        QueIns(&opc2->asm_hash_que,&asm_hash[at]);
    }
  }
  Free(opc);
  Free(name);
  return opc;
}
// Build the hash/bucket entries from one generated table row.  This is the
// data-driven twin of AO(): the alias splitting, ADD_REG expansion and
// prefix-precedence ordering are identical, so existing lookup behaviour is
// preserved while the table itself is now declarative.
U0 AORow(I64 row) {
  CX86Opcode *opc=CAlloc(sizeof CX86Opcode),*opc2,*test;
  I64 idx,idx2,at,cnt;
  U8 *name;
  I64 pf=x86_op_pf[row],so=x86_op_so[row],vex=x86_op_vex[row];
  I32 flags=x86_op_flags[row];
  opc->type=HTT_OPCODE;
  opc->pf=pf;
  opc->_0f=x86_op_esc[row];
  opc->po=x86_op_po[row];
  opc->so=so;
  opc->flags=flags;
  opc->mode=x86_op_mode[row];
  for(idx=0;idx!=4;idx++)
    opc->operands[idx]=x86_op_ops[row*4+idx];
  opc->vex=vex;
  opc->vex_pp=x86_op_vex_pp[row];
  opc->vex_w=x86_op_vex_w[row];
  opc->op_disp_name=x86_op_op_disp_name[row];
  opc->addi_reg=x86_op_addi[row];
  for(idx=0;idx!=4;idx++)
    if(opc->operands[idx].u8[0]&&opc->operands[idx].u8[0]!=X86_OPERAND_EXT)
      opc->arity++;
//VEX rows live in their own bucket range: po|(map<<8).
  if(vex!=-1)
    at=opc->po|(vex<<8);
  else if(so==-1)
    at=opc->po;
  else
    at=opc->po|(so<<8);
  name=StrNew(x86_op_name[row]);
  idx=StrOcc(name,',')+1;
  for(idx2=0;idx-1!=idx2;idx2++)
    *StrLastOcc(name,",")=0;
  for(idx2=0;idx!=idx2;idx2++) {
    test=HashFind(LstSub(idx2,name),cmp.asm_hash,HTT_OPCODE);
    if(test&&test->arity!=opc->arity) {
      DbgPrint("ARITYMISSAMATCH:%s\n",LstSub(idx2,name));
      throw('AsmItrn');
    }
    cnt=8;
    if(flags&X86_OPCF_ADD_REG) {
      while(--cnt>=0) {
        opc2=MAllocIdent(opc);
        opc2->addi_reg=cnt;
        opc2->str=StrNew(LstSub(idx2,name));
        HashAdd(opc2,cmp.asm_hash);
        if(pf==-1)
          QueIns(&opc2->asm_hash_que,asm_hash[at+cnt].last);
        else
          QueIns(&opc2->asm_hash_que,&asm_hash[at+cnt]);
      }
    } else {
      opc2=MAllocIdent(opc);
      opc2->str=StrNew(LstSub(idx2,name));
      HashAdd(opc2,cmp.asm_hash);
      //VEX/EVEX rows live in vex_hash[] so they never collide with legacy 16-bit opcodes.
      if(vex!=-1)
        QueIns(&opc2->asm_hash_que,vex_hash[opc->po|((vex&7)<<8)].last);
      //Unprefixed forms go last: prefixed forms have higher precedence.
      else if(pf==-1)
        QueIns(&opc2->asm_hash_que,asm_hash[at].last);
      else
        QueIns(&opc2->asm_hash_que,&asm_hash[at]);
    }
  }
  Free(opc);
  Free(name);
}
U0 X86OpcodesInit() {
  I64 row;
  for(row=0;row!=X86_OPCODE_ROWS_CNT;row++)
    AORow(row);
}
//Returns TRUE if just a register,or FALSE if indirect
Bool DecodeSib(U8 *data,I64 rex,I64 *r,I64 *s,I64 *i,I64 *b,I64 *o,I64 *sz=NULL) {
  I64 disp_sz=0,mod=(*data&0b11000000)>>6;
  I64 expanded;
  if(s) *s=-1;
  if(i) *i=-1;
  if(b) *b=-1;
  if(o) *o=0;
  if(r) *r=((*data&0b111000)>>3)|((rex&0b100)<<1);
  switch(mod) {
    case 0b00:
      disp_sz=0;
      if(*data&0b111==0b101) {
        disp_sz=4;
        if(b) *b=REG_RIP;
        data++;
        if(o) *o=data(I32*)[0];
        data+=4;
        if(sz) *sz=5;
        return FALSE;
      }
      if(*data&0b111==0b100) {
        data++;
        goto sib;
      }
      if(b) *b=(*data&0b111)|((rex&1)<<3);
      if(sz) *sz=1;
      return FALSE;
    case 0b01:
      disp_sz=1;
      if(*data&0b111==0b100) {
        data++;
        goto sib;
      }
      if(b) *b=(*data&0b111)|((rex&1)<<3);
      if(sz) *sz=2;
      data++;  
      if(o) *o=data(I8*)[0];
      return FALSE;
    case 0b10:
      disp_sz=4;
      if(*data&0b111==0b100) {
        data++;
        goto sib;
      }
      if(b) *b=(*data&0b111)|((rex&1)<<3);
      if(sz) *sz=5;
      data++;  
      if(o) *o=data(I32*)[0];
      return FALSE;
    case 0b11:
      if(b) *b=(*data&0b111)|((rex&1)<<3);
      if(sz) *sz=1;
      return TRUE;
  }
sib:
  if(s)
    switch((*data>>6)&0b11) {
      case 0: *s=1; break;
      case 1: *s=2; break;
      case 2: *s=4; break;
      case 3: *s=8; break;
    }
  switch(mod) {
    case 0:
      if(*data&0b111000==0b100000) {
        if(*data&0b111==0b101) {
	  if(sz) *sz=6;
	  if(o) *o=(data+1)(I32*)[0];
	  if(s) *s=-1;
	  //if(b) *b=REG_RIP;
	  return FALSE;
	}
        if(sz) *sz=2;
        if(b) *b=(*data&0b111)|((rex&0b1)<<3);      
        return FALSE;
      } else {
        if(*data&0b111==0b101) {
	  if(i) *i=((*data>>3)&0b111)|((rex&0b10)<<2);
	  if(o) *o=(data+1)(I32*)[0];
	  if(sz) *sz=6;
	  return FALSE;
        }
	if(sz) *sz=2;
        if(i) *i=((*data>>3)&0b111)|((rex&0b10)<<2);
        if(b) *b=(*data&0b111)|((rex&0b1)<<3);      
        return FALSE;
      }
    case 1:
	if(*data&0b111000==0b100000) {
	  if(s) *s=-1;
          if(b) *b=(*data&0b111)|((rex&0b1)<<3);
          if(o) *o=data(I8*)[1];
	  if(sz) *sz=3;
  	  return FALSE;  
        }
	if(b) *b=(*data&0b111)|((rex&0b1)<<3);      
        if(i) *i=((*data>>3)&0b111)|((rex&0b10)<<2);
        if(o) *o=data(I8*)[1];
        if(sz) *sz=3;
        return FALSE;
    case 2:
	if(*data&0b111000==0b100000) {
	  if(s) *s=-1;
          if(b) *b=(*data&0b111)|((rex&0b1)<<3);
          if(o) *o=(1+data)(I32*)[0];
          if(sz) *sz=6;
  	  return FALSE;  
        }
        if(b) *b=(*data&0b111)|((rex&0b1)<<3);
        if(i) *i=((*data>>3)&0b111)|((rex&0b10)<<2);
        if(o) *o=(1+data)(I32*)[0];
        if(sz) *sz=6;
        return FALSE;
  }
}
U8 *RegIdx2StrXmm(I64 r) {
  switch(r) {
    case 0: return "XMM0";
    case 1: return "XMM1";
    case 2: return "XMM2";
    case 3: return "XMM3";
    case 4: return "XMM4";
    case 5: return "XMM5";
    case 6: return "XMM6";
    case 7: return "XMM7";
    case 8: return "XMM8";
    case 9: return "XMM9";
    case 10: return "XMM10";
    case 11: return "XMM11";
    case 12: return "XMM12";
    case 13: return "XMM13";
    case 14: return "XMM14";
    case 15: return "XMM15";
    default: throw('Register');
  }
}
U8 *RegIdx2StrMm(I64 r) {
  switch(r) {
    case 0: return "MM0";
    case 1: return "MM1";
    case 2: return "MM2";
    case 3: return "MM3";
    case 4: return "MM4";
    case 5: return "MM5";
    case 6: return "MM6";
    case 7: return "MM7";
    case 8: return "MM8";
    case 9: return "MM9";
    case 10: return "MM10";
    case 11: return "MM11";
    case 12: return "MM12";
    case 13: return "MM13";
    case 14: return "MM14";
    case 15: return "MM15";
    default: throw('Register');
  }
}

U8 *RegIdx2StrX87(I64 r) {
  switch(r) {
    case 0: return "ST0";
    case 1: return "ST1";
    case 2: return "ST2";
    case 3: return "ST3";
    case 4: return "ST4";
    case 5: return "ST5";
    case 6: return "ST6";
    case 7: return "ST7";
    default: throw('Register');
  }
}

U8 *RegIdx2StrSReg(I64 r) {
  switch(r) {
    case 0: return "ES";
    case 1: return "CS";
    case 2: return "SS";
    case 3: return "DS";
    case 4: return "FS";
    case 5: return "GS";
    default: throw('Register');
  }
}


U8 *RegIdx2Str(I64 r,I64 sz=8,Bool rex=FALSE) {
  if(r==REG_RIP)
    return "rip";
  switch((sz<<4)|r) {
    case 0x10: return "al";
    case 0x20: return "ax";
    case 0x40: return "eax";
    case 0x80: return "rax";
    case 0x11: return "cl";
    case 0x21: return "cx";
    case 0x41: return "ecx";
    case 0x81: return "rcx";
    case 0x12: return "dl";
    case 0x22: return "dx";
    case 0x42: return "edx";
    case 0x82: return "rdx";
    case 0x13: return "bl";
    case 0x23: return "bx";
    case 0x43: return "ebx";
    case 0x83: return "rbx";
    case 0x14:
      if(rex)  return "spl";
      return "ah";
    case 0x24: return "sp";
    case 0x44: return "esp";
    case 0x84: return "rsp";
    case 0x15:
      if(rex)  return "bpl";
      return "ch";
    case 0x25: return "bp";
    case 0x45: return "ebp";
    case 0x85: return "rbp";
    case 0x16:
      if(rex)  return "sil";
      return "dh";
    case 0x26: return "si";
    case 0x46: return "esi";
    case 0x86: return "rsi";
    case 0x17:
      if(rex)  return "dil";
      return "bh";
    case 0x27: return "di";
    case 0x47: return "edi";
    case 0x87: return "rdi";
    case 0x18: return "r8l";
    case 0x28: return "r8w";
    case 0x48: return "r8d";
    case 0x88: return "r8";
    case 0x19: return "r9l";
    case 0x29: return "r9w";
    case 0x49: return "r9d";
    case 0x89: return "r9";
    case 0x1a: return "r10l";
    case 0x2a: return "r10w";
    case 0x4a: return "r10d";
    case 0x8a: return "r10";
    case 0x1b: return "r11l";
    case 0x2b: return "r11w";
    case 0x4b: return "r11d";
    case 0x8b: return "r11";
    case 0x1c: return "r12l";
    case 0x2c: return "r12w";
    case 0x4c: return "r12d";
    case 0x8c: return "r12";
    case 0x1d: return "r13l";
    case 0x2d: return "r13w";
    case 0x4d: return "r13d";
    case 0x8d: return "r13";
    case 0x1e: return "r14l";
    case 0x2e: return "r14w";
    case 0x4e: return "r14d";
    case 0x8e: return "r14";
    case 0x1f: return "r15l";
    case 0x2f: return "r15w";
    case 0x4f: return "r15d";
    case 0x8f: return "r15";
    default: throw('Register');
  }
}
#define RS_GP 1
#define RS_XMM 2
#define RS_X87 3
#define RS_MM 4
#define RS_YMM 5
#define RS_ZMM 6
//Assemble one disassembly line in a stack buffer and emit it with a single
//DocPrint.  DocPutS otherwise allocates a CDocEntry per token (and runs
//DocRecalc in GUI mode), which made a 21KB function take ~10s.
#define X86_LINE_CAP 512
class CX86Line {
  U8 buf[X86_LINE_CAP];
  I64 len;
};
U0 X86LinePrint(CX86Line *out,U8 *fmt,...) {
  U8 tmp[256];
  U8 *st=StrPrintJoin(tmp,fmt,argc,argv);
  I64 n=StrLen(st);
  if(out->len+n>=X86_LINE_CAP-1)
    n=X86_LINE_CAP-1-out->len;
  if(n>0) MemCpy(out->buf+out->len,st,n);
  out->len+=n;
  out->buf[out->len]=0;
}
U0 PrintRMMode(CX86Line *out,U8 segment,I64 rex=0,U8 *data,I64 sz,Bool small=FALSE,I64 reg_set=RS_GP,I64 evex_rm_hi=0) {
  switch(sz) {
    case 1: X86LinePrint(out,"U8 "); break;
    case 2: X86LinePrint(out,"U16 "); break;
    case 4: X86LinePrint(out,"U32 "); break;
    case 8: X86LinePrint(out,"U64 "); break;
    case 16: X86LinePrint(out,"U128 "); break;
    case 32: X86LinePrint(out,"U256 "); break;
    case 64: X86LinePrint(out,"U512 "); break;
  }
  I64 s,i,b,o;
  if(DecodeSib(data,rex,NULL,&s,&i,&b,&o)) {
    switch(reg_set) {
      case RS_GP:
        X86LinePrint(out,"%s ",RegIdx2Str(b,sz,rex));
	return;
      case RS_XMM:
        X86LinePrint(out,"XMM%d ",b|evex_rm_hi);
	return;
      case RS_YMM:
        X86LinePrint(out,"YMM%d ",b|evex_rm_hi);
	return;
      case RS_ZMM:
        X86LinePrint(out,"ZMM%d ",b|evex_rm_hi);
	return;
      case RS_X87:
        X86LinePrint(out,"%s ",RegIdx2StrX87(b));
	return;
      case RS_MM:
        X86LinePrint(out,"%s ",RegIdx2StrMm(b));
	return;
    }
  }
  switch(segment) {
    case 0x2E: X86LinePrint(out,"CS ");break;
    case 0x36: X86LinePrint(out,"SS ");break;
    case 0x3E: X86LinePrint(out,"DS ");break;
    case 0x26: X86LinePrint(out,"ES ");break;
    case 0x64: X86LinePrint(out,"FS ");break;
    case 0x65: X86LinePrint(out,"GS ");break;
  }

  if(o!=INVALID_PTR&&i==-1&&b==-1) {
    X86LinePrint(out,"[");
    X86LinePrint(out,"%X",o);
    X86LinePrint(out,"] ");
    return;
  }
  if(o!=INVALID_PTR)
    X86LinePrint(out,"%X",o);
  X86LinePrint(out,"[");
  if(b!=-1) {
    X86LinePrint(out,"%s",RegIdx2Str(b,8-4*small,rex));
    if(i!=-1) X86LinePrint(out,"+");
  }
  if(i!=-1)
    X86LinePrint(out,"%s",RegIdx2Str(i,8-4*small,rex));
  if(s!=-1)
    X86LinePrint(out,"*%d",s);
  X86LinePrint(out,"] ");
}
I64 GetOpcodeReg(CX86Opcode *opc,I64 rex,U8 *data) {
  I64 idx=0,m_reg,b_reg;
  Bool has_use_m_reg=FALSE;
  if(opc->flags&X86_OPCF_ADD_REG) {
    if(rex&0b001)
      return opc->addi_reg+8;
    return opc->addi_reg;
  }
  if(opc->flags&X86_OPCF_MODRM) {
    DecodeSib(data,rex,&m_reg,NULL,NULL,&b_reg,NULL);
    for(idx=0;idx!=4;idx++) {
      //If register is reserved for a fuckin EXTension,use the base register motherfucker
      if(opc->operands[idx].u8[0]==X86_OPERAND_EXT) {
        return b_reg;
      }
    }
    return ((*data&0b111000)>>3)|((rex&0b100)<<1);
  }
  throw('UAsmItrn');
}
// Print a moffs address at its real width.  A 67-prefixed address is 4
// bytes in 64-bit mode, not 8; the old code always read 8.
U0 PrintMOFF(CX86Line *out,U8 seg_prefix,U8 *data,I64 sz) {
  switch(seg_prefix) {
    case 0x2E: X86LinePrint(out,"CS:");break;
    case 0x36: X86LinePrint(out,"SS:");break;
    case 0x3E: X86LinePrint(out,"DS:");break;
    case 0x26: X86LinePrint(out,"ES:");break;
    case 0x64: X86LinePrint(out,"FS:");break;
    case 0x65: X86LinePrint(out,"GS:");break;
  }
//A moffs is an absolute address, not a code pointer: print it numerically
//rather than with %P (which tries to resolve it to a nearby symbol).
  if(sz==4)
    X86LinePrint(out,"[%X] ",(data+sz)(U32*)[-1]);
  else
    X86LinePrint(out,"[%X] ",(data+sz)(U64*)[-1]);
}
// sym_name/sym_base let callers that already know the containing function
// supply the address label directly.  Otherwise %P resolves it through the
// symbol table on every instruction (a 256-entry cache scan, plus a full
// hash-table scan on a miss) -- the single biggest remaining hot-path cost.
U8 *DisasOpc(CDoc *doc,U8 *data,U8 *sym_name=NULL,U8 *sym_base=NULL) {
  CDoc *doc_out=doc;
//Disassembly is a pure text stream: write straight into doc_out instead of
//building a temporary CDoc per instruction and copying it with DocInsDoc.
//The old path allocated/freed two documents per instruction, ran DocRecalc
//several times and doubled all entry allocations (see DEVLOG).
  CX86Line line;
  line.len=0;
  line.buf[0]=0;
  U8 *odata=data;
  I64 prefix_groups=0,opc,ext,i;
  Bool found_opc=FALSE;
  I64 pf1=-1,cnt,cnt2;
  Bool _66=FALSE,_67=FALSE,_0f=FALSE;
  I64 rex=0,len;
  I64 vex=-1,vex_pp=0,vex_w=0,vex_vvvv=0,vex_l=0;
  I64 evex_r2=0,evex_rm_hi=0,evex_aaa=0,evex_z=0,vr;
  U8 *vex_data=NULL;
  U8 seg_prefix=0;
  Bool has_modrm=FALSE,wants_rexw=FALSE;
  CX86Opcode *cur,*head,*valid_opc=NULL;
  I64 imm_off=0;
  U8 *od;
prefix:
  while(TRUE) {
//VEX prefixes: C5 (2-byte, 0F map) or C4 (3-byte, any map); EVEX: 62 (4-byte).
//R/X/B and vvvv are inverted in VEX/EVEX; synthesize an equivalent REX byte
//so the existing ModRM/SIB decoder and register naming work unchanged.
    if(*data==0xc5||*data==0xc4||*data==0x62) {
      U8 b1,b2,b3;
      vex_data=data;
      b1=data[1];
      if(*data==0xc5) {
        vex=1,vex_w=0;
        vex_vvvv=(~b1>>3)&0xf;
        vex_l=(b1>>2)&1;
        rex=(~b1&0x80)>>5;
        vex_pp=b1&3;
        data+=2;
      } else if(*data==0xc4) {
        b2=data[2];
        vex=b1&0x1f;
        vex_w=(b2>>7)&1;
        rex=((~b1&0x80)>>5)|((~b1&0x40)>>5)|((~b1&0x20)>>5)|(vex_w<<3);
        vex_vvvv=(~b2>>3)&0xf;
        vex_l=(b2>>2)&1;
        vex_pp=b2&3;
        data+=3;
      } else {
        b2=data[2],b3=data[3];
        vex=b1&0x7;
        vex_w=(b2>>7)&1;
        rex=((~b1&0x80)>>5)|((~b1&0x40)>>5)|((~b1&0x20)>>5)|(vex_w<<3);
        evex_r2=(~b1&0x10);
        evex_rm_hi=(~b1&0x40)>>2;
        vex_vvvv=((~b2>>3)&0xf)|((~b3&0x08)<<1);
        vex_l=(b3>>5)&3;
        vex_pp=b2&3;
        evex_aaa=b3&7;
        evex_z=(b3>>7)&1;
        data+=4;
      }
      if(vex==1) _0f=TRUE;
      break;
    }
    if(!Bt(&prefix_groups,1)) {
      switch(*data) {
        case 0xf0:
        case 0xf1:
        case 0xf2:
        case 0xf3:
        case 0x9b:
	  Bts(&prefix_groups,1);
	  pf1=*data++;
	  goto prefix;
      }
    } 
    if(!Bt(&prefix_groups,2)) {
      switch(*data) {
        start:
	  Bts(&prefix_groups,2);
	  case 0x2e: break;
	  case 0x36: break;
	  case 0x3e: break;
	  case 0x26: break;
	  case 0x64: break;
	  case 0x65: break;
//AMD does have these,I am not checking for Branch instructions either
	    //          case 0x2e: X86LinePrint(&line,"BranchNotTaken "); break;
	    //          case 0x3e: X86LinePrint(&line,"BranchTaken "); break;
        end:
	  seg_prefix=*data++;
	  goto prefix;
      }
    }
//Accept repeated 0x66 prefixes (used by multi-byte alignment NOPs).
    if(*data==0x66){
      Bts(&prefix_groups,3);
      _66=TRUE;
      data++;
      goto prefix;
    }
    if(!Bt(&prefix_groups,4))
      if(*data==0x67){
        Bts(&prefix_groups,4);
        _67=TRUE;
        data++;
        goto prefix;
      }
    if(!Bt(&prefix_groups,5))
      if(*data&0xf0==0x40){
        Bts(&prefix_groups,5);
        rex=*data++;
        goto prefix;
      }
    if(!Bt(&prefix_groups,6))
      if(*data==0xf){
        Bts(&prefix_groups,6);
        _0f=TRUE;
        data++;
        break;
      }
    break;
  }
//VEX/EVEX opcodes are always one byte after the prefix; look them up in
//vex_hash[] so they never collide with legacy 16-bit opcode buckets.
  if(vex!=-1) {
    opc=*data|((vex&7)<<8);
    imm_off=1;
    head=&vex_hash[opc];
  } else {
//First try 16bit opcode only when 0F-prefixed (or x87 D8..DF/9B/DB/DE).
//Otherwise a 1-byte opcode like 01 D0 (ADD) collides with 0F 01 D0 (XGETBV).
    if(_0f||(*data>=0xd8&&*data<=0xdf)) {
      opc=data(U16*)[0],imm_off=2;
      if(!opc.u8[1])
        imm_off=1;
      if(!QueCnt(&asm_hash[opc]))
        opc=*data,imm_off=1;
    } else {
      opc=*data,imm_off=1;
    }
    head=&asm_hash[opc];
  }
  if(!QueCnt(head)) {
bad:
//The old code printed (Bad,..) into a temp doc that was never copied to
//doc_out, so emit nothing here and only resynchronise the byte stream.
//An unknown VEX instruction still has a ModRM/SIB and possibly an
//immediate.  Skipping only the opcode would resynchronise in the middle
//of the instruction and cascade into bogus mnemonics.
    if(vex!=-1) {
      I64 vex_bad_sz=0;
      DecodeSib(data+1,rex,&ext,NULL,NULL,NULL,NULL,&vex_bad_sz);
      return data+1+vex_bad_sz;
    }
//A 0F38/0F3A opcode consumed two bytes; skipping one would split the
//secondary opcode byte off as a bogus standalone instruction.
    if(imm_off==2) {
      I64 esc_bad_sz=0;
      DecodeSib(data+2,rex,&ext,NULL,NULL,NULL,NULL,&esc_bad_sz);
      return data+2+esc_bad_sz;
    }
    return data+1;
  }
  data+=imm_off;
  od=data;
  imm_off=0;
//If one of our opcodes is promoted by X86_OPCF_REXW,require it if we have rex.W
  if(rex&0b1000)
    for(cur=head->next;cur!=head;cur=cur->next) {
      cur=cur(U8*)-offset(CX86Opcode.asm_hash_que);
      if(cur->flags&X86_OPCF_REXW) {
        wants_rexw=TRUE;
        break;
      }
      cur=cur(U8*)+offset(CX86Opcode.asm_hash_que);
    }
  for(cur=head->next;cur!=head;cur=cur->next) {
    cur=cur(U8*)-offset(CX86Opcode.asm_hash_que);
    data=od;
    if(vex!=-1) {
//VEX rows carry their mandatory prefix in pp and their W bit in the
//payload.  A row with vex_pp/vex_w of -1 accepts any value.
      if(cur->vex!=vex)
        goto next;
      if(cur->vex_pp!=-1&&cur->vex_pp!=vex_pp)
        goto next;
      if(cur->vex_w!=-1&&cur->vex_w!=vex_w)
        goto next;
    } else {
//If our old valid opcode wants(and has) a rex.w,ignore "newer" canidates that lack the need for a rex.
      if(valid_opc&&!(cur->flags&X86_OPCF_REXW))
        if(wants_rexw&&valid_opc->flags&X86_OPCF_REXW)
          goto next;
//If our valid opcode uses _66,ensure _66 is used by our "newer" one 
      if(valid_opc)
        switch(valid_opc->pf) {
          case -1:
	    break;
          case 0x66:
	    if(cur->pf!=0x66)
	      goto next;
	    break;
          default:
	    if(cur->pf==-1)
	      goto next;
        }
      switch(cur->pf) {
        case 0x66:
          if(!_66)
	    goto next;
          break;
        case 0xf0:
        case 0xf1:
        case 0xf2:
        case 0xf3:
        case 0x9b:
          if(pf1!=cur->pf)
	    goto next;
          break;
      }
      if((cur->_0f==0xf)!=_0f)
        goto next;
      if(cur->flags&X86_OPCF_REXW)
        if(!(rex&0b1000))
          goto next;
      // Per Intel SDM, 0x90 without REX.B is always NOP (never XCHG eax, eax);
      // REX.B=1 (0x41 0x90 / 0x49 0x90) encodes XCHG r8d/r8, eax/rax.
      if(cur->po==0x90&&cur->_0f==-1&&(cur->flags&X86_OPCF_ADD_REG)&&
         cur->addi_reg==0&&!(rex&1))
        goto next;
    }
    if(cur->flags&X86_OPCF_MODRM) {
      DecodeSib(data,rex,&ext,NULL,NULL,NULL,NULL,&len);
      for(cnt=0;cnt!=4;cnt++)
        if(cur->operands[cnt].u8[0]==X86_OPERAND_EXT)
	  if(cur->operands[cnt].u8[1]!=ext&0x7)
	    goto next;
      imm_off=len;
//If Opcode wants a MEMORY only ass motherfucker,make sure ModRM/SIB
      //points to a memory address,AND NOT A FUCKIN register
      for(cnt=0;cnt!=4;cnt++) {
        switch(cur->operands[cnt].u8[0]) {
	  case X86_OPERAND_Mx:
	  case X86_OPERAND_M8:
	  case X86_OPERAND_M16:
	  case X86_OPERAND_M32:
	  case X86_OPERAND_M64:
	  case X86_OPERAND_M80:
	  case X86_OPERAND_M128:
//Returns TRUE if a fuckin register motherfucker
	    if(DecodeSib(data,rex,&ext,NULL,NULL,NULL,NULL))
	      goto next;
	    break;
	  case X86_OPERAND_Rx:
	  case X86_OPERAND_R8:
	  case X86_OPERAND_R16:
	  case X86_OPERAND_R32:
	  case X86_OPERAND_R64:
	  case X86_OPERAND_VVVV:
	  case X86_OPERAND_STi:
	  case X86_OPERAND_FR:
	  case X86_OPERAND_SREG:
//Check the converse Motherfucker ONLY if ext is used as the register
	  //This will place our fucker at ModRM base field
	    for(cnt2=0;cnt2!=4;cnt2++) {
	      if(cur->operands[cnt2].u8[0]==X86_OPERAND_EXT) {
	        if(!DecodeSib(data,rex,&ext,NULL,NULL,NULL,NULL))
		  goto next;
	      }
	    }
        }
      }
    } else
      imm_off=0;
    valid_opc=cur;
next:
    cur=cur(U8*)+offset(CX86Opcode.asm_hash_que);
  }
  if(valid_opc) {
    cur=valid_opc;
//Address comes first, as it did when the temp document was inserted after
//this print into doc_out.
    if(sym_name&&sym_base&&odata>=sym_base)
      X86LinePrint(&line,"&%s+0x%04X\t\t",sym_name,odata-sym_base);
    else
      X86LinePrint(&line,"%P\t\t",odata);
    switch(cur->pf) {
      case 0x66: //If 0x66 is part of the opcode,it may be an SSE prefix,so ignore it?
        _66=FALSE;
        break;
      case 0xf0:
      case 0xf1:
      case 0xf2:
      case 0xf3:
      case 0x9b:
        Btr(&prefix_groups,1);
    }
    if(Bt(&prefix_groups,1))
      switch(pf1) {
        case 0xf0:
	  X86LinePrint(&line,"LOCK ");
	  break; 
        case 0xf2:
	  X86LinePrint(&line,"REPNZ ");
	  break;
        case 0xf3:
	  X86LinePrint(&line,"REPZ ");
	  break;

      }
    if(cur->op_disp_name)
      X86LinePrint(&line,"%s ",cur->op_disp_name);
    else
      X86LinePrint(&line,"%s ",cur->str);
    imm_off=0;
    if(cur->flags&X86_OPCF_MODRM)
      DecodeSib(data,rex,&ext,NULL,NULL,NULL,NULL,&imm_off);
    for(cnt=0;cnt!=4;cnt++) {
      switch(cur->operands[cnt]&0xff) {
        start:
	  if(cnt) X86LinePrint(&line,", ");
	  case X86_OPERAND_R8:
	    X86LinePrint(&line,"U8 %s ",RegIdx2Str(GetOpcodeReg(cur,rex,data),1));
	    break;
	  case X86_OPERAND_RM8:
	    PrintRMMode(&line,seg_prefix,rex,data,1,_67);
	    break;
	  case X86_OPERAND_R16:
	    X86LinePrint(&line,"U16 %s ",RegIdx2Str(GetOpcodeReg(cur,rex,data),2));
	    break;
	  case X86_OPERAND_RM16:
	    PrintRMMode(&line,seg_prefix,rex,data,2,_67);
	    break;
	  case X86_OPERAND_R32:
	    X86LinePrint(&line,"U32 %s ",RegIdx2Str(GetOpcodeReg(cur,rex,data),4));
	    break;
	  case X86_OPERAND_RM32:
	    PrintRMMode(&line,seg_prefix,rex,data,4,_67);
	    break;
	  case X86_OPERAND_R64:
	    X86LinePrint(&line,"U64 %s ",RegIdx2Str(GetOpcodeReg(cur,rex,data),8));
	    break;
	  case X86_OPERAND_RM64:
	    PrintRMMode(&line,seg_prefix,rex,data,8,_67);
	    break;
	  case X86_OPERAND_IMM8:
	    X86LinePrint(&line,"I8 %d ",data(U8*)[imm_off]);
	    imm_off++;
	    break;
	  case X86_OPERAND_IMM16:
	    X86LinePrint(&line,"I16 %d ",(data+imm_off)(I16*)[0]);
	    imm_off+=2;
	    break;
	  case X86_OPERAND_IMM32:
	    X86LinePrint(&line,"I32 %d ",(data+imm_off)(I32*)[0]);
	    imm_off+=4;
	    break;
	  case X86_OPERAND_IMM64:
	    X86LinePrint(&line,"I64 %d ",(data+imm_off)(U64*)[0]);
	    imm_off+=8;
	    break;
	  case X86_OPERAND_CONST_R8:
	    X86LinePrint(&line,"U8 %s ",RegIdx2Str(cur->operands[cnt].u8[1],1));
	    break;
	  case X86_OPERAND_CONST_R16:
	    X86LinePrint(&line,"U16 %s ",RegIdx2Str(cur->operands[cnt].u8[1],2));
	    break;
	  case X86_OPERAND_CONST_R32:
	    X86LinePrint(&line,"U32 %s ",RegIdx2Str(cur->operands[cnt].u8[1],4));
	    break;
	  case X86_OPERAND_CONST_R64:
	    X86LinePrint(&line,"U64 %s ",RegIdx2Str(cur->operands[cnt].u8[1],8));
	    break;
	  case X86_OPERAND_RMx:
	    // In 64-bit mode, near indirect CALL (FF /2) and JMP (FF /4) are
	    // f64 (always 64-bit), and PUSH (FF /6) is d64 (64-bit unless 0x66).
	    if(cur->_0f==-1&&cur->po==0xff&&((ext&7)==2||(ext&7)==4))
	      PrintRMMode(&line,seg_prefix,rex,data,8,_67);
	    else if(_66) 
	      PrintRMMode(&line,seg_prefix,rex,data,2,_67);
	    else if(!(rex&0b1000)&&!(cur->_0f==-1&&cur->po==0xff&&(ext&7)==6))
	      PrintRMMode(&line,seg_prefix,rex,data,4,_67);
	    else
	      PrintRMMode(&line,seg_prefix,rex,data,8,_67);
	    break;
	  case X86_OPERAND_Rx:
	    if(_66) 
	      X86LinePrint(&line,"U16 %s ",RegIdx2Str(GetOpcodeReg(cur,rex,data),2));
	    else if(!(rex&0b1000))
	      X86LinePrint(&line,"U32 %s ",RegIdx2Str(GetOpcodeReg(cur,rex,data),4));
	    else
	      X86LinePrint(&line,"U64 %s ",RegIdx2Str(GetOpcodeReg(cur,rex,data),8));
	    break;
	  case X86_OPERAND_CONST_IMM:
	    X86LinePrint(&line,"I64 %d ",cur->operands[cnt].u8[1]);
	    break;
	  case X86_OPERAND_IMMx:
	    if(_66) {
	      X86LinePrint(&line,"I16 %d ",(data+imm_off)(I16*)[0]);
	      imm_off+=2;
	    } else {
	      X86LinePrint(&line,"I32 %d ",(data+imm_off)(I32*)[0]);
	      imm_off+=4;
	    }
	    break;
	  case X86_OPERAND_CONST_Rx:
	    if(_66) 
	      X86LinePrint(&line,"U16 %s ",RegIdx2Str(cur->operands[cnt].u8[1],2));
	    else if(!(rex&0b1000))
	      X86LinePrint(&line,"U32 %s ",RegIdx2Str(cur->operands[cnt].u8[1],4));
	    else
	      X86LinePrint(&line,"U64 %s ",RegIdx2Str(cur->operands[cnt].u8[1],8));
	    break;
	    break;
	  case X86_OPERAND_RXMM:
	    vr=GetOpcodeReg(cur,rex,data)|evex_r2;
	    if(vex!=-1&&vex_l==2)
	      X86LinePrint(&line,"U512 ZMM%d ",vr);
	    else if(vex!=-1&&vex_l==1)
	      X86LinePrint(&line,"U256 YMM%d ",vr);
	    else
	      X86LinePrint(&line,"U128 XMM%d ",vr);
	    if(evex_aaa) {
	      if(evex_z) X86LinePrint(&line,"{k%d}{z} ",evex_aaa);
	      else X86LinePrint(&line,"{k%d} ",evex_aaa);
	    }
	    break;
	  case X86_OPERAND_RMXMM:
	  case X86_OPERAND_RMXMM128:
	    if(vex!=-1&&vex_l==2)
	      PrintRMMode(&line,seg_prefix,rex,data,64,_67,RS_ZMM,evex_rm_hi);
	    else if(vex!=-1&&vex_l==1)
	      PrintRMMode(&line,seg_prefix,rex,data,32,_67,RS_YMM,evex_rm_hi);
	    else
	      PrintRMMode(&line,seg_prefix,rex,data,16,_67,RS_XMM,evex_rm_hi);
	    break;
	  case X86_OPERAND_RMXMM64:
	    PrintRMMode(&line,seg_prefix,rex,data,8,_67,RS_XMM,evex_rm_hi);
	    break;
	  case X86_OPERAND_RMXMM32:
	    PrintRMMode(&line,seg_prefix,rex,data,4,_67,RS_XMM,evex_rm_hi);
	    break;
	  case X86_OPERAND_RMM:
	    X86LinePrint(&line,"U64 %s ",RegIdx2StrMm(GetOpcodeReg(cur,rex,data)));
	    break;
	  case X86_OPERAND_RMMM:
	    PrintRMMode(&line,seg_prefix,rex,data,8,_67,RS_MM);
	    break;
	  case X86_OPERAND_REL8:
	    X86LinePrint(&line,"I8 %P ",(data+1)+(data+imm_off)(I8*)[0]);
	    imm_off+=1;
	    break;
	  case X86_OPERAND_REL32:
	    X86LinePrint(&line,"I32 %P ",(data+4)+(data+imm_off)(I32*)[0]);
	    imm_off+=4;
	    break;
	  case X86_OPERAND_M8:
	    PrintRMMode(&line,seg_prefix,rex,data,1,_67);
	    break;
	  case X86_OPERAND_M16:
	    PrintRMMode(&line,seg_prefix,rex,data,2,_67);
	    break;
	  case X86_OPERAND_M32:
	    PrintRMMode(&line,seg_prefix,rex,data,4,_67);
	    break;
	  case X86_OPERAND_M64:
	    PrintRMMode(&line,seg_prefix,rex,data,8,_67);
	    break;
	  case X86_OPERAND_ST0:
	    X86LinePrint(&line,"F64 ST0");
	    break;
	  case X86_OPERAND_STi:
	    X86LinePrint(&line,"F64 ST%d",GetOpcodeReg(cur,rex,data));
	    break;
	  case X86_OPERAND_FRM32:
	    PrintRMMode(&line,seg_prefix,rex,data,4,_67,RS_X87);
	    break;
	  case X86_OPERAND_FRM64:
	    PrintRMMode(&line,seg_prefix,rex,data,8,_67,RS_X87);
	    break;
          case X86_OPERAND_M128:
	    PrintRMMode(&line,seg_prefix,rex,data,16,_67,RS_X87);
	    break;
	  case X86_OPERAND_M80:
	    PrintRMMode(&line,seg_prefix,rex,data,10,_67,RS_X87);
	    break;
	  case X86_OPERAND_VVVV:
	    if(_66)
	      X86LinePrint(&line,"U16 %s ",RegIdx2Str(vex_vvvv,2));
	    else if(!(rex&0b1000))
	      X86LinePrint(&line,"U32 %s ",RegIdx2Str(vex_vvvv,4));
	    else
	      X86LinePrint(&line,"U64 %s ",RegIdx2Str(vex_vvvv,8));
	    break;
	  case X86_OPERAND_Mx:
	    if(_66) 
	      PrintRMMode(&line,seg_prefix,rex,data,2,_67);
	    else if(!(rex&0b1000))
	      PrintRMMode(&line,seg_prefix,rex,data,4,_67);
	    else
	      PrintRMMode(&line,seg_prefix,rex,data,8,_67);
	    break;
	  case X86_OPERAND_SREG:
	    X86LinePrint(&line,"%s ",RegIdx2StrSReg(GetOpcodeReg(cur,rex,data)));
	    break;
	  case X86_OPERAND_MOFF8:
	    X86LinePrint(&line,"I8  ");
	    imm_off=8;
	    if(_67) imm_off=4;
	    PrintMOFF(&line,seg_prefix,data,imm_off);
	    break;
	  case X86_OPERAND_MOFFx:
	    if(_66)
	      X86LinePrint(&line,"I16 ");
	    else if(!(rex&0b1000))
	      X86LinePrint(&line,"I32 ");
	    else
	      X86LinePrint(&line,"I64 ");
	    imm_off=8;
	    if(_67) imm_off=4;
	    PrintMOFF(&line,seg_prefix,data,imm_off);
	    break;
	  case X86_OPERAND_RMMM64:
	    PrintRMMode(&line,seg_prefix,rex,data,8,_67,RS_MM);
        end:
	  break;
        case X86_OPERAND_EXT:
	  break;
        case 0:
	  break;
        default:
	  throw("UAsmItrn");
      }
    }
    DocPrint(doc_out,"%s\n",line.buf);
    return data+imm_off;
  }
//wut
  goto bad;
}
U0 UAsmInit() {
  I64 cnt=0;
  for(cnt=0;cnt!=0x10000;cnt++)
    QueInit(&asm_hash[cnt]);
  for(cnt=0;cnt!=0x800;cnt++)
    QueInit(&vex_hash[cnt]);
  AR("AL",0,REGT_R8);
  AR("CL",1,REGT_R8);
  AR("DL",2,REGT_R8);
  AR("BL",3,REGT_R8);
//With rex
  AR("SPL",4,REGT_R8);
  AR("BPL",5,REGT_R8);
  AR("SIL",6,REGT_R8);
  AR("DIL",7,REGT_R8);
//Without rex
  AR("AH",4,REGT_R8);
  AR("CH",5,REGT_R8);
  AR("DH",6,REGT_R8);
  AR("BH",7,REGT_R8);

  AR("R8L",8,REGT_R8);
  AR("R9L",9,REGT_R8);
  AR("R10L",10,REGT_R8);
  AR("R11L",11,REGT_R8);
  AR("R12L",12,REGT_R8);
  AR("R13L",13,REGT_R8);
  AR("R14L",14,REGT_R8);
  AR("R15L",15,REGT_R8);

  AR("AX",0,REGT_R16);
  AR("CX",1,REGT_R16);
  AR("DX",2,REGT_R16);
  AR("BX",3,REGT_R16);
  AR("SP",4,REGT_R16);
  AR("BP",5,REGT_R16);
  AR("SI",6,REGT_R16);
  AR("DI",7,REGT_R16);
  AR("R8",8,REGT_R16);
  AR("R9",9,REGT_R16);
  AR("R10W",10,REGT_R16);
  AR("R11W",11,REGT_R16);
  AR("R12W",12,REGT_R16);
  AR("R13W",13,REGT_R16);
  AR("R14W",14,REGT_R16);
  AR("R15W",15,REGT_R16);

  AR("EAX",0,REGT_R32);
  AR("ECX",1,REGT_R32);
  AR("EDX",2,REGT_R32);
  AR("EBX",3,REGT_R32);
  AR("ESP",4,REGT_R32);
  AR("EBP",5,REGT_R32);
  AR("ESI",6,REGT_R32);
  AR("EDI",7,REGT_R32);
  AR("R8D",8,REGT_R32);
  AR("R9D",9,REGT_R32);
  AR("R10D",10,REGT_R32);
  AR("R11D",11,REGT_R32);
  AR("R12D",12,REGT_R32);
  AR("R13D",13,REGT_R32);
  AR("R14D",14,REGT_R32);
  AR("R15D",15,REGT_R32);

  AR("RAX",0,REGT_R64);
  AR("RCX",1,REGT_R64);
  AR("RDX",2,REGT_R64);
  AR("RBX",3,REGT_R64);
  AR("RSP",4,REGT_R64);
  AR("RBP",5,REGT_R64);
  AR("RSI",6,REGT_R64);
  AR("RDI",7,REGT_R64);
  AR("R8",8,REGT_R64);
  AR("R9",9,REGT_R64);
  AR("R10",10,REGT_R64);
  AR("R11",11,REGT_R64);
  AR("R12",12,REGT_R64);
  AR("R13",13,REGT_R64);
  AR("R14",14,REGT_R64);
  AR("R15",15,REGT_R64);

  AR("MM0",0,REGT_MM);
  AR("MM1",1,REGT_MM);
  AR("MM2",2,REGT_MM);
  AR("MM3",3,REGT_MM);
  AR("MM4",4,REGT_MM);
  AR("MM5",5,REGT_MM);
  AR("MM6",6,REGT_MM);
  AR("MM7",7,REGT_MM);

  AR("XMM0",0,REGT_XMM);
  AR("XMM1",1,REGT_XMM);
  AR("XMM2",2,REGT_XMM);
  AR("XMM3",3,REGT_XMM);
  AR("XMM4",4,REGT_XMM);
  AR("XMM5",5,REGT_XMM);
  AR("XMM6",6,REGT_XMM);
  AR("XMM7",7,REGT_XMM);
  AR("XMM8",8,REGT_XMM);
  AR("XMM9",9,REGT_XMM);
  AR("XMM10",10,REGT_XMM);
  AR("XMM11",11,REGT_XMM);
  AR("XMM12",12,REGT_XMM);
  AR("XMM13",13,REGT_XMM);
  AR("XMM14",14,REGT_XMM);
  AR("XMM15",15,REGT_XMM);

  AR("ES",0,REGT_SEG);
  AR("CS",1,REGT_SEG);
  AR("SS",2,REGT_SEG);
  AR("DS",3,REGT_SEG);
  AR("FS",4,REGT_SEG);
  AR("GS",5,REGT_SEG);

  AR("ST0",0,REGT_FSTK);
  AR("ST1",1,REGT_FSTK);
  AR("ST2",2,REGT_FSTK);
  AR("ST3",3,REGT_FSTK);
  AR("ST4",4,REGT_FSTK);
  AR("ST5",5,REGT_FSTK);
  AR("ST6",6,REGT_FSTK);
  AR("ST7",7,REGT_FSTK);


  X86OpcodesInit();
//XRSTOR
//XSAVE
//XSAVE
//XSETBV
}
I8 SSE_ShuffleByte(I64 a,I64 b,I64 c,I64 d) {
//I8 noreg  forces no promition
  I8 noreg r=(a&3)|((b&3)<<2)|((c&3)<<4)|((d&3)<<6);
  return r;
}
UAsmInit;
#ifdef ASM_TEST
U8 *d="\x55\x48\x89\xE5\xC9\xC3";
d=DisasOpc(DocPut,d);
d=DisasOpc(DocPut,d);
d=DisasOpc(DocPut,d);
d=DisasOpc(DocPut,d);

d=
"\x55\x48\x89\xE5\x48\xC7\xC0\x00\x00\x00\x00\xF0\x48\x0F\xBA\x2F\x01\x72\x07\x48\xC7\xC0\x01\x00\x00\x00\xC9\xC3";
d=DisasOpc(DocPut,d);
d=DisasOpc(DocPut,d);
d=DisasOpc(DocPut,d);
d=DisasOpc(DocPut,d);
d=DisasOpc(DocPut,d);
d=DisasOpc(DocPut,d);
d=DisasOpc(DocPut,d);
d=DisasOpc(DocPut,d);
U8 *od;
d="\xF3\x0F\x7E\x04\xB0\x14\xfe";
od=d;
d=DisasOpc(DocPut,d);
d=DisasOpc(DocPut,d);

/*
//ModRM/SIB Fuzz test
U8 buf[STR_LEN];
CDoc *doc=DocNew("fuzzy.DD");
I64 modrm=0,sib,sz;
for(modrm=0;modrm<=0xff;modrm++) {
  switch(modrm&011000000) {
    case 0: sz=0;
      break;
    case 0b01000000:
      sz=1;
      break;
    case 0b10000000:
      sz=4;
      break;
  }
  buf[0]=0x11;
  buf[1]=modrm;
  if(modrm&0b111==0b100) {
    for(sib=0;sib<=0xff;sib++) {
      buf[2]=sib;
      buf[3](I32)=0x11223344;
      DocPrint(doc,"MODRM/SIB:%X/%X is ",modrm,sib);
      DisasOpc(doc,buf);
    }
  } else {
    DocPrint(doc,"MODRM:%X is ",modrm,sib);
    buf[2](I32)=0x11223344;
    DisasOpc(doc,buf);
  }
}
DocWrite(doc);
DocDel(doc);*/
/*
ADC BYTE PTR [RAX],BL
ADC QWORD PTR [RAX+RBX*8],RBX
ADC BL,BYTE PTR [RAX]
ADC RBX,QWORD PTR [RAX+RBX*8]
ADC AL,0xfe
ADC RAX,0xf00f1e
ADC BYTE PTR [RAX],0xfe
ADC QWORD PTR [RAX+RBX*8],0xf00f1e
ADC QWORD PTR [RAX+RBX*8],0xfe

ADD BYTE PTR [RAX],BL
ADD QWORD PTR [RAX+RBX*8],RBX
ADD BL,BYTE PTR [RAX]
ADD RBX,QWORD PTR [RAX+RBX*8]
ADD AL,0xfe
ADD RAX,0xf00f1e
ADD BYTE PTR [RAX],0xfe
ADD QWORD PTR [RAX+RBX*8],0xf00f1e
ADD QWORD PTR [RAX+RBX*8],0xfe
*/
d="\x10\x18\x48\x11\x1C\xD8\x12\x18\x48\x13"
"\x1C\xD8\x14\xFE\x48\x15\x1E\x0F\xF0\x00"
"\x80\x10\xFE\x48\x81\x14\xD8\x1E\x0F\xF0"
"\x00\x48\x81\x14\xD8\xFE\x00\x00\x00\x00"
"\x18\x48\x01\x1C\xD8\x02\x18\x48\x03\x1C"
"\xD8\x04\xFE\x48\x05\x1E\x0F\xF0\x00\x80"
"\x00\xFE\x48\x81\x04\xD8\x1E\x0F\xF0\x00"
"\x48\x81\x04\xD8\xFE\x00\x00\x00";
I64 cnt=9*2;
while(cnt--)
  d=DisasOpc(DocPut,d);
/*
ADDPD XMM0, [RAX]
ADDPS XMM0, [RAX]
ADDSD XMM0, [RAX]
ADDSS XMM0, [RAX]
ADDSUBPD XMM0, [RAX]
ADDSUBPS XMM0, [RAX]
*/
d="\x66\x0F\x58\x00\x0F\x58\x00\xF2\x0F\x58"
"\x00\xF3\x0F\x58\x00\x66\x0F\xD0\x00\xF2"
"\x0F\xD0\x00";
cnt=6;
while(cnt--)
  d=DisasOpc(DocPut,d);
/*
AND BYTE PTR [RAX],BH
AND QWORD PTR [RAX],RBX
AND BH,BYTE PTR [RAX]
AND RBX,QWORD PTR [RAX]
AND AL,0xfe
AND RAX,0xf00f1e
AND BYTE PTR [RAX],0xfe
AND QWORD PTR [RAX],0xf00f1e
ANDNPD XMM0,[RAX]
ANDNPS XMM0,[RAX]
ANDPD XMM0,[RAX]
ANDPS XMM0,[RAX]
BLENDPS XMM0,[RAX],1
BLENDPD XMM0,[RAX],1
BSR RAX,[RAX]
BSF RAX,[RAX]
BSWAP RAX
BT QWORD PTR [RAX],1
BT QWORD PTR [RAX],RBX
BTS QWORD PTR [RAX],1
BTS QWORD PTR [RAX],RBX
BTR QWORD PTR [RAX],1
BTR QWORD PTR [RAX],RBX
BTC QWORD PTR [RAX],1
BTC QWORD PTR [RAX],RBX
CBW
CWDE
CDQE
CLC
CLD
CLFLUSH [RAX]
CLI
CMC
CMOVB RAX,[RAX]
CMOVBE R14,[R14]
CMOVL R14,[R14]
CMOVLE R14,[R14]
CMOVNB R14,[R14]
CMOVNBE R14,[R14+R15]
CMOVNL R14,[R14+R15]
CMOVNLE R14,[R14+R15]
CMOVNO R14,[R14+R15]
CMOVNP R14,[R14+R15]
CMOVNS R14,[R14+R15]
CMOVNZ R14,[R14+R15]
CMOVO R14,[R14+R15]
CMOVP R14,[R14+R15]
CMOVS R14,[R14+R15]
CMOVZ R14,[R14+R15]
CMP BYTE PTR [RAX],BH
CMP QWORD PTR [RAX],RBX
CMP BH,BYTE PTR [RAX]
CMP RBX,QWORD PTR [RAX]
CMP AL,0xfe
CMP RAX,0xf00f1e
CMP BYTE PTR [RAX],0xfe
CMP QWORD PTR [RAX],0xf00f1e
CMPSB
CMPSW
CMPSD
CMPSQ
CMPSD XMM0,QWORD PTR [RAX],1
CMPSS XMM0,DWORD PTR [RAX],1
CMPXCHG BYTE PTR [RAX],BH
CMPXCHG QWORD PTR [RAX],RBX
CMPXCHG8B QWORD PTR [RAX]
CMPXCHG16B [RAX]
COMISD XMM0,QWORD PTR [RAX]
COMISS XMM0,DWORD PTR [RAX]
CRC32 RAX,BYTE PTR [RAX]
CRC32 RAX,RBX
CVTPI2PD XMM0,[RAX]
CVTPI2PS XMM0,[RAX]
CVTPD2PI MM0,[RAX]
CVTPS2PI MM0,[RAX]
CVTSD2SS XMM0,[RAX]
CVTSS2SD XMM0,[RAX]
CVTSS2SI RAX,[RAX]
CVTTPS2PI MM0,XMM0
CVTTSS2SI RAX,[RAX]
CVTTSS2SI RAX,[RAX]
CWD
CDQ
CQO
DEC BL
DEC QWORD PTR [RCX]
DIV DIL
DIV RDX
DIVSD XMM0,[RAX]
DIVSS XMM0,[RAX]
ENTER 16,7
EXTRACTPS EDX,XMM0,1
F2xM1
FABS
FADD ST(1)
FADD QWORD PTR [RAX]
FADD DWORD PTR [RAX]
FADD ST(1),ST(0)
FADDP ST(2),ST(0)
FCHS
FCLEX
FCMOVB ST(0),ST(1)
FCMOVBE ST(0),ST(1)
FCMOVE ST(0),ST(1)
FCMOVNB ST(0),ST(1)
FCMOVNBE ST(0),ST(1)
FCMOVNE ST(0),ST(1)
FCMOVNU ST(0),ST(1)
FCMOVU ST(0),ST(1)
FCOM ST(2)
FCOM DWORD PTR [RAX]
FCOM QWORD PTR [RAX]
FCOMI ST(2)
FCOMP ST(2)
FCOMP DWORD PTR [RAX]
FCOMP QWORD PTR [RAX]
FCOMIP ST(2)
FCOMPP
FCOS
FDECSTP
FDIV ST(2)
FDIV QWORD PTR [RAX]
FDIV DWORD PTR [RAX]
FDIV ST(2),ST
FDIVP ST(2)
FDIVR ST(2)
FDIVR QWORD PTR [RAX]
FDIVR DWORD PTR [RAX]
FDIVR ST(2),ST
FFREE ST(1)
FIADD DWORD PTR [RAX]
FIADD WORD PTR [RAX]
FICOM DWORD PTR [RAX]
FICOM WORD PTR [RAX]
FICOMP DWORD PTR [RAX]
FICOMP WORD PTR [RAX]
FIDIV DWORD PTR [RAX]
FIDIV WORD PTR [RAX]
FIDIVR DWORD PTR [RAX]
FIDIVR WORD PTR [RAX]
FILD DWORD PTR [RAX]
FILD WORD PTR [RAX]
FILD QWORD PTR [RAX]
FIMUL DWORD PTR [RAX]
FIMUL WORD PTR [RAX]
FINCSTP
FINIT
FIST DWORD PTR [RAX]
FIST WORD PTR [RAX]
FISTP DWORD PTR [RAX]
FISTP WORD PTR [RAX]
FISTP QWORD PTR [RAX]
FISTTP DWORD PTR [RAX]
FISTTP WORD PTR [RAX]
FISTTP QWORD PTR [RAX]
FISUB DWORD PTR [RAX] 
FISUB WORD PTR [RAX] 
FISUBR DWORD PTR [RAX] 
FISUBR WORD PTR [RAX] 
FLD ST(1)
FLD DWORD PTR [RAX]
FLD QWORD PTR [RAX]
FLD1
FLDCW [RAX]
FLDENV [RAX]
FLDL2E
FLDL2T
FLDLG2
FLDLN2
FLDPI
FLDZ
FMUL ST,ST(1)
FMUL DWORD PTR [RAX]
FMUL QWORD PTR [RAX]
FMUL ST(1),ST
FMULP ST(1),ST
FNCLEX
FNINIT
FNOP
FNSTCW [RAX]
FNSTENV [RAX]
FNSTSW [RAX]
FNSTSW AX
FPATAN
FPREM
FPREM1
FPTAN
FRNDINT
FSCALE
FSIN
FSINCOS
FSQRT
FST DWORD PTR [RAX]
FST QWORD PTR [RAX]
FST ST(1)
FSTCW [rAX]
FSTENV [RAX]
FSTP DWORD PTR [RAX]
FSTP QWORD PTR [RAX]
FSTP ST(1)
FSTSW [RAX]
FSTSW AX
FSUB DWORD PTR [RAX]
FSUB QWORD PTR [RAX]
FSUB ST(1),ST
FSUB ST,ST(1)
FSUBP ST(1),ST
FSUBR DWORD PTR [RAX]
FSUBR QWORD PTR  [RAX]
FSUBR ST(1),ST
FUCOM ST(1)
FUCOMI ST(1)
FUCOMIP ST(1)
FUCOMP ST(1)
FXAM
FXCH ST(1)
HLT
IDIV BYTE PTR [RAX]
IDIV QWORD PTR [RAX]
IMUL RDX,RBX,3
IMUL RDX,RBX,0x100
IMUL DIL
IMUL RDI
FXTRACT
FYL2X
FYL2XP1
IN AL,1
IN EAX,1
IN AL,DX
IN EAX,Dx
INC BYTE PTR [R15]
INC R15
INSB
INSW
INSD
INSERTPS XMM0,XMM1,1
INSERTPS XMM0,DWORD PTR [RAX],1
INT 3
INT 123
INVD
IRET
IRETD
IRETQ
JB _jb
_jb:
JBE _jbe
_jbe:
JECXZ _jecxz
_jecxz:
JL _jl
_jl:
JLE _jle
_jle:
JMP _jmp
_jmp:
JMP RAX
JNB _jnb
_jnb:
JNBE _jnbe
_jnbe:
JNL _jnl
_jnl:
JNLE _jnle
_jnle:
JNO _jno
_jno:
JNP _jnp
_jnp:
JNS _jns
_jns:
JNZ _jnz
_jnz:
JO _jo
_jo:
JP _jp
_jp:
JS _js
_js:
JZ _jz
_jz:
LAHF
LEA R15,[R14+R15*8]
LEAVE
LFENCE
LODSB
LODSW
LODSD
LODSQ
l1:
LOOP l1
l2:
LOOPNE l2
l3:
LOOPZ l3
MAXSD XMM0,XMM15
MAXSS XMM0,XMM15
MFENCE
MINSD XMM0,XMM15
MINSS XMM0,XMM15
MOV BH,[RAX]
MOV RBX,[RAX]
MOV [RAX],BH
MOV [RAX],RBX
MOV [0x112233445566],AL
MOV [0x112233445566],RAX
MOV AL,[0x112233445566]
MOV RAX,[0x112233445566]
MOV DIL,1
MOV RDI,1
MOV RDI,0x112233
MOV BYTE PTR [RAX],1
MOV QWORD PTR [RAX],1
MOV QWORD PTR[ RAX],0x112233
MOVBE [RAX],RBX
MOVBE RBX,[RAX];
MOVQ XMM1,RAX
MOVD XMM1,EAX
MOVQ RAX,XMM1
MOVD EAX,XMM1
MOVDDUP XMM0,XMM1
MOVDQ2Q MM0,XMM1
MOVHLPS XMM0,XMM1
MOVHPD XMM0,QWORD PTR [RAX]
MOVHPD QWORD PTR [RAX],XMM0
MOVHPS XMM0,QWORD PTR [RAX]
MOVHPS QWORD PTR [RAX],XMM0
MOVLHPS XMM0,XMM1
MOVLPD XMM0,QWORD PTR [RAX]
MOVLPD QWORD PTR [RAX],XMM0
MOVLPS XMM0,QWORD PTR [RAX]
MOVLPS QWORD PTR [RAX],XMM0
MOVMSKPD RAX,XMM0
MOVMSKPS RAX,XMM0
MOVNTI QWORD PTR [RAX],RAX
MOVNTQ QWORD PTR [RAX],MM0
MOVQ2DQ XMM0,MM0
MOVSB
MOVSW
MOVSD
MOVSQ
MOVSD XMM0,QWORD PTR [RAX]
MOVSD QWORD PTR[RAX],XMM0
MOVSHDUP XMM0,XMM1
MOVSLDUP XMM0,XMM1
MOVSS DWORD PTR [RAX],XMM0
MOVSS XMM0,DWORD PTR [RAX]
MOVSX RBX,BL
MOVSX RBX,BX
MOVSXD RBX,EBX
MOVZX RBX,BL
MOVZX RBX,BX
MUL BH
MUL RBX
MULSD XMM0,QWORD PTR [RAX]
MULSS XMM0,DWORD PTR [RAX]
NEG BH
NEG RBX
NOT BH
NOT RBX
OR BYTE PTR [RAX],BL
OR QWORD PTR [RAX],RBX
OR BL,BYTE PTR [RAX]
OR RBX,QWORD PTR [RAX]
OR AL,1
OR RAX,0x112233
OR BL,1
OR RBX,0x112233
OR RBX,1
OUT 1,AL
OUT 1,EAX
OUT DX,EAX
OUTSB
OUTSW
OUTSD
PACKSSDW MM0,QWORD PTR [RAX]
PACKSSWB MM0,QWORD PTR [RAX]
PACKUSWB MM0,QWORD PTR [RAX]
PADDB MM0,QWORD PTR [RAX]
PADDD MM0,QWORD PTR [RAX]
PADDQ MM0,QWORD PTR [RAX]
PADDSB MM0,QWORD PTR [RAX]
PADDSW MM0,QWORD PTR [RAX]
PADDUSB MM0,QWORD PTR [RAX]
PADDUSW MM0,QWORD PTR [RAX]
PADDW MM0,QWORD PTR [RAX]
PAND MM0,QWORD PTR [RAX]
PANDN MM0,QWORD PTR [RAX]
PAUSE
PAVGB MM0,QWORD PTR [RAX]
PAVGW MM0,QWORD PTR [RAX]
PCMPEQB MM0,QWORD PTR [RAX]
PCMPEQD MM0,QWORD PTR [RAX]
PCMPEQW MM0,QWORD PTR [RAX]
PCMPGTB MM0,QWORD PTR [RAX]
PCMPGTD MM0,QWORD PTR [RAX]
PCMPGTW MM0,QWORD PTR [RAX]
PEXTRB BYTE PTR [RAX],XMM0,1
PEXTRD DWORD PTR[RAX],XMM0,1
PEXTRQ QWORD PTR[RAX],XMM0,1
PEXTRW WORD PTR[RAX],XMM0,1
PINSRB XMM0,EAX,1
PINSRW XMM0,EAX,1
PINSRD XMM0,EAX,1
PINSRQ XMM0,RAX,1
PMADDWD MM0,QWORD PTR [RAX]
PMAXSW MM0,QWORD PTR [RAX]
PMAXUB MM0,QWORD PTR [RAX]
PMINSW MM0,QWORD PTR [RAX]
PMINUB MM0,QWORD PTR [RAX]
PMOVMSKB EAX,MM0
PMOVMSKB EAX,XMM0
PMULHUW MM0,QWORD PTR [RAX]
PMULHW MM0,QWORD PTR [RAX]
PMULLW MM0,QWORD PTR [RAX]
PMULUDQ MM0,QWORD PTR [RAX]
POP R15
POP WORD PTR [RAX]
POP WORD PTR [RAX]
POPCNT RBX,QWORD PTR [RAX]
POPF
POPFQ
POR MM0,MM1
PREFETCHNTA BYTE PTR [RAX]
PREFETCHT0  BYTE PTR [RAX]
PREFETCHT1  BYTE PTR [RAX]
PREFETCHT2  BYTE PTR [RAX]
PSADBW MM0,MM7
PSHUFW MM0,MM1,2
PSLLD MM0,2
PSLLD XMM15,2
PSLLD MM0,QWORD PTR [RAX]
PSLLQ MM0,2
PSLLQ XMM15,2
PSLLW MM0,2
PSLLW XMM15,2
PSLLW MM0,QWORD PTR [RAX]
PSRAD MM0,2
PSRAD XMM15,2
PSRAD MM0,QWORD PTR [RAX]
PSRAW MM0,2
PSRAW XMM15,2
PSRAW MM0,QWORD PTR [RAX]
PSRLD MM0,2
PSRLD XMM15,2
PSRLD MM0,QWORD PTR [RAX]
PSRLQ MM0,2
PSRLQ XMM15,2
PSRLW MM0,2
PSRLW XMM15,2
PSRLW MM0,QWORD PTR [RAX]
PSUBB MM0,QWORD PTR [RAX]
PSUBD MM0,QWORD PTR [RAX]
PSUBQ MM0,QWORD PTR [RAX]
PSUBSB MM0,QWORD PTR [RAX]
PSUBSW MM0,QWORD PTR [RAX]
PSUBUSB MM0,QWORD PTR [RAX]
PSUBW MM0,QWORD PTR [RAX]
PUNPCKHBW MM0,QWORD PTR [RAX]
PUNPCKHDQ MM0,QWORD PTR [RAX]
PUNPCKHWD MM0,QWORD PTR [RAX]
PUSH R15
PUSH 0x11ff
PUSH 0x11223344
PUSH 0x1
PUSHF
PXOR MM0,MM7
RCL RBX,3
RCL BL,3
RCL RBX,1
RCL BL,1
RCL RBX,CL
RCL BL,CL
RCL RBX,3
RCR BL,3
RCR RBX,1
RCR BL,1
RCR RBX,CL
RCR BL,CL
RET 15
ROL RBX,3
ROL BL,3
ROL RBX,1
ROL BL,1
ROL RBX,CL
ROL BL,CL
ROL RBX,3
ROR BL,3
ROR RBX,1
ROR BL,1
ROR RBX,CL
ROR BL,CL
ROUNDSD XMM0,QWORD PTR [RAX],1
ROUNDSS XMM0,DWORD PTR [RAX],1
SAHF
SAL BL,3
SAL RBX,3
SAL BL,1
SAL RBX,1
SAL BL,CL
SAL RBX,CL
SAR BL,3
SAR RBX,3
SAR BL,1
SAR RBX,1
SAR BL,CL
SAR RBX,CL

SBB [RBX],RBX
SBB BL,BL 
SBB RBX,RBX
SBB BL,1
SBB RBX,0x1122
SBB RBX,1
SBB AL,1
SBB RAX,0x1122

SCASB
SCASD
SCASW
SCASQ

SETB AL
SETBE AL
SETL AL
SETLE AL
SETNB AL
SETNBE AL
SETNL AL
SETNO AL
SETNP AL
SETNS AL
SETS AL
SETP AL
SETO AL
SETNZ AL
SETZ AL

SHLD RAX,RBX,1
SHLD RAX,RBX,CL
SHRD RAX,RBX,1
SHRD RAX,RBX,CL
SHR BL,1
SHR RBX,1
SHR BL,3
SHR RBX,3
SHR BL,CL
SHR RBX,CL
SQRTSS XMM0,XMM1
SQRTSD XMM0,XMM1
STD
STI
STC
STOSB
STOSD
STOSW
STOSQ
SUB BL,BYTE PTR [RAX]
SUB EBX,DWORD PTR [RAX]
SUB BYTE PTR [RAX],BL
SUB DWORD PTR [RAX],EBX
SUB AL,1
SUB EAX,1
SUB BL,1
SUB EBX,0x1122
SUB EBX,1
SUBSD XMM0,[RAX]
SUBSS XMM0,[RAX]
TEST R8b,BYTE PTR[R15]
TEST R8, [R15]
TEST AL,1
TEST RAX,0x1122
TEST RAX,1
TEST R8b,1
TEST R8,0x1122
TEST R8,1
UCOMISD XMM0,[RAX]
UCOMISS XMM0,[RAX]
UD2
UNPCKHPS XMM0,XMM1
UNPCKLPS XMM0,XMM9
XADD R8b,R9b
XADD R8,R9
XCHG R8b,R9b
XCHG R8,RAX
XLATB
XOR BL,BYTE PTR [RAX]
XOR EBX,DWORD PTR [RAX]
XOR BYTE PTR [RAX],BL
XOR DWORD PTR [RAX],EBX
XOR AL,1
XOR EAX,1
XOR BL,1
XOR EBX,0x1122
XOR EBX,1
*/
d="\x20\x38\x48\x21\x18\x22\x38\x48\x23\x18"
"\x24\xFE\x48\x25\x1E\x0F\xF0\x00\x80\x20"
"\xFE\x48\x81\x20\x1E\x0F\xF0\x00"
"\x66\x0F\x55\x00\x0F\x55\x00\x66\x0F\x54"
"\x00\x0F\x54\x00""\x66\x0F\x3A\x0C\x00\x01"
"\x66\x0F\x3A\x0D\x00\x01"
"\x48\x0F\xBD\x00\x48\x0F\xBC\x00\x48\x0F"
"\xC8\x48\x0F\xBA\x20\x01\x48\x0F\xA3\x18"
"\x48\x0F\xBA\x28\x01\x48\x0F\xAB\x18\x48"
"\x0F\xBA\x30\x01\x48\x0F\xB3\x18\x48\x0F"
"\xBA\x38\x01\x48\x0F\xBB\x18"
"\x66\x98\x98\x48\x98\xF8\xFC\x0F\xAE\x38\xFA\xF5"
"\x48\x0F\x42\x00\x4D\x0F\x46\x36\x4D\x0F\x4C\x36"
"\x4D\x0F\x4E\x36\x4D\x0F\x43\x36\x4F\x0F\x47\x34"
"\x3E\x4F\x0F\x4D\x34\x3E\x4F\x0F\x4F\x34\x3E\x4F"
"\x0F\x41\x34\x3E\x4F\x0F\x4B\x34\x3E\x4F\x0F\x49"
"\x34\x3E\x4F\x0F\x45\x34\x3E\x4F\x0F\x40\x34\x3E"
"\x4F\x0F\x4A\x34\x3E\x4F\x0F\x48\x34\x3E\x4F\x0F"
"\x44\x34\x3E""\x38\x38\x48\x39\x18\x3A\x38\x48"
"\x3B\x18\x3C\xFE\x48\x3D\x1E\x0F\xF0\x00\x80\x38"
"\xFE\x48\x81\x38\x1E\x0F\xF0\x00"
"\xA6\x66\xA7\xA7\x48\xA7\xF2\x0F\xC2\x00\x01\xF3"
"\x0F\xC2\x00\x01""\x0F\xB0\x38\x48\x0F\xB1\x18"
"\x0F\xC7\x08\x48\x0F\xC7\x08"
"\x66\x0F\x2F\x00\x0F\x2F\x00\xF2\x48\x0F\x38"
"\xF0\x00\xF2\x48\x0F\x38\xF1\xC3"
"\x66\x0F\x2A\x00\x0F\x2A\x00\x66\x0F\x2D\x00"
"\x0F\x2D\x00\xF2\x0F\x5A\x00\xF3\x0F\x5A\x00"
"\xF3\x48\x0F\x2D\x00\x0F\x2C\xC0\xF3\x48\x0F"
"\x2C\x00\xF3\x48\x0F\x2C\x00""\x66\x99\x99"
"\x48\x99"
"\xFE\xCB\x48\xFF\x09\x40\xF6\xF7\x48\xF7\xF2"
"\xF2\x0F\x5E\x00\xF3\x0F\x5E\x00""\xC8\x10\x00"
"\x07\x66\x0F\x3A\x17\xC2\x01\xD9\xF0\xD9\xE1"
"\xD8\xC1\xDC\x00\xD8\x00"
"\xDC\xC1\xDE\xC2\xD9\xE0\x9B\xDB\xE2\xDA\xC1"
"\xDA\xD1\xDA\xC9\xDB\xC1\xDB\xD1\xDB\xC9\xDB"
"\xD9\xDA\xD9""\xD8\xD2\xD8\x10\xDC\x10\xDB\xF2"
"\xD8\xDA\xD8\x18\xDC\x18\xDF\xF2"
"\xDE\xD9""\xD9\xFF\xD9\xF6\xD8\xF2\xDC\x30\xD8"
"\x30\xDC\xFA\xDE\xFA\xD8\xFA\xDC\x38\xD8\x38"
"\xDC\xF2"
"\xDD\xC1\xDA\x00\xDE\x00\xDA\x10\xDE\x10\xDA"
"\x18\xDE\x18\xDA\x30\xDE\x30\xDA\x38\xDE\x38"
"\xDB\x00\xDF\x00\xDF\x28\xDA\x08\xDE\x08"
"\xD9\xF7\x9B\xDB\xE3\xDB\x10\xDF\x10\xDB\x18"
"\xDF\x18\xDF\x38\xDB\x08\xDF\x08\xDD\x08\xDA"
"\x20\xDE\x20\xDA\x28\xDE\x28"
"\xD9\xC1\xD9\x00\xDD\x00\xD9\xE8\xD9\x28\xD9"
"\x20\xD9\xEA\xD9\xE9\xD9\xEC\xD9\xED\xD9\xEB"
"\xD9\xEE\xD8\xC9\xD8\x08\xDC\x08\xDC\xC9\xDE\xC9"
"\xDB\xE2\xDB\xE3\xD9\xD0\xD9\x38\xD9\x30\xDD\x38"
"\xDF\xE0\xD9\xF3\xD9\xF8\xD9\xF5\xD9\xF2\xD9\xFC"
"\xD9\xFD\xD9\xFE\xD9\xFB\xD9\xFA\xD9\x10\xDD\x10"
"\xDD\xD1""\x9B\xD9\x38\x9B\xD9\x30\xD9\x18\xDD"
"\x18\xDD\xD9\x9B\xDD\x38\x9B\xDF\xE0\xD8\x20"
"\xDC\x20\xDC\xE9\xD8\xE1\xDE\xE9\xD8\x28\xDC"
"\x28\xDC\xE1\xDE\xE1\xD9\xE4""\xDD\xE1\xDB\xE9"
"\xDF\xE9\xDD\xE9\xD9\xE5\xD9\xC9\xF4\xF6\x38"
"\x48\xF7\x38\x48\x6B\xD3\x03\x48\x69\xD3\x00"
"\x01\x00\x00\x40\xF6\xEF\x48\xF7\xEF"
"\xD9\xF4\xD9\xF1\xD9\xF9\xE4\x01\xE5\x01\xEC"
"\xED\x41\xFE\x07\x49\xFF\xC7\x6C\x66\x6D\x6D"
"\x66\x0F\x3A\x21\xC1\x01\x66\x0F\x3A\x21\x00"
"\x01""\xCC\xCD\x7B""\x0F\x08\xCF\xCF\x48\xCF"
"\x72\x00\x76\x00\x67\xE3\x00\x7C\x00\x7E\x00"
"\xEB\x00\xFF\xE0\x73\x00\x77\x00\x7D\x00\x7F"
"\x00\x71\x00\x7B\x00\x79\x00\x75\x00\x70\x00"
"\x7A\x00\x78\x00\x74\x00"
"\x9F\x4F\x8D\x3C\xFE\xC9\x0F\xAE\xE8\xAC\x66"
"\xAD\xAD\x48\xAD\xE2\xFE\xE0\xFE\xE1\xFE\xF2"
"\x41\x0F\x5F\xC7\xF3\x41\x0F\x5F\xC7\x0F\xAE"
"\xF0\xF2\x41\x0F\x5D\xC7\xF3\x41\x0F\x5D\xC7"
"\x8A\x38\x48\x8B\x18\x88\x38\x48\x89\x18\xA2"
"\x66\x55\x44\x33\x22\x11\x00\x00\x48\xA3\x66"
"\x55\x44\x33\x22\x11\x00\x00\xA0\x66\x55\x44"
"\x33\x22\x11\x00\x00\x48\xA1\x66\x55\x44\x33"
"\x22\x11\x00\x00\x40\xB7\x01\x48\xC7\xC7\x01"
"\x00\x00\x00\x48\xC7\xC7\x33\x22\x11\x00\xC6"
"\x00\x01\x48\xC7\x00\x01\x00\x00\x00\x48\xC7"
"\x00\x33\x22\x11\x00\x48\x0F\x38\xF1\x18\x48"
"\x0F\x38\xF0\x18""\x66\x48\x0F\x6E\xC8\x66"
"\x0F\x6E\xC8\x66\x48\x0F\x7E\xC8\x66\x0F\x7E"
"\xC8\xF2\x0F\x12\xC1\xF2\x0F\xD6\xC1\x0F\x12"
"\xC1\x66\x0F\x16\x00\x66\x0F\x17\x00\x0F\x16"
"\x00\x0F\x17\x00\x0F\x16\xC1\x66\x0F\x12\x00"
"\x66\x0F\x13\x00\x0F\x12\x00\x0F\x13\x00\x66"
"\x0F\x50\xC0\x0F\x50\xC0\x48\x0F\xC3\x00\x0F"
"\xE7\x00\xF3\x0F\xD6\xC0\xA4\x66\xA5\xA5\x48"
"\xA5\xF2\x0F\x10\x00\xF2\x0F\x11\x00\xF3\x0F"
"\x16\xC1\xF3\x0F\x12\xC1"
"\xF3\x0F\x11\x00\xF3\x0F\x10\x00\x48\x0F\xBE"
"\xDB\x48\x0F\xBF\xDB\x48\x63\xDB\x48\x0F\xB6"
"\xDB\x48\x0F\xB7\xDB"
"\xF6\xE7\x48\xF7\xE3\xF2\x0F\x59\x00\xF3\x0F"
"\x59\x00\xF6\xDF\x48\xF7\xDB\xF6\xD7\x48\xF7"
"\xD3\x08\x18\x48\x09\x18\x0A\x18\x48\x0B\x18"
"\x0C\x01\x48\x0D\x33\x22\x11\x00\x80\xCB\x01"
"\x48\x81\xCB\x33\x22\x11\x00\x48\x83\xCB\x01"
"\xE6\x01\xE7\x01\xEF\x6E\x66\x6F\x6F\x0F\x6B"
"\x00\x0F\x63\x00\x0F\x67\x00\x0F\xFC\x00\x0F"
"\xFE\x00\x0F\xD4\x00\x0F\xEC\x00\x0F\xED\x00"
"\x0F\xDC\x00\x0F\xDD\x00\x0F\xFD\x00\x0F\xDB"
"\x00\x0F\xDF\x00\xF3\x90\x0F\xE0\x00\x0F\xE3"
"\x00\x0F\x74\x00\x0F\x76\x00\x0F\x75\x00\x0F"
"\x64\x00\x0F\x66\x00\x0F\x65\x00\x66\x0F\x3A"
"\x14\x00\x01\x66\x0F\x3A\x16\x00\x01\x66\x48"
"\x0F\x3A\x16\x00\x01\x66\x0F\x3A\x15\x00\x01"
"\x66\x0F\x3A\x20\xC0\x01\x66\x0F\xC4\xC0\x01"
"\x66\x0F\x3A\x22\xC0\x01\x66\x48\x0F\x3A\x22"
"\xC0\x01\x0F\xF5\x00\x0F\xEE\x00\x0F\xDE\x00"
"\x0F\xEA\x00\x0F\xDA\x00\x0F\xD7\xC0\x66\x0F"
"\xD7\xC0"
"\x0F\xE4\x00\x0F\xE5\x00\x0F\xD5\x00\x0F\xF4"
"\x00\x41\x5F\x66\x8F\x00\x66\x8F\x00\xF3\x48"
"\x0F\xB8\x18\x9D\x9D\x0F\xEB\xC1\x0F\x18\x00"
"\x0F\x18\x08\x0F\x18\x10\x0F\x18\x18\x0F\xF6"
"\xC7\x0F\x70\xC1\x02\x0F\x72\xF0\x02\x66\x41"
"\x0F\x72\xF7\x02\x0F\xF2\x00\x0F\x73\xF0\x02"
"\x66\x41\x0F\x73\xF7\x02\x0F\x71\xF0\x02\x66"
"\x41\x0F\x71\xF7\x02\x0F\xF1\x00\x0F\x72\xE0"
"\x02\x66\x41\x0F\x72\xE7\x02\x0F\xE2\x00\x0F"
"\x71\xE0\x02\x66\x41\x0F\x71\xE7\x02\x0F\xE1"
"\x00\x0F\x72\xD0\x02\x66\x41\x0F\x72\xD7\x02"
"\x0F\xD2\x00\x0F\x73\xD0\x02\x66\x41\x0F\x73"
"\xD7\x02\x0F\x71\xD0\x02\x66\x41\x0F\x71\xD7"
"\x02\x0F\xD1\x00""\x0F\xF8\x00\x0F\xFA\x00"
"\x0F\xFB\x00\x0F\xE8\x00\x0F\xE9\x00\x0F\xD8"
"\x00\x0F\xF9\x00\x0F\x68\x00\x0F\x6A\x00\x0F"
"\x69\x00\x41\x57\x68\xFF\x11\x00\x00\x68\x44"
"\x33\x22\x11\x6A\x01\x9C\x0F\xEF\xC7\x48\xC1"
"\xD3\x03\xC0\xD3\x03\x48\xD1\xD3\xD0\xD3\x48"
"\xD3\xD3\xD2\xD3\x48\xC1\xD3\x03\xC0\xDB\x03"
"\x48\xD1\xDB\xD0\xDB\x48\xD3\xDB\xD2\xDB\xC2"
"\x0F\x00\x48\xC1\xC3\x03\xC0\xC3\x03\x48\xD1"
"\xC3\xD0\xC3\x48\xD3\xC3\xD2\xC3\x48\xC1\xC3"
"\x03\xC0\xCB\x03\x48\xD1\xCB\xD0\xCB\x48\xD3"
"\xCB\xD2\xCB"
"\x66\x0F\x3A\x0B\x00\x01\x66\x0F\x3A\x0A\x00"
"\x01\x9E\xC0\xE3\x03\x48\xC1\xE3\x03\xD0\xE3"
"\x48\xD1\xE3\xD2\xE3\x48\xD3\xE3\xC0\xFB\x03"
"\x48\xC1\xFB\x03\xD0\xFB\x48\xD1\xFB\xD2\xFB"
"\x48\xD3\xFB\x48\x19\x1B\x18\xDB\x48\x19\xDB"
"\x80\xDB\x01\x48\x81\xDB\x22\x11\x00\x00\x48"
"\x83\xDB\x01\x1C\x01\x48\x1D\x22\x11\x00\x00"
"\xAE\xAF\x66\xAF\x48\xAF\x0F\x92\xC0\x0F\x96"
"\xC0\x0F\x9C\xC0\x0F\x9E\xC0\x0F\x93\xC0\x0F"
"\x97\xC0\x0F\x9D\xC0\x0F\x91\xC0\x0F\x9B\xC0"
"\x0F\x99\xC0\x0F\x98\xC0\x0F\x9A\xC0\x0F\x90"
"\xC0\x0F\x95\xC0\x0F\x94\xC0""\x48\x0F\xA4"
"\xD8\x01\x48\x0F\xA5\xD8\x48\x0F\xAC\xD8\x01"
"\x48\x0F\xAD\xD8\xD0\xEB\x48\xD1\xEB\xC0\xEB"
"\x03\x48\xC1\xEB\x03\xD2\xEB\x48\xD3\xEB"
"\xF3\x0F\x51\xC1\xF2\x0F\x51\xC1\xFD\xFB\xF9"
"\xAA\xAB\x66\xAB\x48\xAB\x2A\x18\x2B\x18\x28"
"\x18\x29\x18\x2C\x01\x83\xE8\x01\x80\xEB\x01"
"\x81\xEB\x22\x11\x00\x00\x83\xEB\x01\xF2\x0F"
"\x5C\x00\xF3\x0F\x5C\x00\x45\x84\x07\x4D\x85"
"\x07\xA8\x01\x48\xA9\x22\x11\x00\x00\x48\xA9"
"\x01\x00\x00\x00\x41\xF6\xC0\x01\x49\xF7\xC0"
"\x22\x11\x00\x00\x49\xF7\xC0\x01\x00\x00\x00"
"\x66\x0F\x2E\x00\x0F\x2E\x00\x0F\x0B\x0F\x15"
"\xC1\x41\x0F\x14\xC1\x45\x0F\xC0\xC8\x4D\x0F"
"\xC1\xC8\x45\x86\xC8\x49\x90\xD7\x32\x18\x33"
"\x18\x30\x18\x31\x18\x34\x01\x83\xF0\x01\x80"
"\xF3\x01\x81\xF3\x22\x11\x00\x00\x83\xF3\x01";
cnt=600;
while(cnt--)
  d=DisasOpc(DocPut,d);
#endif
