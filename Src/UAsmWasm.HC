//Kanye West is lit
//WebAssembly s-expression disassembler, modelled on UAsmX64.HC:
//  * WasmOpcodes.HC is a declarative row table (prefix/code/imm shapes/flags)
//    that a future Wasm assembler can consume.
//  * CWasmOpcode is the CHash entry used for name lookup.
//  * WasmDisasOpc() decodes exactly one instruction and returns the next byte.
//  * WasmUf() locates a code-section body, prints the (func ...) envelope and
//    loops WasmDisasOpc.  One parenthesized expression per instruction.

#define WASM_BUNDLE_BASE 1048576

// Operand shapes.  A row names the bytes WasmDisasOpc must consume; the same
// shapes describe what an assembler must emit.
#define WASM_IMM_NONE		0
#define WASM_IMM_BLOCKTYPE	1
#define WASM_IMM_U32		2
#define WASM_IMM_LOCAL_IDX	3
#define WASM_IMM_GLOBAL_IDX	4
#define WASM_IMM_TABLE_IDX	5
#define WASM_IMM_FUNC_IDX	6
#define WASM_IMM_TYPE_IDX	7
#define WASM_IMM_DATA_IDX	8
#define WASM_IMM_ELEM_IDX	9
#define WASM_IMM_MEM_IDX	10
#define WASM_IMM_S32		11
#define WASM_IMM_S64		12
#define WASM_IMM_F32		13
#define WASM_IMM_F64		14
#define WASM_IMM_MEMARG		15
#define WASM_IMM_BR_TABLE	16
#define WASM_IMM_TRY_TABLE	17
#define WASM_IMM_SELECT_TYPES	18
#define WASM_IMM_CALL_INDIRECT	19
#define WASM_IMM_MEMORY_INIT	20
#define WASM_IMM_MEMORY_COPY	21
#define WASM_IMM_TABLE_INIT	22
#define WASM_IMM_TABLE_COPY	23
#define WASM_IMM_HEAPTYPE	24
#define WASM_IMM_V128		25
#define WASM_IMM_SHUFFLE	26
#define WASM_IMM_LANE		27
#define WASM_IMM_MEMARG_LANE	28

// Control nesting hints; END/ELSE/DELEGATE are handled before the line is
// indented, OPEN after it is printed.
#define WASM_OPF_OPEN		1
#define WASM_OPF_ELSE		2
#define WASM_OPF_END		4
#define WASM_OPF_DELEGATE	8
#define WASM_OPF_TRY_TABLE	16
#define WASM_OPF_LEGACY_CATCH	32

#include "WasmOpcodes.HC"

class CWasmOpcode:CHash {
  I64 prefix,opcode,imm1,imm2,flags;
};

// One table row per (prefix,opcode); no aliases are needed for disassembly.
// The name hash is kept for a future assembler, like cmp.asm_hash in UAsmX64.
CWasmOpcode *wasm_op_buckets[0x10000];
CHashTable *wasm_op_names;

I64 WasmOpBucket(I64 prefix,I64 code) {
  if(code<0||code>255) return -1;
  if(prefix==-1) return code;
  if(prefix==0xfc) return 0xfc00+code;
  if(prefix==0xfd) return 0xfd00+code;
  if(prefix==0xfe) return 0xfe00+code;
  return -1;
}

CWasmOpcode *WasmFindOp(I64 prefix,I64 code) {
  I64 idx=WasmOpBucket(prefix,code);
  if(idx<0) return NULL;
  return wasm_op_buckets[idx];
}

U0 WasmUAsmInit() {
  I64 row,idx;
  CWasmOpcode *opc;
  wasm_op_names=HashTableNew(0x800);
  MemSet(wasm_op_buckets,0,sizeof(I64)*0x10000);
  for(row=0;row!=WASM_OPCODE_ROWS_CNT;row++) {
    opc=CAlloc(sizeof(CWasmOpcode));
    opc->type=HTT_OPCODE;
    opc->prefix=wasm_op_prefix[row];
    opc->opcode=wasm_op_code[row];
    opc->imm1=wasm_op_imm1[row];
    opc->imm2=WASM_IMM_NONE;
    opc->flags=wasm_op_flags[row];
    opc->str=StrNew(wasm_op_name[row]);
    HashAdd(opc,wasm_op_names);
    idx=WasmOpBucket(opc->prefix,opc->opcode);
    if(idx>=0)
      wasm_op_buckets[idx]=opc;
  }
}
WasmUAsmInit;

