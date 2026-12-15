// Call target and signature resolution helpers.

static int aiwn_valid_call_target(void *p, int wasm_aot) {
  if (!p || p == (void *)(uintptr_t)UINT64_MAX || p == CL_DoNothingAddr())
    return 0;
#if AIWN_ARCH_WASM
  if (wasm_aot) {
    uint64_t ip = (uint64_t)(uintptr_t)p;
    uint64_t base = CL_AotBundleBase();
    if (ip < 0x10000)
      return ip != 0; /* host C import slot */
    return ip >= base && ip < base + (uint64_t)AiwnWasmAotBundleCount();
  }
#else
  (void)wasm_aot;
#endif
  return 1;
}

static int fun_ret_f64(CHashFun *fn) {
  return fn && fn->return_class && fn->return_class->raw_type == RT_F64;
}

static int fun_is_vargs(CHashFun *fn) {
  return fn && (fn->base.flags & CLSF_VARGS) != 0;
}

static int fun_arg_raws(CHashFun *fn, int *out, int max) {
  int n = 0;
  if (!fn)
    return 0;
  for (CMemberLst *m = fn->base.members_lst; m && n < max; m = m->next, n++)
    out[n] = m->member_class ? m->member_class->raw_type : RT_I64i;
  return n;
}

typedef struct {
  uint64_t addr;    // 0 means empty
  uint64_t f64mask; // bit i: parameter i is F64
  uint32_t nargs;
  uint8_t vararg;
} FnSig;
static _Thread_local FnSig *aiwn_fnsigs;
static _Thread_local size_t aiwn_fnsig_cap, aiwn_fnsig_n;

static size_t fnsig_hash(uint64_t addr, size_t mask) {
  uint64_t x = addr >> 4;
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ULL;
  return (size_t)((x ^ (x >> 33)) & (uint64_t)mask);
}

static void fnsig_grow(void) {
  size_t cap = aiwn_fnsig_cap ? aiwn_fnsig_cap * 2 : 64;
  FnSig *p = calloc(cap, sizeof *p);
  if (!p)
    FAIL("out of memory");
  for (size_t i = 0; i < aiwn_fnsig_cap; i++) {
    FnSig s = aiwn_fnsigs[i];
    if (!s.addr)
      continue;
    size_t h = fnsig_hash(s.addr, cap - 1);
    while (p[h].addr)
      h = (h + 1) & (cap - 1);
    p[h] = s;
  }
  free(aiwn_fnsigs);
  aiwn_fnsigs = p;
  aiwn_fnsig_cap = cap;
aiwn_fail:
  return;
}

static void fnsig_add(uint64_t addr, int nargs, uint64_t f64mask, int vararg) {
  if (!addr)
    return;
  if ((aiwn_fnsig_n + 1) * 10 >= aiwn_fnsig_cap * 7)
    fnsig_grow();
  size_t mask = aiwn_fnsig_cap - 1, h = fnsig_hash(addr, mask);
  while (aiwn_fnsigs[h].addr && aiwn_fnsigs[h].addr != addr)
    h = (h + 1) & mask;
  if (!aiwn_fnsigs[h].addr)
    aiwn_fnsig_n++;
  aiwn_fnsigs[h].addr = addr;
  aiwn_fnsigs[h].f64mask = f64mask;
  aiwn_fnsigs[h].nargs = nargs > 0 ? (uint32_t)nargs : 0;
  aiwn_fnsigs[h].vararg = vararg != 0;
}

static const FnSig *fnsig_find(uint64_t addr) {
  if (!addr || !aiwn_fnsig_cap)
    return NULL;
  size_t mask = aiwn_fnsig_cap - 1, h = fnsig_hash(addr, mask);
  while (aiwn_fnsigs[h].addr) {
    if (aiwn_fnsigs[h].addr == addr)
      return &aiwn_fnsigs[h];
    h = (h + 1) & mask;
  }
  return NULL;
}
