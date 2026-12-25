// Symbol lookup and declared HolyC signature queries.

int32_t CL_FunArityByName(const char *name) {
  CHash *h = HashFind((char *)name, Fs->hash_table, HTT_FUN, 1);
  if (!h)
    return -1;
  return (int32_t)((CHashFun *)h)->argc;
}
//
// Resolve a symbol to its current value (fun_ptr/data_addr) for the JIT
// backend, mirroring what the stock x86 backend did for DEFINED symbols
// (emit the absolute address; only undefined symbols get reloc slots).
// Returns NULL when the symbol is unknown or still undefined (EXTERN).
//
void *CL_SymValByName(const char *name) {
  CHash *h;
  if (!name)
    return NULL;
  // Mirror the module loader's lookup: naked C imports (PrsAddSymbolNaked)
  // only create an HTT_EXPORT_SYS_SYM entry, so that mask must be included.
  h = HashFind((char *)name, Fs->hash_table,
               HTT_FUN | HTT_GLBL_VAR | HTT_EXPORT_SYS_SYM, 1);
  if (!h)
    return NULL;
  if (h->type & HTT_FUN) {
    CHashFun *fun = (CHashFun *)h;
    if (!(fun->base.flags & HC_FF_INTERNAL) && fun->fun_ptr &&
        fun->fun_ptr != &DoNothing && fun->fun_ptr != INVALID_PTR)
      return fun->fun_ptr;
    // _intern / unresolved extern HTT_FUN entries must not mask the C FFI
    // export entry (e.g. Sqrt -> STK_sqrt thunk rather than opcode 0x6E).
    CHash *exp_h = HashFind((char *)name, Fs->hash_table, HTT_EXPORT_SYS_SYM, 1);
    if (!exp_h)
      return NULL;
    h = exp_h;
  }
  if (h->type & HTT_GLBL_VAR) {
    CHashGlblVar *glbl = (CHashGlblVar *)h;
    if (!glbl->data_addr)
      return NULL;
    return glbl->data_addr;
  }
  if (h->type & HTT_EXPORT_SYS_SYM) {
    CHashExport *exp = (CHashExport *)h;
    if (!exp->val || (void *)exp->val == &DoNothing ||
        (void *)exp->val == INVALID_PTR)
      return NULL;
    return exp->val;
  }
  return NULL;
}


int32_t CL_FunVargsByName(const char *name) {
  CHash *h = HashFind((char *)name, Fs->hash_table, HTT_FUN, 1);
  if (!h)
    return 0;
  return !!(((CHashFun *)h)->base.flags & CLSF_VARGS);
}
// declared parameter/return raw types by stable symbol name.  The
// backend needs the *declared* signature (not the raw type of an individual
// expression) to type F64 arguments/returns as F64, which is what puts them
// in XMM registers under the host ABI.  AOT statement compiles have no
// CCmpCtrl::cur_fun, so the same name-based lookup serves both worlds.
static CHashFun *FunByName(const char *name) {
  if (!name || !*name || !Fs || !Fs->hash_table)
    return NULL;
  CHash *h = HashFind((char *)name, Fs->hash_table, HTT_FUN, 1);
  return h ? (CHashFun *)h : NULL;
}
int32_t CL_FunArgRawByName(const char *name, int64_t i) {
  CHashFun *f = FunByName(name);
  if (!f)
    return RT_UNDEF;
  CMemberLst *m = f->base.members_lst;
  while (m && i-- > 0)
    m = m->next;
  return m && m->member_class ? m->member_class->raw_type : RT_U0;
}
// 1 = non-naked C import (bound to an FFI thunk that still takes every
// argument as an i64 in a GPR), 2 = naked C import (the raw host function),
// 0 = an ordinary HolyC function.  AOT short calls resolve a C import by name
// just like JIT calls, so the backend needs this to keep feeding the legacy
// thunks their GPR bit patterns until the c/ FFI_CALL_TOS_* call sites are
// migrated to direct host-ABI calls.
int32_t CL_FunCImportKindByName(const char *name) {
  CHashFun *f = FunByName(name);
  if (f && !(f->base.flags & HC_FF_INTERNAL) && f->fun_ptr &&
      f->fun_ptr != &DoNothing && f->fun_ptr != INVALID_PTR) {
    if (f->base.flags & CLSF_CIMPORT_NAKED)
      return 2;
    return (f->base.flags & CLSF_CIMPORT) != 0 ? 1 : 0;
  }
  if (!name || !*name || !Fs || !Fs->hash_table)
    return 0;
  CHash *h = HashFind((char *)name, Fs->hash_table, HTT_EXPORT_SYS_SYM, 1);
  if (!h)
    return 0;
  CHashExport *e = (CHashExport *)h;
  // PrsBindCSymbol stores the raw C function in ->oval.  A naked import's
  // ->val is that same function; a non-naked one's ->val is the FFI thunk.
  // AOT-resolved exports have no `oval`: their ->val is the raw host function.
  return (!e->oval || (void *)e->val == (void *)e->oval) ? 2 : 1;
}
// O(1) reverse-address cache for unnamed (address-only) HolyC callees.
// The self-hosted compiler emits calls by resolved code-heap address with no
// symbol name; previously CL_FunCImportKindByAddr / CL_FunArgRawByAddr /
// CL_FunVargsByAddr each did a full O(N) HashTableForEach scan (~13% of
// bootstrap time).  This open-addressed cache indexes (fun_ptr, orig_fun_ptr,
// val) -> CHash* in one pass per HashTableGen bump and caches negative misses.
extern uint64_t HashTableGen(CHashTable *table);

