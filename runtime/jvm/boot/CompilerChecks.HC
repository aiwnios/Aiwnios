CHashDefineStr *DefEntry(U8 *key) {
  CHashTable *t=Fs->hash_table;
  CHashDefineStr *d=t->body[HashIdx(key,t->mask)];
  I64 i;
  for (;d;d=d->next) {
    if (d->type&HTT_DEFINE_STR) {
      for(i=0;key[i] && key[i]==d->str[i];i++);
      if (key[i]==d->str[i]) return d;
    }
  }
  return NULL;
}
U8 *DefLink(U8 *key) { CHashDefineStr *d=DefEntry(key); if(d) return d->src_link; return NULL; }
U64 DefDigest(U8 *key) {
  CHashDefineStr *d=DefEntry(key);
  I64 i,j;
  U8 *item,*copy;
  U64 h=14695981039346656037;
  if (!d || d->cnt<1 || d->cnt>128) return 0;
  copy=d->data;
  for(i=0;i<d->cnt;i++) {
    item=d->sub_idx[i];
    for(j=0;j<128;j++) {
      if (*item!=*copy) return 0;
      h=(h^*item)*1099511628211;
      copy++;
      if (!*item++) break;
    }
  }
  if (*copy) return 0; return h;
}
I64 CmpBytes() { return sizeof(CCmpGlbls); }
U64 CmpDigest() {
  U64 h=14695981039346656037;
  I64 i;
  for(i=0;i<TK_TKS_NUM;i++) {
    h=(h^cmp.dual_U16_tokens1[i])*1099511628211;
    h=(h^cmp.dual_U16_tokens2[i])*1099511628211;
    h=(h^cmp.dual_U16_tokens3[i])*1099511628211;
    h=(h^cmp.binary_ops[i])*1099511628211;
  }
  return h;
}

CHash *MiscLookup(U8 *key,I64 type) {
  CHashTable *table=cmp.asm_hash;
  CHash *entry;
  I64 i;
  for(entry=table->body[HashIdx(key,table->mask)];entry;entry=entry->next) {
    if(entry->type==type) {
      for(i=0;key[i] && key[i]==entry->str[i];i++);
      if(key[i]==entry->str[i]) return entry;
    }
  }
  return NULL;
}
U64 MiscDigest() {
  CHashClass *entry,*tip;
  CHashGeneric *keyword;
  I64 i,j;
  CInternalType *type;
  U64 h=14695981039346656037;
  if (!cmp.asm_hash || adam_task->hash_table->next!=cmp.asm_hash ||
      cmp.asm_hash->mask!=4095 || cmp.asm_hash->next ||
      !cmp.internal_types[RT_I64-RT_I0] ||
      cmp.internal_types[RT_PTR-RT_I0]!=cmp.internal_types[RT_I64-RT_I0])
    return 0xBAD00001;
  for(i=0;i<INTERNAL_TYPES_NUM;i++) {
    type=&internal_types_table[i];
    entry=MiscLookup(type->name,HTT_INTERNAL_TYPE);
    if (!entry || entry->raw_type!=type->type || entry->size!=type->size ||
        entry->last_in_member_lst!= &entry->member_lst_and_root ||
        !(entry->flags & (1<<Cf_INTERNAL_TYPE)) || entry->str==type->name)
      return 0xBAD00100+i;
    for(tip=entry+1,j=1;j<=PTR_STARS_NUM;j++,tip++)
      if (tip->type!=HTT_CLASS || tip->ptr_stars_cnt!=j ||
          tip->raw_type!=RT_PTR || tip->size!=sizeof(U8 *)) return 0xBAD00200+i;
    if(i==INTERNAL_TYPES_NUM-1 || internal_types_table[i+1].type!=type->type)
      if (cmp.internal_types[type->type-RT_I0]!=entry) return 0xBAD00300+i;
    h=(h^type->type)*1099511628211;
    h=(h^type->size)*1099511628211;
    for(j=0;entry->str[j];j++) h=(h^entry->str[j])*1099511628211;
    h=h*1099511628211;
  }
  for(i=0;i<KwTotal;i++) {
    keyword=MiscLookup(KwName(i),HTT_KEYWORD);
    if (!keyword || keyword->user_data0!=KwExpected(i)) return 0xBAD00400+i;
    h=(h^keyword->user_data0)*1099511628211;
    for(j=0;keyword->str[j];j++) h=(h^keyword->str[j])*1099511628211;
    h=h*1099511628211;
  }
  return h;
}