//A bounded LEB reader.  p==end is the only terminator; no declared size is
//trusted, so a truncated body simply stops the decode.
class CWasmRd {
  U8 *p,*lim;
};

Bool WasmRdByte(CWasmRd *r,U8 *out) {
  if(r->p>=r->lim) return FALSE;
  *out=*r->p++;
  return TRUE;
}

Bool WasmRdBytes(CWasmRd *r,U8 **out,I64 n) {
  if(n<0||n>r->lim-r->p) return FALSE;
  *out=r->p;
  r->p+=n;
  return TRUE;
}

Bool WasmRdU32(CWasmRd *r,U32 *out) {
  I64 i;
  U8 b;
  U64 v=0;
  for(i=0;i<5;i++) {
    if(!WasmRdByte(r,&b)) return FALSE;
    if(i==4) {
      if(b&0x70) return FALSE;
    }
    v|=(b&0x7f)<<(7*i);
    if(!(b&0x80)) {
      *out=v;
      return TRUE;
    }
  }
  return FALSE;
}

Bool WasmRdU64(CWasmRd *r,U64 *out) {
  I64 i;
  U8 b;
  U64 v=0;
  for(i=0;i<10;i++) {
    if(!WasmRdByte(r,&b)) return FALSE;
    if(i==9) {
      if(b&0x7e) return FALSE;
    }
    v|=(b&0x7f)<<(7*i);
    if(!(b&0x80)) {
      *out=v;
      return TRUE;
    }
  }
  return FALSE;
}

Bool WasmRdSleb(CWasmRd *r,I64 bits,I64 *out) {
  I64 i,max,shift;
  U8 b;
  U64 v=0;
  max=(bits+6)/7;
  shift=0;
  for(i=0;i<max;i++) {
    if(!WasmRdByte(r,&b)) return FALSE;
    v|=(b&0x7f)<<shift;
    shift+=7;
    if(!(b&0x80)) {
      if(shift<64&&(b&0x40))
        v|=0xFFFFFFFFFFFFFFFF<<shift;
      *out=v;
      return TRUE;
    }
  }
  return FALSE;
}

Bool WasmRdU32le(CWasmRd *r,U32 *out) {
  U8 *p;
  U32 v;
  if(!WasmRdBytes(r,&p,4)) return FALSE;
  v=p[0]|p[1]<<8|p[2]<<16|p[3]<<24;
  *out=v;
  return TRUE;
}

Bool WasmRdU64le(CWasmRd *r,U64 *out) {
  U8 *p;
  U64 v=0;
  I64 i;
  if(!WasmRdBytes(r,&p,8)) return FALSE;
  for(i=0;i<8;i++)
    v|=p[i]<<(8*i);
  *out=v;
  return TRUE;
}

Bool WasmSkipName(CWasmRd *r) {
  U8 *p;
  U32 n;
  if(!WasmRdU32(r,&n)) return FALSE;
  return WasmRdBytes(r,&p,n);
}

U8 *WasmHeaptypeName(I64 v) {
  switch(v) {
    case -16: return "func";
    case -17: return "extern";
    case -18: return "any";
    case -19: return "eq";
    case -20: return "i31";
    case -21: return "struct";
    case -22: return "array";
    case -23: return "exn";
    case -15: return "none";
    case -14: return "noextern";
    case -13: return "nofunc";
    case -12: return "noexn";
  }
  return NULL;
}

U8 *WasmValtypeName(U8 b) {
  switch(b) {
    case 0x7f: return "i32";
    case 0x7e: return "i64";
    case 0x7d: return "f32";
    case 0x7c: return "f64";
    case 0x7b: return "v128";
    case 0x70: return "funcref";
    case 0x6f: return "externref";
    case 0x6e: return "anyref";
    case 0x6d: return "eqref";
    case 0x6c: return "i31ref";
    case 0x6b: return "structref";
    case 0x6a: return "arrayref";
    case 0x69: return "exnref";
    case 0x74: return "nullexnref";
    case 0x73: return "nullfuncref";
    case 0x72: return "nullexternref";
    case 0x71: return "nullref";
  }
  return NULL;
}

