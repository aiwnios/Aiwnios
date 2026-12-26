/* Capture ownership and HolyC relocation binding only. AIR owns everything
 * from the resolved bindings down, including the JVM class and method layout. */
#include "backend/jvm_bridge.h"
#include "air/block_ir.h"
#include <limits.h>

enum { JVM_MODULE_LIMIT = 256 };
typedef struct {
  const HcCHashFun *symbol;
  AirFunction f;
  AirJvmBinding *calls, *globals, *addresses, *blobs;
  size_t ncalls, nglobals, naddresses, nblobs;
  unsigned *managed_calls;
  size_t nmanaged_calls;
  AirJvmExceptionRegion *exceptions;
  size_t nexceptions;
} AirJvmCapture;

typedef struct {
  const HcCHash *symbol;
  int event;
  int constant;
  uint64_t initial;
} AirJvmGlobalCapture;

typedef struct {
  HcCHashTable *table;
  // Only the -db image sink resolves global definitions automatically.
  int (*image_address)(const HcCHash *symbol);
  char *method_list, *global_list, *import_list, *data_import_list, *code_address_list;
  const char *methods[JVM_MODULE_LIMIT], *globals[JVM_MODULE_LIMIT];
  size_t nmethods, nglobals;
  unsigned initializers[JVM_MODULE_LIMIT];
  size_t ninitializers;
  const char *import_names[JVM_MODULE_LIMIT];
  const HcCHash *import_symbols[JVM_MODULE_LIMIT];
  AirJvmImport imports[JVM_MODULE_LIMIT];
  unsigned char data_import[JVM_MODULE_LIMIT];
  unsigned char managed_indirect[JVM_MODULE_LIMIT];
  size_t nimports;
  AirJvmBlob *blobs;
  size_t nblobs, blobcap;
  AirJvmCapture body[JVM_MODULE_LIMIT];
  AirJvmGlobalCapture data[JVM_MODULE_LIMIT];
  const char *error;
} AirJvmModuleCapture;

static _Thread_local AirJvmModuleCapture air_jvm_module;

static int air_jvm_module_wants(CCmpCtrl *cc, const char *name) {
  const AirJvmModuleCapture *m = &air_jvm_module;
  if (!m->table || m->table != (void *)(uintptr_t)cc->backend_user_data5 || m->error)
    return 0;
  for (size_t i = 0; i < m->nmethods; ++i)
    if (!strcmp(m->methods[i], name)) return 1;
  return 0;
}

static size_t air_jvm_split(char *list, const char **names, int unique, int *ok) {
  size_t n = 0;
  if (!list || !*list) return 0;
  for (char *name = list;;) {
    char *end = strchr(name, ',');
    if (end) *end = 0;
    if (!*name || n == JVM_MODULE_LIMIT) { *ok = 0; break; }
    if (unique)
      for (size_t i = 0; i < n; ++i)
        if (!strcmp(names[i], name)) { *ok = 0; return n; }
    names[n++] = name;
    if (!end) break;
    name = end + 1;
  }
  return n;
}

static int air_jvm_named(const char *name, const char *const *names, size_t count) {
  if (name)
    for (size_t i = 0; i < count; ++i)
      if (!strcmp(name, names[i])) return (int)i;
  return -1;
}

static const char *air_jvm_resolve_initializers(AirJvmModuleCapture *m, const char *csv) {
  if (!csv || !*csv) return NULL;
  char *list = strdup(csv);
  if (!list) return "cannot allocate JVM module initializer list";
  const char *names[JVM_MODULE_LIMIT];
  const char *why = NULL;
  int ok = 1;
  size_t n = air_jvm_split(list, names, 0, &ok);
  if (!ok) why = "invalid JVM module initializer list";
  for (size_t i = 0; !why && i < n; ++i) {
    int method = air_jvm_named(names[i], m->methods, m->nmethods);
    if (method < 0) why = "JVM module initializer must be a selected HolyC method";
    else m->initializers[m->ninitializers++] = (unsigned)method;
  }
  free(list);
  return why;
}

static const char *air_jvm_resolve_managed(AirJvmModuleCapture *m, const char *csv) {
  if (!csv || !*csv) return NULL;
  char *list = strdup(csv);
  if (!list) return "cannot allocate JVM managed-call method list";
  const char *names[JVM_MODULE_LIMIT];
  int ok = 1;
  size_t n = air_jvm_split(list, names, 1, &ok);
  for (size_t i = 0; ok && i < n; ++i) {
    int index = air_jvm_named(names[i], m->methods, m->nmethods);
    if (index < 0) ok = 0;
    else m->managed_indirect[index] = 1;
  }
  free(list);
  return ok ? NULL : "managed indirect calls require distinct selected JVM methods";
}

