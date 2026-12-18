//Deferred AOT asm global-VALUE immediates: slots are filled by IET_MAIN thunks
//in LoadPass2, so the deref must be applied afterwards in LoadPass3.
#define AOT_DEREF_MAX 256
U8 *aot_deref_site[AOT_DEREF_MAX];
U8 *aot_deref_slot[AOT_DEREF_MAX];
I64 aot_deref_width[AOT_DEREF_MAX];
I64 aot_deref_cnt;

#ifdef TARGET_E2K
U0 E2kPatchLiteral(U8 *site,U64 value)
{//A packet stores the high 32-bit LTS syllable before the low one.
  U32 words[2];
  words[0]=value>>32;
  words[1]=value;
  WriteProtectMemCpy(site,words,8);
}
#endif

U0 LoadOneImport(U8 **_src,U8 *module_base,I64 ld_flags)
{
  U8 *src=*_src,*ptr2,*st_ptr;
  I64 i,etype,off,width,low12,write;
  U8 v8;
  U16 v16;
  U32 v32;
  CHashExport *tmpex=NULL;
  CHashImport *tmpiss;
  Bool first=TRUE;

  while (etype=*src++) {
#ifdef TARGET_E2K
    // Only unnamed ordinary imports continue an existing symbol group.
    // ABS_ADDR, DATA_HEAP and MODULE64 also have empty names.
    if (!first && (etype<IET_REL_I0 || etype>IET_REL_RISCV)) {
      *_src=src-1;
      return;
    }
#endif
    i=*src(U32 *)++;
    off=0;
    width=4;
    switch (etype) {
#ifdef TARGET_E2K
      case IET_E2K_LITERAL64:
#endif
      case IET_REL_I0 ... IET_REL_RISCV:
#ifdef TARGET_E2K
        // CMain.HC stores an I32 signed addend before the import name.
        off=*src(I32*)++;
#else
        off=*src(U32*)++;
#endif
        width=8;
    }
    st_ptr=src;
    src+=StrLen(st_ptr)+1;
    if (*st_ptr) {
      if (!first) {
        *_src=st_ptr-1-width;
        return;
      } else {
        first=FALSE;
        tmpex=HashFind(st_ptr,
	      Fs->hash_table,HTG_ALL-HTT_IMPORT_SYS_SYM);
        // _intern HTT_FUN entries hold an IR opcode number in exe_addr, not a
        // callable machine-code pointer; resolve against exported C/HCRT symbols.
        if (tmpex && (tmpex->type & HTT_FUN) &&
            (tmpex(CHashFun *)->flags & (1<<Ff_INTERNAL)))
          tmpex=HashFind(st_ptr,Fs->hash_table,HTT_EXPORT_SYS_SYM);
        if (!tmpex) {
	  if (!(ld_flags & LDF_SILENT))
	    "Unresolved Reference:%s\n",st_ptr;
	  tmpiss=CAlloc(sizeof(CHashImport));
	  tmpiss->str=StrNew(st_ptr);
	  tmpiss->type=HTT_IMPORT_SYS_SYM;
	  tmpiss->module_header_entry=st_ptr-1-width;
	  tmpiss->module_base=module_base;
	  HashAdd(tmpiss,Fs->hash_table);
        }
      }
    }
    if (tmpex) {
      ptr2=module_base+i;
      if (tmpex->type & HTT_FUN)
        i=tmpex(CHashFun *)->exe_addr;
      else if (tmpex->type & HTT_GLBL_VAR)
        i=tmpex(CHashGlblVar *)->data_addr;
      else
        i=tmpex->val;
      i+=off;
      switch (etype) {
        case IET_REL_I8:
	  i=i - ptr2 - 1;
	  v8=i; WriteProtectMemCpy(ptr2,&v8,1);
	  break;
        case IET_IMM_U8:
	  v8=i; WriteProtectMemCpy(ptr2,&v8,1);
	  break;
        case IET_REL_I16:
	  i=i - ptr2 - 4;
	  v16=i; WriteProtectMemCpy(ptr2,&v16,2);
	  break;
        case IET_IMM_U16:
	  v16=i; WriteProtectMemCpy(ptr2,&v16,2);
	  break;
        case IET_REL_I32:
	  i=i - ptr2 - 4;
	  v32=i; WriteProtectMemCpy(ptr2,&v32,4);
	  break;
        case IET_IMM_U32:
	  v32=i; WriteProtectMemCpy(ptr2,&v32,4);
	  break;
        case IET_REL_I64:
	  i=i - ptr2 - 8;
	  WriteProtectMemCpy(ptr2,&i,8);
	  break;
        case IET_IMM_I64:
	  WriteProtectMemCpy(ptr2,&i,8);
	  break;
#ifdef TARGET_E2K
        case IET_E2K_LITERAL64:
          E2kPatchLiteral(ptr2,i);
          break;
#endif
        case IET_ASM_IMM32:
        case IET_ASM_IMM64:
	  //AOT asm absolute immediate: write the resolved symbol value.
	  if(etype==IET_ASM_IMM32)
	    WriteProtectMemCpy(ptr2,&i,4);
	  else
	    WriteProtectMemCpy(ptr2,&i,8);
	  break;
        case IET_ASM_IMM_DEREF32:
        case IET_ASM_IMM_DEREF64:
	  //Defer: i is the slot ADDRESS; its value is set in LoadPass2.
	  if(aot_deref_cnt<AOT_DEREF_MAX) {
	    aot_deref_site[aot_deref_cnt]=ptr2;
	    aot_deref_slot[aot_deref_cnt]=i;
	    if(etype==IET_ASM_IMM_DEREF32)
	      aot_deref_width[aot_deref_cnt]=4;
	    else
	      aot_deref_width[aot_deref_cnt]=8;
	    aot_deref_cnt++;
	  }
	  break;
	case IET_REL_RISCV:
	  i=i-ToI64(ptr2);
	  low12 = i - (i & ~((1 << 12) - 1));
	  write=ptr2(U64*)[0];
	  switch(write>>12) {
	    default:
	    case 1:
	    case 2:
	      if (-(1<<11)<=low12<=1<<11-1) { /*Chekc for bit 12 being set*/
	        write.u32[0] |= (i >> 12) << 12;
	        write.u32[1] |= low12 << 20;
	      } else {
	        write.u32[0] |= ((i >> 12) + 1) << 12;
	        write.u32[1] |= low12 << 20;
	      }
          WriteProtectMemCpy(ptr2,&write,8);
	      break;
      }
    }
    }
#ifdef TARGET_E2K
    if (etype==IET_E2K_LITERAL64) {
      *_src=src;
      return;
    }
#endif
  }
  *_src=src-1;
}