Bool WasmReadHeaptype(CWasmRd *r,U8 *out,I64 cap) {
  I64 v;
  U8 *name;
  if(!WasmRdSleb(r,33,&v)) return FALSE;
  name=WasmHeaptypeName(v);
  if(name)
    StrPrint(out,"%s",name);
  else if(v>=0)
    StrPrint(out,"type %d",v);
  else
    StrPrint(out,"heaptype %d",v);
  return TRUE;
}

Bool WasmReadValtype(CWasmRd *r,U8 *out,I64 cap) {
  U8 b,ht[96];
  U8 *name;
  if(!WasmRdByte(r,&b)) return FALSE;
  name=WasmValtypeName(b);
  if(name) {
    StrPrint(out,"%s",name);
    return TRUE;
  }
  if(b==0x63||b==0x64) {
    if(!WasmReadHeaptype(r,ht,96)) return FALSE;
    if(b==0x63)
      StrPrint(out,"(ref null %s)",ht);
    else
      StrPrint(out,"(ref %s)",ht);
    return TRUE;
  }
  return FALSE;
}

Bool WasmReadBlocktype(CWasmRd *r,U8 *out,I64 cap) {
  U8 b,vt[96];
  I64 v;
  if(r->p>=r->lim) return FALSE;
  b=*r->p;
  if(b==0x40) {
    r->p++;
    out[0]=0;
    return TRUE;
  }
  if(WasmValtypeName(b)||b==0x63||b==0x64) {
    if(!WasmReadValtype(r,vt,96)) return FALSE;
    StrPrint(out,"(result %s)",vt);
    return TRUE;
  }
  if(!WasmRdSleb(r,33,&v)) return FALSE;
  if(v<0) return FALSE;
  StrPrint(out,"(type %d)",v);
  return TRUE;
}

Bool WasmReadMemarg(CWasmRd *r,I64 *align,I64 *ofs,I64 *mem,Bool *has_mem) {
  U32 a,mi,off;
  if(!WasmRdU32(r,&a)) return FALSE;
  *has_mem=(a&0x40)!=0;
  *mem=0;
  if(*has_mem) {
    a&=~0x40;
    if(!WasmRdU32(r,&mi)) return FALSE;
    *mem=mi;
  }
  if(!WasmRdU32(r,&off)) return FALSE;
  *align=a;
  *ofs=off;
  return TRUE;
}

#define WASM_LINE_CAP 4096
class CWasmLine {
  U8 buf[WASM_LINE_CAP];
  I64 len;
};

U0 WasmLinePrint(CWasmLine *out,U8 *fmt,...) {
  U8 tmp[512];
  U8 *st=StrPrintJoin(tmp,fmt,argc,argv);
  I64 n=StrLen(st);
  if(out->len+n>=WASM_LINE_CAP-1)
    n=WASM_LINE_CAP-1-out->len;
  if(n>0)
    MemCpy(out->buf+out->len,st,n);
  out->len+=n;
  out->buf[out->len]=0;
}

U0 WasmLineIndent(CWasmLine *out,I64 indent) {
  while(indent-->0)
    WasmLinePrint(out,"  ");
}

U0 WasmDocIndent(CDoc *doc,I64 indent) {
  while(indent-->0)
    DocPrint(doc,"  ");
}

U0 WasmPrintMemarg(CWasmLine *line,I64 align,I64 ofs,I64 mem,Bool has_mem) {
  I64 bytes;
  bytes=0;
  if(align<63)
    bytes=1<<align;
  WasmLinePrint(line," align=%d offset=%d",bytes,ofs);
  if(has_mem)
    WasmLinePrint(line," index=%d",mem);
}