static const char *air_jvm_read_imports(AirJvmModuleCapture *m, const char *csv, int data) {
  if (!csv || !*csv) return NULL;
  char **list = data == 2 ? &m->code_address_list : data ? &m->data_import_list : &m->import_list;
  *list = strdup(csv);
  if (!*list) return "cannot allocate JVM module import list";
  const char *entries[JVM_MODULE_LIMIT];
  int ok = 1;
  size_t count = air_jvm_split(*list, entries, 0, &ok);
  if (!ok || count > JVM_MODULE_LIMIT - m->nimports) return "invalid JVM module import list";
  for (size_t i = 0; i < count; ++i) {
    char *name = (char *)entries[i];
    char *owner = strchr(name, '=');
    if (!owner || owner == name) return "expected HolyCName=package/Owner.method:descriptor";
    *owner++ = 0;
    char *desc = strchr(owner, ':');
    if (!desc || !desc[1]) return "expected HolyCName=package/Owner.method:descriptor";
    *desc++ = 0;
    char *method = strrchr(owner, '.');
    if (!method || method == owner || !method[1])
      return "expected HolyCName=package/Owner.method:descriptor";
    *method++ = 0;
    if (air_jvm_named(name, m->import_names, m->nimports) >= 0)
      return "duplicate JVM import mapping";
    int selected = air_jvm_named(name, m->methods, m->nmethods);
    if (data == 2 && selected < 0)
      return "JVM code-address provider needs a selected HolyC method";
    if (data != 2 && selected >= 0)
      return "JVM import cannot replace a selected HolyC method";
    if (data == 1 && air_jvm_named(name, m->globals, m->nglobals) >= 0)
      return "JVM data import cannot replace a selected HolyC global";
    uint64_t borrow = 0;
    char *suffix = strchr(desc, '@');
    if (suffix) {
      if (data || !suffix[1]) return "only function imports can borrow a JVM frame";
      *suffix++ = 0;
      for (const char *x = suffix; *x; ++x) {
        unsigned digit = *x >= '0' && *x <= '9' ? (unsigned)(*x-'0') :
                         *x >= 'a' && *x <= 'f' ? (unsigned)(*x-'a'+10) : 16;
        if (digit > 15 || borrow > UINT64_MAX >> 4) return "invalid JVM frame borrow mask";
        borrow = (borrow << 4) | digit;
      }
      if (!borrow) return "empty JVM frame borrow mask";
    }
    if (data && strcmp(desc, "()J")) return "JVM address provider must have descriptor ()J";
    m->import_names[m->nimports] = name;
    m->data_import[m->nimports] = data;
    m->imports[m->nimports++] = (AirJvmImport){owner, method, desc, borrow};
  }
  return NULL;
}

static void air_jvm_drop_body(AirJvmCapture *c) {
  free(c->exceptions);
  free(c->managed_calls);
  free(c->f.v); free(c->f.block); free(c->f.vars);
  free(c->f.switches); free(c->f.switch_cases);
  free(c->f.calls); free(c->f.call_args); free(c->f.param_f64);
  free(c->calls); free(c->globals); free(c->addresses); free(c->blobs);
}

static void air_jvm_module_drop(void) {
  AirJvmModuleCapture *m = &air_jvm_module;
  for (size_t i = 0; i < m->nmethods; ++i) {
    AirJvmCapture *c = &m->body[i];
    air_jvm_drop_body(c);
  }
  for (size_t i = 0; i < m->nblobs; ++i) free((void *)m->blobs[i].bytes);
  free(m->blobs);
  free(m->method_list);
  free(m->global_list);
  free(m->import_list);
  free(m->data_import_list);
  free(m->code_address_list);
  *m = (AirJvmModuleCapture){0};
}

static void *air_jvm_copy_array(const void *src, size_t n, size_t elem) {
  if (!n) return NULL;
  if (!src || n > SIZE_MAX / elem) return NULL;
  void *dest = malloc(n * elem);
  if (dest) memcpy(dest, src, n * elem);
  return dest;
}

static int air_jvm_capture_blob(AirJvmModuleCapture *m, const DataItem *d, unsigned *index) {
  if (!d->len || d->align > UINT_MAX || m->nblobs == UINT_MAX) return 0;
  if (m->nblobs == m->blobcap) {
    if (m->blobcap > SIZE_MAX / 2 / sizeof *m->blobs) return 0;
    size_t cap = m->blobcap ? m->blobcap * 2 : 8;
    AirJvmBlob *blobs = realloc(m->blobs, cap * sizeof *blobs);
    if (!blobs) return 0;
    m->blobs = blobs;
    m->blobcap = cap;
  }
  const uint8_t *bytes = air_jvm_copy_array(d->bytes, d->len, 1);
  if (!bytes) return 0;
  *index = (unsigned)m->nblobs;
  m->blobs[m->nblobs++] = (AirJvmBlob){.bytes=bytes, .size=d->len, .alignment=(unsigned)d->align};
  return 1;
}

