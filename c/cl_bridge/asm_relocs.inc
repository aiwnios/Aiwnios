// Inline-asm relocation accessors and AOT asm relocation side-table.

// ---- inline-asm relocation accessors ---------------------------------------
// Rust never reads C's CAsmReloc layout directly: it copies each record into
// the cbindgen-generated AsmRelocOut POD through this accessor.
int32_t CL_AsmRelocCount(void *relocs) {
  CAsmRelocArray *a = (CAsmRelocArray *)relocs;
  return a ? a->n : 0;
}

void CL_AsmRelocAt(void *relocs, int32_t i, AsmRelocOut *out) {
  CAsmRelocArray *a = (CAsmRelocArray *)relocs;
  if (!a || i < 0 || i >= a->n || !out)
    return;
  out->off = a->v[i].off;
  out->width = a->v[i].width;
  out->kind = a->v[i].kind;
  out->flags = a->v[i].flags;
  out->pad = a->v[i].pad;
  out->addend = a->v[i].addend;
  memcpy(out->name, a->v[i].name, AIWN_ASM_RELOC_NAME_MAX);
}

// Publish a label defined inside an inline-asm blob as a resolved export so
// later code (and the AOT writer, once it consumes these records) can find it.
void CL_AsmAddExport(const char *name, uint64_t val, int32_t is_export) {
  CHashExport *e;
  if (!name || !*name)
    return;
  if (HashFind((char *)name, Fs->hash_table, HTT_EXPORT_SYS_SYM, 1))
    return;
  e = calloc(1, sizeof *e);
  e->base.str = strdup(name);
  e->base.type = HTT_EXPORT_SYS_SYM | (uint32_t)is_export;
  e->val = (char *)val;
  HashAdd(&e->base, Fs->hash_table);
}

// AOT asm relocation side-table. Rust leaves AOT symbol patch sites zeroed and
// records (site exec addr, name, IET type) here; the HolyC AOT writer drains it
// into CAOTImportExport entries. Scalar-only API keeps the struct boundary.
typedef struct CL_AotAsmReloc {
  struct CL_AotAsmReloc *next;
  void *site;
  char *name;
  int64_t offset;
  int64_t type;
  int64_t width;
} CL_AotAsmReloc;
static _Thread_local CL_AotAsmReloc *aot_ar_head, *aot_ar_tail;
static _Thread_local int64_t aot_ar_count;
static _Thread_local CL_AotAsmReloc *aot_ar_cursor;
static _Thread_local int64_t aot_ar_next_idx;
// enclosing-function name of an AOT statement compile.  The HolyC code
// generator sets it through CL_AotSetFunName (bound as a C symbol in main.c);
// the Rust inliner uses it as the stable identity of a candidate body.
const char *CL_AotFunName(CCmpCtrl *cc) {
  if (!cc || !cc->backend_user_data0)
    return NULL;
  return (const char *)(uintptr_t)cc->backend_user_data0;
}

void CL_AotAsmRelocClear(void) {
  CL_AotAsmReloc *p = aot_ar_head, *n;
  while (p) {
    n = p->next;
    free(p->name);
    free(p);
    p = n;
  }
  aot_ar_head = aot_ar_tail = NULL;
  aot_ar_count = 0;
  aot_ar_cursor = NULL;
  aot_ar_next_idx = 0;
}
void CL_AotAsmRelocAdd(void *site, const char *name, int64_t offset,
                       int64_t type, int64_t width) {
  int module_literal = type == AIWN_IET_E2K_MODULE64;
  int e2k_literal = module_literal || type == AIWN_IET_E2K_LITERAL64;
  if (e2k_literal &&
      (!site || !name || width != 8 || offset > INT32_MAX ||
       (module_literal ? *name || offset < 0 : !*name || offset < INT32_MIN))) {
    fprintf(stderr, "Invalid e2k AOT literal relocation (type %lld, offset %lld)\n",
            (long long)type, (long long)offset);
    abort();
  }
  if (!name || (!*name && !module_literal))
    return;
  CL_AotAsmReloc *p = calloc(1, sizeof *p);
  if (!p) {
    if (e2k_literal)
      abort(); // Never publish an e2k image with a missing relocation.
    return;
  }
  p->site = site;
  p->name = strdup(name);
  if (e2k_literal && !p->name)
    abort();
  p->offset = offset;
  p->type = type;
  p->width = width;
  if (aot_ar_tail)
    aot_ar_tail->next = p;
  else
    aot_ar_head = p;
  aot_ar_tail = p;
  aot_ar_count++;
  aot_ar_cursor = NULL;
}
int64_t CL_AotAsmRelocCount(void) {
  return aot_ar_count;
}
void CL_AotAsmRelocAt(int64_t i, void **site, char **name, int64_t *offset,
                      int64_t *type) {
  CL_AotAsmReloc *p;
  // The HolyC drain walks 0,1,2,...; keep a cursor so the whole drain is
  // O(N) instead of re-walking the list from the head for every element.
  if (aot_ar_cursor && i == aot_ar_next_idx)
    p = aot_ar_cursor;
  else {
    p = aot_ar_head;
    for (int64_t k = 0; p && k < i; k++)
      p = p->next;
  }
  aot_ar_cursor = p ? p->next : NULL;
  aot_ar_next_idx = i + 1;
  if (!p)
    return;
  if (site)
    *site = p->site;
  if (name)
    *name = p->name;
  if (offset)
    *offset = p->offset;
  if (type)
    *type = p->type;
}