typedef struct {
  void *addr;
  CHash *h;
  uint64_t miss_gen;
} CL_AddrSlot;

typedef struct {
  CL_AddrSlot *slots;
  size_t cap;
  size_t used;
  CHashTable *ht;
  uint64_t scanned_gen;
} CL_AddrCache;

static _Thread_local CL_AddrCache cl_addr_cache;

static inline size_t cl_addr_hash(void *p) {
  uintptr_t x = (uintptr_t)p;
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  return (size_t)x;
}

static void cl_addr_cache_grow(CL_AddrCache *c, size_t new_cap) {
  CL_AddrSlot *ns = (CL_AddrSlot *)calloc(new_cap, sizeof(CL_AddrSlot));
  if (!ns)
    return;
  size_t mask = new_cap - 1;
  if (c->slots) {
    for (size_t i = 0; i < c->cap; i++) {
      if (c->slots[i].addr && c->slots[i].h) {
        size_t idx = cl_addr_hash(c->slots[i].addr) & mask;
        while (ns[idx].addr)
          idx = (idx + 1) & mask;
        ns[idx] = c->slots[i];
      }
    }
    free(c->slots);
  }
  c->slots = ns;
  c->cap = new_cap;
  c->used = 0;
  for (size_t i = 0; i < new_cap; i++)
    if (ns[i].addr)
      c->used++;
}

static void cl_addr_cache_put(CL_AddrCache *c, void *addr, CHash *h,
                              uint64_t miss_gen) {
  if (!addr)
    return;
  if (!c->slots)
    cl_addr_cache_grow(c, 16384);
  else if (c->used * 2 >= c->cap)
    cl_addr_cache_grow(c, c->cap * 2);
  if (!c->slots)
    return;
  size_t mask = c->cap - 1;
  size_t idx = cl_addr_hash(addr) & mask;
  while (c->slots[idx].addr) {
    if (c->slots[idx].addr == addr) {
      // Prefer HTT_FUN over HTT_EXPORT_SYS_SYM if both share an address,
      // and always overwrite a negative miss with a real entry.
      if (!c->slots[idx].h || (h && (h->type & HTT_FUN))) {
        c->slots[idx].h = h;
        c->slots[idx].miss_gen = miss_gen;
      }
      return;
    }
    idx = (idx + 1) & mask;
  }
  c->slots[idx].addr = addr;
  c->slots[idx].h = h;
  c->slots[idx].miss_gen = miss_gen;
  c->used++;
}

