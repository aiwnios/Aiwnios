// Data blob layout, helper addresses and inline assembler relocations.

// ---------------------------------------------------------------------------
// Data blob helpers
// ---------------------------------------------------------------------------
static void data_push(Be *b, DataItem *d, const void *src, size_t n) {
  if (d->len + n > d->cap) {
    size_t cap = d->cap ? d->cap : 64;
    while (cap < d->len + n)
      cap *= 2;
    unsigned char *p = realloc(d->bytes, cap);
    if (!p)
      FAIL("out of memory");
    d->bytes = p;
    d->cap = cap;
  }
  if (n && src)
    memcpy(d->bytes + d->len, src, n);
  d->len += n;
aiwn_fail:
  return;
}
static DataItem *data_add(Be *b, DataKind kind, size_t align, CCodeMisc *misc) {
  if (b->ndata == b->datacap) {
    int cap = b->datacap ? b->datacap * 2 : 16;
    DataItem *p = realloc(b->data, (size_t)cap * sizeof *p);
    if (!p)
      FAIL("out of memory");
    b->data = p;
    b->datacap = cap;
  }
  DataItem *d = &b->data[b->ndata++];
  memset(d, 0, sizeof *d);
  d->kind = kind;
  d->align = align ? align : 1;
  d->misc = misc;
  return d;
aiwn_fail:
  return NULL;
}
static int find_data(Be *b, DataKind kind, CCodeMisc *m) {
  for (int i = 0; i < b->ndata; i++)
    if (b->data[i].kind == kind && b->data[i].misc == m)
      return i;
  return -1;
}
static size_t align_up(size_t v, size_t a) {
  return (v + a - 1) & ~(a - 1);
}
// AIWN: address of a data item inside the blob.  Emits `lea r, [rip+disp32]`
// (MIR_AIWN_BLOB_REF) with a token recorded for the finalization pass; the
// same encoding serves JIT and AOT because both site and target live in the
// blob (the Rust oracle's colocated/RIP-relative data model).
static MIR_reg_t data_addr(Be *b, int idx, int64_t extra) {
  if (b->nblob_refs == b->blob_ref_cap) {
    int cap = b->blob_ref_cap ? b->blob_ref_cap * 2 : 16;
    void *p = realloc(b->blob_refs, (size_t)cap * sizeof *b->blob_refs);
    if (!p)
      FAIL("out of memory");
    b->blob_refs = p;
    b->blob_ref_cap = cap;
  }
  int token = b->nblob_refs++;
  b->blob_refs[token].idx = idx;
  b->blob_refs[token].extra = extra;
  MIR_reg_t r = new_i64(b);
  emit_insn(b, MIR_aiwn_blob_ref(b->ctx, rop(r), (uint64_t)token));
  if (extra)
    addi(b, r, r, extra);
  return r;
aiwn_fail:
  return 0;
}
// AIWN: oracle helper_call (lib.rs:601-623) loads a helper's address from a
// named reloc slot in AOT (so the module loader can patch it) and embeds the
// host pointer as an iconst only in JIT.  Using a raw movabs in AOT baked a
// bootstrap-time JIT thunk address into HCRT2.BIN, which later faulted.
static MIR_reg_t helper_addr(Be *b, CCmpCtrl *cc, const char *name,
                             void *host) {
  if (!b->is_aot) {
    MIR_reg_t v = new_i64(b);
    movi(b, v, (int64_t)(uintptr_t)host);
    return v;
  }
  CCodeMisc *m = CL_RelocMiscForName(cc, name);
  if (!m)
    FAIL("helper reloc misc missing");
  int idx = find_data(b, DK_RELOC, m);
  if (idx < 0) {
    DataItem *d = data_add(b, DK_RELOC, 8, m);
    data_push(b, d, NULL, 8);
    memset(d->bytes + d->len - 8, 0, 8);
    idx = b->ndata - 1;
  }
  MIR_reg_t slot = data_addr(b, idx, 0), v = new_i64(b);
  emit2(b, MIR_MOV, rop(v), MIR_new_mem_op(b->ctx, MIR_T_I64, 0, slot, 0, 1));
  return v;
aiwn_fail:
  return 0;
}
// AIWN: copy the HolyC assembler's relocation array into backend-owned memory.
static int collect_asm_relocs(const CLFlatNode *nd, AsmReloc **out) {
  void *ptr = nd->misc4;
  int n = CL_AsmRelocCount(ptr);
  *out = NULL;
  if (n <= 0)
    return 0;
  AsmReloc *r = calloc((size_t)n, sizeof *r);
  if (!r)
    FAIL("out of memory");
  for (int i = 0; i < n; i++) {
    AsmRelocOut o;
    memset(&o, 0, sizeof o);
    CL_AsmRelocAt(ptr, i, &o);
    r[i].off = o.off;
    r[i].width = o.width;
    r[i].kind = o.kind;
    r[i].flags = o.flags;
    r[i].addend = o.addend;
    memcpy(r[i].name, o.name, sizeof r[i].name);
    r[i].name[sizeof r[i].name - 1] = 0;
  }
  *out = r;
  return n;
aiwn_fail:
  return 0;
}
static void asm_add_reloc(Be *b, int data_idx, const AsmReloc *r) {
  if (b->nasm_relocs == b->asm_reloc_cap) {
    int cap = b->asm_reloc_cap ? b->asm_reloc_cap * 2 : 8;
    void *p = realloc(b->asm_relocs, (size_t)cap * sizeof *b->asm_relocs);
    if (!p)
      FAIL("out of memory");
    b->asm_relocs = p;
    b->asm_reloc_cap = cap;
  }
  b->asm_relocs[b->nasm_relocs].data_idx = data_idx;
  b->asm_relocs[b->nasm_relocs].r = *r;
  b->nasm_relocs++;
aiwn_fail:
  return;
}
static void asm_write_patch(unsigned char *site, int width, int64_t value) {
  uint64_t u = (uint64_t)value;
  for (int i = 0; i < width; i++)
    site[i] = (unsigned char)(u >> (8 * i));
}
// AIWN: resolve a blob relocation exactly like the oracle's AOT/JIT finalizer
// (lib.rs:3245-3323).  `site` is the absolute patch address, `base` the code
// blob base, `blob_base` the data blob base.
static void asm_resolve_reloc(Be *b, const AsmReloc *r, unsigned char *site,
                              int64_t base, int64_t blob_base) {
  if (r->kind == AIWN_ASM_RELOC_EXPORT) {
    // AIWN: label definitions have width 0 and no patch site.
    if (!b->is_aot)
      CL_AsmAddExport(r->name, (uint64_t)(blob_base + r->addend),
                      (r->flags & AIWN_ASM_RELOC_F_EXPORT) != 0);
    return;
  }
  int w = r->width;
  if (w <= 0 || w > 8)
    FAIL("asm reloc width %d out of range", w);
  int has_name = r->name[0] != 0;
  if (b->is_aot && has_name &&
      (r->kind == AIWN_ASM_RELOC_ABS || r->kind == AIWN_ASM_RELOC_REL)) {
    memset(site, 0, (size_t)w);
    aiwn_flush_code(site, (size_t)w);
    int64_t iet = r->kind == AIWN_ASM_RELOC_REL ? AIWN_IET_REL_I32
                  : w == 4                      ? AIWN_IET_ASM_IMM32
                                                : AIWN_IET_ASM_IMM64;
    // AIWN: HolyC computes `rip = site - machine_code`, and machine_code is
    // the EXEC pointer, so publish the EXEC alias of the patch site.  The
    // zeroing above was made through `site` (the RW alias).
    CL_AotAsmRelocAdd(aiwn_publish_code_ptr(site), r->name, r->addend, iet, w);
    if (cl_debug())
      fprintf(stderr, "asm aot reloc site=%#lx name='%s' iet=%lld w=%d\n",
              (unsigned long)(uintptr_t)site, r->name, (long long)iet, w);
    return;
  }
  int64_t s = r->addend;
  if (r->kind == AIWN_ASM_RELOC_LOCAL) {
    s += blob_base;
    if (r->flags & AIWN_ASM_RELOC_F_REL)
      s -= (int64_t)(uintptr_t)site + w;
  } else if (r->kind == AIWN_ASM_RELOC_REL) {
    s -= (int64_t)(uintptr_t)site + w;
  } else if (r->kind == AIWN_ASM_RELOC_FRAME) {
    s = -s;
  }
  (void)base;
  asm_write_patch(site, w, s);
  aiwn_flush_code(site, (size_t)w);
  if (cl_debug())
    fprintf(stderr,
            "asm reloc site=%#lx kind=%d flags=%#x addend=%#lx -> %#lx\n",
            (unsigned long)(uintptr_t)site, r->kind, r->flags,
            (unsigned long)r->addend, (unsigned long)s);
aiwn_fail:
  return;
}
// AIWN: encode the same inline-asm header the oracle's x64 emitter understands
// (RawAsmBytes); MIR's emitter strips it and reports the patch sites.
static unsigned char *asm_encode_inline(const AsmReloc *relocs, int n,
                                        const unsigned char *body, size_t len,
                                        size_t *out_len) {
  size_t cap = 12 + len, used = 0;
  for (int i = 0; i < n; i++)
    cap += 20 + strlen(relocs[i].name) + 1;
  unsigned char *p = malloc(cap);
  if (!p)
    FAIL("out of memory");
  memcpy(p, "AIWN", 4);
  used = 4;
  uint32_t hdr[2] = {(uint32_t)n, (uint32_t)len};
  memcpy(p + used, hdr, sizeof hdr);
  used += sizeof hdr;
  for (int i = 0; i < n; i++) {
    const AsmReloc *r = &relocs[i];
    size_t nl = strlen(r->name) + 1;
    uint32_t off = r->off, nlen = (uint32_t)nl;
    uint64_t addend = (uint64_t)r->addend;
    memcpy(p + used, &off, 4);
    used += 4;
    p[used++] = r->width;
    p[used++] = r->kind;
    p[used++] = r->flags;
    p[used++] = 0;
    memcpy(p + used, &addend, 8);
    used += 8;
    memcpy(p + used, &nlen, 4);
    used += 4;
    memcpy(p + used, r->name, nl);
    used += nl;
  }
  memcpy(p + used, body, len);
  used += len;
  *out_len = used;
  return p;
aiwn_fail:
  return NULL;
}
