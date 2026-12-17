CHashClass *PromptTypeResolve(CCmpCtrl *cc,I64 raw,U8 *name,I64 depth)
{
  CHashClass *base;
  if(depth<0 || depth>PTR_STARS_NUM) LexExcept(cc,"Invalid prompt pointer depth");
  if(name) base=HashFind(name,cc->htc.hash_table_lst,HTT_CLASS|HTT_INTERNAL_TYPE);
  else base=cmp.internal_types[raw-RT_I0];
  if(!base) LexExcept(cc,"Missing prompt parameter type");
  return base+depth;
}

// Inspect the parsed compiler records: class fields 0..6, member fields
// 7..15 and 25, and native ABI constants 16..24. No host guess at packed offsets.
I64 PromptTypeInfo(I64 address,I64 field)
{
  CHashClass *cls=address;
  CMemberLst *member=address;
  switch(field) {
  case 0: return (cls-cls->ptr_stars_cnt)->str;
  case 1: return (cls-cls->ptr_stars_cnt)->raw_type;
  case 2: return cls->ptr_stars_cnt;
  case 3: return cls->size;
  case 4: return cls->fwd_class;
  case 5: return cls->base_class;
  case 6: return cls->member_lst_and_root;
  case 7: return member->str;
  case 8: return member->member_class;
  case 9: return member->offset;
  case 10: return member->size;
  case 11: return member->dim.total_cnt;
  case 12: return member->next;
  case 13: return member->fun_ptr;
  case 14: return member->dim.next && member->dim.next->next;
  case 15: return member->dim.next!=NULL;
  case 16: return sizeof(CHashClass);
  case 17: return RT_U0;
  case 18: return RT_F64;
  case 19: return RT_I64;
  case 20: return RT_PTR;
  case 21: return RT_U64; // Bool
  case 22: return RT_U16;
  case 23: return RT_I32;
  case 24: return RT_U8;
  case 25:
    if(member->flags&MLF_BITFIELD) return member->dft_val;
    return 0;
  }
  return 0;
}

CHashClass *PromptRecordNew(CCmpCtrl *cc,U8 *name,I64 size,CHashClass *parent)
{
  CHashClass *base=HashFind(name,cc->htc.hash_table_lst,HTT_CLASS);
  if(base) return NULL;
  base=PrsClassNew;
  base->str=StrNew(name);
  base->size=size;
  base->base_class=parent;
  HashAdd(base,cc->htc.glbl_hash_table);
  return base;
}

U0 PromptRecordMember(CCmpCtrl *cc,CHashClass *base,U8 *name,
                      CHashClass *type,I64 offset,I64 size,I64 count,I64 bit_layout)
{
  CMemberLst *member=MemberLstNew(REG_UNDEF);
  member->str=StrNew(name);
  member->member_class=type;
  member->offset=offset;
  member->size=size;
  if(bit_layout) {
    member->flags|=MLF_BITFIELD;
    member->dft_val=bit_layout;
  }
  member->dim.total_cnt=1;
  if(count) {
    member->dim.next=CAlloc(sizeof(CArrayDim));
    member->dim.next->cnt=count;
    member->dim.next->total_cnt=1;
    member->dim.total_cnt=count;
  }
  MemberAdd(cc,member,base,PRS1B_NULL);
  base->member_cnt++;
}


// Registry execution has a fresh source and CIR but publishes into the
// caller's exact hash tables, just as native ExeDoc does.
U0 PromptBorrowHash(CCmpCtrl *child,CCmpCtrl *parent)
{
  child->htc.hash_table_lst=parent->htc.hash_table_lst;
  child->htc.glbl_hash_table=parent->htc.glbl_hash_table;
  child->htc.local_hash_table=parent->htc.glbl_hash_table;
  child->htc.define_hash_table=parent->htc.define_hash_table;
  child->htc.hash_mask=parent->htc.hash_mask;
}

// ClassRep reads Fs->hash_table, not the current compiler tables. Publish
// only its class layout graph. The selected heap belongs to the prompt;
// never copy source links, lexer state, callback addresses, or member trees.
CHashClass *PromptReflectType(CHashTable *table,CHashClass *source)
{
  CHashClass *copy,*field;
  CMemberLst *m,*member;
  I64 stars;
  if (!source) return NULL;
  stars=source->ptr_stars_cnt;
  source-=stars;
  copy=HashSingleTableFind(source->str,table,source->type & (HTT_CLASS|HTT_INTERNAL_TYPE));
  if (copy) return copy+stars;

  copy=PrsClassNew;
  copy->str=StrNew(source->str);
  copy->type=source->type & (HTT_CLASS|HTT_INTERNAL_TYPE);
  copy->size=source->size;
  copy->raw_type=source->raw_type;
  // Register before visiting fields, so recursive records share one copy.
  HashAdd(copy,table);
  copy->base_class=PromptReflectType(table,source->base_class);
  copy->fwd_class=PromptReflectType(table,source->fwd_class);
  for (m=source->member_lst_and_root;m;m=m->next) {
    field=PromptReflectType(table,m->member_class);
    member=MemberLstNew(REG_UNDEF);
    member->str=StrNew(m->str);
    member->member_class=field;
    member->offset=m->offset;
    member->size=m->size;
    member->dim.total_cnt=m->dim.total_cnt;
    member->flags=m->flags & MLF_BITFIELD;
    if (member->flags) member->dft_val=m->dft_val;
    *copy->last_in_member_lst=member;
    copy->last_in_member_lst=&member->next;
    copy->member_cnt++;
  }
  return copy+stars;
}

// A secondary lexer has no native code-generator state. Keep its input
// address and the stock compiler's buffer ownership contract.
CCmpCtrl *PromptScanNew(CCmpCtrl *parent,U8 *input,I64 flags,U8 *filename)
{
  CCmpCtrl *cc=CAlloc(sizeof(CCmpCtrl));
  CLexFile *file=LexFilePush(cc);
  LexPrepare(cc,file,input,flags);
  file->full_name=StrNew(filename);
  QueInit(&cc->next_stream_blk);
  PromptBorrowHash(cc,parent);
  return cc;
}

U0 PromptScanDel(CCmpCtrl *cc)
{
  while (LexFilePop(cc));
  Free(cc->cur_str);
  Free(cc->cur_help_idx);
  Free(cc->dollar_buf);
  Free(cc);
}