U0 SysSymImportsResolve(U8 *st_ptr,I64 ld_flags)
{
  CHashImport *tmpiss;
  U8 *ptr;
  while (tmpiss=HashSingleTableFind(st_ptr,
	Fs->hash_table,HTT_IMPORT_SYS_SYM)) {
    ptr=tmpiss->module_header_entry;
    LoadOneImport(&ptr,tmpiss->module_base,ld_flags);
    // Unlink instead of leaving an HTT_INVALID tombstone: the old pattern
    // accumulated dead nodes in Fs->hash_table for the whole bootstrap.
    HashRemDel(tmpiss,Fs->hash_table);
  }
}

#ifdef TARGET_RISCV
#define AIWN_AOT_IMPORT_ADDENDS 1
#endif
#ifdef TARGET_E2K
#define AIWN_AOT_IMPORT_ADDENDS 1
#endif
U0 LoadPass1(U8 *src,U8 *module_base,I64 ld_flags)
{
  U8 *ptr2,*ptr3,*st_ptr;
  I64 i,j,cnt,etype;
  CHashExport *tmpex=NULL;
#ifndef TARGET_E2K
  I64 val;
  I32 val32;
#endif
  aot_deref_cnt=0;
#ifdef TARGET_E2K
  CBinFile *header=module_base-sizeof(CBinFile);
  U8 *src_end=header(U8 *)+header->file_size;
  I64 image_bytes=src-module_base,off,nbytes,text_len,label_bytes;
  U8 *labels;
  U64 value;
#endif
  while (etype=*src++) {
    i=*src(U32 *)++;
#ifdef TARGET_E2K
    text_len=0;
    label_bytes=0;
    labels=NULL;
    if (etype==IET_E2K_TEXT_EXPORT || etype==IET_E2K_LABELLED_EXPORT) {
      if (src_end-src<6 || !src[4])
        throw('BinModul');
      text_len=*src(U32 *)++;
      if ((i&7) || (text_len&7) || text_len<8 || i+text_len>image_bytes)
        throw('BinModul');
      for (j=0;src+j<src_end && src[j];j++);
      if (src+j==src_end)
        throw('BinModul');
      if (etype==IET_E2K_LABELLED_EXPORT) {
        labels=src+j+1;
        if (src_end-labels<4)
          throw('BinModul');
        label_bytes=*labels(U32 *)++;
        if (!label_bytes || label_bytes>src_end-labels)
          throw('BinModul');
        j=0;
        while (j<label_bytes) {
          if (label_bytes-j<6 || !labels[j+4])
            throw('BinModul');
          off=labels[j](U32);
          if ((off&7) || off>=text_len)
            throw('BinModul');
          j+=4;
          while (j<label_bytes && labels[j])
            j++;
          if (j>=label_bytes)
            throw('BinModul');
          j++;
        }
      }
      etype=IET_REL32_EXPORT;
    }
    if (etype==IET_E2K_LITERAL64 || etype==IET_E2K_MODULE64) {
      if (src_end-src<5 || (i&3) || i+8>image_bytes)
        throw('BinModul');
      if (etype==IET_E2K_MODULE64) {
        off=*src(I32 *)++;
        if (*src++ || off<0 || off>=image_bytes)
          throw('BinModul');
        E2kPatchLiteral(module_base+i,module_base+off);
      } else {
        if (!src[4])
          throw('BinModul');
        src-=5;
        LoadOneImport(&src,module_base,ld_flags);
      }
      goto lp1_next;
    }
#endif
#ifdef AIWN_AOT_IMPORT_ADDENDS
    //Use an if, not another range case: adding this range to this switch
    //miscompiles the C frontend's bounded-switch lowering during bootstrap.
    if (etype>=IET_REL_I0 && etype<=IET_REL_RISCV)
      src+=4; // [bin offset, target addend]
#endif
    st_ptr=src;
    src+=StrLen(st_ptr)+1;
    switch (etype) {
      case IET_REL32_EXPORT:
      case IET_IMM32_EXPORT:
      case IET_REL64_EXPORT:
      case IET_IMM64_EXPORT:
	tmpex=CAlloc(sizeof(CHashExport));
	tmpex->str=StrNew(st_ptr);
	tmpex->type=HTT_EXPORT_SYS_SYM|HTF_IMM;
	if (etype==IET_IMM32_EXPORT||etype==IET_IMM64_EXPORT)
	  tmpex->val=i;
	else
	  tmpex->val=i+module_base;
#ifdef TARGET_E2K
        if (text_len) {
          tmpex->dbg_info=CAlloc(sizeof(CDbgInfo)+sizeof(U8 *));
          tmpex->dbg_info->body[0]=module_base+i;
          tmpex->dbg_info->body[1]=module_base+i+text_len;
          tmpex->dbg_info->e2k_labels=labels;
          tmpex->dbg_info->e2k_label_bytes=label_bytes;
          if (label_bytes)
            src=labels+label_bytes;
        }
#endif
	HashAdd(tmpex,Fs->hash_table);
	SysSymImportsResolve(st_ptr,ld_flags);
	break;
#ifdef AIWN_AOT_IMPORT_ADDENDS
      case IET_REL_I0...IET_REL_RISCV:
	src=st_ptr-9;
	LoadOneImport(&src,module_base,ld_flags);
	break;
#else
      case IET_REL_I0...IET_IMM_I64:
#endif
      case IET_ASM_IMM32:
      case IET_ASM_IMM64:
      case IET_ASM_IMM_DEREF32:
      case IET_ASM_IMM_DEREF64:
	src=st_ptr-5;
	LoadOneImport(&src,module_base,ld_flags);
	break;
#ifdef TARGET_E2K
      case IET_ABS_ADDR:
        // CMain.HC writes U32 sites even for 64-bit target values.
        if (i>(src_end-src)/4)
          throw('BinModul');
        if (ld_flags&LDF_NO_ABSS)
          src+=i*4;
        else
          for (j=0;j<i;j++) {
            off=*src(U32 *)++;
            if (off+8>image_bytes)
              throw('BinModul');
            ptr2=module_base+off;
            value=*ptr2(U64 *)+module_base;
            WriteProtectMemCpy(ptr2,&value,8);
          }
        break;
      case IET_CODE_HEAP ... IET_ZEROED_DATA_HEAP:
        // The Aiwnios format is [size, initial data for DATA_HEAP,
        // i pairs of U32 site and I32 addend], not TempleOS site-only.
        if (etype<=IET_ZEROED_CODE_HEAP) {
          if (src_end-src<4)
            throw('BinModul');
          nbytes=*src(I32 *)++;
          if (nbytes<0 || nbytes>0x4000000)
            throw('BinModul');
          ptr3=CAlloc(nbytes,Fs->code_heap);
        } else {
          if (src_end-src<8)
            throw('BinModul');
          nbytes=*src(I64 *)++;
          if (nbytes<0 || nbytes>src_end-src)
            throw('BinModul');
          ptr3=MAlloc(nbytes);
          if (nbytes)
            MemCpy(ptr3,src,nbytes);
          src+=nbytes;
        }
        if (*st_ptr) {
          tmpex=CAlloc(sizeof(CHashExport));
          tmpex->str=StrNew(st_ptr);
          tmpex->type=HTT_EXPORT_SYS_SYM|HTF_IMM;
          tmpex->val=ptr3;
          HashAdd(tmpex,Fs->hash_table);
        }
        if (i>(src_end-src)/8)
          throw('BinModul');
        for (j=0;j<i;j++) {
          off=*src(U32 *)++;
          if (off+8>image_bytes)
            throw('BinModul');
          value=ptr3+*src(I32 *)++;
          WriteProtectMemCpy(module_base+off,&value,8);
        }
        break;
#else
      case IET_ABS_ADDR:
	if (ld_flags & LDF_NO_ABSS)
	  src+=i*sizeof(U64);
	else {
	  cnt=i;
	  for (j=0;j<cnt;j++) {
	    ptr2=module_base+*src(U64 *)++;
	    val=*ptr2(U64 *)+module_base;
	    WriteProtectMemCpy(ptr2,&val,8);
	  }
	}
	break;

      start:
	case IET_CODE_HEAP:
	  ptr3=MAlloc(*src(I32 *)++,Fs->code_heap);
	  break;
	case IET_ZEROED_CODE_HEAP:
	  ptr3=CAlloc(*src(I32 *)++,Fs->code_heap);
	  break;
      end:
	if (*st_ptr) {
	  tmpex=CAlloc(sizeof(CHashExport));
	  tmpex->str=StrNew(st_ptr);
	  tmpex->type=HTT_EXPORT_SYS_SYM|HTF_IMM;
	  tmpex->val=ptr3;
	  HashAdd(tmpex,Fs->hash_table);
	}
	cnt=i;
	for (j=0;j<cnt;j++) {
	  ptr2=module_base+*src(U32 *)++;
	  val32=*ptr2(I32 *)+ptr3;
	  WriteProtectMemCpy(ptr2,&val32,4);
	}
	break;

      start:
	case IET_DATA_HEAP:
	  ptr3=MAlloc(*src(I64 *)++);
	  break;
	case IET_ZEROED_DATA_HEAP:
	  ptr3=CAlloc(*src(I64 *)++);
	  break;
      end:
	if (*st_ptr) {
	  tmpex=CAlloc(sizeof(CHashExport));
	  tmpex->str=StrNew(st_ptr);
	  tmpex->type=HTT_EXPORT_SYS_SYM|HTF_IMM;
	  tmpex->val=ptr3;
	  HashAdd(tmpex,Fs->hash_table);
	}
	cnt=i;
	for (j=0;j<cnt;j++) {
	  ptr2=module_base+*src(U32 *)++;
	  val=*ptr2(I64 *)+ptr3;
	  WriteProtectMemCpy(ptr2,&val,8);
	}
	break;
#endif
    }
#ifdef TARGET_E2K
lp1_next:;
    if (src>=src_end)
      throw('BinModul');
#endif
  }
}