//Decode ONE instruction as an indented s-expression, returning the next byte.
//On an unknown opcode the expression is printed and NULL is returned; the
//caller stops that function body.
U8 *WasmDisasOpc(CDoc *doc,U8 *data,U8 *lim,I64 *indent) {
  CWasmRd r;
  CWasmLine line;
  CWasmOpcode *opc;
  U8 op,ch;
  U8 bt[96],vt[96],ht[96];
  U8 *p;
  U32 ua,ub,bits;
  U64 bits64;
  I64 prefix,code,indent2,i,count,align,ofs,mem,has_mem,v,e;
  F64 d;
  r.p=data;
  r.lim=lim;
  line.len=0;
  line.buf[0]=0;
  if(!WasmRdByte(&r,&op))
    return NULL;
  prefix=-1;
  code=op;
  if(op==0xfc||op==0xfd||op==0xfe) {
    if(!WasmRdU32(&r,&ua))
      return NULL;
    prefix=op;
    code=ua;
  }
  opc=WasmFindOp(prefix,code);
  if(!opc) {
    WasmDocIndent(doc,*indent);
    if(prefix==-1)
      DocPrint(doc,"(unknown 0x%02X)\n",code);
    else
      DocPrint(doc,"(unknown 0x%02X 0x%X)\n",prefix,code);
    return NULL;
  }
  indent2=*indent;
  if(opc->flags&WASM_OPF_END) {
    indent2--;
    if(indent2<0) indent2=0;
    *indent=indent2;
  } else if(opc->flags&WASM_OPF_ELSE) {
    indent2--;
    if(indent2<0) indent2=0;
  } else if(opc->flags&WASM_OPF_DELEGATE) {
    indent2--;
    if(indent2<0) indent2=0;
    *indent=indent2;
  }

  //br_table vectors are unbounded; print them straight to the document so a
  //huge switch table cannot overflow the line buffer.
  if(opc->imm1==WASM_IMM_BR_TABLE) {
    if(!WasmRdU32(&r,&ua)) return NULL;
    WasmDocIndent(doc,indent2);
    DocPrint(doc,"(br_table");
    for(i=0;i<ua;i++) {
      if(!WasmRdU32(&r,&ub)) return NULL;
      DocPrint(doc," %d",ub);
    }
    if(!WasmRdU32(&r,&ub)) return NULL;
    DocPrint(doc," %d)\n",ub);
    return r.p;
  }

  //try_table's catch vector is part of the instruction (and opens a block).
  if(opc->flags&WASM_OPF_TRY_TABLE) {
    if(!WasmReadBlocktype(&r,bt,96)) return NULL;
    WasmDocIndent(doc,indent2);
    if(bt[0])
      DocPrint(doc,"(try_table %s)\n",bt);
    else
      DocPrint(doc,"(try_table)\n");
    (*indent)++;
    if(!WasmRdU32(&r,&ua)) return NULL;
    for(i=0;i<ua;i++) {
      if(!WasmRdByte(&r,&ch)) return NULL;
      WasmDocIndent(doc,*indent);
      if(ch==0x00||ch==0x01) {
        if(!WasmRdU32(&r,&ua)) return NULL;
        if(!WasmRdU32(&r,&ub)) return NULL;
        if(ch==0x00)
          DocPrint(doc,"(catch tag=%d br=%d)\n",ua,ub);
        else
          DocPrint(doc,"(catch_ref tag=%d br=%d)\n",ua,ub);
      } else if(ch==0x02||ch==0x03) {
        if(!WasmRdU32(&r,&ua)) return NULL;
        if(ch==0x02)
          DocPrint(doc,"(catch_all br=%d)\n",ua);
        else
          DocPrint(doc,"(catch_all_ref br=%d)\n",ua);
      } else
        return NULL;
    }
    return r.p;
  }

  WasmLineIndent(&line,indent2);
  WasmLinePrint(&line,"(%s",opc->str);

  if(opc->imm1==WASM_IMM_BLOCKTYPE) {
    if(!WasmReadBlocktype(&r,bt,96)) return NULL;
    if(bt[0])
      WasmLinePrint(&line," %s",bt);
  } else if(opc->imm1==WASM_IMM_U32||opc->imm1==WASM_IMM_LOCAL_IDX||
	    opc->imm1==WASM_IMM_GLOBAL_IDX||opc->imm1==WASM_IMM_FUNC_IDX) {
    if(!WasmRdU32(&r,&ua)) return NULL;
    WasmLinePrint(&line," %d",ua);
  } else if(opc->imm1==WASM_IMM_TYPE_IDX) {
    if(!WasmRdU32(&r,&ua)) return NULL;
    WasmLinePrint(&line," type=%d",ua);
  } else if(opc->imm1==WASM_IMM_TABLE_IDX||opc->imm1==WASM_IMM_MEM_IDX||
	    opc->imm1==WASM_IMM_DATA_IDX||opc->imm1==WASM_IMM_ELEM_IDX) {
    if(!WasmRdU32(&r,&ua)) return NULL;
    WasmLinePrint(&line," index=%d",ua);
  } else if(opc->imm1==WASM_IMM_CALL_INDIRECT) {
    if(!WasmRdU32(&r,&ua)) return NULL;
    if(!WasmRdU32(&r,&ub)) return NULL;
    WasmLinePrint(&line," type=%d index=%d",ua,ub);
  } else if(opc->imm1==WASM_IMM_MEMORY_INIT) {
    if(!WasmRdU32(&r,&ua)) return NULL;
    if(!WasmRdU32(&r,&ub)) return NULL;
    WasmLinePrint(&line," data=%d index=%d",ua,ub);
  } else if(opc->imm1==WASM_IMM_MEMORY_COPY) {
    if(!WasmRdU32(&r,&ua)) return NULL;
    if(!WasmRdU32(&r,&ub)) return NULL;
    WasmLinePrint(&line," index=%d index=%d",ua,ub);
  } else if(opc->imm1==WASM_IMM_TABLE_INIT) {
    if(!WasmRdU32(&r,&ua)) return NULL;
    if(!WasmRdU32(&r,&ub)) return NULL;
    WasmLinePrint(&line," elem=%d index=%d",ua,ub);
  } else if(opc->imm1==WASM_IMM_TABLE_COPY) {
    if(!WasmRdU32(&r,&ua)) return NULL;
    if(!WasmRdU32(&r,&ub)) return NULL;
    WasmLinePrint(&line," index=%d index=%d",ua,ub);
  } else if(opc->imm1==WASM_IMM_S32) {
    if(!WasmRdSleb(&r,32,&v)) return NULL;
    WasmLinePrint(&line," %d",v);
  } else if(opc->imm1==WASM_IMM_S64) {
    if(!WasmRdSleb(&r,64,&v)) return NULL;
    WasmLinePrint(&line," %d",v);
  } else if(opc->imm1==WASM_IMM_F32) {
    if(!WasmRdU32le(&r,&bits)) return NULL;
    //The AOT compile has no F32 type: rebuild the IEEE754 single value in
    //an F64 so f32.const prints a decimal number.
    d=bits&0x7fffff;
    e=(bits>>23)&0xff;
    if(e==0xff) {
      if(d) WasmLinePrint(&line," nan");
      else if(bits&0x80000000) WasmLinePrint(&line," -inf");
      else WasmLinePrint(&line," inf");
    } else {
      if(e) {
	d+=0x800000;
	e-=127;
      } else
	e=-126;
      d*=Pow(2,e-23);
      if(bits&0x80000000) d=-d;
      WasmLinePrint(&line," %g",d);
    }
  } else if(opc->imm1==WASM_IMM_F64) {
    if(!WasmRdU64le(&r,&bits64)) return NULL;
    MemCpy(&d,&bits64,8);
    WasmLinePrint(&line," %g",d);
  } else if(opc->imm1==WASM_IMM_MEMARG) {
    if(!WasmReadMemarg(&r,&align,&ofs,&mem,&has_mem)) return NULL;
    WasmPrintMemarg(&line,align,ofs,mem,has_mem);
  } else if(opc->imm1==WASM_IMM_SELECT_TYPES) {
    if(!WasmRdU32(&r,&ua)) return NULL;
    if(ua) {
      WasmLinePrint(&line," (result");
      for(i=0;i<ua;i++) {
        if(!WasmReadValtype(&r,vt,96)) return NULL;
        WasmLinePrint(&line," %s",vt);
      }
      WasmLinePrint(&line,")");
    }
  } else if(opc->imm1==WASM_IMM_HEAPTYPE) {
    if(!WasmReadHeaptype(&r,ht,96)) return NULL;
    WasmLinePrint(&line," %s",ht);
  } else if(opc->imm1==WASM_IMM_V128) {
    if(!WasmRdBytes(&r,&p,16)) return NULL;
    WasmLinePrint(&line," i32x4");
    for(i=0;i<4;i++) {
      bits=p[4*i]|p[4*i+1]<<8|p[4*i+2]<<16|p[4*i+3]<<24;
      WasmLinePrint(&line," 0x%08X",bits);
    }
  } else if(opc->imm1==WASM_IMM_SHUFFLE) {
    if(!WasmRdBytes(&r,&p,16)) return NULL;
    for(i=0;i<16;i++)
      WasmLinePrint(&line," %d",p[i]);
  } else if(opc->imm1==WASM_IMM_LANE) {
    if(!WasmRdByte(&r,&ch)) return NULL;
    WasmLinePrint(&line," %d",ch);
  } else if(opc->imm1==WASM_IMM_MEMARG_LANE) {
    if(!WasmReadMemarg(&r,&align,&ofs,&mem,&has_mem)) return NULL;
    WasmPrintMemarg(&line,align,ofs,mem,has_mem);
    if(!WasmRdByte(&r,&ch)) return NULL;
    WasmLinePrint(&line," lane=%d",ch);
  }

  WasmLinePrint(&line,")");
  DocPrint(doc,"%s\n",line.buf);
  if(opc->flags&WASM_OPF_OPEN)
    (*indent)++;
  return r.p;
}

