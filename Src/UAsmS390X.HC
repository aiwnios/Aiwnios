// Disassembler for Linux-on-Z (s390x, 64-bit big-endian z/Architecture).
// z/Architecture instruction length is encoded in the top 2 bits of the first
// halfword (byte 0): 00 -> 2 bytes, 01/10 -> 4 bytes, 11 -> 6 bytes.

I64 S390XSext(I64 v,I64 bits) {
  I64 sign=1<<(bits-1);
  if (v&sign)
    return v-(1<<bits);
  return v;
}

U16 S390XReadBE16(U8 *p) {
  return (p[0]<<8)|p[1];
}

U32 S390XReadBE32(U8 *p) {
  return (p[0]<<24)|(p[1]<<16)|(p[2]<<8)|p[3];
}

I64 S390XDisp20(U8 *p) {
  I64 dl=((p[2]&0xF)<<8)|p[3];
  I64 dh=p[4];
  I64 d=(dh<<12)|dl;
  return S390XSext(d,20);
}

U0 S390XPrintMem(CDoc *doc,I64 disp,I64 x2,I64 b2) {
  if (x2)
    DocPrint(doc,"%d(%%r%d,%%r%d)",disp,x2,b2);
  else if (b2)
    DocPrint(doc,"%d(%%r%d)",disp,b2);
  else
    DocPrint(doc,"%d",disp);
}

U0 S390XPrintTarget(CDoc *doc,U8 *pc,I64 rel_half,U8 *sym_name,U8 *sym_base) {
  U8 *dst=pc+(rel_half<<1);
  if (sym_name && sym_base)
    DocPrint(doc,"%s+0x%X (0x%p)",sym_name,dst-sym_base,dst);
  else
    DocPrint(doc,"0x%p",dst);
}