static int air_jvm_clone_function(AirFunction *f, const AirFunction *source) {
  // Reject unsupported raw asm before copying any pointer into native storage.
  // JVM HCRT image bodies contain reserved negative short_data_idx pseudo calls
  // (variadic argv packing) that the class emitter consumes, so validate them
  // with air_valid_jvm_image() rather than native air_valid().
  if (source->nasms || !air_valid_jvm_image(source)) return 0;
  *f = *source;
#define CLONE_ARRAY(field, count, cap) \
  f->field = air_jvm_copy_array(source->field, source->count, sizeof *f->field); \
  f->cap = f->count;
  CLONE_ARRAY(v, nv, vcap)
  CLONE_ARRAY(block, nb, bcap)
  CLONE_ARRAY(switches, nswitches, switchcap)
  CLONE_ARRAY(switch_cases, nswitch_cases, switch_casecap)
  CLONE_ARRAY(vars, nvars, varcap)
  CLONE_ARRAY(calls, ncalls, callcap)
  CLONE_ARRAY(call_args, ncall_args, call_argcap)
  CLONE_ARRAY(param_f64, argc, param_cap)
#undef CLONE_ARRAY
  f->asms = NULL;
  f->asmcap = 0;
  return (!(f->nv && !f->v) && !(f->nb && !f->block) &&
          !(f->nswitches && !f->switches) && !(f->nswitch_cases && !f->switch_cases) &&
          !(f->nvars && !f->vars) && !(f->ncalls && !f->calls) &&
          !(f->ncall_args && !f->call_args) && !(f->argc && !f->param_f64));
}

static int air_jvm_bucket_has(const HcCHashTable *table, const HcCHash *symbol) {
  uint64_t idx = HcHashMix(HcHashStr(symbol->str)) & (uint64_t)table->mask;
  for (const HcCHash *h = table->body[idx]; h; h = h->next)
    if (h == symbol) return 1;
  return 0;
}

static const HcCHash *air_jvm_lookup_local(const HcCHashTable *table,
                                         const char *name, uint32_t kind) {
  uint64_t idx = HcHashMix(HcHashStr((const uint8_t *)name)) & (uint64_t)table->mask;
  for (const HcCHash *h = table->body[idx]; h; h = h->next)
    if ((h->type & kind) && !strcmp((const char *)h->str, name)) return h;
  return NULL;
}

static const HcCHashFun *air_jvm_import_decl(const HcCHash *h) {
  if (!h || !(h->type & HC_HTT_FUN) || (h->type & HC_HTF_RESOLVE)) return NULL;
  const HcCHashFun *fun = (const HcCHashFun *)h;
  if (!(h->type & HC_HTF_IMPORT) && !(fun->base.flags & HC_CF_EXTERN)) return NULL;
  return fun;
}

static int air_jvm_data_import_decl(const HcCHash *h) {
  if (!h || !(h->type & HC_HTT_GLBL_VAR) || (h->type & HC_HTF_RESOLVE)) return 0;
  const HcCHashGlblVar *g = (const HcCHashGlblVar *)h;
  return !(g->flags & HC_GVF_ALIAS) && (g->flags & (HC_GVF_EXTERN | HC_GVF_IMPORT));
}

static char air_jvm_import_abi(int64_t raw, int unsafe_memory) {
  if (raw == RT_U0) return 'V';
  if (raw == RT_F64) return 'D';
  if ((raw >= RT_I8i && raw <= RT_U64i) || (unsafe_memory && raw == RT_PTR)) return 'J';
  return 0;
}

// AIR parses and validates JVM descriptors and call records. The additional
// declaration check guards distinctions lost in AIR, such as a void result vs
// an ignored integer result, and requires --unsafe for native pointer types.
static int air_jvm_import_signature(const HcCHashFun *fun, const char *descriptor,
                                    int unsafe_memory) {
  int variadic = !!(fun->base.flags & (1U<<14)); // Ff_DOT_DOT_DOT
  if (fun->base.flags & 0x3f00 || (variadic && !unsafe_memory)) return 0;
  unsigned argc = fun->arg_cnt;
  size_t end = argc + 1 + (variadic ? 2 : 0);
  if (argc > 127 || strlen(descriptor) != end + 2 || descriptor[0] != '(' ||
      descriptor[end] != ')' || (variadic && strncmp(descriptor+argc+1, "[J", 2))) return 0;
  const HcCMemberLst *member = fun->base.member_lst_and_root;
  for (unsigned i = 0; i < argc; ++i, member = member->next) {
    if (!member) return 0;
    int64_t raw = (member->flags & HC_MLF_FUN)
        ? RT_PTR : air_jvm_holyc_raw(member->member_class);
    char type = air_jvm_import_abi(raw, unsafe_memory);
    if (!type || type == 'V' || type != descriptor[i+1]) return 0;
  }
  char ret = air_jvm_import_abi(air_jvm_holyc_raw(fun->return_class), unsafe_memory);
  return ret && ret == descriptor[end+1];
}

