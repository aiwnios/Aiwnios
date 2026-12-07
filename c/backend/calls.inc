// Call target and signature resolution, imports, and MIR call emission.

// ---------------------------------------------------------------------------
// Values
// ---------------------------------------------------------------------------

// A call target comes from HolyC's symbol table, so it is usable whenever it
// is not one of the unresolved-symbol sentinels.  There is deliberately no
// address-range test: the old <2GiB check encoded the x86-64 MAP_32BIT code
// heap, and made every AArch64 JIT function fall back to a DoNothing import
// slot.  MIR materialises a full-width pointer and calls through a register
// on both backends, so high and low code addresses are equally valid.
static int aiwn_valid_call_target(void *p, int wasm_aot) {
  if (!p || p == (void *)(uintptr_t)UINT64_MAX || p == CL_DoNothingAddr())
    return 0;
#if AIWN_ARCH_WASM
  if (wasm_aot) {
    uint64_t ip = (uint64_t)(uintptr_t)p;
    uint64_t base = CL_AotBundleBase();
    if (ip < 0x10000)
      return ip != 0; /* host C import slot */
    return ip >= base && ip < base + (uint64_t)MIR_wasm_bundle_count();
  }
#else
  (void) wasm_aot;
#endif
  return 1;
}

// the HolyC frontend's runtime calls to the memory builtins arrive as
// an IC_I64 callee holding the FFI-thunk address (lib.rs:2726-2741).  Match
// that address by name so JIT compiles take the same inline path as C-import
// compiles.  CL_SymValByName resolves the same symbol the thunk wraps.
static const char *mem_builtin_name(uint64_t addr) {
  static const char *const names[] = {"MemCpy", "MemMove", "MemSet", "MemCmp"};
  for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
    void *p = CL_SymValByName(names[i]);
    if (p && (uint64_t)(uintptr_t)p == addr)
      return names[i];
  }
  return NULL;
}
#if AIWN_WASM_EMIT
static const char *wasm_scalar_builtin_name(uint64_t addr) {
  static const char *const names[] = {
      "Floor", "Ceil", "Trunc", "Abs", "Sqrt", "Sqr", "Bsf", "Bsr", "BCnt",
      "Clamp"};
  for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
    void *p = CL_SymValByName(names[i]);
    if (p && (uint64_t)(uintptr_t)p == addr)
      return names[i];
  }
  return NULL;
}
#endif

// the host ABI types a function by its *declared* signature, not by the
// raw type of an individual expression.  JIT compiles own their CHashFun; AOT
// statement compiles only carry the enclosing name (CL_AotSetFunName), so look
// the same declaration up in the HolyC symbol table.
static CHashFun *declared_fun(Be *b, CCmpCtrl *cc) {
  if (cc->cur_fun)
    return (CHashFun *)cc->cur_fun;
  if (!b->aot_fun_name || !Fs || !Fs->hash_table)
    return NULL;
  CHash *h = HashFind((char *)b->aot_fun_name, Fs->hash_table, HTT_FUN, 1);
  return h ? (CHashFun *)h : NULL;
}
static int fun_ret_f64(CHashFun *fn) {
  return fn && fn->return_class && fn->return_class->raw_type == RT_F64;
}
static int fun_is_vargs(CHashFun *fn) {
  return fn && (fn->base.flags & CLSF_VARGS) != 0;
}
// declared parameter raw types, in source order (argc/argv included for
// varargs functions).  Returns the number actually filled.
static int fun_arg_raws(CHashFun *fn, int *out, int max) {
  int n = 0;
  if (!fn)
    return 0;
  for (CMemberLst *m = fn->base.members_lst; m && n < max; m = m->next, n++)
    out[n] = m->member_class ? m->member_class->raw_type : RT_I64i;
  return n;
}