U8 *DisasOpc(CDoc *doc,U8 *data,U8 *sym_name=NULL,U8 *sym_base=NULL) {
  U8 b0=data[0],b1=data[1];
  I64 top=b0>>6;
  I64 len,i;
  I64 r1,r2,r3,x2,b2,d12,d20,imm16,imm32;
  U16 op16;
  U8 op2;

  if (top==0)
    len=2;
  else if (top==3)
    len=6;
  else
    len=4;

  if (sym_name && sym_base)
    DocPrint(doc,"%s+%04X  ",sym_name,data-sym_base);
  else
    DocPrint(doc,"%016X  ",data);

  for (i=0;i<6;i++) {
    if (i<len)
      DocPrint(doc,"%02X",data[i]);
    else
      DocPrint(doc,"  ");
    if (i==1 || i==3)
      DocPrint(doc," ");
  }
  DocPrint(doc,"  ");

  if (len==2) {
    r1=(b1>>4)&15;
    r2=b1&15;
    if (b0==0x07) {
      if (r1==15)
        DocPrint(doc,"BR %%r%d\n",r2);
      else if (r1==0)
        DocPrint(doc,"NOPR %%r%d\n",r2);
      else
        DocPrint(doc,"BCR %d,%%r%d\n",r1,r2);
    } else if (b0==0x0A) {
      DocPrint(doc,"SVC %d\n",b1);
    } else if (b0==0x0D) {
      DocPrint(doc,"BASR %%r%d,%%r%d\n",r1,r2);
    } else if (b0==0x18) {
      DocPrint(doc,"LR %%r%d,%%r%d\n",r1,r2);
    } else if (b0==0x28) {
      DocPrint(doc,"LDR %%f%d,%%f%d\n",r1,r2);
    } else if (b0==0x00 && b1==0x01) {
      DocPrint(doc,"TRAP2\n");
    } else {
      DocPrint(doc,"DU16 0x%04X\n",S390XReadBE16(data));
    }
    return data+2;
  }

  if (len==4) {
    op16=S390XReadBE16(data);
    r1=(b1>>4)&15;
    r2=b1&15;
    if (b0==0x41 || b0==0x50 || b0==0x58 || b0==0x60 || b0==0x68) {
      x2=r2;
      b2=(data[2]>>4)&15;
      d12=((data[2]&15)<<8)|data[3];
      if (b0==0x41) {
        DocPrint(doc,"LA %%r%d,",r1);
      } else if (b0==0x50) {
        DocPrint(doc,"ST %%r%d,",r1);
      } else if (b0==0x58) {
        DocPrint(doc,"L %%r%d,",r1);
      } else if (b0==0x60) {
        DocPrint(doc,"STD %%f%d,",r1);
      } else {
        DocPrint(doc,"LD %%f%d,",r1);
      }
      S390XPrintMem(doc,d12,x2,b2);
      DocPrint(doc,"\n");
      return data+4;
    }
    if (b0==0xA7) {
      imm16=S390XSext(S390XReadBE16(data+2),16);
      switch (r2) {
        case 0x4:
          DocPrint(doc,"BRC %d,",r1);
          S390XPrintTarget(doc,data,imm16,sym_name,sym_base);
          DocPrint(doc,"\n");
          break;
        case 0x8: DocPrint(doc,"LHI %%r%d,%d\n",r1,imm16); break;
        case 0x9: DocPrint(doc,"LGHI %%r%d,%d\n",r1,imm16); break;
        case 0xA: DocPrint(doc,"AHI %%r%d,%d\n",r1,imm16); break;
        case 0xB: DocPrint(doc,"AGHI %%r%d,%d\n",r1,imm16); break;
        case 0xC: DocPrint(doc,"MHI %%r%d,%d\n",r1,imm16); break;
        case 0xD: DocPrint(doc,"MGHI %%r%d,%d\n",r1,imm16); break;
        case 0xE: DocPrint(doc,"CHI %%r%d,%d\n",r1,imm16); break;
        case 0xF: DocPrint(doc,"CGHI %%r%d,%d\n",r1,imm16); break;
        default:  DocPrint(doc,"DU32 0x%08X\n",S390XReadBE32(data)); break;
      }
      return data+4;
    }
    if (b0==0xB9 || b0==0xB3 || b0==0xB2) {
      r3=(data[2]>>4)&15;
      r1=(data[3]>>4)&15;
      r2=data[3]&15;
      switch (op16) {
        case 0xB902: DocPrint(doc,"LTGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB903: DocPrint(doc,"LCGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB904: DocPrint(doc,"LGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB906: DocPrint(doc,"LGBR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB907: DocPrint(doc,"LGHR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB908: DocPrint(doc,"AGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB909: DocPrint(doc,"SGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB90C: DocPrint(doc,"MSGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB90D: DocPrint(doc,"DSGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB914: DocPrint(doc,"LGFR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB916: DocPrint(doc,"LLGFR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB920: DocPrint(doc,"CGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB921: DocPrint(doc,"CLGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB980: DocPrint(doc,"NGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB981: DocPrint(doc,"OGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB982: DocPrint(doc,"XGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB983: DocPrint(doc,"FLOGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB984: DocPrint(doc,"LLGCR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB986: DocPrint(doc,"MLGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB987: DocPrint(doc,"DLGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB90F: DocPrint(doc,"LRVGR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB91F: DocPrint(doc,"LRVR %%r%d,%%r%d\n",r1,r2); break;
        case 0xB964: DocPrint(doc,"NNGRK %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB965: DocPrint(doc,"OCGRK %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB966: DocPrint(doc,"NOGRK %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB968: DocPrint(doc,"CLZG %%r%d,%%r%d\n",r1,r2); break;
        case 0xB969: DocPrint(doc,"CTZG %%r%d,%%r%d\n",r1,r2); break;
        case 0xB96C: DocPrint(doc,"BEXTG %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB96D: DocPrint(doc,"BDEPG %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB975: DocPrint(doc,"OCRK %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB976: DocPrint(doc,"NORK %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB9E1: DocPrint(doc,"POPCNT %%r%d,%%r%d,%d\n",r1,r2,r3); break;
        case 0xB9E2: DocPrint(doc,"LOCGR %%r%d,%%r%d,%d\n",r1,r2,r3); break;
        case 0xB9E3: DocPrint(doc,"SELGR %%r%d,%%r%d,%%r%d,%d\n",r1,r2,r3,data[2]&15); break;
        case 0xB9E4: DocPrint(doc,"NGRK %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB9E5: DocPrint(doc,"NCGRK %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB9E6: DocPrint(doc,"OGRK %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB9E7: DocPrint(doc,"XGRK %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB9E8: DocPrint(doc,"AGRK %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB9E9: DocPrint(doc,"SGRK %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB9EC: DocPrint(doc,"MGRK %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB9F0: DocPrint(doc,"SELR %%r%d,%%r%d,%%r%d,%d\n",r1,r2,r3,data[2]&15); break;
        case 0xB9F5: DocPrint(doc,"NCRK %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB91E: DocPrint(doc,"KMAC %%r%d,%%r%d\n",r1,r2); break;
        case 0xB929: DocPrint(doc,"KMA %%r%d,%%r%d,%%r%d\n",r1,r3,r2); break;
        case 0xB92C: DocPrint(doc,"PCC\n"); break;
        case 0xB938: DocPrint(doc,"SORTL %%r%d,%%r%d\n",r1,r2); break;
        case 0xB939: DocPrint(doc,"DFLTCC %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB93A: DocPrint(doc,"KDSA %%r%d,%%r%d\n",r1,r2); break;
        case 0xB93B: DocPrint(doc,"NNPA\n"); break;
        case 0xB93C: DocPrint(doc,"PRNO %%r%d,%%r%d\n",r1,r2); break;
        case 0xB93F: DocPrint(doc,"KLMD %%r%d,%%r%d\n",r1,r2); break;
        case 0xB9BF: DocPrint(doc,"TRTE %%r%d,%%r%d,%d\n",r1,r2,r3); break;
        case 0xB315: DocPrint(doc,"SQDBR %%f%d,%%f%d\n",r1,r2); break;
        case 0xB319: DocPrint(doc,"CDBR %%f%d,%%f%d\n",r1,r2); break;
        case 0xB31A: DocPrint(doc,"ADBR %%f%d,%%f%d\n",r1,r2); break;
        case 0xB31B: DocPrint(doc,"SDBR %%f%d,%%f%d\n",r1,r2); break;
        case 0xB31C: DocPrint(doc,"MDBR %%f%d,%%f%d\n",r1,r2); break;
        case 0xB31D: DocPrint(doc,"DDBR %%f%d,%%f%d\n",r1,r2); break;
        case 0xB30E: DocPrint(doc,"MAEBR %%f%d,%%f%d,%%f%d\n",r3,r1,r2); break;
        case 0xB31E: DocPrint(doc,"MADBR %%f%d,%%f%d,%%f%d\n",r3,r1,r2); break;
        case 0xB3A4: DocPrint(doc,"CEGBR %%f%d,%%r%d\n",r1,r2); break;
        case 0xB3A5: DocPrint(doc,"CDGBR %%f%d,%%r%d\n",r1,r2); break;
        case 0xB3A8: DocPrint(doc,"CGEBR %%r%d,%d,%%f%d\n",r1,r3,r2); break;
        case 0xB3A9: DocPrint(doc,"CGDBR %%r%d,%d,%%f%d\n",r1,r3,r2); break;
        case 0xB3C1: DocPrint(doc,"LDGR %%f%d,%%r%d\n",r1,r2); break;
        case 0xB3CD: DocPrint(doc,"LGDR %%r%d,%%f%d\n",r1,r2); break;
        case 0xB24E: DocPrint(doc,"SAR %%a%d,%%r%d\n",r1,r2); break;
        case 0xB24F: DocPrint(doc,"EAR %%r%d,%%a%d\n",r1,r2); break;
        case 0xB254: DocPrint(doc,"MVPG %%r%d,%%r%d\n",r1,r2); break;
        case 0xB255: DocPrint(doc,"MVST %%r%d,%%r%d\n",r1,r2); break;
        case 0xB257: DocPrint(doc,"CUSE %%r%d,%%r%d\n",r1,r2); break;
        case 0xB9C0: DocPrint(doc,"SELFHR %%r%d,%%r%d,%%r%d,%d\n",r1,r2,r3,(data[2])&15); break;
        case 0xB9C8: DocPrint(doc,"AHHHR %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB9C9: DocPrint(doc,"SHHHR %%r%d,%%r%d,%%r%d\n",r1,r2,r3); break;
        case 0xB25E: DocPrint(doc,"SRST %%r%d,%%r%d\n",r1,r2); break;
        case 0xB263: DocPrint(doc,"CMPSC %%r%d,%%r%d\n",r1,r2); break;
        case 0xB27C: DocPrint(doc,"STCKF %d(%%r%d)\n",S390XReadBE16(data+2)&0xFFF,(data[2]>>4)&15); break;
        case 0xB2FA: DocPrint(doc,"NIAI %d,%d\n",r1,r2); break;
        default:     DocPrint(doc,"DU32 0x%08X\n",S390XReadBE32(data)); break;
      }
      return data+4;
    }
    DocPrint(doc,"DU32 0x%08X\n",S390XReadBE32(data));
    return data+4;
  }

  // 6-byte instructions (top == 3: 0xC0..0xFF)
  r1=(b1>>4)&15;
  r2=b1&15;
  op2=data[5];
  if (b0==0xC0) {
    imm32=S390XSext(S390XReadBE32(data+2),32);
    switch (r2) {
      case 0x0:
        DocPrint(doc,"LARL %%r%d,",r1);
        S390XPrintTarget(doc,data,imm32,sym_name,sym_base);
        DocPrint(doc,"\n");
        break;
      case 0x1: DocPrint(doc,"LGFI %%r%d,%d\n",r1,imm32); break;
      case 0x4:
        if (r1==15)
          DocPrint(doc,"JG ");
        else
          DocPrint(doc,"BRCL %d,",r1);
        S390XPrintTarget(doc,data,imm32,sym_name,sym_base);
        DocPrint(doc,"\n");
        break;
      case 0x5:
        DocPrint(doc,"BRASL %%r%d,",r1);
        S390XPrintTarget(doc,data,imm32,sym_name,sym_base);
        DocPrint(doc,"\n");
        break;
      case 0x8: DocPrint(doc,"IIHF %%r%d,0x%08X\n",r1,S390XReadBE32(data+2)); break;
      case 0x9: DocPrint(doc,"IILF %%r%d,0x%08X\n",r1,S390XReadBE32(data+2)); break;
      case 0xE: DocPrint(doc,"LLIHF %%r%d,0x%08X\n",r1,S390XReadBE32(data+2)); break;
      case 0xF: DocPrint(doc,"LLILF %%r%d,0x%08X\n",r1,S390XReadBE32(data+2)); break;
      default:  DocPrint(doc,"DU16 0x%04X,0x%04X,0x%04X\n",
                         S390XReadBE16(data),S390XReadBE16(data+2),S390XReadBE16(data+4)); break;
    }
    return data+6;
  }
  if (b0==0xC2) {
    imm32=S390XSext(S390XReadBE32(data+2),32);
    switch (r2) {
      case 0x8: DocPrint(doc,"AGFI %%r%d,%d\n",r1,imm32); break;
      case 0x9: DocPrint(doc,"AFI %%r%d,%d\n",r1,imm32); break;
      case 0xC: DocPrint(doc,"CGFI %%r%d,%d\n",r1,imm32); break;
      case 0xD: DocPrint(doc,"CFI %%r%d,%d\n",r1,imm32); break;
      case 0xE: DocPrint(doc,"CLGFI %%r%d,0x%08X\n",r1,S390XReadBE32(data+2)); break;
      case 0xF: DocPrint(doc,"CLFI %%r%d,0x%08X\n",r1,S390XReadBE32(data+2)); break;
      default:  DocPrint(doc,"DU16 0x%04X,0x%04X,0x%04X\n",
                         S390XReadBE16(data),S390XReadBE16(data+2),S390XReadBE16(data+4)); break;
    }
    return data+6;
  }
  if (b0==0xE3 || b0==0xED) {
    x2=r2;
    b2=(data[2]>>4)&15;
    d20=S390XDisp20(data);
    if (b0==0xE3) {
      switch (op2) {
        case 0x04: DocPrint(doc,"LG %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x14: DocPrint(doc,"LGF %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x15: DocPrint(doc,"LGH %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x16: DocPrint(doc,"LLGF %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x24: DocPrint(doc,"STG %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x36: DocPrint(doc,"PFD %d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x49: DocPrint(doc,"STGSC %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x4C: DocPrint(doc,"LGG %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x4D: DocPrint(doc,"LGSC %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x50: DocPrint(doc,"STY %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x58: DocPrint(doc,"LY %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x60: DocPrint(doc,"LXAB %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x62: DocPrint(doc,"LXAH %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x64: DocPrint(doc,"LXAF %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x66: DocPrint(doc,"LXAG %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x68: DocPrint(doc,"LXAQ %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x70: DocPrint(doc,"STHY %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x71: DocPrint(doc,"LAY %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x72: DocPrint(doc,"STCY %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x77: DocPrint(doc,"LGB %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x8E: DocPrint(doc,"STPQ %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x8F: DocPrint(doc,"LPQ %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x90: DocPrint(doc,"LLGC %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x91: DocPrint(doc,"LLGH %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0xCA: DocPrint(doc,"LFH %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0xCB: DocPrint(doc,"STFH %%r%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        default:   DocPrint(doc,"DU16 0x%04X,0x%04X,0x%04X\n",
                            S390XReadBE16(data),S390XReadBE16(data+2),S390XReadBE16(data+4)); break;
      }
    } else {
      switch (op2) {
        case 0x64: DocPrint(doc,"LEY %%f%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x65: DocPrint(doc,"LDY %%f%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x66: DocPrint(doc,"STEY %%f%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        case 0x67: DocPrint(doc,"STDY %%f%d,",r1); S390XPrintMem(doc,d20,x2,b2); DocPrint(doc,"\n"); break;
        default:   DocPrint(doc,"DU16 0x%04X,0x%04X,0x%04X\n",
                            S390XReadBE16(data),S390XReadBE16(data+2),S390XReadBE16(data+4)); break;
      }
    }
    return data+6;
  }
  if (b0==0xEB) {
    r3=r2;
    b2=(data[2]>>4)&15;
    d20=S390XDisp20(data);
    switch (op2) {
      case 0x04: DocPrint(doc,"LMG %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0x0A: DocPrint(doc,"SRAG %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0x0B: DocPrint(doc,"SLAG %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0x0C: DocPrint(doc,"SRLG %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0x0D: DocPrint(doc,"SLLG %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0x14: DocPrint(doc,"CSY %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0x24: DocPrint(doc,"STMG %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0x30: DocPrint(doc,"CSG %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0x3E: DocPrint(doc,"CDSG %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0xE4: DocPrint(doc,"LANG %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0xE6: DocPrint(doc,"LAOG %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0xE7: DocPrint(doc,"LAXG %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0xE8: DocPrint(doc,"LAAG %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0xF4: DocPrint(doc,"LAN %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0xF6: DocPrint(doc,"LAO %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0xF7: DocPrint(doc,"LAX %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      case 0xF8: DocPrint(doc,"LAA %%r%d,%%r%d,",r1,r3); S390XPrintMem(doc,d20,0,b2); DocPrint(doc,"\n"); break;
      default:   DocPrint(doc,"DU16 0x%04X,0x%04X,0x%04X\n",
                          S390XReadBE16(data),S390XReadBE16(data+2),S390XReadBE16(data+4)); break;
    }
    return data+6;
  }
  if (b0==0xEC && (op2==0x55 || op2==0x59)) {
    DocPrint(doc,"%s %%r%d,%%r%d,%d,%d,%d\n",
             op2==0x59 ? "RISBGN" : "RISBG",r1,r2,data[2],data[3],data[4]);
    return data+6;
  }
  if (b0==0xEC && op2==0x46) {
    DocPrint(doc,"LOCGHI %%r%d,%d,%d\n",r1,S390XSext(S390XReadBE16(data+2),16),r2);
    return data+6;
  }
  if (b0==0xEC && op2==0x70) {
    DocPrint(doc,"CGIT %%r%d,%d,%d\n",r1,S390XSext(S390XReadBE16(data+2),16),(data[4]>>4)&15);
    return data+6;
  }
  if (b0==0xE5 && b1==0x0A) {
    DocPrint(doc,"MVCRL %d(%%r%d),%d(%%r%d)\n",S390XReadBE16(data+2)&0xFFF,(data[2]>>4)&15,S390XReadBE16(data+4)&0xFFF,(data[4]>>4)&15);
    return data+6;
  }
  if (b0==0xC6 && r2==0x2) {
    DocPrint(doc,"PFDRL %d,%d\n",r1,S390XSext(S390XReadBE32(data+2),32)*2);
    return data+6;
  }
  if (b0==0xC7) {
    DocPrint(doc,"BPP %d,%d,%d(%%r%d)\n",r1,S390XSext(S390XReadBE16(data+4),16),
             S390XReadBE16(data+2)&0xFFF,(data[2]>>4)&15);
    return data+6;
  }
  if (b0==0xC8 && r2==0x5) {
    DocPrint(doc,"LPDG %%r%d,%d(%%r%d),%d(%%r%d)\n",r1,
             S390XReadBE16(data+2)&0xFFF,(data[2]>>4)&15,
             S390XReadBE16(data+4)&0xFFF,(data[4]>>4)&15);
    return data+6;
  }
  if (b0==0xD2 || b0==0xD5 || b0==0xD7 || b0==0xDC || b0==0xDD) {
    U8 *mn="XC";
    if (b0==0xD2) mn="MVC";
    else if (b0==0xD5) mn="CLC";
    else if (b0==0xDC) mn="TR";
    else if (b0==0xDD) mn="TRT";
    DocPrint(doc,"%s %d(%d,%%r%d),%d(%%r%d)\n",
             mn,
             S390XReadBE16(data+2)&0xFFF,b1+1,(data[2]>>4)&15,
             S390XReadBE16(data+4)&0xFFF,(data[4]>>4)&15);
    return data+6;
  }
  if (b0==0xEE) {
    DocPrint(doc,"PLO %%r%d,%d(%%r%d),%%r%d,%d(%%r%d)\n",r1,
             S390XReadBE16(data+2)&0xFFF,(data[2]>>4)&15,r2,
             S390XReadBE16(data+4)&0xFFF,(data[4]>>4)&15);
    return data+6;
  }
  if (b0==0xE7) {
    I64 rxb=data[4]&15;
    I64 v1=r1|(((rxb>>3)&1)<<4), v2=r2|(((rxb>>2)&1)<<4);
    I64 v3=((data[2]>>4)&15)|(((rxb>>1)&1)<<4), v4=((data[4]>>4)&15)|((rxb&1)<<4);
    switch (op2) {
      case 0x05: DocPrint(doc,"VLREP %%v%d,%d(%%r%d),%d\n",v1,S390XReadBE16(data+2)&0xFFF,(data[2]>>4)&15,(data[4]>>4)&15); break;
      case 0x06: DocPrint(doc,"VL %%v%d,%d(%%r%d)\n",v1,S390XReadBE16(data+2)&0xFFF,(data[2]>>4)&15); break;
      case 0x07: DocPrint(doc,"VLBB %%v%d,%d(%%r%d),%d\n",v1,S390XReadBE16(data+2)&0xFFF,(data[2]>>4)&15,(data[4]>>4)&15); break;
      case 0x0E: DocPrint(doc,"VST %%v%d,%d(%%r%d)\n",v1,S390XReadBE16(data+2)&0xFFF,(data[2]>>4)&15); break;
      case 0x21: DocPrint(doc,"VLGV %%r%d,%%v%d,%d,%d\n",r1,v2,S390XReadBE16(data+2)&0xFFF,(data[4]>>4)&15); break;
      case 0x22: DocPrint(doc,"VLVG %%v%d,%%r%d,%d,%d\n",v1,r2,S390XReadBE16(data+2)&0xFFF,(data[4]>>4)&15); break;
      case 0x27: DocPrint(doc,"LCBB %%r%d,%d(%%r%d),%d\n",r1,S390XReadBE16(data+2)&0xFFF,(data[2]>>4)&15,(data[4]>>4)&15); break;
      case 0x36: DocPrint(doc,"VLM %%v%d,%%v%d,%d(%%r%d)\n",v1,v2,S390XReadBE16(data+2)&0xFFF,(data[2]>>4)&15); break;
      case 0x3E: DocPrint(doc,"VSTM %%v%d,%%v%d,%d(%%r%d)\n",v1,v2,S390XReadBE16(data+2)&0xFFF,(data[2]>>4)&15); break;
      case 0x4D: DocPrint(doc,"VREP %%v%d,%%v%d,%d,%d\n",v1,v2,S390XReadBE16(data+2),(data[4]>>4)&15); break;
      case 0x80: DocPrint(doc,"VFEE %%v%d,%%v%d,%%v%d,%d,%d\n",v1,v2,v3,(data[4]>>4)&15,(data[3]>>4)&15); break;
      case 0x81: DocPrint(doc,"VFENE %%v%d,%%v%d,%%v%d,%d,%d\n",v1,v2,v3,(data[4]>>4)&15,(data[3]>>4)&15); break;
      case 0x88: DocPrint(doc,"VEVAL %%v%d,%%v%d,%%v%d,%%v%d,0x%02X\n",v1,v2,v3,v4,data[3]); break;
      case 0x89: DocPrint(doc,"VBLEND %%v%d,%%v%d,%%v%d,%%v%d,%d\n",v1,v2,v3,v4,data[2]&15); break;
      case 0x8B: DocPrint(doc,"VSTRS %%v%d,%%v%d,%%v%d,%%v%d,%d,%d\n",v1,v2,v3,v4,data[2]&15,(data[3]>>4)&15); break;
      case 0x8F: DocPrint(doc,"VFMA %%v%d,%%v%d,%%v%d,%%v%d,%d\n",v1,v2,v3,v4,data[3]&15); break;
      case 0xA2: DocPrint(doc,"VML %%v%d,%%v%d,%%v%d,%d\n",v1,v2,v3,(data[4]>>4)&15); break;
      case 0x44: DocPrint(doc,"VGBM %%v%d,0x%04X\n",v1,S390XReadBE16(data+2)); break;
      case 0xB4: DocPrint(doc,"VGFM %%v%d,%%v%d,%%v%d,%d\n",v1,v2,v3,(data[4]>>4)&15); break;
      case 0xBC: DocPrint(doc,"VGFMA %%v%d,%%v%d,%%v%d,%%v%d,%d\n",v1,v2,v3,v4,data[2]&15); break;
      case 0xF3: DocPrint(doc,"VA %%v%d,%%v%d,%%v%d,%d\n",v1,v2,v3,(data[4]>>4)&15); break;
      case 0xF7: DocPrint(doc,"VS %%v%d,%%v%d,%%v%d,%d\n",v1,v2,v3,(data[4]>>4)&15); break;
      default:   DocPrint(doc,"VX_0x%02X %%v%d,%%v%d,%%v%d\n",op2,v1,v2,v3); break;
    }
    return data+6;
  }

  DocPrint(doc,"DU16 0x%04X,0x%04X,0x%04X\n",
           S390XReadBE16(data),S390XReadBE16(data+2),S390XReadBE16(data+4));
  return data+6;
}