typedef struct {
  int method, global, address;
  int reloc_slot;
  unsigned blob;
  int64_t addend;
  const HcCHash *import_symbol;
} AirJvmRef;

static AirJvmRef air_jvm_data_ref(const AirJvmModuleCapture *m, const DataItem *d) {
  AirJvmRef ref = {.method=-1, .global=-1, .address=-1, .blob=UINT_MAX};
  if (!d->misc || (d->kind != DK_SHORT && d->kind != DK_RELOC)) return ref;
  const HcCHash *h = (const HcCHash *)(uintptr_t)CL_MiscHi(d->misc);
  if (!h || !h->str || !air_jvm_bucket_has(m->table, h))
    return ref;
  if (d->kind == DK_RELOC && (d->misc->flags & CMF_STATIC)) return ref;
  ref.reloc_slot = d->kind == DK_RELOC;
  ref.addend = ref.reloc_slot ? CL_RelocAddend(d->misc) : CL_MiscLo(d->misc);
  const char *name = (const char *)h->str;
  int imported = air_jvm_named(name, m->import_names, m->nimports);
  if (h->type & HC_HTT_FUN) {
    if (ref.addend) return ref;
    if (!(h->type & HC_HTF_IMPORT))
      ref.method = air_jvm_named(name, m->methods, m->nmethods);
    if (ref.method >= 0 && imported >= 0 && m->data_import[imported] == 2) {
      ref.address = imported;
      ref.import_symbol = h;
    } else if (ref.method < 0 && imported >= 0 && !m->data_import[imported] && air_jvm_import_decl(h)) {
      ref.method = (int)m->nmethods + imported;
      ref.import_symbol = h;
    }
  } else if (h->type & HC_HTT_GLBL_VAR) {
    if (m->image_address) {
      ref.address = m->image_address(h);
      ref.import_symbol = h;
      return ref;
    }
    if (!ref.addend && !(h->type & HC_HTF_IMPORT))
      ref.global = air_jvm_named(name, m->globals, m->nglobals);
    if (ref.global < 0 && imported >= 0 && m->data_import[imported] == 1 && air_jvm_data_import_decl(h)) {
      ref.address = imported;
      ref.import_symbol = h;
    }
  }
  return ref;
}

static int air_jvm_record_import(AirJvmModuleCapture *m, unsigned index,
                                 const HcCHash *symbol) {
  if (m->image_address && symbol && (symbol->type & HC_HTT_GLBL_VAR))
    return m->image_address(symbol) == (int)index;
  if (index >= m->nimports || !symbol || (m->import_symbols[index] && m->import_symbols[index] != symbol)) return 0;
  m->import_symbols[index] = symbol;
  return 1;
}

static void air_jvm_uses(const AirFunction *f, unsigned *uses) {
  for (unsigned i = 0; i < f->nv; ++i) {
    const AirValue *v = &f->v[i];
    if (v->op == AIR_CALL) {
      const AirCall *call = &f->calls[v->aux];
      if (!call->is_short) ++uses[v->a];
      for (unsigned j = 0; j < call->nargs; ++j)
        ++uses[f->call_args[call->arg_start + j].val];
      if (call->has_vargc_val) ++uses[call->vargc_val];
    } else {
      int n = air_arity(v->op);
      if (n >= 1) ++uses[v->a];
      if (n >= 2) ++uses[v->b];
      if (n == 3) ++uses[v->c];
    }
  }
  for (unsigned i = 0; i < f->nb; ++i)
    if (air_exit_has_value(f->block[i].exit)) ++uses[f->block[i].result];
}