//Find one section payload (id 2 import, 10 code, ...).  Bounds checked.
Bool WasmFindSection(U8 *module,I64 len,I64 want,U8 **start,U8 **lim) {
  CWasmRd r;
  U8 id;
  U32 sz;
  if(len<8) return FALSE;
  if(module[0]||module[1]!='a'||module[2]!='s'||module[3]!='m')
    return FALSE;
  if(module[4]!=1||module[5]||module[6]||module[7])
    return FALSE;
  r.p=module+8;
  r.lim=module+len;
  while(r.p<r.lim) {
    if(!WasmRdByte(&r,&id)) return FALSE;
    if(!WasmRdU32(&r,&sz)) return FALSE;
    if(sz>r.lim-r.p) return FALSE;
    if(id==want) {
      *start=r.p;
      *lim=r.p+sz;
      return TRUE;
    }
    r.p+=sz;
  }
  return FALSE;
}

Bool WasmSkipLimits(CWasmRd *r) {
  U8 flags;
  U32 v;
  U64 v64;
  if(!WasmRdByte(r,&flags)) return FALSE;
  if(flags&~7) return FALSE;
  if(flags&4) {
    if(!WasmRdU64(r,&v64)) return FALSE;
    if(flags&1)
      if(!WasmRdU64(r,&v64)) return FALSE;
  } else {
    if(!WasmRdU32(r,&v)) return FALSE;
    if(flags&1)
      if(!WasmRdU32(r,&v)) return FALSE;
  }
  return TRUE;
}

