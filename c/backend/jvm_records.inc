/* Cmp may know private struct bodies that the native loader only sees as
 * extern class declarations. Keep the actual signature's class identity
 * until seal; an unrelated same-named class must never complete it. */
static void air_jvm_record_type(const HcCHashClass *c) {
  AirJvmImage *img = &air_jvm_image;
  if (!c || c->raw_type != RT_PTR || c->ptr_stars_cnt) return;
  const char *name = air_jvm_image_ident((const char *)c->base.base.str);
  if (!name) return;
  for (size_t i = 0; i < img->nrecords; ++i) {
    if (!strcmp(name, (const char *)img->records[i]->base.base.str)) {
      if (c != img->records[i]) img->ambiguous[i] = 1;
      return;
    }
  }
  if (img->nrecords == JVM_IMAGE_LIMIT) { img->failed = 1; return; }
  img->records[img->nrecords++] = c;
}

static int air_jvm_record_complete(const HcCHashClass *c) {
  /* Do not silently flatten inherited, union, flexible, or function fields.
   * For implemented shapes, only ordinary fixed records with the compiler's
   * exact offsets and dimensions are serialized. */
  if (c->size < 1 || c->size > 65536 || !c->member_cnt || c->member_cnt > 512 ||
      c->base_class || c->neg_offset || c->fwd_class || (c->flags & HC_CF_EXTERN) ||
      (c->base.base.type & HC_HTF_RESOLVE)) return 0;
  const HcCHashTable *table = air_jvm_module.table;
  uint64_t idx = HcHashMix(HcHashStr(c->base.base.str)) & (uint64_t)table->mask;
  int matches = 0;
  for (const HcCHash *h = table->body[idx]; h; h = h->next)
    if ((h->type & HC_HTT_CLASS) && !strcmp((const char *)h->str,(const char *)c->base.base.str)) {
      if (h != &c->base.base) return 0;
      ++matches;
    }
  if (matches != 1) return 0;
  const HcCMemberLst *field = c->member_lst_and_root;
  int64_t end = 0;
  for (unsigned i = 0; i < c->member_cnt; ++i, field = field->next) {
    if (!field || !air_jvm_image_ident((const char *)field->str) || field->flags ||
        !field->member_class || field->member_class->ptr_stars_cnt > 2 ||
        field->offset != end || field->size < 0 || field->offset > c->size - field->size)
      return 0;
    end = field->offset + field->size;
    const HcCArrayDim *array = field->dim.next;
    if (field->dim.cnt || (array ? array->next || array->cnt < 1 || array->total_cnt != 1 ||
        field->dim.total_cnt != array->cnt : field->dim.total_cnt != 1)) return 0;
    const HcCHashClass *base = field->member_class - field->member_class->ptr_stars_cnt;
    if (!air_jvm_image_ident((const char *)base->base.base.str) || !air_jvm_image_fwd(base)) return 0;
  }
  return !field && end == c->size;
}

static void air_jvm_seal_records(void) {
  AirJvmImage *img = &air_jvm_image;
  /* Iterate with a growing frontier, not a recursive walk over cycles.
   * Delay writing until *all* signatures and member identities agree. */
  for (size_t i = 0; i < img->nrecords; ++i) {
    const HcCHashClass *c = img->records[i];
    if (img->ambiguous[i] || !air_jvm_record_complete(c)) { img->ambiguous[i] = 1; continue; }
    for (const HcCMemberLst *m = c->member_lst_and_root; m; m = m->next)
      air_jvm_record_type(m->member_class - m->member_class->ptr_stars_cnt);
  }
  for (size_t i = 0; i < img->nrecords; ++i) {
    if (img->ambiguous[i]) continue;
    const HcCHashClass *c = img->records[i];
    const char *name = (const char *)c->base.base.str;
    fprintf(img->symbols, "record\t%s\t%lld\t%u\n",name,(long long)c->size,c->member_cnt);
    for (const HcCMemberLst *m = c->member_lst_and_root; m; m = m->next) {
      unsigned depth = m->member_class->ptr_stars_cnt;
      const HcCHashClass *base = m->member_class - depth;
      fprintf(img->symbols,"field\t%s\t%s\t%s\t%u\t%lld\t%lld\t%lld\t%lld\n",
              name,m->str,base->base.base.str,depth,(long long)m->offset,(long long)m->size,
              (long long)air_jvm_image_fwd(base)->raw_type,
              (long long)(m->dim.next ? m->dim.next->cnt : 0));
    }
  }
}