static int air_jvm_module_bind(AirJvmCapture *c, const DataItem *data, unsigned ndata, int allow_managed) {
  AirJvmModuleCapture *m = &air_jvm_module;
  AirFunction *f = &c->f;
  AirJvmRef *refs = calloc(ndata ? ndata : 1, sizeof *refs);
  unsigned *uses = calloc(f->nv ? f->nv : 1, sizeof *uses);
  c->calls = calloc(f->nv ? f->nv : 1, sizeof *c->calls);
  c->globals = calloc(f->nv ? f->nv : 1, sizeof *c->globals);
  int needs_addresses = m->image_address || m->data_import_list || m->code_address_list;
  if (needs_addresses) c->addresses = calloc(f->nv ? f->nv : 1, sizeof *c->addresses);
  if (!refs || !uses || !c->calls || !c->globals || (needs_addresses && !c->addresses))
    goto failed;
  for (unsigned i = 0; i < ndata; ++i) refs[i] = air_jvm_data_ref(m, &data[i]);
  air_jvm_uses(f, uses);

  // The host AOT representation loads an address out of a relocation
  // slot. The module binding needs the symbol itself, not this native
  // indirection. Rewrite only a plain word load from a proven symbol slot.
  for (unsigned i = 0; i < f->nv; ++i) {
    AirValue *v = &f->v[i];
    if (v->op != AIR_LOAD || (v->aux & ~16) != 8) continue;
    const AirValue *p = &f->v[v->a];
    if (p->op != AIR_DATA_ADDR || p->imm || (unsigned)p->aux >= ndata) continue;
    AirJvmRef ref = refs[p->aux];
    if (!ref.reloc_slot || (ref.global < 0 && ref.method < 0 && ref.address < 0)) continue;
    --uses[v->a];
    if (ref.address >= 0 && uses[i]) {
      // The provider returns the symbol address, not the native relocation
      // cell. Preserve the addend that the loader applied to that cell.
      if (!air_jvm_record_import(m, (unsigned)ref.address, ref.import_symbol)) goto failed;
      c->addresses[c->naddresses++] = (AirJvmBinding){i, (unsigned)ref.address};
      // Keep zero-addend resolved values distinct from original cell
      // addresses so a subsequent load of the object is never rewritten.
      *v = (AirValue){.op=ref.addend ? AIR_DATA_ADDR : AIR_SHORT_ADDR,
                     .type=AIR_I64, .aux=p->aux, .line=v->line, .imm=ref.addend};
    } else {
      *v = (AirValue){.op=AIR_SHORT_ADDR, .type=AIR_I64, .aux=p->aux, .line=v->line};
    }
  }
  for (unsigned i = 0; i < f->nv; ++i) {
    AirValue *v = &f->v[i];
    if (v->op == AIR_CALL) {
      const AirCall *call = &f->calls[v->aux];
      unsigned idx = (unsigned)call->short_data_idx;
      if (!call->is_short) {
        const AirValue *p = &f->v[v->a];
        idx = p->op == AIR_SHORT_ADDR && !p->imm ? (unsigned)p->aux : ndata;
      }
      if (idx < ndata && refs[idx].method >= 0) {
        unsigned target = (unsigned)refs[idx].method;
        if (target >= m->nmethods &&
            !air_jvm_record_import(m, target - (unsigned)m->nmethods, refs[idx].import_symbol))
          goto failed;
        c->calls[c->ncalls++] = (AirJvmBinding){i, target};
      } else if (allow_managed && !call->is_short &&
                 f->v[v->a].op != AIR_SHORT_ADDR && f->v[v->a].op != AIR_DATA_ADDR) {
        if (!c->managed_calls) {
          c->managed_calls = calloc(f->nv, sizeof *c->managed_calls);
          if (!c->managed_calls) goto failed;
        }
        c->managed_calls[c->nmanaged_calls++] = i;
      }
    } else if (v->op == AIR_SHORT_ADDR || v->op == AIR_DATA_ADDR) {
      // Short calls include a dead address node; the actual edge is in
      // the call record. Unused native relocation slots are likewise dead.
      if (!uses[i]) {
        v->op = AIR_NOP;
      } else if (v->op == AIR_DATA_ADDR && (unsigned)v->aux < ndata &&
                 data[v->aux].kind == DK_BYTES && data[v->aux].misc &&
                 data[v->aux].misc->type == CMT_STRING) {
        // This is the frontend's exact literal, not a native statics/asm
        // buffer. Share only repeated references to the same data item.
        if (!c->blobs) {
          c->blobs = calloc(f->nv, sizeof *c->blobs);
          if (!c->blobs) goto failed;
        }
        unsigned *blob = &refs[v->aux].blob;
        if (*blob == UINT_MAX && !air_jvm_capture_blob(m, &data[v->aux], blob)) goto failed;
        c->blobs[c->nblobs++] = (AirJvmBinding){i, *blob};
      } else if (v->op == AIR_SHORT_ADDR && !v->imm &&
                 (unsigned)v->aux < ndata && refs[v->aux].global >= 0) {
        c->globals[c->nglobals++] = (AirJvmBinding){i, (unsigned)refs[v->aux].global};
      } else if (v->op == AIR_SHORT_ADDR && !v->imm &&
                 (unsigned)v->aux < ndata && !refs[v->aux].reloc_slot &&
                 refs[v->aux].address >= 0) {
        AirJvmRef ref = refs[v->aux];
        if (!air_jvm_record_import(m, (unsigned)ref.address, ref.import_symbol)) goto failed;
        c->addresses[c->naddresses++] = (AirJvmBinding){i, (unsigned)ref.address};
        v->op = AIR_DATA_ADDR;
        v->imm = ref.addend;
      }
    }
  }
  free(refs); free(uses);
  return 1;
failed:
  free(refs); free(uses);
  return 0;
}