// ---------------------------------------------------------------------------
// Imports / named calls
// ---------------------------------------------------------------------------
static MIR_item_t get_import(Be *b, const char *name, void *addr) {
  for (int i = 0; i < b->nimports; i++)
    if (!strcmp(b->imports[i].name, name)) {
      if (addr && !b->imports[i].addr) {
        b->imports[i].addr = addr;
        MIR_load_external(b->ctx, name, addr);
      }
      return b->imports[i].item;
    }
  if (b->nimports == b->importcap) {
    int cap = b->importcap ? b->importcap * 2 : 16;
    void *p = realloc(b->imports, (size_t)cap * sizeof *b->imports);
    if (!p)
      FAIL("out of memory");
    b->imports = p;
    b->importcap = cap;
  }
  MIR_item_t it = MIR_new_import(b->ctx, name);
  b->imports[b->nimports].name = strdup(name);
  b->imports[b->nimports].m = NULL;
  b->imports[b->nimports].addr = addr;
  b->imports[b->nimports].item = it;
  b->nimports++;
  if (addr)
    MIR_load_external(b->ctx, name, addr);
  return it;
aiwn_fail:
  return 0;
}
static const char *known_call_name(Be *b, uint64_t addr) {
  for (int i = 0; i < b->ncall_targets; i++)
    if (b->call_targets[i].addr == addr)
      return b->call_targets[i].name;
  if (b->ncall_targets == b->callcap) {
    int cap = b->callcap ? b->callcap * 2 : 16;
    void *p = realloc(b->call_targets, (size_t)cap * sizeof *b->call_targets);
    if (!p)
      FAIL("out of memory");
    b->call_targets = p;
    b->callcap = cap;
  }
  char name[64];
  snprintf(name, sizeof name, "__call_%llx_%d", (unsigned long long)addr,
           b->ncall_targets);
  b->call_targets[b->ncall_targets].name = strdup(name);
  b->call_targets[b->ncall_targets].addr = addr;
  b->ncall_targets++;
  return b->call_targets[b->ncall_targets - 1].name;
aiwn_fail:
  return NULL;
}
static const char *short_name(Be *b, CCodeMisc *m) {
  for (int i = 0; i < b->nshorts; i++)
    if (b->shorts[i].m == m)
      return b->shorts[i].name;
  if (b->nshorts == b->shortcap) {
    int cap = b->shortcap ? b->shortcap * 2 : 16;
    void *p = realloc(b->shorts, (size_t)cap * sizeof *b->shorts);
    if (!p)
      FAIL("out of memory");
    b->shorts = p;
    b->shortcap = cap;
  }
  char name[64];
  snprintf(name, sizeof name, "__shortcall_%d", b->nshorts);
  b->shorts[b->nshorts].name = strdup(name);
  b->shorts[b->nshorts].m = m;
  b->nshorts++;
  return b->shorts[b->nshorts - 1].name;
aiwn_fail:
  return NULL;
}
static CCodeMisc *short_by_name(Be *b, const char *name) {
  for (int i = 0; i < b->nshorts; i++)
    if (!strcmp(b->shorts[i].name, name))
      return b->shorts[i].m;
  return NULL;
}

// signatures of compiled HolyC functions, keyed by entry address.  A
// call through a function pointer (IC_I64) has no CHashFun on its callee node,
// but the host ABI still needs the callee's typed prototype: an F64 parameter
// lives in XMM only, and a varargs body expects argc in %ah.  C-import thunks
// are never entered here, so they keep the legacy uniform-i64 ABI.
typedef struct {
  uint64_t addr;    // 0 means empty
  uint64_t f64mask; // bit i: parameter i is MIR_T_D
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
static MIR_item_t get_proto_ex(Be *b, int nargs, const int *isf, int retf,
                               int vararg_p) {
  MIR_type_t rt = retf ? MIR_T_D : MIR_T_I64, *res = &rt;
  MIR_var_t vars[128];
  char names[128][16];
  if (nargs > 128)
    FAIL("too many call arguments");
  for (int i = 0; i < nargs; i++) {
    vars[i].type = (isf && isf[i]) ? MIR_T_D : MIR_T_I64;
    vars[i].name = names[i];
    vars[i].size = 0;
  }
  for (int i = 0; i < nargs; i++)
    snprintf(names[i], sizeof names[i], "a%d", i);
  static _Thread_local int seq;
  char name[32];
  snprintf(name, sizeof name, "p%d", seq++);
#if AIWN_ARCH_X86_64
  return vararg_p
             ? MIR_new_vararg_proto_arr(b->ctx, name, 1, res, (size_t)nargs,
                                        vars)
             : MIR_new_proto_arr(b->ctx, name, 1, res, (size_t)nargs, vars);
#else
  /* HolyC varargs pass (fixed..., argc, argv) as ordinary fixed parameters;
     only x86_64 uses SysV vararg %al/%ah semantics.  On Apple Silicon AArch64,
     marking a MIR prototype vararg triggers Darwin's stack-vararg ABI. */
  (void)vararg_p;
  return MIR_new_proto_arr(b->ctx, name, 1, res, (size_t)nargs, vars);
#endif
aiwn_fail:
  return 0;
}
static MIR_item_t get_proto(Be *b, int nargs, const int *isf, int retf) {
  return get_proto_ex(b, nargs, isf, retf, 0);
}
// `name` is the callee's stable symbol identity (used by the inlining
// pass); `site_name` is the AOT short-ref call-site symbol.  The two differ
// for short calls: the site name is a per-compile placeholder token, not a
// function identity.  AOT call sites carry the AOT namespace bit so a JIT
// candidate body can never be embedded into an AOT blob (and vice versa).
static MIR_insn_t emit_call(Be *b, const char *name, const char *site_name,
                            MIR_item_t proto, MIR_op_t callee, MIR_reg_t result,
                            MIR_reg_t *args, int nargs) {
  int nops = 2 + (result ? 1 : 0) + nargs;
  MIR_op_t *ops = opbuf(b, nops);
  int k = 0;
  ops[k++] = MIR_new_ref_op(b->ctx, proto);
  ops[k++] = callee;
  if (result)
    ops[k++] = rop(result);
  for (int i = 0; i < nargs; i++)
    ops[k++] = rop(args[i]);
  MIR_insn_t in = emit_arr(b, MIR_CALL, nops, ops);
  if (name)
    in->aiwn_name = _MIR_uniq_string(b->ctx, name);
  if (site_name)
    in->aiwn_site_name = _MIR_uniq_string(b->ctx, site_name);
  // keep JIT and AOT bodies in disjoint inline namespaces.  The name is
  // a symbol identity, never a code address; the AOT bit only prevents a JIT
  // thunk from being matched by (or inlined into) an AOT blob.
  in->aiwn_aot = b->is_aot;
  return in;
}