U0 LoadPass3()
{//Apply deferred AOT asm global-VALUE immediates after IET_MAIN ran in LoadPass2.
  I64 j,v;
  I32 v32;
  for(j=0;j<aot_deref_cnt;j++) {
    v=aot_deref_slot[j](I64 *)[0];
    if(aot_deref_width[j]==4) {
      v32=v;
      WriteProtectMemCpy(aot_deref_site[j],&v32,4);
    } else
      WriteProtectMemCpy(aot_deref_site[j],&v,8);
  }
  aot_deref_cnt=0;
}

#ifdef TARGET_E2K
// Used by both the initializer walk and the read-only symbol pass in Uf.
// Return 0 for IET_END, -1 for a truncated record. No payload is followed
// as an address, and even an empty name must terminate inside the image.
I64 E2kNextPatch(U8 **cursor,U8 *end,I64 *site,U8 **name)
{
  U8 *src=*cursor;
  I64 kind,count,n;
  if (src>=end)
    return -1;
  if (!(kind=*src++))
    return 0;
  if (end-src<4)
    return -1;
  count=*src(U32 *)++;
  *site=count;
  if (kind==IET_E2K_TEXT_EXPORT || kind==IET_E2K_LABELLED_EXPORT ||
      kind==IET_E2K_LITERAL64 ||
      kind==IET_E2K_MODULE64 || (kind>=IET_REL_I0 && kind<=IET_REL_RISCV)) {
    if (end-src<4)
      return -1;
    src+=4;
  }
  *name=src;
  while (src<end && *src)
    src++;
  if (src>=end)
    return -1;
  src++;
  switch (kind) {
    case IET_E2K_LABELLED_EXPORT:
      if (end-src<4)
        return -1;
      n=*src(U32 *)++;
      if (!n || n>end-src)
        return -1;
      src+=n;
      break;
    case IET_ABS_ADDR:
      if (count>(end-src)/4)
        return -1;
      src+=4*count;
      break;
    case IET_CODE_HEAP:
    case IET_ZEROED_CODE_HEAP:
      if (end-src<4+8*count)
        return -1;
      src+=4+8*count;
      break;
    case IET_DATA_HEAP:
    case IET_ZEROED_DATA_HEAP:
      if (end-src<8+8*count)
        return -1;
      n=*src(I64 *)++;
      if (n<0 || n>end-src-8*count)
        return -1;
      src+=n+8*count;
      break;
  }
  *cursor=src;
  return kind;
}
#endif