/* A native HolyC function delivers F64 as integer bits; a linked JVM
 * method delivers D. Adapt only a verified F64 declaration and the lowering's
 * immediately following single-use raw-bits conversion, in the cloned AIR.
 * Never reinterpret calls through unknown addresses or relax AIR validation. */
static const char *air_jvm_link_f64(AirJvmModuleCapture *m, AirJvmCapture *c) {
  unsigned *uses = NULL;
  AirFunction *f = &c->f;
  for (size_t i = 0; i < c->ncalls; ++i) {
    unsigned id = c->calls[i].value, target = c->calls[i].index;
    int wants_double;
    if (target < m->nmethods) {
      const HcCHashFun *fun = m->body[target].symbol;
      wants_double = fun && air_jvm_holyc_raw(fun->return_class) == RT_F64;
    } else {
      const char *desc = m->imports[target - m->nmethods].descriptor;
      wants_double = desc[strlen(desc) - 1] == 'D';
    }
    if (!wants_double || f->v[id].type != AIR_I64 || id + 1 >= f->nv) continue;
    AirValue *next = &f->v[id + 1];
    if (next->op != AIR_BITCAST_I2F || next->type != AIR_F64 || next->a != id) continue;
    if (!uses) {
      uses = calloc(f->nv, sizeof *uses);
      if (!uses) return "cannot check JVM F64 call uses";
      air_jvm_uses(f, uses);
    }
    if (uses[id] != 1) continue;
    f->calls[f->v[id].aux].ret_f64 = 1;
    f->v[id].type = AIR_F64;
    next->op = AIR_COPY;
  }
  free(uses);
  return NULL;
}