static void cl_addr_populate_cb(CHash *h, void *ud) {
  CL_AddrCache *c = (CL_AddrCache *)ud;
  if (h->type & HTT_FUN) {
    CHashFun *f = (CHashFun *)h;
    if (f->fun_ptr)
      cl_addr_cache_put(c, (void *)f->fun_ptr, h, 0);
    if (f->orig_fun_ptr && f->orig_fun_ptr != f->fun_ptr)
      cl_addr_cache_put(c, (void *)f->orig_fun_ptr, h, 0);
  } else if (h->type & HTT_EXPORT_SYS_SYM) {
    CHashExport *e = (CHashExport *)h;
    if (e->val)
      cl_addr_cache_put(c, (void *)e->val, h, 0);
  }
}

static int cl_addr_entry_valid(CHash *h, void *addr) {
  if (h->type & HTT_FUN) {
    CHashFun *f = (CHashFun *)h;
    return (void *)f->fun_ptr == addr || (void *)f->orig_fun_ptr == addr;
  }
  if (h->type & HTT_EXPORT_SYS_SYM) {
    CHashExport *e = (CHashExport *)h;
    return (void *)e->val == addr;
  }
  return 0;
}

static CHash *CL_AddrLookup(void *addr) {
  if (!addr || !Fs || !Fs->hash_table)
    return NULL;
  CL_AddrCache *c = &cl_addr_cache;
  CHashTable *ht = Fs->hash_table;
  uint64_t gen = HashTableGen(ht);
  if (c->ht != ht) {
    if (c->slots) {
      memset(c->slots, 0, c->cap * sizeof(CL_AddrSlot));
      c->used = 0;
    }
    c->ht = ht;
    c->scanned_gen = 0;
  }
  if (c->slots) {
    size_t mask = c->cap - 1;
    size_t idx = cl_addr_hash(addr) & mask;
    while (c->slots[idx].addr) {
      if (c->slots[idx].addr == addr) {
        CHash *h = c->slots[idx].h;
        if (h && cl_addr_entry_valid(h, addr))
          return h;
        if (!h && c->slots[idx].miss_gen == gen)
          return NULL;
        break;
      }
      idx = (idx + 1) & mask;
    }
  }
  if (c->scanned_gen != gen) {
    if (c->slots) {
      memset(c->slots, 0, c->cap * sizeof(CL_AddrSlot));
      c->used = 0;
    }
    HashTableForEach(ht, cl_addr_populate_cb, c);
    c->scanned_gen = gen;
    if (c->slots) {
      size_t mask = c->cap - 1;
      size_t idx = cl_addr_hash(addr) & mask;
      while (c->slots[idx].addr) {
        if (c->slots[idx].addr == addr)
          return c->slots[idx].h;
        idx = (idx + 1) & mask;
      }
    }
  }
  cl_addr_cache_put(c, addr, NULL, gen);
  return NULL;
}

int32_t CL_FunCImportKindByAddr(void *addr) {
  CHash *h = CL_AddrLookup(addr);
  if (!h)
    return 0;
  if (h->type & HTT_FUN) {
    CHashFun *f = (CHashFun *)h;
    if (f->base.flags & CLSF_CIMPORT_NAKED)
      return 2;
    return (f->base.flags & CLSF_CIMPORT) != 0 ? 1 : 0;
  }
  if (h->type & HTT_EXPORT_SYS_SYM) {
    CHashExport *e = (CHashExport *)h;
    return (!e->oval || (void *)e->val == (void *)e->oval) ? 2 : 1;
  }
  return 0;
}

int32_t CL_FunArgRawByAddr(void *addr, int64_t i) {
  CHash *h = CL_AddrLookup(addr);
  if (!h || !(h->type & HTT_FUN))
    return RT_UNDEF;
  CHashFun *f = (CHashFun *)h;
  CMemberLst *m = f->base.members_lst;
  while (m && i-- > 0)
    m = m->next;
  return (m && m->member_class) ? m->member_class->raw_type : RT_UNDEF;
}