//Imported functions occupy the first indices of the name/table index space.
//Number of defined functions in the code section.  Image symbols use
//WASM_BUNDLE_BASE + ordinal, so this bounds the ordinal passed to WasmUf().
I64 WasmDefinedFnCount(U8 *module,I64 len) {
  U8 *code,*lim;
  CWasmRd r;
  U32 n;
  if(!WasmFindSection(module,len,10,&code,&lim)) return 0;
  r.p=code;
  r.lim=lim;
  if(!WasmRdU32(&r,&n)) return 0;
  return n;
}

I64 WasmImportFuncCount(U8 *sec,U8 *lim) {
  CWasmRd r;
  U8 kind,vt,mut,attr;
  U32 n,t;
  I64 i,count=0;
  r.p=sec;
  r.lim=lim;
  if(!WasmRdU32(&r,&n)) return -1;
  for(i=0;i<n;i++) {
    if(!WasmSkipName(&r)) return -1;
    if(!WasmSkipName(&r)) return -1;
    if(!WasmRdByte(&r,&kind)) return -1;
    switch(kind) {
      case 0:
        if(!WasmRdU32(&r,&t)) return -1;
        count++;
        break;
      case 1:
        if(!WasmRdByte(&r,&vt)) return -1;
        if(!WasmSkipLimits(&r)) return -1;
        break;
      case 2:
        if(!WasmSkipLimits(&r)) return -1;
        break;
      case 3:
        if(!WasmRdByte(&r,&vt)) return -1;
        if(vt==0x63||vt==0x64) {
          I64 ht;
          if(!WasmRdSleb(&r,33,&ht)) return -1;
        }
        if(!WasmRdByte(&r,&mut)) return -1;
        break;
      case 4:
        if(!WasmRdByte(&r,&attr)) return -1;
        if(!WasmRdU32(&r,&t)) return -1;
        break;
      default:
        return -1;
    }
  }
  return count;
}