static void air_jvm_module_capture(const AirJvmRequest *req, CCmpCtrl *cc,
                                   const CLFuncInfo *info, const AirFunction *f,
                                   const DataItem *data, unsigned ndata) {
  AirJvmModuleCapture *m = &air_jvm_module;
  if (m->error) return;
  const HcCHashFun *fun = (const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
  int idx = air_jvm_named((const char *)fun->base.base.base.str, m->methods, m->nmethods);
  if (idx < 0) return;
  AirJvmCapture *c = &m->body[idx];
  m->error = air_jvm_check_holyc(req, fun, info, f);
  if (!m->error && c->symbol) m->error = "duplicate HolyC method body";
  if (!m->error && !air_jvm_clone_function(&c->f, f)) m->error = "cannot capture AIR body";
  if (!m->error && !air_jvm_module_bind(c, data, ndata, m->managed_indirect[idx])) m->error = "cannot bind HolyC AIR symbols";
  if (m->error)
    fprintf(stderr, "air-jvm: %s rejected: %s\n", m->methods[idx], m->error);
  else
    c->symbol = fun;
}

static void air_jvm_module_global(void *table, void *symbol, int64_t event,
                                  uint64_t bits) {
  AirJvmModuleCapture *m = &air_jvm_module;
  if (m->table != table || m->error || event >= JVM_GLOBAL_ELEMENT) return;
  if (event == JVM_MODULE_TOP_LEVEL) {
    m->error = "executable top-level HolyC statements are not module declarations";
    return;
  }
  if (!symbol) return;
  const HcCHash *h = symbol;
  int idx = air_jvm_named((const char *)h->str, m->globals, m->nglobals);
  if (idx < 0) return;
  AirJvmGlobalCapture *g = &m->data[idx];
  // Src/KernelA.HH's JVM_GLOBAL_* events, sent by the actual parser.
  if (event == JVM_GLOBAL_CONSTANT) {
    if (g->symbol == h && g->event == JVM_GLOBAL_INITIALIZER) { g->initial = bits; g->constant = 1; }
  } else if (g->symbol) {
    m->error = "duplicate HolyC global definition";
  } else {
    g->symbol = h;
    g->event = (int)event;
  }
}

/* Automatic scalar exports may have compiler-generated local spills. The
 * full memory mode cannot be used for them: integer arguments must not
 * become pointers. Only loads/stores proven rooted at the private frame go
 * through to AIR, which checks their bounds and escape constraints. */
static const char *air_jvm_local_frame_only(const AirJvmMethod *method) {
  const AirFunction *f = method->function;
  if (method->nglobals || method->naddresses || method->nblobs || method->nmanaged_calls)
    return "private-frame JVM export cannot use external data or indirect calls";
  unsigned char *local = calloc(f->nv ? f->nv : 1, 1);
  if (!local) return "cannot check JVM private frame operands";
  const char *why = NULL;
  for (unsigned i = 0; i < f->nv && !why; ++i) {
    const AirValue *v = f->v + i;
    switch (v->op) {
    case AIR_FRAME_ADDR: local[i] = 1; break;
    case AIR_COPY: local[i] = v->a < i && local[v->a]; break;
    case AIR_ADD:
      local[i] = v->a < i && v->b < i && (local[v->a] != local[v->b]);
      break;
    case AIR_SUB:
      local[i] = v->a < i && v->b < i && local[v->a] && !local[v->b];
      break;
    case AIR_SELECT:
      local[i] = v->b < i && v->c < i && local[v->b] && local[v->c];
      break;
    case AIR_LOAD: case AIR_STORE:
      if (v->a >= i || !local[v->a]) why = "JVM memory access is not rooted in a private frame";
      break;
    case AIR_MEMCPY_SMALL: case AIR_MEMSET_SMALL: case AIR_MEMCMP_SMALL:
    case AIR_V128_BIN_MEM: case AIR_V128_LOAD: case AIR_V128_STORE:
    case AIR_V128_SPLAT_RR: case AIR_V128_LANE_RR: case AIR_V256_FMADD_RR:
    case AIR_VEC_CMP_MASK:
    case AIR_SVEC_VL: case AIR_SVEC_SETVL: case AIR_SVEC_LOAD: case AIR_SVEC_STORE:
    case AIR_SVEC_SPLAT: case AIR_SVEC_LANE: case AIR_SVEC_FMADD:
    case AIR_SVEC_CMP_MASK: case AIR_SVEC_REDUCE: case AIR_SVEC_EXTRACT:
    case AIR_SEG_LOAD: case AIR_BITOP:
      why = "operation is outside the private-frame JVM subset";
      break;
    default: break;
    }
  }
  free(local);
  return why;
}

static int64_t air_jvm_module_scope(void *table, int64_t op) {
  AirJvmModuleCapture *m = &air_jvm_module;
  const AirJvmRequest *req = air_jvm_config();
  if (op == 0) {
    if (!req->module_methods || !req->class_name || !req->output || !table || m->table)
      return 0;
    int ok = 1;
    m->table = table;
    m->method_list = strdup(req->module_methods);
    m->global_list = strdup(req->module_globals ? req->module_globals : "");
    m->nmethods = air_jvm_split(m->method_list, m->methods, 1, &ok);
    m->nglobals = air_jvm_split(m->global_list, m->globals, 1, &ok);
    if (!ok || !m->nmethods || !m->global_list) m->error = "invalid JVM module symbol lists";
    else {
      m->error = air_jvm_resolve_initializers(m, req->module_initializers);
      if (!m->error) m->error = air_jvm_resolve_managed(m, req->managed_indirect);
      if (!m->error) m->error = air_jvm_read_imports(m, req->module_imports, 0);
      if (!m->error && req->module_data_imports && *req->module_data_imports) {
        if (!req->unsafe_memory) m->error = "JVM data import requires --unsafe";
        else m->error = air_jvm_read_imports(m, req->module_data_imports, 1);
      }
      if (!m->error && req->module_code_addresses && *req->module_code_addresses) {
        if (!req->unsafe_memory) m->error = "JVM code-address provider requires --unsafe";
        else m->error = air_jvm_read_imports(m, req->module_code_addresses, 2);
      }
    }
    return 1;
  }
  if (m->table != table) return 1;
  int ok = 1;
  if (op == 1) {
    AirJvmMethod methods[JVM_MODULE_LIMIT] = {{0}};
    AirJvmGlobal globals[JVM_MODULE_LIMIT] = {{0}};
    AirMachineCode code = {0};
    AirCompileError diagnostic = {0};
    const char *why = m->error, *symbol = NULL;
    for (size_t i = 0; !why && i < m->nmethods; ++i) {
      AirJvmCapture *c = &m->body[i];
      if (!c->symbol ||
          air_jvm_lookup_local(m->table, m->methods[i], HC_HTT_FUN) != &c->symbol->base.base.base) {
        symbol = m->methods[i]; why = "missing or rebound HolyC method";
      } else {
        methods[i] = (AirJvmMethod){.name = m->methods[i], .function = &c->f,
                                   .calls = c->calls, .ncalls = c->ncalls,
                                   .globals = c->globals, .nglobals = c->nglobals,
                                   .addresses = c->addresses, .naddresses = c->naddresses,
                                   .blobs = c->blobs, .nblobs = c->nblobs,
                                   .managed_calls = c->managed_calls, .nmanaged_calls = c->nmanaged_calls,
                                   .returns_void = air_jvm_holyc_raw(c->symbol->return_class) == RT_U0};
      }
    }
    for (size_t i = 0; !why && i < m->nglobals; ++i) {
      AirJvmGlobalCapture *g = &m->data[i];
      symbol = m->globals[i];
      if (!g->symbol || air_jvm_lookup_local(m->table, symbol, HC_HTT_GLBL_VAR) != g->symbol)
        why = "missing or rebound HolyC global";
      else if (g->event != JVM_GLOBAL_ZERO && g->event != JVM_GLOBAL_INITIALIZER)
        why = "expected an I64 or U64 module global";
      else if (g->event == JVM_GLOBAL_INITIALIZER && !g->constant)
        why = "HolyC global initializer is not a folded integer constant";
      else
        globals[i] = (AirJvmGlobal){symbol, g->initial};
    }
    for (size_t i = 0; !why && i < m->nimports; ++i) {
      symbol = m->import_names[i];
      uint32_t kind = m->data_import[i] == 1 ? HC_HTT_GLBL_VAR : HC_HTT_FUN;
      const HcCHash *h = air_jvm_lookup_local(m->table, symbol, kind);
      int rebound = m->import_symbols[i] && h != m->import_symbols[i];
      if (m->data_import[i] == 2) {
        int method = air_jvm_named(symbol, m->methods, m->nmethods);
        if (rebound || method < 0 || !m->body[method].symbol ||
            h != &m->body[method].symbol->base.base.base)
          why = "JVM code-address provider requires an unrebound selected HolyC body";
      } else if (m->data_import[i] == 1) {
        if (rebound || !air_jvm_data_import_decl(h))
          why = "JVM data mapping requires an unrebound HolyC extern or import global";
      } else {
        const HcCHashFun *fun = air_jvm_import_decl(h);
        if (rebound || !fun)
          why = "JVM mapping requires an unrebound HolyC extern or import function";
        else if (!air_jvm_import_signature(fun, m->imports[i].descriptor, req->unsafe_memory))
          why = "JVM import signature disagrees with the HolyC declaration";
      }
    }
    if (!why) symbol = NULL;
    for (size_t i=0; !why && i<m->nmethods; ++i)
      why = air_jvm_link_f64(m, &m->body[i]);
    if (!why && req->frame_only && (m->nglobals || m->nblobs))
      why = "private-frame JVM export cannot have module data";
    for (size_t i = 0; !why && req->frame_only && i < m->nmethods; ++i)
      why = air_jvm_local_frame_only(&methods[i]);
    if (!why && req->checked_memory && (m->nglobals || m->nblobs || m->ninitializers))
      why = "checked JVM export cannot have module data or initializers";
    for (size_t i = 0; !why && req->checked_memory && i < m->nimports; ++i)
      if (strcmp(m->imports[i].class_name, "java/lang/Math"))
        why = "checked JVM export requires pure scalar Math imports";
    if (!why && req->checked_memory &&
        !air_compile_jvm_module_checked(req->class_name, methods, m->nmethods,
                                       m->imports, m->nimports, "aiwnios/runtime/LiveDataMemory$Checked",
                                       &code, &diagnostic))
      why = diagnostic.message ? diagnostic.message : "checked module classfile generation failed";
    if (!why && !req->checked_memory && !air_compile_jvm_module_with_data(req->class_name, methods, m->nmethods,
                                                 globals, m->nglobals, m->initializers, m->ninitializers,
                                                 m->imports, m->nimports, m->blobs, m->nblobs,
                                                 req->unsafe_memory, &code, &diagnostic))
      why = diagnostic.message ? diagnostic.message : "module classfile generation failed";
    if (!why) why = air_jvm_write(req->output, &code);
    if (why) {
      fprintf(stderr, "air-jvm: module%s%s rejected (line %u): %s\n",
              symbol ? " symbol " : "", symbol ? symbol : "", diagnostic.line, why);
      ok = 0;
    } else {
      fprintf(stderr, "air-jvm: exported %zu HolyC methods and %zu globals (%zu bytes)\n",
              m->nmethods, m->nglobals, code.size);
    }
    free(code.bytes);
  }
  air_jvm_module_drop();
  return ok;
}

#include "backend/jvm_image.inc"

static void air_jvm_install_bridge(void) {
  static _Thread_local int checked;
  if (checked) return;
  checked = 1;
  if (getenv("AIWN_AIR_JVM_IMAGE")) AiwnJvmRegisterBridge(air_jvm_image_scope, air_jvm_image_global);
  else if (air_jvm_config()->module_methods)
    AiwnJvmRegisterBridge(air_jvm_module_scope, air_jvm_module_global);
}