int32_t CL_FunVargsByAddr(void *addr) {
  CHash *h = CL_AddrLookup(addr);
  if (!h || !(h->type & HTT_FUN))
    return 0;
  CHashFun *f = (CHashFun *)h;
  return !!(f->base.flags & CLSF_VARGS);
}
int32_t CL_FunArgDefaultByName(const char *name, int64_t i, int64_t *out) {
  CHash *h = HashFind((char *)name, Fs->hash_table, HTT_FUN, 1);
  CMemberLst *m;
  if (!h)
    return -1;
  m = ((CHashFun *)h)->base.members_lst;
  while (m && i-- > 0)
    m = m->next;
  if (!m)
    return 0;
  if (m->flags & MLF_DFT_AVAILABLE) {
    if (m->member_class->raw_type == RT_F64) {
      double d = m->dft_val_flt;
      memcpy(out, &d, 8);
    } else
      *out = m->dft_val;
    return 1;
  }
  return 0;
}

/* Single-HashFind resolver for named call sites: avoids 4-15 redundant hash
 * lookups and repeated members_lst walks per call site in block_lower.inc. */
void CL_FunNamedLookup(const char *name, CLFunNamedInfo *out) {
  memset(out, 0, sizeof *out);
  out->arity = -1;
  if (!name || !*name || !Fs || !Fs->hash_table)
    return;
  CHash *h = HashFind((char *)name, Fs->hash_table,
                      HTT_FUN | HTT_GLBL_VAR | HTT_EXPORT_SYS_SYM, 1);
  if (!h)
    return;
  if (h->type & HTT_FUN) {
    CHashFun *fun = (CHashFun *)h;
    out->found = 1;
    out->fun = fun;
    out->arity = (int32_t)fun->argc;
    out->is_vargs = !!(fun->base.flags & CLSF_VARGS);
    if (!(fun->base.flags & HC_FF_INTERNAL) && fun->fun_ptr &&
        fun->fun_ptr != &DoNothing && fun->fun_ptr != INVALID_PTR) {
      out->sym_val = fun->fun_ptr;
      if (fun->base.flags & CLSF_CIMPORT_NAKED)
        out->cimport_kind = 2;
      else if (fun->base.flags & CLSF_CIMPORT)
        out->cimport_kind = 1;
      return;
    }
    CHash *exp_h = HashFind((char *)name, Fs->hash_table, HTT_EXPORT_SYS_SYM, 1);
    if (!exp_h)
      return;
    h = exp_h;
  }
  if (h->type & HTT_GLBL_VAR) {
    CHashGlblVar *glbl = (CHashGlblVar *)h;
    out->sym_val = glbl->data_addr;
    return;
  }
  if (h->type & HTT_EXPORT_SYS_SYM) {
    CHashExport *e = (CHashExport *)h;
    if (e->val && (void *)e->val != &DoNothing && (void *)e->val != INVALID_PTR)
      out->sym_val = e->val;
    out->cimport_kind = (!e->oval || (void *)e->val == (void *)e->oval) ? 2 : 1;
  }
}

/* Single linear walk to fill default argument values for indices [start, end). */
int32_t CL_FunArgDefaults(CHashFun *f, int32_t start, int32_t end, int64_t *out) {
  if (!f || start >= end) return 0;
  CMemberLst *m = f->base.members_lst;
  for (int32_t i = 0; i < start && m; i++)
    m = m->next;
  for (int32_t i = start; i < end; i++) {
    int64_t val = 0;
    if (m) {
      if (m->flags & MLF_DFT_AVAILABLE) {
        if (m->member_class && m->member_class->raw_type == RT_F64) {
          double d = m->dft_val_flt;
          memcpy(&val, &d, 8);
        } else {
          val = m->dft_val;
        }
      }
      m = m->next;
    }
    out[i - start] = val;
  }
  return 1;
}

int32_t CL_FunNodeArity(CHashFun *fun) {
  if (!fun)
    return -1;
  return (int32_t)fun->argc;
}
int32_t CL_FunNodeFlags(CHashFun *fun) {
  return fun ? (int32_t)fun->base.flags : 0;
}
//
// Allocate the executable blob from the caller's heap.  Callers that know
// their heap (the C frontend's `ccmp->final_hc`, the Src compiler's explicit
// argument) pass it so each task's own code heap is used; NULL still means
