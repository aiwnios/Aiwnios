// Inline assembly relocation helpers.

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

static void asm_write_patch(unsigned char *site, int width, int64_t value) {
  uint64_t u = (uint64_t)value;
  for (int i = 0; i < width; i++)
    site[i] = (unsigned char)(u >> (8 * i));
}
