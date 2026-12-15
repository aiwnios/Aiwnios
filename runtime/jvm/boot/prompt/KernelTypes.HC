// Populate original compiler structures; no native addresses are imported.
CHashClass *JvmKernelDeclareType(CCmpCtrl *cc,U8 *name,I64 bytes,I64 raw)
{
  CHashClass *klass=HashFind(name,cc->htc.glbl_hash_table,HTT_CLASS|HTT_INTERNAL_TYPE);
  if (klass) return klass;
  klass=PrsClassNew;
  klass->str=StrNew(name);
  klass->size=bytes;
  klass->raw_type=raw;
  HashAdd(klass,cc->htc.glbl_hash_table);
  return klass;
}

CHashClass *JvmKernelScalar(I64 raw)
{
  if (raw<RT_I0 || raw>RT_F64 || !raw || raw==RT_PTR) return NULL;
  return cmp.internal_types[raw-RT_I0];
}

CMemberLst *JvmKernelAddMember(CCmpCtrl *cc,CHashClass *owner,CHashClass *field,
  U8 *name,I64 stars,I64 offset,I64 bytes,I64 elems,I64 count)
{
  CMemberLst *member=MemberLstNew(REG_UNDEF);
  member->str=StrNew(name);
  member->member_class=field+stars;
  member->offset=offset;
  member->size=bytes;
  member->dim.cnt=count;
  member->dim.total_cnt=elems;
  MemberAdd(cc,member,owner,0);
  owner->member_cnt++;
  return member;
}

CArrayDim *JvmKernelAddDim(CArrayDim *previous,I64 count,I64 total)
{
  CArrayDim *dim=CAlloc(sizeof(CArrayDim));
  dim->cnt=count;
  dim->total_cnt=total;
  previous->next=dim;
  return dim;
}

CArrayDim *JvmKernelFirstDim(CMemberLst *member)
{
  return &member->dim;
}

U0 JvmKernelSetBase(CHashClass *owner,CHashClass *base)
{
  owner->base_class=base;
}

I64 JvmKernelInspectMember(CHashClass *owner,U8 *name,I64 which)
{
  CMemberLst *m=MemberFind(name,owner);
  if (!m) return -1;
  if (which==0) return m->offset;
  if (which==1) return m->size;
  if (which==2) return m->member_class->ptr_stars_cnt;
  return m->dim.total_cnt;
}

U0 JvmKernelBindLiteral(CCmpCtrl *cc,U8 *name,U8 *value)
{
  CHashDefineStr *def=CAlloc(sizeof(CHashDefineStr));
  def->type=HTT_DEFINE_STR;
  def->str=StrNew(name);
  def->data=StrNew(value);
  def->cnt=-1;
  HashAdd(def,cc->htc.define_hash_table);
}

// Recreate the original parser's function pointer metadata, not an address.
CHashFun *JvmKernelCallback(CMemberLst *field,CHashClass *result,I64 stars)
{
  CHashFun *prototype=PrsFunNew;
  prototype->return_class=result+stars;
  field->fun_ptr=prototype+1;
  field->flags|=MLF_FUN;
  return prototype;
}

U0 JvmKernelCallbackArg(CHashFun *prototype,CHashClass *type,I64 stars)
{
  CMemberLst *m=MemberLstNew(REG_UNDEF);
  m->member_class=type+stars;
  m->size=m->member_class->size;
  m->offset=16+8*prototype->arg_cnt;
  *prototype->last_in_member_lst=m;
  prototype->last_in_member_lst=&m->next;
  prototype->member_cnt++;
  prototype->arg_cnt++;
}

// Called only with a fresh zeroed entry and a checked, NUL-terminated
// guest full_name. Keep CDirEntry layout and attribute values guest-owned.
U0 JvmDirEntry(CDirEntry *de,CDirEntry *next,U8 *full_name,I64 skip,
               I64 bytes,I64 stamp,Bool dir,Bool compressed)
{
  U8 *name=full_name+skip;
  I64 i;
  de->next=next;
  de->full_name=full_name;
  de->size=bytes;
  de->datetime=Unix2CDate(stamp);
  if (dir) de->attr|=RS_ATTR_DIR;
  if (compressed) de->attr|=RS_ATTR_COMPRESSED;
  for (i=0;i<CDIR_FILENAME_LEN-1 && name[i];i++) de->name[i]=name[i];
}