//Disassemble the function at `func_ordinal` (0-based among defined functions;
//the bundle's table offset).  Imports are added back for the printed index.
U0 WasmUf(U8 *module,I64 len,I64 func_ordinal,CDoc *doc=NULL) {
  U8 *code,*code_end,*imp,*imp_end,*body,*body_end,*p;
  CWasmRd cr,br;
  U32 count,sz,ngroups,nlocals;
  U8 vt[96];
  I64 i,nimports,indent;
  if(!doc)
    doc=DocPut;
  if(!WasmFindSection(module,len,10,&code,&code_end)) {
    DocPrint(doc,"; wasm: no code section\n");
    return;
  }
  nimports=0;
  if(WasmFindSection(module,len,2,&imp,&imp_end))
    nimports=WasmImportFuncCount(imp,imp_end);
  if(nimports<0)
    nimports=0;
  cr.p=code;
  cr.lim=code_end;
  if(!WasmRdU32(&cr,&count)) {
    DocPrint(doc,"; wasm: bad code section\n");
    return;
  }
  if(func_ordinal<0||func_ordinal>=count) {
    DocPrint(doc,"; wasm: function %d not in code section\n",func_ordinal);
    return;
  }
  body=NULL;
  body_end=NULL;
  for(i=0;i<=func_ordinal;i++) {
    if(!WasmRdU32(&cr,&sz)) {
      DocPrint(doc,"; wasm: truncated code section\n");
      return;
    }
    if(sz>cr.lim-cr.p) {
      DocPrint(doc,"; wasm: body past code section\n");
      return;
    }
    if(i==func_ordinal) {
      body=cr.p;
      body_end=cr.p+sz;
    }
    cr.p+=sz;
  }
  br.p=body;
  br.lim=body_end;
  if(!WasmRdU32(&br,&ngroups)) {
    DocPrint(doc,"; wasm: bad locals vector\n");
    return;
  }
  DocPrint(doc,"(func %d\n",func_ordinal+nimports);
  for(i=0;i<ngroups;i++) {
    if(!WasmRdU32(&br,&nlocals)) {
      DocPrint(doc,"; wasm: bad locals group\n");
      return;
    }
    if(!WasmReadValtype(&br,vt,96)) {
      DocPrint(doc,"; wasm: bad local type\n");
      return;
    }
    if(nlocals) {
      WasmDocIndent(doc,1);
      if(nlocals>1)
        DocPrint(doc,"(local %s) ;; x%d\n",vt,nlocals);
      else
        DocPrint(doc,"(local %s)\n",vt);
    }
  }
  indent=1;
  p=br.p;
  while(p<body_end) {
    p=WasmDisasOpc(doc,p,body_end,&indent);
    if(!p) {
      //Unknown/truncated instruction already printed.  Close the blocks that
      //are still open so the s-expressions stay balanced.
      while(indent>0) {
        indent--;
        WasmDocIndent(doc,indent);
        DocPrint(doc,"(end)\n");
      }
      break;
    }
    if(indent<=0)
      break;
  }
  DocPrint(doc,")\n");
}