U0 LoadPass2(U8 *src,U8 *module_base,I64)
{
  U8 *st_ptr;
  I64 i,etype;
  U0 (*code)();
#ifdef TARGET_E2K
  I64 off,image_bytes=src-module_base;
  CBinFile *header=module_base-sizeof(CBinFile);
  U8 *end=header(U8 *)+header->file_size;
  while (etype=E2kNextPatch(&src,end,&i,&st_ptr)) {
    if (etype<0)
      throw('BinModul');
    if (etype==IET_MAIN) {
      off=i&4095;
      if (i>=image_bytes || (i&7) || (off>=0xDC0 && off<0xE00) || off>=0xEE0)
        throw('BinModul');
      code=i+module_base;
      (*code)();
      LoadPass3();
    }
  }
#else
  while (etype=*src++) {
    i=*src(U32 *)++;
    switch(etype) {
      case IET_REL_I0 ... IET_REL_RISCV:
        src+=4; //Nroot,in Aiwnios AOT,i do [binoff,offset]
    }
    st_ptr=src;
    src+=StrLen(st_ptr)+1;
    switch (etype) {
      case IET_MAIN:
        code=i+module_base;
	(*code)();
	//Apply deferred global-VALUE asm immediates now that init thunks ran;
	//must happen before the thunk that uses the asm block.
	LoadPass3();
        break;
      case IET_ABS_ADDR:
        src+=sizeof(U64)*i;
        break;
      case IET_CODE_HEAP:
      case IET_ZEROED_CODE_HEAP:
        src+=4+sizeof(U32)*i;
        break;
      case IET_DATA_HEAP:
      case IET_ZEROED_DATA_HEAP:
        src+=8+sizeof(U32)*i;
        break;
    }
  }
#endif
}


CBinFile *Load(U8 *filename,I64 ld_flags=0,CBinFile *bfh_addr=INVALID_PTR)
{//Load a .BIN file module into memory.
//bfh_addr==INVALID_PTR means don't care what load addr.
  U8 *fbuf,*module_base,*absname,*as_code;
  I64 size,module_align,misalignment;
  CBinFile *bfh;

  fbuf=ExtDft(filename,"BIN.Z");
  if (!(bfh=FileRead(fbuf,&size))) {
    Free(fbuf);
    return NULL;
  }

#ifdef TARGET_E2K
  if (size<sizeof(CBinFile) || bfh->module_align_bits!=12 ||
      bfh->file_size!=size ||
      bfh->patch_table_offset<sizeof(CBinFile) || bfh->patch_table_offset>=size) {
    Free(bfh);
    Free(fbuf);
    throw('BinModul');
  }
#endif
  as_code=MAllocIdent(bfh,Fs->code_heap);
  Free(bfh);
  bfh=as_code;

  //See $$LK,"Patch Table Generation",A="FF:::/Compiler/CMain.HC,IET_ABS_ADDR"$$
  module_align=1<<bfh->module_align_bits;
#ifdef TARGET_E2K
  // Match the AOT scheduler's address modulo 4096 for every entry.
  if (module_align<4096 || bfh->bin_signature!='E2K') {
#else
#ifdef TARGET_RISCV
  // Cmp() emits an RV64 module, not a legacy TempleOS binary.
  if (!module_align || bfh->bin_signature!='RV64') {
#else
#ifdef TARGET_S390X
  if (!module_align || bfh->bin_signature!=0x53333930) {
#else
  if (!module_align || bfh->bin_signature!=BIN_SIGNATURE_VAL) {
#endif
#endif
#endif
    Free(bfh);
    Free(fbuf);
    throw('BinModul');
  }

  if (bfh_addr==INVALID_PTR) {
    if (bfh->org==INVALID_PTR) {
      misalignment=module_align-sizeof(CBinFile);
      if (misalignment<0)
	misalignment&=module_align-1;
      if (Fs->code_heap!=Fs->data_heap) {
	if (module_align<16)
	  module_align=16;
	bfh_addr=MAllocAligned(size,module_align,Fs->code_heap,misalignment);
      } else if (module_align>8)
	bfh_addr=MAllocAligned(size,module_align,,misalignment);
      else {//Less than 2Gig system memory
	bfh_addr=bfh;
	goto lo_skip; //File is already in code heap area, don't copy.
      }
    } else
      bfh_addr=bfh->org;
  }
#ifdef TARGET_E2K
  if ((bfh_addr(U8 *)+sizeof(CBinFile))(I64)&4095) {
    Free(bfh);
    Free(fbuf);
    throw('BinModul');
  }
#endif
  // Code heap allocations on W^X hosts are RX; copy through the RW alias.
  WriteProtectMemCpy(bfh_addr,bfh,size);
  Free(bfh);

  lo_skip:
  module_base=bfh_addr(U8 *)+sizeof(CBinFile);

  absname=FileNameAbs(fbuf);
  Free(fbuf);
  fbuf=StrNew(absname);
  FileExtRem(fbuf);
  if (fbuf[1]==':' && StrLen(fbuf)>2)
#ifdef TARGET_E2K
    HashGenericAdd(fbuf+2,HTT_MODULE|HTF_PUBLIC,bfh_addr,size,'E2K');
#else
    HashGenericAdd(fbuf+2,HTT_MODULE|HTF_PUBLIC,bfh_addr);
#endif
  LoadPass1(bfh_addr(U8 *)+bfh_addr->patch_table_offset,module_base,ld_flags);
  if (!(ld_flags&LDF_JUST_LOAD))
    LoadPass2(bfh_addr(U8 *)+bfh_addr->patch_table_offset,module_base,ld_flags);
  Free(absname);
  Free(fbuf);
  return bfh_addr;
}
