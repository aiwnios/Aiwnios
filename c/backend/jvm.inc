/* Explicit, self-hosted HolyC AOT export. Ordinary Aiwnios's native output
 * is unchanged; the command wrapper publishes only the requested class. */
#include "air/jvm.h"
#include "backend/jvm_bridge.h"
#include "hc_ir_mirror.h"

typedef struct {
  const char *function, *class_name, *output;
  const char *module_methods, *module_globals, *module_initializers, *module_imports;
  const char *module_data_imports, *module_code_addresses, *managed_indirect;
  int unsafe_memory, frame_only, checked_memory, image;
} AirJvmRequest;

static _Thread_local AirJvmRequest air_jvm_embedded_request;
static int64_t air_jvm_module_scope(void *table, int64_t op);
static void air_jvm_module_global(void *table, void *symbol, int64_t event, uint64_t bits);

void AiwnJvmEmbeddedRequest(const char *methods, const char *class_name, const char *output,
                            int unsafe_memory) {
  air_jvm_embedded_request = (AirJvmRequest){.class_name=class_name, .output=output,
                                             .module_methods=methods, .unsafe_memory=unsafe_memory};
  if (methods) AiwnJvmRegisterBridge(air_jvm_module_scope, air_jvm_module_global);
}

static const AirJvmRequest *air_jvm_config(void) {
  if (air_jvm_embedded_request.module_methods) return &air_jvm_embedded_request;
  static _Thread_local int checked;
  static _Thread_local AirJvmRequest req;
  if (!checked) {
    checked = 1;
    req.function = getenv("AIWN_AIR_JVM_FUNCTION");
    req.class_name = getenv("AIWN_AIR_JVM_CLASS");
    req.output = getenv("AIWN_AIR_JVM_OUTPUT");
    req.module_methods = getenv("AIWN_AIR_JVM_MODULE_METHODS");
    req.module_globals = getenv("AIWN_AIR_JVM_MODULE_GLOBALS");
    req.module_initializers = getenv("AIWN_AIR_JVM_MODULE_INITIALIZERS");
    req.module_imports = getenv("AIWN_AIR_JVM_MODULE_IMPORTS");
    req.module_data_imports = getenv("AIWN_AIR_JVM_MODULE_DATA_IMPORTS");
    req.module_code_addresses = getenv("AIWN_AIR_JVM_MODULE_CODE_ADDRESSES");
    req.managed_indirect = getenv("AIWN_AIR_JVM_MANAGED_INDIRECT");
    req.checked_memory = aiwn_env_flag("AIWN_AIR_JVM_CHECKED", 1);
    req.frame_only = aiwn_env_flag("AIWN_AIR_JVM_FRAME_ONLY", 1);
    req.unsafe_memory = req.frame_only || aiwn_env_flag("AIWN_AIR_JVM_UNSAFE", 1);
  }
  return &req;
}

static int air_jvm_module_wants(CCmpCtrl *cc, const char *name);
static void air_jvm_module_capture(const AirJvmRequest *req, CCmpCtrl *cc,
                                   const CLFuncInfo *info, const AirFunction *f,
                                   const DataItem *data, unsigned ndata);

static const AirJvmRequest *air_jvm_request(CCmpCtrl *cc, const CLFuncInfo *info) {
  if (!info->is_aot || !cc->backend_user_data4)
    return NULL;
  const AirJvmRequest *req = air_jvm_config();
  const HcCHashFun *fun = (const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
  const char *name = (const char *)fun->base.base.base.str;
  if (!name || !req->class_name || !req->output) return NULL;
  if (req->module_methods) return air_jvm_module_wants(cc, name) ? req : NULL;
  return req->function && !strcmp(name, req->function) ? req : NULL;
}

static int64_t air_jvm_holyc_raw(const HcCHashClass *type) {
  if (!type) return RT_UNDEF;
  if (type->ptr_stars_cnt) return RT_PTR;
  int64_t size = type->size;
  for (int i = 0; type->fwd_class && i < 128; ++i) type = type->fwd_class;
  switch (type->raw_type) {
  case RT_U0: return !size ? RT_U0 : RT_UNDEF;
  case RT_I8i: case RT_U8i: return size == 1 ? type->raw_type : RT_UNDEF;
  case RT_I16i: case RT_U16i: return size == 2 ? type->raw_type : RT_UNDEF;
  case RT_I32i: case RT_U32i: return size == 4 ? type->raw_type : RT_UNDEF;
  case RT_I64i: case RT_U64i: case RT_F64:
    return size == 8 ? type->raw_type : RT_UNDEF;
  default: return RT_UNDEF;
  }
}

static int air_holyc_result(CCmpCtrl *cc) {
  const HcCHashFun *fun = (const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
  return (int)air_jvm_holyc_raw(fun->return_class);
}

// Check the external signature, not the function body's CIR opcodes. The
// usual CIR-to-AIR lowerer and JVM emitter decide which operations can run.
static const char *air_jvm_check_holyc(const AirJvmRequest *req,
                                      const HcCHashFun *fun,
                                      const CLFuncInfo *info, const AirFunction *f) {
  // Ff_INTERRUPT, Ff_HASERRCODE, Ff_ARGPOP, Ff_NOARGPOP, Ff_INTERNAL,
  // Ff__EXTERN, Ff_DOT_DOT_DOT (Src/KernelA.HH); Ff_RET1 is ordinary.
  int packed = !!(fun->base.flags & HC_F_DOT_DOT_DOT);
  if ((fun->base.flags & 0x3f00) || !!info->is_vargs != packed || !!f->is_vararg != packed ||
      (packed && (!req->image || !req->checked_memory || fun->arg_cnt > 14)) ||
      info->param_count != (int64_t)fun->arg_cnt + 2 * packed ||
      (uint64_t)info->param_count != f->argc)
    return "nonstandard HolyC calling convention";
  int64_t ret = air_jvm_holyc_raw(fun->return_class);
  if (req->checked_memory && (!req->module_methods || req->unsafe_memory))
    return "checked memory requires a standalone checked module";
  if ((!req->unsafe_memory || req->frame_only) && ret == RT_PTR && !req->image)
    return "returning a native pointer requires --unsafe";
  if ((ret != RT_U0 || !req->module_methods) && (ret < RT_I8i || ret > RT_F64))
    return "HolyC result does not have a supported JVM calling convention";
  if ((ret == RT_F64) != !!f->ret_f64)
    return "AIR return type disagrees with the HolyC declaration";

  const HcCMemberLst *member = fun->base.member_lst_and_root;
  for (unsigned i = 0; i < f->argc; ++i, member = member->next) {
    if (!member) return "could not identify the HolyC parameters";
    int64_t raw = (member->flags & HC_MLF_FUN)
        ? RT_PTR : air_jvm_holyc_raw(member->member_class);
    // PrsDotDotDot appends a hidden I64 argc, I64 *argv pair beyond
    // arg_cnt. Only the image path supplies scoped checked guest storage.
    if (i >= fun->arg_cnt) {
      int vector = i > fun->arg_cnt;
      const HcCHashClass *type = member->member_class;
      if (!(member->flags & HC_MLF_DOT_DOT_DOT) || !type ||
          type->ptr_stars_cnt != vector || air_jvm_holyc_raw(type-vector) != RT_I64i)
        return "invalid HolyC varargs tail";
    }
    if (req->checked_memory) {
      int64_t depth = member->member_class ? member->member_class->ptr_stars_cnt : 0;
      if (((member->flags & HC_MLF_FUN) && !req->image) || (raw == RT_PTR &&
          depth != 1 && !(depth == 2 && !strcmp(req->module_methods, "image"))))
        return "checked pointer parameters require a data indirection or an image cursor";
    }
    if ((!req->unsafe_memory || req->frame_only) && !req->checked_memory && raw == RT_PTR)
      return "native pointer parameters require --unsafe";
    if (raw < RT_I8i || raw > RT_F64 || (raw == RT_F64) != !!f->param_f64[i])
      return "AIR argument type disagrees with the HolyC declaration";
  }
  return NULL;
}

// Only publish an already-emitted classfile buffer, never encode one here.
static const char *air_jvm_write(const char *path, const AirMachineCode *code) {
  FILE *out = fopen(path, "wbx");
  if (!out) return "cannot create classfile";
  int ok = fwrite(code->bytes, 1, code->size, out) == code->size;
  if (fclose(out) || !ok) {
    remove(path);
    return "cannot write complete classfile";
  }
  return NULL;
}

static void air_jvm_export(const AirJvmRequest *req, CCmpCtrl *cc,
                           const CLFuncInfo *info, const AirFunction *f,
                           const DataItem *data, unsigned ndata) {
  if (req->module_methods) {
    air_jvm_module_capture(req, cc, info, f, data, ndata);
    return;
  }
  const HcCHashFun *fun = (const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
  AirMachineCode code = {0};
  AirCompileError diagnostic = {0};
  unsigned line = 0;
  const char *why = air_jvm_check_holyc(req, fun, info, f);
  if (!why) {
    int ok = req->unsafe_memory
        ? air_compile_jvm_unsafe(f, req->class_name, req->function, &code, &diagnostic)
        : air_compile_jvm(f, req->class_name, req->function, &code, &diagnostic);
    if (!ok) {
      why = diagnostic.message ? diagnostic.message : "classfile generation failed";
      line = diagnostic.line;
    }
  }
  if (!why) why = air_jvm_write(req->output, &code);
  if (why)
    fprintf(stderr, "air-jvm: %s rejected (line %u): %s\n", req->function, line, why);
  else
    fprintf(stderr, "air-jvm: %s exported (%zu bytes)\n", req->function, code.size);
  // JVM output owns only the bytes buffer; there is no native line table.
  free(code.bytes);
}

/* Capture ownership and HolyC relocation binding only. AIR owns everything
 * from the resolved bindings down, including the JVM class and method layout. */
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

#include "backend/aot_inline_bridge.h"
#include "air/block_cfg.h"
/* A second, opt-in sink for the existing Cmp -> typed CIR -> AIR pipeline.
 * No HCRT source text crosses this boundary. Retain AIR by value until the
 * compiler closes its AOT scope: forward declarations and cycles are legal.
 * Only resolved symbolic edges survive; native addresses never reach disk. */
/* Only generated by the image sink: real short relocation indices are
 * nonnegative. They are never exposed to the native linker or a caller. */
enum { JVM_IMAGE_LIMIT = 4096, JVM_BEGIN_ARGV = -1, JVM_END_ARGV = -2, JVM_REQUIRE_ARGV = -3 };
/* Private data indices follow all possible callback indices. They share
 * the checked data path, not the native-memory JVM blob ABI. */
enum { JVM_LITERAL_BASE = JVM_IMAGE_LIMIT + JVM_MODULE_LIMIT + 1 };
typedef struct {
  const HcCHashFun *fun;
  AirJvmCapture body;
  const char *why;
  const uint8_t *entry;
  int seen, checked, owns_result;
  int callbacks[16];
  unsigned argv_ops;
} AirJvmImageNode;
typedef struct {
  char name[80], descriptor[24];
  unsigned arity;
  int variadic;
} AirJvmCallback;
typedef struct {
  uint64_t bits;
  unsigned width;
} AirJvmImageElement;
typedef struct {
  AirJvmImageElement *v;
  size_t count, cap;
  uint64_t bytes;
} AirJvmImageInit;
typedef struct AirJvmRawNode AirJvmRawNode;
typedef struct {
  const char *dir;
  FILE *report, *symbols;
  AirJvmGlobalCapture *data;
  AirJvmImageInit *init;
  size_t ndata;
  unsigned ncallbacks;
  AirJvmCallback callbacks[JVM_MODULE_LIMIT+1];
  unsigned char available[JVM_IMAGE_LIMIT];
  unsigned char *literals;
  const HcCHashClass *records[JVM_IMAGE_LIMIT];
  unsigned char ambiguous[JVM_IMAGE_LIMIT];
  size_t nrecords;
  AirJvmImageNode *nodes;
  AirJvmRawNode *raw;
  size_t count;
  char *excludes;
  const char *excluded[JVM_MODULE_LIMIT];
  size_t nexcluded;
  int failed;
} AirJvmImage;
static _Thread_local AirJvmImage air_jvm_image;

static const char *air_jvm_image_ident(const char *name) {
  if (!name || !*name || (*name >= '0' && *name <= '9')) return NULL;
  for (size_t i = 0; name[i]; ++i) {
    char x = name[i];
    if (i >= 160 || !(x == '_' || (x >= 'A' && x <= 'Z') ||
        (x >= 'a' && x <= 'z') || (x >= '0' && x <= '9'))) return NULL;
  }
  return name;
}

static const char *air_jvm_image_name(const HcCHashFun *fun) {
  return air_jvm_image_ident((const char *)fun->base.base.base.str);
}

static const HcCHashClass *air_jvm_image_fwd(const HcCHashClass *type) {
  for (int i = 0; type && type->fwd_class && i < 128; ++i) type = type->fwd_class;
  return type && !type->fwd_class ? type : NULL;
}

static int air_jvm_image_address(const HcCHash *symbol) {
  AirJvmImage *img = &air_jvm_image;
  if (!air_jvm_image_ident((const char *)symbol->str)) return -1;
  for (size_t i = 0; i < img->ndata; ++i)
    if (img->data[i].symbol == symbol) return (int)i;
  if (img->ndata == JVM_IMAGE_LIMIT) { img->failed = 1; return -1; }
  int id = (int)img->ndata++;
  img->data[id] = (AirJvmGlobalCapture){.symbol=symbol, .event=-1};
  return id;
}

/* This callback observes Cmp's declarations, not the native data_addr.
 * The latter can point at a relocation slot or at uninitialized padding. */
static void air_jvm_image_global(void *table, void *symbol, int64_t event, uint64_t bits) {
  AirJvmImage *img = &air_jvm_image;
  if (table != air_jvm_module.table || img->failed || !symbol) return;
  int id = air_jvm_image_address(symbol);
  if (id < 0) return;
  AirJvmGlobalCapture *g = img->data + id;
  if (event >= JVM_GLOBAL_ELEMENT) {
    // Fold only complete, contiguous aggregate initializers. A missing
    // element may be a string relocation, pointer or executable thunk.
    // Never use a partial snapshot as if it were a zero-filled object.
    AirJvmImageInit *init = img->init + id;
    uint64_t offset = (uint64_t)(event-JVM_GLOBAL_ELEMENT) / 16;
    unsigned width = (unsigned)event & 15;
    if (g->event != JVM_GLOBAL_BAD_TYPE || offset != init->bytes ||
        (width != 1 && width != 2 && width != 4 && width != 8)) return;
    if (init->count == init->cap) {
      size_t cap = init->cap ? init->cap * 2 : 8;
      if (cap <= init->cap || cap > SIZE_MAX / sizeof *init->v) { img->failed = 1; return; }
      AirJvmImageElement *v = realloc(init->v,cap*sizeof *v);
      if (!v) { img->failed = 1; return; }
      init->cap = cap;
      init->v = v;
    }
    if (width < 8) bits &= (UINT64_C(1) << (8*width)) - 1;
    init->v[init->count++] = (AirJvmImageElement){bits,width};
    init->bytes += width;
  } else if (event == JVM_GLOBAL_CONSTANT) {
    if (g->event == JVM_GLOBAL_INITIALIZER || g->event == JVM_GLOBAL_TYPED_INIT) {
      g->constant = 1;
      g->initial = bits;
    }
  } else g->event = (int)event;
}

static int air_jvm_image_data_id(unsigned index) {
  AirJvmImage *img = &air_jvm_image;
  const HcCHashGlblVar *g = (const HcCHashGlblVar *)img->data[index].symbol;
  const HcCHash *h = air_jvm_lookup_local(air_jvm_module.table,
                                          (const char *)g->base.base.str, HC_HTT_GLBL_VAR);
  if (h == &g->base.base) return (int)index;
  /* Only a typed forward extern can become an alias of its definition. */
  const HcCHashGlblVar *resolved = (const HcCHashGlblVar *)h;
  if (!resolved || !(g->flags & HC_GVF_EXTERN) || g->var_class != resolved->var_class ||
      g->size != resolved->size || ((g->flags ^ resolved->flags) & (HC_GVF_FUN | HC_GVF_ARRAY)))
    return -1;
  for (size_t i = 0; i < img->ndata; ++i)
    if (img->data[i].symbol == h) return (int)i;
  return -1;
}

static const char *air_jvm_image_data_kind(const AirJvmGlobalCapture *d) {
  const HcCHashGlblVar *g = (const HcCHashGlblVar *)d->symbol;
  if (g->flags & (HC_GVF_ALIAS | HC_GVF_FUN)) return "unsupported";
  if (d->constant && g->size > 0 && g->size <= 8) return "bits";
  if (d->event == JVM_GLOBAL_ZERO || d->event == JVM_GLOBAL_TYPED_ZERO) return "zero";
  if (g->flags & (HC_GVF_IMPORT | HC_GVF_EXTERN) || d->event == JVM_GLOBAL_BAD_TYPE)
    return "external";
  return "unsupported";
}

static void air_jvm_image_seal_data(void) {
  AirJvmImage *img = &air_jvm_image;
  for (size_t i = 0; i < img->ndata; ++i) {
    AirJvmGlobalCapture *d = img->data + i;
    const HcCHashGlblVar *g = (const HcCHashGlblVar *)d->symbol;
    if (air_jvm_image_data_id((unsigned)i) != (int)i || !g->var_class || g->size <= 0 ||
        g->var_class->ptr_stars_cnt > 4 || (g->flags & HC_GVF_FUN)) continue;
    const HcCHashClass *base = g->var_class - g->var_class->ptr_stars_cnt;
    const HcCHashClass *raw = air_jvm_image_fwd(base);
    const char *type = air_jvm_image_ident((const char *)base->base.base.str);
    if (!raw || !type) continue;
    const char *name = (const char *)d->symbol->str;
    const AirJvmImageInit *init = img->init + i;
    const char *kind = air_jvm_image_data_kind(d);
    int complete = d->event == JVM_GLOBAL_BAD_TYPE && init->bytes == (uint64_t)g->size;
    if (complete) kind = "zero";
    uint64_t bits = d->initial;
    if (g->size < 8) bits &= (UINT64_C(1) << (8*g->size)) - 1;
    fprintf(img->symbols, "data\t%s\t%s\t%u\t%lld\t%lld\t%s\t%llu\n", name, type,
            (unsigned)g->var_class->ptr_stars_cnt, (long long)raw->raw_type,
            (long long)g->size, kind, (unsigned long long)bits);
    for (const HcCArrayDim *dim = g->dim.next; dim; dim = dim->next)
      fprintf(img->symbols, "dim\t%s\t%lld\t%lld\n", name,
              (long long)dim->cnt, (long long)dim->total_cnt);
    if (complete) {
      for (size_t j = 0, pos = 0; j < init->count; ++j) {
        AirJvmImageElement e = init->v[j];
        fprintf(img->symbols, "init\t%s\t%zu\t%u\t%llu\n", name,pos,e.width,
                (unsigned long long)e.bits);
        pos += e.width;
      }
    }
    if (strcmp(kind,"unsupported")) img->available[i] = 1;
  }
}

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
      const HcCHashClass *fwd = air_jvm_image_fwd(base);
      fprintf(img->symbols,"field\t%s\t%s\t%s\t%u\t%lld\t%lld\t%lld\t%lld\n",
              name,m->str,base->base.base.str,depth,(long long)m->offset,(long long)m->size,
              (long long)(fwd ? fwd->raw_type : RT_UNDEF),
              (long long)(m->dim.next ? m->dim.next->cnt : 0));
    }
  }
}


/* The real declaration also covers definitions with no separate header:
 * those can have a native export without a typed runtime HashFind entry. */
static int air_jvm_image_type(FILE *out, const HcCHashClass *type, const HcCMemberLst *arg) {
  type = air_jvm_image_fwd(type);
  if (!type || type->ptr_stars_cnt > 4) return 0;
  const HcCHashClass *base = type - type->ptr_stars_cnt;
  const char *name = air_jvm_image_ident((const char *)base->base.base.str);
  if (!name) return 0;
  if (!out) return 1;
  air_jvm_record_type(base);
  fprintf(out, "\t%s:%u:%lld", name, (unsigned)type->ptr_stars_cnt, (long long)base->raw_type);
  if (arg) {
    int has_default = (arg->flags & 1) != 0;
    fprintf(out, ":%u:%d:", (unsigned)arg->flags, has_default && !arg->dft_val);
    if (has_default && !(arg->flags & HC_MLF_FUN) && !type->ptr_stars_cnt &&
        ((type->raw_type >= RT_I8i && type->raw_type <= RT_U64i) || type->raw_type == RT_F64))
      fprintf(out, "%lld", (long long)arg->dft_val);
    else fputc('-', out);
  }
  return 1;
}

static int air_jvm_image_prototype(FILE *out, const char *tag, const HcCHashFun *fun) {
  if (out) fprintf(out, "%s\t%s\t%u\t%u\t%u\t1", tag, air_jvm_image_name(fun),
                   fun->base.base.base.type, (unsigned)fun->base.flags, fun->arg_cnt);
  if (!air_jvm_image_type(out, fun->return_class, NULL)) return 0;
  const HcCMemberLst *arg = fun->base.member_lst_and_root;
  for (unsigned i = 0; i < fun->arg_cnt; ++i, arg = arg->next)
    if (!arg || !air_jvm_image_type(out, arg->member_class, arg))
      return 0;
  if (out) fputc('\n', out);
  return 1;
}

static int air_jvm_image_abi(FILE *out, const HcCHashFun *fun) {
  return air_jvm_image_prototype(out,"abi",fun);
}

/* C runtime imports have no HolyC body to capture. Bind only the native
 * registration's own name and prototype, never an arbitrary Java method
 * with the same word descriptor. A memory import consumes existing checked
 * spans; it cannot grant a scope, allocate a result or retain a pointer. */
static const struct {
  const char *name, *descriptor, *abi[4];
} air_jvm_memory[] = {
#define AIWN_DESC_1 "(J)J"
#define AIWN_DESC_2 "(JJ)J"
#define AIWN_DESC_3 "(JJJ)J"
#define AIWN_MEMORY(name, arity, ...) {#name, AIWN_DESC_##arity, {__VA_ARGS__}},
#include "../guest_memory.inc"
#undef AIWN_MEMORY
#undef AIWN_DESC_1
#undef AIWN_DESC_2
#undef AIWN_DESC_3
};

static const char air_jvm_memory_owner[] = "aiwnios/runtime/LiveDataMemory$Checked$Memory";

static int air_jvm_image_memory_open(AirJvmImage *img, AirJvmModuleCapture *m) {
  for (size_t i = 0; i < sizeof air_jvm_memory / sizeof *air_jvm_memory; ++i) {
    const char *name = air_jvm_memory[i].name;
    if (air_jvm_named(name,img->excluded,img->nexcluded) < 0) continue;
    if (m->nimports == JVM_MODULE_LIMIT ||
        air_jvm_named(name,m->import_names,m->nimports) >= 0) return 0;
    m->import_names[m->nimports] = name;
    m->imports[m->nimports++] = (AirJvmImport){
      air_jvm_memory_owner,name,air_jvm_memory[i].descriptor,0
    };
  }
  return 1;
}

static int air_jvm_memory_type(const HcCHashClass *type, const char *expected) {
  type = air_jvm_image_fwd(type);
  if (!type || type->ptr_stars_cnt > 1 || !expected) return 0;
  const HcCHashClass *base = type - type->ptr_stars_cnt;
  const char *name = air_jvm_image_ident((const char *)base->base.base.str);
  char text[48];
  return name && snprintf(text,sizeof text,"%s:%u:%lld",name,
                          (unsigned)type->ptr_stars_cnt,(long long)base->raw_type) > 0 &&
          !strcmp(text,expected);
}

static int air_jvm_image_memory_import(const HcCHashFun *fun, const AirJvmImport *target) {
  /* Identity, not strcmp: an environment override cannot grant this ABI. */
  if (!fun || target->class_name != air_jvm_memory_owner || target->frame_borrow_args ||
      fun->arg_cnt > 3 || (fun->base.flags & 0x7f00) ||
      !air_jvm_import_signature(fun,target->descriptor,1)) return 0;
  const char *name = air_jvm_image_name(fun);
  if (!name || strcmp(name,target->method_name)) return 0;
  for (size_t i = 0; i < sizeof air_jvm_memory / sizeof *air_jvm_memory; ++i) {
    if (strcmp(air_jvm_memory[i].name,name)) continue;
    if (!air_jvm_memory_type(fun->return_class,air_jvm_memory[i].abi[0])) return 0;
    const HcCMemberLst *arg = fun->base.member_lst_and_root;
    for (unsigned j = 0; j < fun->arg_cnt; ++j, arg = arg->next)
      if (!arg || (arg->flags & ~32u) ||
          !air_jvm_memory_type(arg->member_class,air_jvm_memory[i].abi[j+1])) return 0;
    return 1;
  }
  return 0;
}

static int air_jvm_image_memory_seal(AirJvmImage *img, AirJvmModuleCapture *m) {
  for (size_t i = 0; i < m->nimports; ++i) {
    if (m->imports[i].class_name != air_jvm_memory_owner) continue;
    const HcCHash *h = air_jvm_lookup_local(m->table,m->import_names[i],HC_HTT_FUN);
    const HcCHashFun *fun = air_jvm_import_decl(h);
    if (air_jvm_image_memory_import(fun,m->imports+i) &&
        !air_jvm_image_prototype(img->symbols,"memory",fun)) return 0;
  }
  return 1;
}


static void air_jvm_image_calls(const AirJvmImageNode *node) {
  AirJvmImage *img = &air_jvm_image;
  for (size_t k = 0; k < node->body.ncalls; ++k) {
    unsigned target = node->body.calls[k].index;
    size_t i = 0;
    while (i < k && node->body.calls[i].index != target) ++i;
    if (i != k) continue;
    const HcCHashFun *callee = target < JVM_IMAGE_LIMIT ? img->nodes[target].fun :
        (const HcCHashFun *)air_jvm_module.import_symbols[target - JVM_IMAGE_LIMIT];
    fprintf(img->symbols, "call\t%s\t%s\t(", air_jvm_image_name(node->fun),
            air_jvm_image_name(callee));
    const HcCMemberLst *arg = callee->base.member_lst_and_root;
    for (unsigned a = 0; a < callee->arg_cnt; ++a, arg = arg->next)
      fputc(air_jvm_import_abi(air_jvm_holyc_raw(arg->member_class), 1), img->symbols);
    if (callee->base.flags & HC_F_DOT_DOT_DOT) fputs("JJ", img->symbols);
    fprintf(img->symbols, ")%c\n", air_jvm_import_abi(air_jvm_holyc_raw(callee->return_class), 1));
  }
}

static int air_jvm_image_id(const HcCHashFun *fun) {
  AirJvmImage *img = &air_jvm_image;
  for (size_t i = 0; i < img->count; ++i)
    if (img->nodes[i].fun == fun) return (int)i;
  if (img->count == JVM_IMAGE_LIMIT) { img->failed = 1; return -1; }
  img->nodes[img->count].fun = fun;
  return (int)img->count++;
}

static void air_jvm_drop_raw_id(int id);
static AirJvmImageNode *air_jvm_image_begin(CCmpCtrl *cc, const CLFuncInfo *info) {
  AirJvmImage *img = &air_jvm_image;
  if (!img->nodes || img->failed || !info->is_aot || !cc->backend_user_data4 ||
      (void *)(uintptr_t)cc->backend_user_data5 != air_jvm_module.table) return NULL;
  const HcCHashFun *fun = (const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
  const char *name = air_jvm_image_name(fun);
  if (!name) return NULL;
  int id = air_jvm_image_id(fun);
  if (id < 0) return NULL;
  AirJvmImageNode *node = img->nodes + id;
  /* Cmp legitimately includes some files twice (StrA.HC in HCRT).
   * Follow its last definition for this symbol, then check both table
   * identity and final code offset again at seal. */
  if (node->seen) {
    air_jvm_drop_body(&node->body);
    air_jvm_drop_raw_id(id);
    *node = (AirJvmImageNode){.fun=fun};
  }
  node->seen = 1;
  node->entry = fun->exe_addr;
  if (air_jvm_named(name, img->excluded, img->nexcluded) >= 0)
    node->why = "environment";
  if (node->why) return NULL;
  return node;
}

/* Only the two host heap operations have this ABI. A (J) carrier by
 * itself is not evidence that a call accepts a guest pointer. Require
 * the declared U8 * and a checked entry with a real data operand. */
static int air_jvm_image_heap_import(const HcCHashFun *fun, const AirJvmImport *target) {
  if (!fun) return 0;
  const char *name = air_jvm_image_name(fun);
  const HcCMemberLst *arg = fun->base.member_lst_and_root;
  if (!name || air_jvm_named(name,air_jvm_image.excluded,air_jvm_image.nexcluded) < 0 ||
      (fun->base.flags & 0x7f00) || fun->arg_cnt != 1 || !arg || (arg->flags & ~32u) || /* MLF_NO_UNUSED_WARN */
      !arg->member_class || arg->member_class->ptr_stars_cnt != 1 ||
      arg->member_class[-1].raw_type != RT_U8i || target->frame_borrow_args ||
      strcmp(target->class_name,"aiwnios/runtime/LiveDataMemory$Checked")) return 0;
  int64_t result = air_jvm_holyc_raw(fun->return_class);
  return (!strcmp(name,"Free") && result == RT_U0 &&
          !strcmp(target->method_name,"freeOwned") && !strcmp(target->descriptor,"(J)V")) ||
         (!strcmp(name,"MSize") && result == RT_I64i &&
          !strcmp(target->method_name,"sizeOwned") && !strcmp(target->descriptor,"(J)J"));
}

static int air_jvm_image_data_operand(const HcCHashFun *root) {
  const HcCMemberLst *arg = root->base.member_lst_and_root;
  for (unsigned i = 0; i < root->arg_cnt && arg; ++i, arg = arg->next)
    if (!(arg->flags & HC_MLF_FUN) && arg->member_class->ptr_stars_cnt == 1) return 1;
  return 0;
}

/* A cursor may read the next word once, advance to that value and
 * optionally query or release the current node. It cannot follow a
 * different word, store into the list, or call arbitrary guest code.
 * The runtime still verifies each node against the caller's grants. */
static int air_jvm_image_cursor(const AirJvmCapture *c) {
  const AirFunction *f = &c->f;
  if (f->argc != 1 || f->ncalls > 1 || c->ncalls != f->ncalls || c->naddresses) return 0;
  unsigned load = f->nv, call = f->nv, target = f->nv, arg = f->nv;
  int releases = 0;
  if (c->ncalls) {
    const AirJvmModuleCapture *m = &air_jvm_module;
    unsigned idx = c->calls[0].index;
    if (idx < m->nmethods || idx >= m->nmethods + m->nimports) return 0;
    idx -= (unsigned)m->nmethods;
    if (!air_jvm_image_heap_import(air_jvm_import_decl(m->import_symbols[idx]), m->imports+idx)) return 0;
    releases = !strcmp(m->import_names[idx],"Free");
    call = c->calls[0].value;
    const AirCall *site = &f->calls[f->v[call].aux];
    if (site->nargs != 1 || site->is_vararg) return 0;
    if (!site->is_short) target = f->v[call].a;
    arg = f->call_args[site->arg_start].val;
    if (arg >= call || f->v[arg].op != AIR_VGET) return 0;
  }
  for (unsigned i = 0; i < f->nv; ++i) {
    const AirValue *v = f->v + i;
    if (v->op == AIR_LOAD) {
      if (load != f->nv || (v->aux & ~16) != 8 || v->a >= i || f->v[v->a].op != AIR_VGET)
        return 0;
      load = i;
    } else if (i != call && i != target && v->op > AIR_VSET && v->op != AIR_ICMP &&
               v->op != AIR_ZERO && v->op != AIR_ADD) return 0;
  }
  if (load == f->nv) return 0;
  uint64_t slot = f->v[f->v[load].a].imm;
  unsigned root = 0, back = f->nv;
  for (unsigned i = 0; i < f->nv; ++i) {
    const AirValue *v = f->v + i;
    if (v->op != AIR_VSET || v->imm != slot) continue;
    if (v->a >= i) return 0;
    const AirValue *value = f->v + v->a;
    if (value->op == AIR_ARG && !value->imm && i < f->block[0].end) { ++root; continue; }
    if (back != f->nv) return 0;
    if (v->a != load) {
      // Free walkers save next in a local before releasing the node.
      // Permit a single, unaliased definition of that local only.
      if (!releases || value->op != AIR_VGET || v->a <= call) return 0;
      unsigned saves = 0;
      for (unsigned j = 0; j < f->nv; ++j) {
        const AirValue *save = f->v + j;
        if (save->op != AIR_VSET || save->imm != value->imm) continue;
        if (save->a != load || j <= load || j >= call || ++saves > 1) return 0;
      }
      if (!saves) return 0;
    }
    back = i;
  }
  if (root != 1 || back == f->nv) return 0;
  if (!c->ncalls) return 1;
  if (f->v[arg].imm != slot || call >= back || (releases && call <= load)) return 0;
  for (unsigned i = 0; i < f->nb; ++i) {
    const AirBlock *b = f->block+i;
    if (b->start <= arg && b->start <= f->v[load].a && back < b->end) return 1;
  }
  return 0;
}

/* module_bind captures only Cmp's DK_BYTES / CMT_STRING data items.
 * Retain the identity of the compiler item (including embedded NULs),
 * never coalesce different objects based on matching bytes. */
static const char *air_jvm_image_literals(AirJvmCapture *c) {
  AirJvmModuleCapture *m = &air_jvm_module;
  if (c->nblobs + c->naddresses > c->f.nv) return "oversized literal table";
  for (size_t i = 0; i < c->nblobs; ++i) {
    AirJvmBinding b = c->blobs[i];
    if (b.index >= m->nblobs || b.index > INT_MAX - JVM_LITERAL_BASE - 128)
      return "invalid literal index";
    const AirJvmBlob *literal = &m->blobs[b.index];
    if (literal->alignment != 1 || !literal->size || literal->size > (1u<<20) ||
        literal->bytes[literal->size-1] || c->f.v[b.value].imm > literal->size)
      return "invalid compiler string literal";
    c->addresses[c->naddresses++] = (AirJvmBinding){b.value, JVM_LITERAL_BASE+b.index};
  }
  return NULL;
}

/* Replace resolved guest addresses, never native data slots, with calls
 * to the per-image checked symbol provider. A nonzero relocation addend
 * becomes ordinary AIR arithmetic. The generic JVM address-import ABI is
 * intentionally for native memory only and is not enabled on this path. */
static const char *air_jvm_image_lower_data(AirJvmCapture *c) {
  AirFunction *f = &c->f;
  if (!c->naddresses) return NULL;
  if (f->nv > INT_MAX/3 || f->ncalls > f->nv || c->naddresses > f->nv)
    return "oversized AIR image";
  unsigned extra = 0;
  for (size_t i = 0; i < c->naddresses; ++i) {
    AirJvmBinding b = c->addresses[i];
    if (b.index < JVM_LITERAL_BASE) {
      const HcCHashGlblVar *g = (const HcCHashGlblVar *)air_jvm_image.data[b.index].symbol;
      if (g->size <= 0 || f->v[b.value].imm > (uint64_t)g->size)
        return "invalid guest relocation addend";
    }
    if (f->v[b.value].imm) extra += 2;
  }
  AirCall *calls = realloc(f->calls, (f->ncalls + c->naddresses)*sizeof *calls);
  if (!calls) return "cannot allocate guest calls";
  f->calls = calls;
  f->callcap = (unsigned)(f->ncalls + c->naddresses);
  unsigned *map = calloc(f->nv+1, sizeof *map);
  AirValue *values = calloc(f->nv+extra, sizeof *values);
  if (!map || !values) {
    free(map); free(values);
    return "cannot allocate guest address values";
  }
  for (size_t i = 0; i < c->naddresses; ++i)
    map[c->addresses[i].value] = (unsigned)i + 1;
  unsigned next = 0;
  for (unsigned i = 0; i < f->nv; ++i) {
    AirValue v = f->v[i];
    if (map[i]) {
      AirJvmBinding *b = &c->addresses[map[i]-1];
      b->value = next;
      calls[f->ncalls] = (AirCall){.is_short=1};
      values[next++] = (AirValue){.op=AIR_CALL,.type=AIR_I64,.aux=(int)f->ncalls++,.line=v.line};
      if (v.imm) {
        values[next++] = (AirValue){.op=AIR_IMM,.type=AIR_I64,.imm=v.imm,.line=v.line};
        values[next] = (AirValue){.op=AIR_ADD,.type=AIR_I64,.a=next-2,.b=next-1,.line=v.line};
        ++next;
      }
    } else {
      int n = air_arity(v.op);
      if (n >= 1 || (v.op == AIR_CALL && !calls[v.aux].is_short)) v.a = map[v.a];
      if (n >= 2) v.b = map[v.b];
      if (n >= 3) v.c = map[v.c];
      values[next++] = v;
    }
    map[i] = next-1;
  }
  for (unsigned i = 0; i < f->ncall_args; ++i)
    f->call_args[i].val = map[f->call_args[i].val];
  for (unsigned i = 0; i < f->ncalls; ++i)
    if (calls[i].has_vargc_val) calls[i].vargc_val = map[calls[i].vargc_val];
  for (size_t i = 0; i < c->ncalls; ++i) c->calls[i].value = map[c->calls[i].value];
  for (size_t i = 0; i < c->nmanaged_calls; ++i) c->managed_calls[i] = map[c->managed_calls[i]];
  for (unsigned i = 0; i < f->nb; ++i) {
    AirBlock *b = f->block+i;
    b->start = b->start ? map[b->start-1]+1 : 0;
    b->end = b->end ? map[b->end-1]+1 : 0;
    if (air_exit_has_value(b->exit)) b->result = map[b->result];
  }
  free(map);
  free(f->v);
  f->v = values;
  f->nv = f->vcap = next;
  // JVM image transforms preserve the producer's reserved negative
  // short_data_idx pseudo calls until the class emitter resolves them.
  return air_valid_jvm_image(f) ? NULL : "invalid remapped guest address";
}

/* A word is not a pointer just because it fits the JVM carrier. Trace
 * each return back to one typed parameter or a resolved data relocation.
 * Unknown/ambiguous ownership, raw loads and local frames never qualify.
 * A virtual local can have several definitions, including a loop backedge:
 * only a common base (and optionally NULL) survives the fixed point. */
enum { JVM_NOT_BORROWED = -1, JVM_NULL = -2, JVM_UNSEEN = 0 };
static int air_jvm_join_parent(int a, int b) {
  if (!a || a == JVM_NULL) return b ? b : a;
  if (!b || b == JVM_NULL || a == b) return a;
  return JVM_NOT_BORROWED;
}

/* The frontend lowers a constant subfield read to frame + index * width.
 * Resolve only literal word arithmetic. In particular, a runtime index,
 * truncating arithmetic or an escaping address is not a disjoint field. */
static int air_jvm_frame_field(const AirFunction *f, const AirValue *v, uint64_t *offset) {
  if (v->op != AIR_ADD || v->type != AIR_I64 || f->v[v->a].op != AIR_FRAME_ADDR) return 0;
  const AirValue *d = f->v + v->b;
  if (d->type != AIR_I64) return 0;
  uint64_t delta;
  if (d->op == AIR_IMM) delta = d->imm;
  else if (d->op == AIR_MUL && f->v[d->a].op == AIR_IMM && f->v[d->b].op == AIR_IMM &&
           f->v[d->a].type == AIR_I64 && f->v[d->b].type == AIR_I64)
    delta = (uint64_t)f->v[d->a].imm * (uint64_t)f->v[d->b].imm;
  else return 0;
  *offset = f->v[v->a].imm + delta;
  return 1;
}

/* Cmp sometimes spills every incoming argument even for a trivial return.
 * Recover only exact entry stores of T* into a private, unaliased word.
 * Any escaping frame address, partial rewrite or second store invalidates
 * that proof. Returning the frame address itself is never permitted. */
static void air_jvm_image_spills(const AirFunction *f, int *state, const int *args) {
  if (!f->nb || !f->nv || f->argc > 127) return;
  unsigned *uses = calloc(f->nv,sizeof *uses);
  if (!uses) return;
  air_jvm_uses(f,uses);
  for (unsigned i = 0; i < f->nv; ++i) {
    const AirValue *v = f->v+i;
    if (v->op == AIR_LOAD || (v->op == AIR_STORE && f->v[v->a].op == AIR_FRAME_ADDR))
      --uses[v->a];
  }
  for (unsigned i = 0; i < f->nv; ++i) {
    const AirValue *v = f->v+i;
    uint64_t offset;
    // A computed frame address is permitted only as a pure load operand.
    if (!uses[i] && air_jvm_frame_field(f,v,&offset)) --uses[v->a];
  }
  for (unsigned i = 0; i < f->nv; ++i)
    if (f->v[i].op == AIR_FRAME_ADDR && uses[i]) { free(uses); return; }
  free(uses);

  unsigned budget = f->argc;
  for (unsigned i = 0; budget && i < f->block[0].end; ++i) {
    const AirValue *v = f->v+i;
    if (v->op != AIR_STORE || v->aux != 8 || f->v[v->a].op != AIR_FRAME_ADDR ||
        f->v[v->b].op != AIR_ARG || args[f->v[v->b].imm] <= 0) continue;
    --budget;
    uint64_t slot = f->v[v->a].imm;
    int unchanged = 1;
    for (unsigned j = 0; j < f->nv; ++j) {
      const AirValue *w = f->v+j;
      if (j == i || (w->op != AIR_STORE && w->op != AIR_LOAD)) continue;
      const AirValue *addr = f->v+w->a;
      uint64_t offset;
      if (addr->op == AIR_FRAME_ADDR) {
        offset = addr->imm;
        // Only a complete, post-spill reload preserves the typed token.
        if (j > i && w->op == AIR_LOAD && (w->aux & ~16) == 8 && offset == slot) continue;
      } else if (!air_jvm_frame_field(f,addr,&offset)) continue;
      if (offset-slot < 8 || slot-offset < (unsigned)(w->aux & 15)) { unchanged = 0; break; }
    }
    if (!unchanged) continue;
    for (unsigned j = i+1; j < f->nv; ++j) {
      const AirValue *load = f->v+j;
      if (load->op == AIR_LOAD && (load->aux & ~16) == 8 &&
          f->v[load->a].op == AIR_FRAME_ADDR && f->v[load->a].imm == slot)
        state[j] = args[f->v[v->b].imm];
    }
  }
}

static int air_jvm_image_parents(const AirJvmCapture *c, int *parents) {
  const AirFunction *f = &c->f;
  int *state = calloc((size_t)f->nv+f->nvars+f->argc+1, sizeof *state);
  if (!state) return 0;
  int *vars = state + f->nv, *args = vars + f->nvars;
  const HcCMemberLst *arg = c->symbol->base.member_lst_and_root;
  for (unsigned i = 0; i < f->argc; ++i, arg = arg->next)
    args[i] = arg->member_class->ptr_stars_cnt == 1 ? (int)i+1 : JVM_NOT_BORROWED;
  for (size_t i = 0; i < c->naddresses; ++i)
    state[c->addresses[i].value] = c->addresses[i].index >= JVM_LITERAL_BASE ?
        JVM_NOT_BORROWED : (int)(f->argc+c->addresses[i].index+1);

  air_jvm_image_spills(f,state,args);
  int stable = 0;
  for (unsigned pass = 0; pass < 64 && !stable; ++pass) {
    stable = 1;
    for (unsigned i = 0; i < f->nv; ++i) {
      const AirValue *v = f->v+i;
      int p = JVM_NOT_BORROWED;
      switch (v->op) {
      case AIR_ARG: p = args[v->imm]; break;
      case AIR_IMM: if (!v->imm) p = JVM_NULL; break;
      case AIR_SHORT_ADDR: case AIR_DATA_ADDR: case AIR_LOAD:
        if (!state[i]) state[i] = JVM_NOT_BORROWED;
        continue;
      case AIR_COPY: p = state[v->a]; break;
      case AIR_VGET: p = vars[v->imm]; break;
      case AIR_VSET: {
        int prev = vars[v->imm];
        vars[v->imm] = air_jvm_join_parent(prev,state[v->a]);
        if (prev != vars[v->imm]) stable = 0;
        break;
      }
      case AIR_SELECT: p = air_jvm_join_parent(state[v->b],state[v->c]); break;
      case AIR_ADD: case AIR_SUB: {
        int a = state[v->a], b = state[v->b];
        if (!a || !b) p = JVM_UNSEEN;
        else if (a > 0 && b < 0) p = a;
        else if (a < 0 && b > 0 && v->op == AIR_ADD) p = b;
        break;
      }
      default: break;
      }
      state[i] = p;
    }
  }
  for (unsigned i = 0; stable && i < f->nb; ++i) {
    const AirBlock *b = f->block+i;
    if (b->exit != AIR_RET) continue;
    int p = state[b->result];
    if (p == JVM_UNSEEN || p == JVM_NOT_BORROWED ||
        (p == JVM_NULL && f->v[b->result].op != AIR_IMM)) stable = 0;
    parents[i] = p;
  }
  free(state);
  return stable;
}

/* Insert a guard at every pointer-returning AIR_RET, not just at the
 * outer MethodHandle. A direct AOT caller must not get an unchecked alias.
 * The guard receives the original parent address, never its current local
 * value after a pointer walk, and the complete pointee extent from Cmp. */
static const char *air_jvm_image_lower_results(AirJvmCapture *c, int *parents,
                                               unsigned width) {
  AirFunction *f = &c->f;
  unsigned count = 0;
  for (unsigned i = 0; i < f->nb; ++i)
    if (parents[i] > 0) ++count;
  if (!count) return NULL;
  if (f->nv > AIR_MAX_VALUES || count > (AIR_MAX_VALUES-f->nv)/3 ||
      f->ncall_args > UINT_MAX-3*count || f->ncalls > UINT_MAX-2*count)
    return "oversized AIR return graph";
  AirValue *values = calloc(f->nv+3*count,sizeof *values);
  AirCall *calls = calloc(f->ncalls+2*count,sizeof *calls);
  AirCallArg *args = calloc(f->ncall_args+3*count,sizeof *args);
  AirJvmBinding *bindings = calloc(c->naddresses+2*count,sizeof *bindings);
  if (!values || !calls || !args || !bindings) {
    free(values); free(calls); free(args); free(bindings);
    return "cannot lower checked borrow";
  }
  if (f->ncalls) memcpy(calls,f->calls,f->ncalls*sizeof *calls);
  if (f->ncall_args) memcpy(args,f->call_args,f->ncall_args*sizeof *args);
  if (c->naddresses) memcpy(bindings,c->addresses,c->naddresses*sizeof *bindings);
  unsigned next = 0;
  // AIR operands are local to their block. Shift the value IDs of each
  // block by the number of inserted values in earlier return blocks.
  unsigned *shift = calloc(f->nv+1,sizeof *shift);
  if (!shift) {
    free(values); free(calls); free(args); free(bindings);
    return "cannot allocate checked return map";
  }
  size_t old_addresses = c->naddresses;
  for (unsigned i = 0; i < f->nb; ++i) {
    AirBlock *b = f->block+i;
    unsigned start = b->start, delta = next-start;
    b->start = next;
    for (unsigned j = start; j < b->end; ++j) {
      AirValue v = f->v[j];
      int n = air_arity(v.op);
      if (n >= 1 || (v.op == AIR_CALL && !calls[v.aux].is_short)) v.a += delta;
      if (n >= 2) v.b += delta;
      if (n >= 3) v.c += delta;
      if (v.op == AIR_CALL) {
        AirCall *call = &calls[v.aux];
        for (unsigned k = 0; k < call->nargs; ++k)
          args[call->arg_start+k].val += delta;
        if (call->has_vargc_val) call->vargc_val += delta;
      }
      shift[j] = delta;
      values[next++] = v;
    }
    if (air_exit_has_value(b->exit)) b->result += delta;
    if (parents[i] > 0) {
      unsigned parent = (unsigned)parents[i]-1;
      if (parent < f->argc)
        values[next++] = (AirValue){.op=AIR_ARG,.type=AIR_I64,.imm=parent,.line=b->line};
      else {
        bindings[c->naddresses++] = (AirJvmBinding){next,parent-f->argc};
        calls[f->ncalls] = (AirCall){.is_short=1};
        values[next++] = (AirValue){.op=AIR_CALL,.type=AIR_I64,.aux=(int)f->ncalls++,.line=b->line};
      }
      values[next++] = (AirValue){.op=AIR_IMM,.type=AIR_I64,.imm=width,.line=b->line};
      calls[f->ncalls] = (AirCall){.is_short=1,.nargs=3,.arg_start=f->ncall_args};
      args[f->ncall_args++] = (AirCallArg){.val=b->result};
      args[f->ncall_args++] = (AirCallArg){.val=next-2};
      args[f->ncall_args++] = (AirCallArg){.val=next-1};
      bindings[c->naddresses++] = (AirJvmBinding){next,JVM_IMAGE_LIMIT};
      b->result = next;
      values[next++] = (AirValue){.op=AIR_CALL,.type=AIR_I64,.aux=(int)f->ncalls++,.line=b->line};
    }
    b->end = next;
  }
  for (size_t i = 0; i < c->ncalls; ++i) c->calls[i].value += shift[c->calls[i].value];
  for (size_t i = 0; i < old_addresses; ++i) bindings[i].value += shift[bindings[i].value];
  free(shift);
  free(f->v); free(f->calls); free(f->call_args); free(c->addresses);
  f->v = values; f->vcap = f->nv = next;
  f->calls = calls; f->callcap = f->ncalls;
  f->call_args = args; f->call_argcap = f->ncall_args;
  c->addresses = bindings;
  return air_valid_jvm_image(f) ? NULL : "invalid checked return graph";
}

/* A code token and an integer have the same JVM carrier. Use Cmp's
 * actual CHashFun, not the erased AIR_CALL, to keep those ABIs distinct.
 * Raw types are the existing RT_* numbers, pN is one data indirection.
 * The signature names only a checked adapter, never a guest symbol. */
static int air_jvm_image_callback(const HcCMemberLst *arg) {
  if (!arg || (arg->flags & 31) != HC_MLF_FUN || !arg->fun_ptr ||
      arg->fun_ptr->base.ptr_stars_cnt != 1) return 0;
  const HcCHashFun *fun = arg->fun_ptr-1;
  int variadic = !!(fun->base.flags & HC_F_DOT_DOT_DOT);
  if ((fun->base.flags & 0x3f00) || fun->arg_cnt > (variadic ? 14 : 16)) return 0;
  AirJvmCallback cb = {.arity=fun->arg_cnt+2*variadic,.variadic=variadic};
  int64_t result = air_jvm_holyc_raw(fun->return_class);
  if (result != RT_U0 && !(result >= RT_I8i && result <= RT_U64i) && result != RT_F64)
    return 0;
  if (result == RT_U0) strcpy(cb.name, "callback_v");
  else snprintf(cb.name,sizeof cb.name,"callback_%d",(int)result);
  const HcCMemberLst *param = fun->base.member_lst_and_root;
  for (unsigned i = 0; i < fun->arg_cnt; ++i, param = param->next) {
    if (!param || (param->flags & 31) || !param->member_class) return 0;
    const HcCHashClass *type = param->member_class;
    unsigned depth = type->ptr_stars_cnt;
    if (depth > 1 || (variadic && depth)) return 0;
    int64_t raw = air_jvm_holyc_raw(type-depth);
    if (!(raw >= RT_I8i && raw <= RT_U64i) && raw != RT_F64) return 0;
    size_t off = strlen(cb.name);
    snprintf(cb.name+off,sizeof cb.name-off,"_%s%d",depth ? "p" : "",(int)raw);
  }
  if (variadic) {
    // A real hidden vector and two ordinary words must never share a key.
    for (unsigned k = 0; k < 2; ++k, param = param->next)
      if (!param || !(param->flags & HC_MLF_DOT_DOT_DOT) || !param->member_class ||
          param->member_class->ptr_stars_cnt != k ||
          air_jvm_holyc_raw(param->member_class-k) != RT_I64i) return 0;
    strcat(cb.name,"_va");
  }
  /* Cmp's indirect call convention passes and returns raw words, even
   * for F64. ProgramLinker converts the bits to the exact Java carriers. */
  cb.descriptor[0] = '(';
  memset(cb.descriptor+1,'J',cb.arity+1);
  strcpy(cb.descriptor+cb.arity+2,")J");
  AirJvmImage *img = &air_jvm_image;
  for (unsigned i = 1; i <= img->ncallbacks; ++i)
    if (!strcmp(img->callbacks[i].name,cb.name)) return (int)i;
  if (img->ncallbacks == JVM_MODULE_LIMIT) return 0;
  img->callbacks[++img->ncallbacks] = cb;
  return (int)img->ncallbacks;
}

/* A local callback can be chosen by several branches. A full-width store
 * of the same proven signature must precede every read along every path.
 * Scan the subgraph reachable without crossing such a store: a read there
 * would admit an uninitialized token. The entry-spill proof above already
 * excluded escaping or dynamically indexed frame addresses. */
static int air_jvm_callback_alias(const AirFunction *f, int *state, unsigned *uses,
                                  uint64_t slot, int sig) {
  if (!f->nb || f->nb > AIR_CFG_MAX_BLOCKS || f->nasms) return 0;
  uint64_t written = 0, early = 0;
  int loaded = 0;
  for (unsigned k = 0; k < f->nb; ++k) {
    const AirBlock *b = f->block+k;
    uint64_t bit = air_cfg_bit(k);
    for (unsigned i = b->start; i < b->end; ++i) {
      const AirValue *v = f->v+i;
      if (v->op != AIR_LOAD && v->op != AIR_STORE) continue;
      const AirValue *addr = f->v+v->a;
      uint64_t offset;
      if (addr->op == AIR_FRAME_ADDR) offset = addr->imm;
      else if (!air_jvm_frame_field(f,addr,&offset)) continue;
      if (offset-slot >= 8 && slot-offset >= (unsigned)(v->aux & 15)) continue;
      if (addr->op != AIR_FRAME_ADDR || slot != offset || (v->aux & ~16) != 8) return 0;
      if (v->op == AIR_STORE) {
        if (state[v->b] != sig) return 0;
        written |= bit;
      } else {
        if (!(written & bit)) early |= bit;
        loaded = 1;
      }
    }
  }
  if (!loaded) return 0;
  uint64_t pending = 1, seen = 0;
  while (pending) {
    unsigned k = air_cfg_take(&pending);
    uint64_t bit = air_cfg_bit(k), edges;
    if (early & bit) return 0;
    seen |= bit;
    if (written & bit) continue;
    if (!air_cfg_successors(f,k,&edges)) return 0;
    pending |= edges & ~seen;
  }
  for (unsigned i = 0; i < f->nv; ++i) {
    const AirValue *v = f->v+i;
    if ((v->op == AIR_LOAD || v->op == AIR_STORE) && f->v[v->a].op == AIR_FRAME_ADDR &&
        f->v[v->a].imm == slot) {
      if (v->op == AIR_STORE) --uses[v->b];
      else state[i] = sig;
    }
  }
  return 1;
}

/* Approve only synchronous consumption of a declared callback parameter:
 * a direct invocation or forwarding to a parameter of the same type.
 * Recover unmodified entry spills, but never treat an arbitrary integer,
 * a function loaded out of guest storage or a host address as code. */
static const char *air_jvm_lower_callbacks(AirJvmImageNode *node,const int *ids) {
  AirJvmCapture *c = &node->body;
  AirFunction *f = &c->f;
  AirJvmImage *img = &air_jvm_image;
  if (c->ncalls+c->nmanaged_calls+c->naddresses+node->argv_ops != f->ncalls) return "unbound call or indirect call";
  int *state = calloc(f->nv+1,sizeof *state);
  unsigned *uses = calloc(f->nv+1,sizeof *uses);
  const char *why = "unproven synchronous callback";
  if (!state || !uses) goto done;
  air_jvm_image_spills(f,state,node->callbacks);
  air_jvm_uses(f,uses);
  // A proven entry reload is also evidence that the frame did not escape.
  uint64_t aliases[16];
  unsigned count = 0;
  for (unsigned i = 0; i < f->nv; ++i) {
    const AirValue *v = f->v+i;
    if (v->op != AIR_STORE || f->v[v->a].op != AIR_FRAME_ADDR ||
        f->v[v->b].op != AIR_LOAD || !state[v->b]) continue;
    uint64_t slot = f->v[v->a].imm;
    unsigned j = 0;
    while (j < count && aliases[j] != slot) ++j;
    if (j != count) continue;
    if (count == 16 || !air_jvm_callback_alias(f,state,uses,slot,state[v->b])) goto done;
    aliases[count++] = slot;
  }
  for (unsigned i = 0; i < f->nv; ++i) {
    const AirValue *v = f->v+i;
    if (v->op == AIR_ARG) state[i] = node->callbacks[v->imm];
    if (v->op == AIR_COPY && state[v->a]) {
      state[i] = state[v->a];
      --uses[v->a];
    }
    if (v->op == AIR_STORE && v->aux == 8 && state[v->b] &&
        f->v[v->b].op == AIR_ARG && f->v[v->a].op == AIR_FRAME_ADDR &&
        i < f->block[0].end) {
      // Only a private prologue spill with a proven reload counts.
      for (unsigned j = i+1; j < f->nv; ++j) {
        const AirValue *load = f->v+j;
        if (load->op == AIR_LOAD && state[j] == state[v->b] &&
            f->v[load->a].imm == f->v[v->a].imm) { --uses[v->b]; break; }
      }
    }
  }
  for (size_t i = 0; i < c->ncalls; ++i) {
    AirJvmBinding b = c->calls[i];
    if (b.index >= air_jvm_module.nmethods) continue;
    const HcCHashFun *target = img->nodes[ids[b.index]].fun;
    const HcCMemberLst *param = target->base.member_lst_and_root;
    const AirCall *call = f->calls+f->v[b.value].aux;
    if (target->arg_cnt+2*!!(target->base.flags & HC_F_DOT_DOT_DOT) != call->nargs) goto done;
    for (unsigned j = 0; j < call->nargs; ++j, param = param->next) {
      if (!param) goto done;
      unsigned value = f->call_args[call->arg_start+j].val;
      if (!(param->flags & HC_MLF_FUN)) continue;
      if (!state[value] || state[value] != air_jvm_image_callback(param)) goto done;
      --uses[value];
    }
  }
  if (f->ncall_args > UINT_MAX-c->nmanaged_calls) goto done;
  if (c->nmanaged_calls) {
    // Repack the arguments exactly once. Token is now the leading word
    // of a static checked import, never AIR's process-wide indirect ABI.
    AirCallArg *args = calloc(f->ncall_args+c->nmanaged_calls,sizeof *args);
    if (!args) goto done;
    unsigned pos = 0;
    size_t k = 0;
    for (unsigned i = 0; i < f->nv; ++i) {
      AirValue *v = f->v+i;
      if (v->op != AIR_CALL) continue;
      AirCall *call = f->calls+v->aux;
      int indirect = k < c->nmanaged_calls && i == c->managed_calls[k];
      if (pos+call->nargs+indirect > f->ncall_args+c->nmanaged_calls) { free(args); goto done; }
      unsigned start = pos;
      if (indirect) {
        unsigned id = state[v->a];
        if (!id || call->is_short || !!call->is_vararg != img->callbacks[id].variadic ||
            call->has_vargc_val || call->ret_f64 || call->nargs != img->callbacks[id].arity) {
          free(args); goto done;
        }
        call->is_vararg = 0;
        for (unsigned j = 0; j < call->nargs; ++j)
          if (f->call_args[call->arg_start+j].is_f64) { free(args); goto done; }
        args[pos++] = (AirCallArg){.val=v->a};
        --uses[v->a];
        call->is_short = 1;
        v->a = 0;
        c->addresses[c->naddresses++] = (AirJvmBinding){i,JVM_IMAGE_LIMIT+id};
        ++k;
      }
      for (unsigned j = 0; j < call->nargs; ++j) args[pos++] = f->call_args[call->arg_start+j];
      call->arg_start = start;
      call->nargs += indirect;
    }
    free(f->call_args);
    f->call_args = args;
    f->call_argcap = f->ncall_args = pos;
  }
  for (unsigned i = 0; i < f->nv; ++i) if (state[i] && uses[i]) goto done;
  why = air_valid_jvm_image(f) ? NULL : "invalid checked callback lowering";
done:
  free(state); free(uses);
  return why;
}

static int air_jvm_argv_op(const AirFunction *f, unsigned i) {
  if (f->v[i].op != AIR_CALL) return 0;
  const AirCall *call = &f->calls[f->v[i].aux];
  if (!call->is_short) return 0;
  int op = call->short_data_idx;
  return op == JVM_BEGIN_ARGV || op == JVM_END_ARGV || op == JVM_REQUIRE_ARGV ? op : 0;
}

/* A call either owns an explicit __IC_VARGS pack, or directly forwards the
 * calling function's live vector. The receiver checks the exact pair before
 * its first expression. A normal HolyC call f(argc,argv) still packs TWO
 * words: this is not a source-level "spread" operator. */
static const char *air_jvm_image_varargs(AirJvmImageNode *node, const int *ids) {
  AirJvmCapture *c = &node->body;
  AirFunction *f = &c->f;
  unsigned packed = 0;
  for (size_t i = 0; i < c->ncalls+c->nmanaged_calls; ++i) {
    int indirect = i >= c->ncalls;
    unsigned id = indirect ? c->managed_calls[i-c->ncalls] : c->calls[i].value;
    AirCall *call = &f->calls[f->v[id].aux];
    if (indirect) {
      // The callback proof will still check the exact typed token, arity
      // and variadic marker. Only accept an explicit pack on this path.
      if (!call->is_vararg) continue;
      if (call->has_vargc_val || call->nargs < 2 || call->nargs > 16)
        return "invalid indirect variadic signature";
    } else {
      unsigned dest = c->calls[i].index;
      const HcCHashFun *fun = dest < air_jvm_module.nmethods ? air_jvm_image.nodes[ids[dest]].fun : NULL;
      int variadic = fun && (fun->base.flags & HC_F_DOT_DOT_DOT);
      if (!call->is_vararg && !variadic) continue;
      if (!call->is_vararg || !variadic || fun->arg_cnt > 14 || call->nargs != fun->arg_cnt+2)
        return "invalid direct variadic signature";
    }
    if (call->vargc_imm < 0 || call->vargc_imm > 256) return "invalid variadic count";
    const AirCallArg *tail = &f->call_args[call->arg_start + call->nargs-2];
    const AirValue *count = &f->v[tail[0].val];
    unsigned ptr = tail[1].val, end = id+1;
    if (call->has_vargc_val) {
      // Only a variadic caller can already own a checked incoming vector.
      // Its lifetime spans the call, so do not allocate or end it here.
      if (!f->is_vararg || tail[0].is_f64 || tail[1].is_f64 ||
          call->vargc_imm || call->vargc_val != tail[0].val ||
          count->type != AIR_I64 || f->v[ptr].type != AIR_I64)
        return "invalid forwarded variadic vector";
      call->is_vararg = call->has_vargc_val = 0;
      call->vargc_val = 0;
      continue;
    }
    if (end < f->nv && f->v[end].op == AIR_BITCAST_I2F && f->v[end].a == id) ++end;
    if (tail[0].is_f64 || tail[1].is_f64 || count->op != AIR_IMM ||
        count->imm != (uint64_t)call->vargc_imm || air_jvm_argv_op(f,ptr) != JVM_BEGIN_ARGV ||
        end >= f->nv || air_jvm_argv_op(f,end) != JVM_END_ARGV)
      return "unsupported outgoing variadic vector";
    const AirValue *size = &f->v[f->call_args[f->calls[f->v[ptr].aux].arg_start].val];
    if (size->op != AIR_IMM || size->imm != count->imm ||
        f->call_args[f->calls[f->v[end].aux].arg_start].val != ptr)
      return "unmatched outgoing variadic vector";
    if (!indirect) call->is_vararg = 0;
    call->vargc_imm = 0;
    ++packed;
  }
  unsigned expected = 2*packed + !!f->is_vararg;
  if (c->ncalls + c->nmanaged_calls + expected != f->ncalls) return "unbound call or indirect call";
  if (expected) {
    unsigned guards = 0;
    for (unsigned i = 0; i < f->nv; ++i) {
      int op = air_jvm_argv_op(f,i);
      if (!op) continue;
      ++node->argv_ops;
      if (op != JVM_REQUIRE_ARGV) continue;
      ++guards;
      const AirCall *call = &f->calls[f->v[i].aux];
      if (call->nargs != 2 || f->argc < 2) return "invalid variadic guard";
      for (unsigned k = 0; k < 2; ++k) {
        const AirValue *arg = f->v+f->call_args[call->arg_start+k].val;
        if (arg->op != AIR_ARG || arg->imm != f->argc-2+k || arg->type != AIR_I64)
          return "mismatched variadic guard";
      }
    }
    if (guards != !!f->is_vararg || node->argv_ops != expected || node->checked == 2)
      return "invalid varargs scope";
    node->checked = 1;
  }
  return NULL;
}

/* A constructor can transfer one newly allocated block to its caller.
 * Keep this effect separate from ordinary imports and borrowed pointers:
 * no external write targets, no nested calls, no frame escape, no aliases
 * or offsets in the return value. Only a verified environment allocation
 * may open this contract. The runtime still checks the exact allocation
 * token and extent, and rolls it back on fault or missing return. */
static int air_jvm_image_allocator(const HcCHashFun *fun) {
  const char *name = air_jvm_image_name(fun);
  const HcCMemberLst *size = fun->base.member_lst_and_root;
  const HcCMemberLst *task = size ? size->next : NULL;
  const HcCHashClass *ret = fun->return_class;
  return name && (!strcmp(name,"MAlloc") || !strcmp(name,"CAlloc")) &&
         air_jvm_named(name,air_jvm_image.excluded,air_jvm_image.nexcluded) >= 0 &&
         !(fun->base.flags & 0x7f00) && fun->arg_cnt == 2 && size && task &&
         !size->flags && air_jvm_holyc_raw(size->member_class) == RT_I64i &&
         task->flags == 1 && !task->dft_val && task->member_class &&
         task->member_class->ptr_stars_cnt == 1 && task->member_class[-1].base.base.str &&
         !strcmp((const char *)task->member_class[-1].base.base.str,"CTask") &&
         ret && ret->ptr_stars_cnt == 1 && ret[-1].raw_type == RT_U8i;
}

static int air_jvm_image_owned(AirJvmCapture *c, const int *ids) {
  AirFunction *f = &c->f;
  if (c->ncalls != 1 || c->naddresses || c->calls[0].index >= air_jvm_module.nmethods ||
      !air_jvm_image_allocator(air_jvm_image.nodes[ids[c->calls[0].index]].fun)) return 0;
  unsigned source = c->calls[0].value;
  const AirCall *call = &f->calls[f->v[source].aux];
  if (call->nargs != 2 || call->has_vargc_val) return 0;
  unsigned selector = f->call_args[call->arg_start+1].val;
  AirValue *task = f->v+selector;
  /* t=0 selects Fs->data_heap. An explicit Fs has the same meaning, but
   * only eliminate a sole-use current-task read at this exact call site. */
  int self = task->op == AIR_SEG_LOAD && !task->aux && task->imm == AIWN_TLS_FS_OFF;
  if (!self && (task->op != AIR_IMM || task->imm)) return 0;
  unsigned *uses = calloc(f->nv,sizeof *uses);
  if (!uses) return 0;
  air_jvm_uses(f,uses);
  int ok = !self || uses[selector] == 1;
  for (unsigned j = 0; j < f->nv; ++j) {
    const AirValue *v = f->v+j;
    if (v->op == AIR_LOAD || v->op == AIR_STORE) --uses[v->a];
    if ((v->op == AIR_SEG_LOAD && j != selector) || v->op == AIR_PIN_GET ||
        v->op == AIR_PIN_SET || v->op == AIR_PIN_ADDR) ok = 0;
  }
  for (unsigned j = 0; j < f->nv; ++j)
    if (f->v[j].op == AIR_FRAME_ADDR && uses[j]) ok = 0;
  free(uses);
  int returns = 0;
  for (unsigned i = 0; ok && i < f->nb; ++i) {
    const AirBlock *b = f->block+i;
    if (b->exit != AIR_RET) continue;
    const AirValue *ret = f->v+b->result;
    if (ret->op == AIR_IMM && !ret->imm) continue;
    ++returns;
    if (b->result == source) continue;
    /* A single assignment into an unaliased local word, then a reload.
     * Refuse overlapping writes, even when the second store is narrower. */
    int reg = ret->op == AIR_VGET;
    if (!reg && (ret->op != AIR_LOAD || (ret->aux & ~16) != 8 ||
                 f->v[ret->a].op != AIR_FRAME_ADDR)) return 0;
    uint64_t slot = reg ? ret->imm : f->v[ret->a].imm;
    int found = 0;
    for (unsigned j = 0; j < f->nv; ++j) {
      const AirValue *v = f->v+j;
      if (reg) {
        if (v->op != AIR_VSET || v->imm != slot) continue;
        if (v->a != source) return 0;
      } else {
        if (v->op != AIR_STORE || f->v[v->a].op != AIR_FRAME_ADDR) continue;
        uint64_t at = f->v[v->a].imm;
        if (at-slot >= 8 && slot-at >= (unsigned)(v->aux & 15)) continue;
        if (at != slot || v->aux != 8 || v->b != source) return 0;
      }
      if (++found != 1 || j >= b->result) return 0;
    }
    if (!found) return 0;
  }
  if (!ok || !returns) return 0;
  if (self) {
    *task = (AirValue){.op=AIR_IMM,.type=AIR_I64,.line=task->line};
    f->npins = 0; /* no native TLS reservation survives this rewrite */
  }
  return 1;
}

/* Unified checked-DataHeap kernel image emitter.
 * Captures every eligible STAGE1.HC function from Cmp without the static
 * pointer-provenance restrictions of HcrtAuto_*, and emits batched
 * HcrtKernel_<N>.class modules whose memory/service imports are projected
 * onto checked DataHeap by BoundedLinks at JAR build time. */

enum {
  JVM_KERNEL_BATCH = 48,
  JVM_KERNEL_FN_BASE = JVM_IMAGE_LIMIT + 1
};

typedef struct {
  const HcCHashFun *fun;   /* non-NULL when target is an HC_HTT_FUN */
  const char *name;
  unsigned value;
} AirJvmRawCall;

struct AirJvmRawNode {
  AirJvmCapture body;
  AirJvmRawCall *raw_calls;
  size_t nraw_calls;
  int ok;
  int batch;
  unsigned batch_slot;
  const char *drop_why;
};

static int air_jvm_kernel_descriptor(const HcCHashFun *fun, char *buf, size_t cap) {
  int packed = !!(fun->base.flags & HC_F_DOT_DOT_DOT);
  size_t pos = 0;
  if (pos + 2 >= cap) return 0;
  buf[pos++] = '(';
  const HcCMemberLst *arg = fun->base.member_lst_and_root;
  for (unsigned i = 0; i < fun->arg_cnt; ++i, arg = arg->next) {
    if (!arg || pos + 4 >= cap) return 0;
    int64_t raw = (arg->flags & HC_MLF_FUN) ? RT_PTR : air_jvm_holyc_raw(arg->member_class);
    buf[pos++] = (raw == RT_F64) ? 'D' : 'J';
  }
  if (packed) {
    if (pos + 4 >= cap) return 0;
    buf[pos++] = 'J';
    buf[pos++] = 'J';
  }
  if (pos + 3 >= cap) return 0;
  buf[pos++] = ')';
  int64_t ret = air_jvm_holyc_raw(fun->return_class);
  buf[pos++] = (ret == RT_U0) ? 'V' : (ret == RT_F64) ? 'D' : 'J';
  buf[pos] = 0;
  return 1;
}

static int air_jvm_callsite_descriptor(const AirFunction *f, unsigned val_id,
                                       int is_void, char *buf, size_t cap,
                                       uint64_t *j_mask_out) {
  const AirValue *v = &f->v[val_id];
  const AirCall *call = &f->calls[v->aux];
  size_t pos = 0;
  uint64_t j_mask = 0;
  if (pos + 2 >= cap || call->nargs > 60) return 0;
  buf[pos++] = '(';
  for (unsigned i = 0; i < call->nargs; ++i) {
    if (pos + 4 >= cap) return 0;
    const AirCallArg *a = &f->call_args[call->arg_start + i];
    if (a->is_f64) {
      buf[pos++] = 'D';
    } else {
      buf[pos++] = 'J';
      if (i < 63) j_mask |= (UINT64_C(1) << i);
    }
  }
  if (pos + 3 >= cap) return 0;
  buf[pos++] = ')';
  buf[pos++] = is_void ? 'V' : call->ret_f64 ? 'D' : 'J';
  buf[pos] = 0;
  if (j_mask_out) *j_mask_out = j_mask;
  return 1;
}

static uint64_t air_jvm_desc_j_mask(const char *desc) {
  uint64_t mask = 0;
  for (unsigned i = 0; desc[i + 1] && desc[i + 1] != ')'; ++i)
    if (desc[i + 1] == 'J' && i < 63) mask |= (UINT64_C(1) << i);
  return mask;
}

static void air_jvm_drop_raw(AirJvmRawNode *raw) {
  air_jvm_drop_body(&raw->body);
  free(raw->raw_calls);
  *raw = (AirJvmRawNode){.batch = -1};
}

static void air_jvm_drop_raw_id(int id) {
  if (air_jvm_image.raw && id >= 0) air_jvm_drop_raw(&air_jvm_image.raw[id]);
}

static void air_jvm_image_capture_raw(AirJvmRawNode *raw, const HcCHashFun *fun,
                                      const CLFuncInfo *info, const AirFunction *f,
                                      const DataItem *data, unsigned ndata,
                                      const AirJvmExceptionRegion *regions, size_t nr) {
  AirJvmModuleCapture *m = &air_jvm_module;
  const char *saved_why = NULL;
  air_jvm_drop_raw(raw);
  int packed = !!(fun->base.flags & HC_F_DOT_DOT_DOT);
  if ((fun->base.flags & 0x3f00) || !!info->is_vargs != packed || !!f->is_vararg != packed ||
      info->param_count != (int64_t)fun->arg_cnt + 2 * packed ||
      (uint64_t)info->param_count != f->argc || f->argc > 16) {
    raw->drop_why = (fun->base.flags & 0x3f00) ? "fun_flags" : f->argc > 16 ? "argc>16" : "vararg_mismatch";
    return;
  }
  int64_t ret = air_jvm_holyc_raw(fun->return_class);
  if ((ret != RT_U0 && (ret < RT_I8i || ret > RT_F64)) || (ret == RT_F64) != !!f->ret_f64) {
    raw->drop_why = "ret_type";
    return;
  }
  const HcCMemberLst *member = fun->base.member_lst_and_root;
  for (unsigned i = 0; i < f->argc; ++i, member = member->next) {
    if (!member) { raw->drop_why = "no_member"; return; }
    int64_t r = (member->flags & HC_MLF_FUN) ? RT_PTR : air_jvm_holyc_raw(member->member_class);
    if (i >= fun->arg_cnt) {
      int vector = i > fun->arg_cnt;
      const HcCHashClass *type = member->member_class;
      if (!(member->flags & HC_MLF_DOT_DOT_DOT) || !type ||
          type->ptr_stars_cnt != vector || air_jvm_holyc_raw(type - vector) != RT_I64i) {
        raw->drop_why = "vararg_tail";
        return;
      }
    }
    if (r < RT_I8i || r > RT_F64 || (r == RT_F64) != !!f->param_f64[i]) {
      raw->drop_why = "param_type";
      return;
    }
  }
  if (!air_jvm_image_abi(NULL, fun)) { raw->drop_why = "image_abi"; return; }

  AirJvmCapture *c = &raw->body;
  if (!air_jvm_clone_function(&c->f, f)) { raw->drop_why = "clone_fail"; return; }
  c->f.is_vararg = 0;
  if (nr) {
    c->exceptions = malloc(nr * sizeof *regions);
    if (!c->exceptions) {
      air_jvm_drop_body(c);
      raw->drop_why = "cannot allocate JVM exception table";
      return;
    }
    memcpy(c->exceptions, regions, nr * sizeof *regions);
    c->nexceptions = nr;
  }

  typedef struct {
    const HcCHashFun *call_fun;
    const char *call_name;
    int global_id;
    int fn_addr_id;
    int reloc_slot;
    int64_t addend;
    unsigned blob;
  } RawRef;

  AirFunction *cf = &c->f;
  RawRef *refs = calloc(ndata ? ndata : 1, sizeof *refs);
  unsigned *uses = calloc(cf->nv ? cf->nv : 1, sizeof *uses);
  raw->raw_calls = calloc(cf->nv ? cf->nv : 1, sizeof *raw->raw_calls);
  c->addresses = calloc(cf->nv ? cf->nv : 1, sizeof *c->addresses);
  if (!refs || !uses || !raw->raw_calls || !c->addresses) goto fail;

  for (unsigned i = 0; i < ndata; ++i) {
    refs[i].global_id = -1;
    refs[i].fn_addr_id = -1;
    refs[i].blob = UINT_MAX;
    const DataItem *d = data + i;
    if (!d->misc || (d->kind != DK_SHORT && d->kind != DK_RELOC)) continue;
    const HcCHash *h = (const HcCHash *)(uintptr_t)CL_MiscHi(d->misc);
    if (!h) continue;
    refs[i].reloc_slot = (d->kind == DK_RELOC);
    refs[i].addend = (int64_t)(int32_t)(uint32_t)d->misc->str_len;
    const char *label = air_jvm_image_ident((const char *)h->str);
    if (h->type & HC_HTT_FUN) {
      const HcCHashFun *dest = (const HcCHashFun *)h;
      if (label) {
        refs[i].call_fun = dest;
        refs[i].call_name = label;
        if (!refs[i].addend && air_jvm_bucket_has(m->table, h)) {
          int fid = air_jvm_image_id(dest);
          if (fid >= 0) refs[i].fn_addr_id = fid;
        }
      }
    } else if (h->type & HC_HTT_EXPORT_SYS_SYM) {
      if (label) refs[i].call_name = label;
      if (air_jvm_bucket_has(m->table, h)) {
        int gid = air_jvm_image_address(h);
        if (gid >= 0) refs[i].global_id = gid;
      }
    } else if (h->type & HC_HTT_GLBL_VAR) {
      if (air_jvm_bucket_has(m->table, h)) {
        int gid = air_jvm_image_address(h);
        if (gid >= 0) refs[i].global_id = gid;
      }
    }
  }

  air_jvm_uses(cf, uses);

  for (unsigned i = 0; i < cf->nv; ++i) {
    AirValue *v = &cf->v[i];
    if (v->op != AIR_LOAD || (v->aux & ~16) != 8) continue;
    const AirValue *p = &cf->v[v->a];
    if (p->op != AIR_DATA_ADDR || p->imm || (unsigned)p->aux >= ndata) continue;
    RawRef ref = refs[p->aux];
    if (!ref.reloc_slot || (!ref.call_name && ref.global_id < 0)) continue;
    --uses[v->a];
    if (ref.global_id >= 0 && !ref.call_fun && uses[i]) {
      /* Could be a global variable OR an exported C function symbol. */
      int used_as_call = 0;
      for (unsigned j = 0; j < cf->nv; ++j)
        if (cf->v[j].op == AIR_CALL && !cf->calls[cf->v[j].aux].is_short && cf->v[j].a == i)
          used_as_call = 1;
      if (used_as_call && ref.call_name) {
        *v = (AirValue){.op = AIR_SHORT_ADDR, .type = AIR_I64, .aux = p->aux, .line = v->line};
      } else {
        c->addresses[c->naddresses++] = (AirJvmBinding){i, (unsigned)ref.global_id};
        *v = (AirValue){.op = ref.addend ? AIR_DATA_ADDR : AIR_SHORT_ADDR,
                        .type = AIR_I64, .aux = p->aux, .line = v->line, .imm = ref.addend};
      }
    } else {
      *v = (AirValue){.op = AIR_SHORT_ADDR, .type = AIR_I64, .aux = p->aux, .line = v->line};
    }
  }

  for (unsigned i = 0; i < cf->nv; ++i) {
    AirValue *v = &cf->v[i];
    if (v->op == AIR_CALL) {
      AirCall *call = &cf->calls[v->aux];
      unsigned idx = (unsigned)call->short_data_idx;
      if (!call->is_short) {
        const AirValue *p = &cf->v[v->a];
        idx = (p->op == AIR_SHORT_ADDR && !p->imm) ? (unsigned)p->aux : ndata;
      }
      if (call->is_short && (call->short_data_idx == JVM_BEGIN_ARGV ||
                             call->short_data_idx == JVM_END_ARGV ||
                             call->short_data_idx == JVM_REQUIRE_ARGV)) {
        const char *helper = call->short_data_idx == JVM_BEGIN_ARGV ? "$beginArgv"
                           : call->short_data_idx == JVM_END_ARGV   ? "$endArgv"
                                                                    : "$requireArgv";
        call->is_vararg = 0;
        call->has_vargc_val = 0;
        call->vargc_imm = 0;
        raw->raw_calls[raw->nraw_calls++] = (AirJvmRawCall){NULL, helper, i};
      } else if (idx < ndata && refs[idx].call_name) {
        call->is_vararg = 0;
        call->has_vargc_val = 0;
        call->vargc_imm = 0;
        raw->raw_calls[raw->nraw_calls++] = (AirJvmRawCall){
            refs[idx].call_fun, refs[idx].call_name, i};
      } else if (!call->is_short) {
        const AirValue *p = &cf->v[v->a];
        if (!uses[i] && call->nargs <= 1 && p->op == AIR_DATA_ADDR && !p->imm &&
            (unsigned)p->aux < ndata && data[p->aux].kind == DK_BYTES &&
            data[p->aux].bytes && data[p->aux].len >= 1 && data[p->aux].len <= 32) {
          static const unsigned char x64_pro[6] = {0x55, 0x66, 0x48, 0x0f, 0x7e, 0xc5};
          static const unsigned char arm_pro[4] = {0xfd, 0x7b, 0xbf, 0xa9};
          static const unsigned char arm_epi[8] = {0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 0x03, 0x5f, 0xd6};
          static const unsigned char arm_ret[4] = {0xc0, 0x03, 0x5f, 0xd6};
          static const unsigned char arm_yield[4] = {0x3f, 0x20, 0x03, 0xd5};
          static const unsigned char arm_nop[4] = {0x1f, 0x20, 0x03, 0xd5};
          static const unsigned char rv_ret[4] = {0x67, 0x80, 0x00, 0x00};
          static const unsigned char rv_pause[4] = {0x0f, 0x00, 0x00, 0x01};
          static const unsigned char rv_nop[4] = {0x13, 0x00, 0x00, 0x00};
          const unsigned char *b = data[p->aux].bytes;
          size_t blen = data[p->aux].len, lo = 0, hi = blen;
          int ok_wrap = 0, is_pause = 0;
          if (blen >= 8 && !memcmp(b, x64_pro, 6) && b[blen - 2] == 0x5d && b[blen - 1] == 0xc3) {
            lo = 6; hi = blen - 2; ok_wrap = 1;
          } else if (b[blen - 1] == 0xc3) {
            lo = 0; hi = blen - 1; ok_wrap = 1;
          }
          for (size_t k = lo; ok_wrap && k < hi; ) {
            if (k + 2 <= hi && b[k] == 0xf3 && b[k + 1] == 0x90) { is_pause = 1; k += 2; }
            else if (b[k] == 0x90) k += 1;
            else ok_wrap = 0;
          }
          if (!ok_wrap && blen >= 4 && (blen & 3) == 0) {
            int arm_ok = 0;
            is_pause = 0;
            if (blen >= 12 && !memcmp(b, arm_pro, 4) && !memcmp(b + blen - 8, arm_epi, 8)) {
              lo = 4; hi = blen - 8; arm_ok = 1;
            } else if (!memcmp(b + blen - 4, arm_ret, 4)) {
              lo = 0; hi = blen - 4; arm_ok = 1;
            }
            for (size_t k = lo; arm_ok && k < hi; k += 4) {
              if (!memcmp(b + k, arm_yield, 4)) is_pause = 1;
              else if (memcmp(b + k, arm_nop, 4)) arm_ok = 0;
            }
            ok_wrap = arm_ok;
          }
          if (!ok_wrap && blen >= 4 && (blen & 1) == 0) {
            int rv_ok = 0;
            is_pause = 0;
            if (blen >= 4 && !memcmp(b + blen - 4, rv_ret, 4)) {
              lo = 0; hi = blen - 4; rv_ok = 1;
            } else if (b[blen - 2] == 0x82 && b[blen - 1] == 0x80) {
              lo = 0; hi = blen - 2; rv_ok = 1;
            }
            for (size_t k = lo; rv_ok && k < hi; ) {
              if (k + 4 <= hi && !memcmp(b + k, rv_pause, 4)) { is_pause = 1; k += 4; }
              else if (k + 4 <= hi && !memcmp(b + k, rv_nop, 4)) k += 4;
              else if (k + 2 <= hi && b[k] == 0x01 && b[k + 1] == 0x00) k += 2;
              else rv_ok = 0;
            }
            ok_wrap = rv_ok;
          }
          if (ok_wrap) {
            if (uses[v->a]) --uses[v->a];
            if (is_pause) {
              if (!raw->raw_calls) {
                raw->raw_calls = calloc(cf->nv, sizeof *raw->raw_calls);
                if (!raw->raw_calls) goto fail;
              }
              call->is_short = 1;
              call->nargs = 0;
              call->is_vararg = 0;
              call->has_vargc_val = 0;
              call->vargc_imm = 0;
              raw->raw_calls[raw->nraw_calls++] = (AirJvmRawCall){NULL, "$onSpinWait", i};
              continue;
            }
            v->op = AIR_NOP;
            continue;
          }
        }
        call->is_vararg = 0;
        call->has_vargc_val = 0;
        call->vargc_imm = 0;
        if (!c->managed_calls) {
          c->managed_calls = calloc(cf->nv, sizeof *c->managed_calls);
          if (!c->managed_calls) goto fail;
        }
        c->managed_calls[c->nmanaged_calls++] = i;
      } else {
        raw->drop_why = "unbound_call";
        goto fail;
      }
    } else if (v->op == AIR_SHORT_ADDR || v->op == AIR_DATA_ADDR) {
      if (!uses[i]) {
        v->op = AIR_NOP;
      } else if (v->op == AIR_DATA_ADDR && (unsigned)v->aux < ndata &&
                 data[v->aux].kind == DK_BYTES) {
        if (!c->blobs) {
          c->blobs = calloc(cf->nv, sizeof *c->blobs);
          if (!c->blobs) goto fail;
        }
        unsigned *blob = &refs[v->aux].blob;
        if (*blob == UINT_MAX && !air_jvm_capture_blob(m, &data[v->aux], blob)) goto fail;
        c->blobs[c->nblobs++] = (AirJvmBinding){i, *blob};
      } else if (v->op == AIR_SHORT_ADDR && !v->imm && (unsigned)v->aux < ndata &&
                 !refs[v->aux].reloc_slot && refs[v->aux].global_id >= 0) {
        c->addresses[c->naddresses++] = (AirJvmBinding){i, (unsigned)refs[v->aux].global_id};
        v->op = AIR_DATA_ADDR;
        v->imm = refs[v->aux].addend;
      } else if (v->op == AIR_SHORT_ADDR && !v->imm && (unsigned)v->aux < ndata &&
                 refs[v->aux].fn_addr_id >= 0) {
        int only_call = 1;
        for (unsigned j = 0; j < cf->nv; ++j) {
          if (cf->v[j].op == AIR_CALL && !cf->calls[cf->v[j].aux].is_short && cf->v[j].a == i)
            continue;
          if ((cf->v[j].a == i || cf->v[j].b == i || cf->v[j].c == i) && cf->v[j].op != AIR_NOP) {
            only_call = 0; break;
          }
        }
        for (unsigned j = 0; only_call && j < cf->ncall_args; ++j)
          if (cf->call_args[j].val == i) only_call = 0;
        if (!only_call) {
          c->addresses[c->naddresses++] =
              (AirJvmBinding){i, (unsigned)(JVM_KERNEL_FN_BASE + refs[v->aux].fn_addr_id)};
          v->op = AIR_DATA_ADDR;
          v->imm = 0;
        }
      }
    }
  }

  free(refs);
  free(uses);
  c->symbol = fun;
  raw->ok = 1;
  return;

fail:
  saved_why = raw->drop_why ? raw->drop_why : "bind_fail";
  free(refs);
  free(uses);
  air_jvm_drop_raw(raw);
  raw->drop_why = saved_why;
}


static int air_jvm_val_used(const AirFunction *f, unsigned val_id) {
  for (unsigned j = 0; j < f->nv; ++j)
    if (f->v[j].op != AIR_NOP &&
        (f->v[j].a == val_id || f->v[j].b == val_id || f->v[j].c == val_id))
      return 1;
  for (unsigned j = 0; j < f->ncall_args; ++j)
    if (f->call_args[j].val == val_id) return 1;
  for (unsigned b = 0; b < f->nb; ++b)
    if (air_exit_has_value(f->block[b].exit) && f->block[b].result == val_id)
      return 1;
  return 0;
}

typedef struct {
  AirJvmImport *imports;
  char (*owners)[64];
  char (*names)[192];
  char (*descs)[80];
  size_t count, cap;
} AirJvmImpTable;

static int air_jvm_imp_intern(AirJvmImpTable *t, const char *cls,
                              const char *name, const char *desc,
                              uint64_t j_mask, unsigned *out_idx) {
  for (size_t p = 0; p < t->count; ++p) {
    if (!strcmp(t->owners[p], cls) && !strcmp(t->names[p], name) &&
        !strcmp(t->descs[p], desc)) {
      *out_idx = (unsigned)p;
      return 1;
    }
  }
  if (t->count == t->cap) {
    size_t ncap = t->cap * 2;
    AirJvmImport *ni = realloc(t->imports, ncap * sizeof *ni);
    char (*no)[64] = realloc(t->owners, ncap * sizeof *no);
    char (*nn)[192] = realloc(t->names, ncap * sizeof *nn);
    char (*nd)[80] = realloc(t->descs, ncap * sizeof *nd);
    if (!ni || !no || !nn || !nd) return 0;
    t->imports = ni; t->owners = no; t->names = nn; t->descs = nd; t->cap = ncap;
    for (size_t q = 0; q < t->count; ++q) {
      t->imports[q].class_name = t->owners[q];
      t->imports[q].method_name = t->names[q];
      t->imports[q].descriptor = t->descs[q];
    }
  }
  size_t p = t->count++;
  strcpy(t->owners[p], cls);
  snprintf(t->names[p], sizeof t->names[p], "%s", name);
  strcpy(t->descs[p], desc);
  t->imports[p] = (AirJvmImport){t->owners[p], t->names[p], t->descs[p], j_mask};
  *out_idx = (unsigned)p;
  return 1;
}

static int air_jvm_kernel_compile_batch(const char *owner, int batch_id,
                                        const unsigned *ids, size_t n,
                                        AirMachineCode *code_out,
                                        AirCompileError *diag_out) {
  AirJvmImage *img = &air_jvm_image;
  AirJvmModuleCapture *m = &air_jvm_module;
  AirJvmMethod methods[JVM_KERNEL_BATCH];
  AirJvmImpTable imps = {.cap = 256};
  int ok = 0;

  memset(methods, 0, sizeof methods);
  imps.imports = calloc(imps.cap, sizeof *imps.imports);
  imps.owners = calloc(imps.cap, sizeof *imps.owners);
  imps.names = calloc(imps.cap, sizeof *imps.names);
  imps.descs = calloc(imps.cap, sizeof *imps.descs);
  if (!imps.imports || !imps.owners || !imps.names || !imps.descs) goto done;

  for (size_t i = 0; i < n; ++i) {
    AirJvmRawNode *raw = &img->raw[ids[i]];
    AirJvmCapture *c = &raw->body;
    AirJvmBinding *calls = raw->nraw_calls ? calloc(raw->nraw_calls, sizeof *calls) : NULL;
    AirJvmBinding *addrs = c->naddresses ? calloc(c->naddresses, sizeof *addrs) : NULL;
    if ((raw->nraw_calls && !calls) || (c->naddresses && !addrs)) { free(calls); free(addrs); goto done; }
    size_t ncalls = 0, naddrs = 0;

    for (size_t k = 0; k < raw->nraw_calls; ++k) {
      const HcCHashFun *dest = raw->raw_calls[k].fun;
      const char *dname = raw->raw_calls[k].name;
      unsigned val_id = raw->raw_calls[k].value;
      const AirCall *site = &c->f.calls[c->f.v[val_id].aux];
      int tid = dest ? air_jvm_image_id(dest) : -1;
      char cls[64], desc[80];
      uint64_t j_mask = 0;
      int direct_ok = 0;
      if (!strcmp(dname, "throw") && site->nargs == 2) {
        strcpy(cls, "aiwnios/runtime/GuestExceptions");
        dname = "raise";
        strcpy(desc, "(JJ)J");
        direct_ok = 1;
      } else if (!strcmp(dname, "$onSpinWait")) {
        strcpy(cls, "java/lang/Thread");
        dname = "onSpinWait";
        strcpy(desc, "()V");
        direct_ok = 1;
      } else if (dname[0] == '$') {
        snprintf(cls, sizeof cls, "aiwnios/runtime/BoundedLinks");
        dname = dname + 1;
        if (!strcmp(dname, "beginArgv")) { strcpy(desc, "(J)J"); j_mask = 0; }
        else if (!strcmp(dname, "endArgv")) { strcpy(desc, "(J)V"); j_mask = 1; }
        else if (!strcmp(dname, "allocateFrame")) { strcpy(desc, "(JJ)J"); j_mask = 0; }
        else if (!strcmp(dname, "freeFrame")) { strcpy(desc, "(J)V"); j_mask = 0; }
        else { strcpy(desc, "(JJ)V"); j_mask = 2; }
        direct_ok = 1;
      } else if (strcmp(dname, "ExpandBuf") && tid >= 0 && img->raw[tid].batch >= 0 && dest &&
                 air_jvm_kernel_descriptor(dest, desc, sizeof desc)) {
        unsigned target_argc = dest->arg_cnt + 2 * !!(dest->base.flags & HC_F_DOT_DOT_DOT);
        int target_void = air_jvm_holyc_raw(dest->return_class) == RT_U0;
        int target_f64 = air_jvm_holyc_raw(dest->return_class) == RT_F64;
        if (site->nargs == target_argc && (!!site->ret_f64 == target_f64)) {
          int val_used = target_void && air_jvm_val_used(&c->f, val_id);
          if (!val_used && img->raw[tid].batch != batch_id) {
            snprintf(cls, sizeof cls, "HcrtKernel_%d", img->raw[tid].batch);
            j_mask = air_jvm_desc_j_mask(desc);
            direct_ok = 1;
          }
        }
      }
      if (!direct_ok) {
        int val_used = air_jvm_val_used(&c->f, val_id);
        int is_void = !val_used && dest && air_jvm_holyc_raw(dest->return_class) == RT_U0;
        if (!air_jvm_callsite_descriptor(&c->f, val_id, is_void, desc, sizeof desc, &j_mask)) {
          free(calls); free(addrs); goto done;
        }
        snprintf(cls, sizeof cls, "aiwnios/runtime/KernelHost");
      }
      /* Always route through AirJvmImport (even for same-batch callees) so
       * frame_borrow_args permits passing &local_var to any callee. */
      unsigned p = 0;
      if (!air_jvm_imp_intern(&imps, cls, dname, desc, j_mask, &p)) {
        free(calls); free(addrs); goto done;
      }
      calls[ncalls++] = (AirJvmBinding){val_id, (unsigned)n + p};
    }

    for (size_t k = 0; k < c->naddresses; ++k) {
      unsigned idx = c->addresses[k].index;
      char mname[192];
      if (idx >= JVM_KERNEL_FN_BASE) {
        const HcCHashFun *fn = img->nodes[idx - JVM_KERNEL_FN_BASE].fun;
        snprintf(mname, sizeof mname, "fn_%s", air_jvm_image_name(fn));
      } else {
        snprintf(mname, sizeof mname, "global_%s", (const char *)img->data[idx].symbol->str);
      }
      const char *cls = "aiwnios/runtime/KernelHost";
      const char *desc = "()J";
      unsigned p = 0;
      if (!air_jvm_imp_intern(&imps, cls, mname, desc, 0, &p)) {
        free(calls); free(addrs); goto done;
      }
      addrs[naddrs++] = (AirJvmBinding){c->addresses[k].value, p};
    }

    methods[i] = (AirJvmMethod){
        .name = air_jvm_image_name(c->symbol),
        .function = &c->f,
        .calls = calls,
        .ncalls = ncalls,
        .addresses = addrs,
        .naddresses = naddrs,
        .blobs = c->blobs,
        .nblobs = c->nblobs,
        .managed_calls = c->managed_calls,
        .nmanaged_calls = c->nmanaged_calls,
        .exceptions = c->exceptions, .nexceptions = c->nexceptions,
        .returns_void = air_jvm_holyc_raw(c->symbol->return_class) == RT_U0};
  }

  ok = air_compile_jvm_module_with_data(owner, methods, n, NULL, 0, NULL, 0,
                                        imps.imports, imps.count, m->blobs, m->nblobs, 1, code_out, diag_out);

done:
  for (size_t i = 0; i < n; ++i) {
    free((void *)methods[i].calls);
    free((void *)methods[i].addresses);
  }
  free(imps.imports);
  free(imps.owners);
  free(imps.names);
  free(imps.descs);
  return ok;
}

static int air_jvm_lower_heap_frame(AirJvmRawNode *raw) {
  AirJvmCapture *c = &raw->body;
  AirFunction *f = &c->f;
  if (f->nb == 0 || f->frame_size < 0 || f->neg_span < 0 || f->extra_frame < 0) return 0;
  unsigned lower = (unsigned)f->frame_size;
  uint64_t upper = (((uint64_t)f->neg_span + 16 + 15) & ~15ULL) +
                   (((uint64_t)f->extra_frame + 15) & ~15ULL);
  unsigned pad = (unsigned)((((uint64_t)lower + 15) & ~15ULL) - lower);
  uint64_t total = (uint64_t)lower + upper;
  if (total == 0 || total > (1024 * 1024)) return 0;

  unsigned nfa = 0, nret = 0;
  for (unsigned i = 0; i < f->nv; ++i)
    if (f->v[i].op == AIR_FRAME_ADDR) ++nfa;
  if (nfa == 0) return 0;
  for (unsigned b = 0; b < f->nb; ++b)
    if (f->block[b].exit == AIR_RET) ++nret;

  unsigned new_nv_cap = f->nv + 7 + 2 * nfa + 2 * nret + 8;
  unsigned new_ncalls_cap = f->ncalls + 1 + nret;
  unsigned new_ncargs_cap = f->ncall_args + 2 + nret;
  unsigned new_nvars_cap = f->nvars + 2;
  size_t new_nraw_cap = raw->nraw_calls + 1 + nret;

  AirValue *nv = calloc(new_nv_cap, sizeof *nv);
  AirCall *nc = calloc(new_ncalls_cap, sizeof *nc);
  AirCallArg *nca = calloc(new_ncargs_cap, sizeof *nca);
  AirVar *nvars_arr = calloc(new_nvars_cap, sizeof *nvars_arr);
  AirJvmRawCall *nrc = calloc(new_nraw_cap, sizeof *nrc);
  unsigned *map = calloc(f->nv ? f->nv : 1, sizeof *map);
  if (!nv || !nc || !nca || !nvars_arr || !nrc || !map) {
    free(nv); free(nc); free(nca); free(nvars_arr); free(nrc); free(map);
    return 0;
  }
  if (f->ncalls) memcpy(nc, f->calls, f->ncalls * sizeof *nc);
  if (f->ncall_args) memcpy(nca, f->call_args, f->ncall_args * sizeof *nca);
  if (f->nvars) memcpy(nvars_arr, f->vars, f->nvars * sizeof *nvars_arr);
  if (raw->nraw_calls) memcpy(nrc, raw->raw_calls, raw->nraw_calls * sizeof *nrc);

  unsigned vslot_raw = f->nvars++;
  unsigned vslot_low = f->nvars++;
  nvars_arr[vslot_raw].type = AIR_I64;
  nvars_arr[vslot_low].type = AIR_I64;
  free(f->vars);
  f->vars = nvars_arr;
  f->varcap = new_nvars_cap;
  unsigned out_nv = 0, out_nc = f->ncalls, out_nca = f->ncall_args;
  size_t out_nrc = raw->nraw_calls;

  for (unsigned b = 0; b < f->nb; ++b) {
    unsigned old_start = f->block[b].start, old_end = f->block[b].end;
    unsigned new_start = out_nv;

    if (b == 0) {
      unsigned v_tot = out_nv++;
      nv[v_tot] = (AirValue){.op = AIR_IMM, .type = AIR_I64, .imm = total};
      unsigned v_pad = out_nv++;
      nv[v_pad] = (AirValue){.op = AIR_IMM, .type = AIR_I64, .imm = pad};
      unsigned arg0 = out_nca;
      nca[out_nca++] = (AirCallArg){.val = v_tot, .is_f64 = 0};
      nca[out_nca++] = (AirCallArg){.val = v_pad, .is_f64 = 0};
      unsigned ci = out_nc++;
      nc[ci] = (AirCall){.arg_start = arg0, .nargs = 2, .is_short = 1};
      unsigned v_raw = out_nv++;
      nv[v_raw] = (AirValue){.op = AIR_CALL, .type = AIR_I64, .aux = (int)ci};
      nrc[out_nrc++] = (AirJvmRawCall){NULL, "$allocateFrame", v_raw};
      unsigned v_setr = out_nv++;
      nv[v_setr] = (AirValue){.op = AIR_VSET, .type = AIR_I64, .a = v_raw, .imm = vslot_raw};
      unsigned v_low = out_nv++;
      nv[v_low] = (AirValue){.op = AIR_ADD, .type = AIR_I64, .a = v_raw, .b = v_pad};
      unsigned v_setl = out_nv++;
      nv[v_setl] = (AirValue){.op = AIR_VSET, .type = AIR_I64, .a = v_low, .imm = vslot_low};
    }

    for (unsigned oid = old_start; oid < old_end; ++oid) {
      AirValue orig = f->v[oid];
      if (orig.op == AIR_FRAME_ADDR) {
        unsigned v_base = out_nv++;
        nv[v_base] = (AirValue){.op = AIR_VGET, .type = AIR_I64, .imm = vslot_low, .line = orig.line};
        unsigned v_off = out_nv++;
        nv[v_off] = (AirValue){.op = AIR_IMM, .type = AIR_I64, .imm = orig.imm + (uint64_t)lower, .line = orig.line};
        unsigned v_addr = out_nv++;
        nv[v_addr] = (AirValue){.op = AIR_ADD, .type = AIR_I64, .a = v_base, .b = v_off, .line = orig.line};
        map[oid] = v_addr;
      } else {
        unsigned nid = out_nv++;
        nv[nid] = orig;
        map[oid] = nid;
      }
    }

    if (f->block[b].exit == AIR_RET) {
      unsigned v_getr = out_nv++;
      nv[v_getr] = (AirValue){.op = AIR_VGET, .type = AIR_I64, .imm = vslot_raw};
      unsigned arg0 = out_nca;
      nca[out_nca++] = (AirCallArg){.val = v_getr, .is_f64 = 0};
      unsigned ci = out_nc++;
      nc[ci] = (AirCall){.arg_start = arg0, .nargs = 1, .is_short = 1};
      unsigned v_free = out_nv++;
      nv[v_free] = (AirValue){.op = AIR_CALL, .type = AIR_I64, .aux = (int)ci};
      nrc[out_nrc++] = (AirJvmRawCall){NULL, "$freeFrame", v_free};
    }

    f->block[b].start = new_start;
    f->block[b].end = out_nv;
  }

  for (unsigned oid = 0; oid < f->nv; ++oid) {
    if (f->v[oid].op == AIR_FRAME_ADDR) continue;
    AirValue *v = &nv[map[oid]];
    if (v->op == AIR_CALL) {
      if (!nc[v->aux].is_short && v->a < f->nv) v->a = map[v->a];
      continue;
    }
    int arity = air_arity(v->op);
    if (arity >= 1 && v->a < f->nv) v->a = map[v->a];
    if (arity >= 2 && v->b < f->nv) v->b = map[v->b];
    if (arity == 3 && v->c < f->nv) v->c = map[v->c];
  }
  for (unsigned k = 0; k < f->ncalls; ++k)
    if (nc[k].has_vargc_val && nc[k].vargc_val < f->nv) nc[k].vargc_val = map[nc[k].vargc_val];
  for (unsigned k = 0; k < f->ncall_args; ++k)
    if (nca[k].val < f->nv) nca[k].val = map[nca[k].val];
  for (unsigned b = 0; b < f->nb; ++b) {
    if (air_exit_has_value(f->block[b].exit) && f->block[b].result < f->nv)
      f->block[b].result = map[f->block[b].result];
  }
  for (size_t k = 0; k < raw->nraw_calls; ++k) nrc[k].value = map[nrc[k].value];
  for (size_t k = 0; k < c->naddresses; ++k) c->addresses[k].value = map[c->addresses[k].value];
  for (size_t k = 0; k < c->nblobs; ++k) c->blobs[k].value = map[c->blobs[k].value];
  for (size_t k = 0; k < c->nmanaged_calls; ++k) c->managed_calls[k] = map[c->managed_calls[k]];

  free(f->v); f->v = nv; f->nv = out_nv; f->vcap = new_nv_cap;
  free(f->calls); f->calls = nc; f->ncalls = out_nc; f->callcap = new_ncalls_cap;
  free(f->call_args); f->call_args = nca; f->ncall_args = out_nca; f->call_argcap = new_ncargs_cap;
  free(raw->raw_calls); raw->raw_calls = nrc; raw->nraw_calls = out_nrc;
  free(map);
  f->frame_size = 0;
  f->neg_span = 0;
  f->extra_frame = 0;
  return 1;
}

static void air_jvm_image_emit_kernel(void) {
  AirJvmImage *img = &air_jvm_image;
  AirJvmModuleCapture *m = &air_jvm_module;
  char path[4096];
  if (snprintf(path, sizeof path, "%s/kernel.tsv", img->dir) >= (int)sizeof path) return;
  FILE *manifest = fopen(path, "wx");
  if (!manifest) return;
  fprintf(manifest, "AIWNIOS-AIR-KERNEL-1\n");

  unsigned *eligible = calloc(img->count ? img->count : 1, sizeof *eligible);
  if (!eligible) { fclose(manifest); return; }
  size_t ne = 0;
  for (size_t i = 0; i < img->count; ++i) {
    img->raw[i].batch = -1;
    if (!img->nodes[i].seen || !img->raw[i].ok) continue;
    const char *name = air_jvm_image_name(img->nodes[i].fun);
    if (!name || air_jvm_lookup_local(m->table, name, HC_HTT_FUN) != &img->nodes[i].fun->base.base.base ||
        img->nodes[i].entry != img->nodes[i].fun->exe_addr)
      continue;
    eligible[ne++] = (unsigned)i;
  }

  size_t kept = 0, dropped = 0;
  for (size_t i = 0; i < ne; ++i) {
    unsigned id = eligible[i];
    AirMachineCode probe = {0};
    AirCompileError diag = {0};
    if (air_jvm_kernel_compile_batch("HcrtKernelProbe", -2, &id, 1, &probe, &diag)) {
      eligible[kept++] = id;
    } else if (diag.message && !strcmp(diag.message, "unsupported JVM frame address use or escape") &&
               !img->raw[id].body.nexceptions && air_jvm_lower_heap_frame(&img->raw[id])) {
      free(probe.bytes);
      probe = (AirMachineCode){0};
      diag = (AirCompileError){0};
      if (air_jvm_kernel_compile_batch("HcrtKernelProbe", -2, &id, 1, &probe, &diag)) {
        eligible[kept++] = id;
      } else {
        img->raw[id].drop_why = diag.message ? diag.message : "air_emit_fail";
        ++dropped;
      }
    } else {
      img->raw[id].drop_why = diag.message ? diag.message : "air_emit_fail";
      ++dropped;
    }
    free(probe.bytes);
  }
  if (getenv("AIWN_AIR_JVM_KERNEL_DIAG")) {
    for (size_t i = 0; i < img->count; ++i)
      if (img->nodes[i].seen && img->raw[i].drop_why)
        fprintf(stderr, "kernel-drop\t%s\t%s\n", air_jvm_image_name(img->nodes[i].fun), img->raw[i].drop_why);
  }
  ne = kept;

  int nbatches = (int)((ne + JVM_KERNEL_BATCH - 1) / JVM_KERNEL_BATCH);
  for (size_t i = 0; i < ne; ++i) {
    img->raw[eligible[i]].batch = (int)(i / JVM_KERNEL_BATCH);
    img->raw[eligible[i]].batch_slot = (unsigned)(i % JVM_KERNEL_BATCH);
  }

  size_t total_emitted = 0;
  for (int b = 0; b < nbatches; ++b) {
    size_t start = (size_t)b * JVM_KERNEL_BATCH;
    size_t count = ne - start;
    if (count > JVM_KERNEL_BATCH) count = JVM_KERNEL_BATCH;
    char owner[64], file[4096];
    snprintf(owner, sizeof owner, "HcrtKernel_%d", b);
    AirMachineCode code = {0};
    AirCompileError diag = {0};
    if (air_jvm_kernel_compile_batch(owner, b, eligible + start, count, &code, &diag)) {
      if (snprintf(file, sizeof file, "%s/%s.class", img->dir, owner) < (int)sizeof file &&
          !air_jvm_write(file, &code)) {
        for (size_t i = 0; i < count; ++i) {
          const HcCHashFun *fn = img->nodes[eligible[start + i]].fun;
          char desc[32];
          air_jvm_kernel_descriptor(fn, desc, sizeof desc);
          fprintf(manifest, "%s\t%s\t%s\n", air_jvm_image_name(fn), owner, desc);
          ++total_emitted;
        }
      }
    }
    free(code.bytes);
  }

  fprintf(stderr, "air-jvm: unified HcrtKernel emitted %zu methods in %d classes (%zu skipped)\n",
          total_emitted, nbatches, dropped);
  free(eligible);
  fclose(manifest);
}


static void air_jvm_image_capture(AirJvmImageNode *node, const CLFuncInfo *info,
                                  const AirFunction *f, const DataItem *data, unsigned ndata,
                                  const AirJvmExceptionRegion *regions, size_t nr) {
  air_jvm_image_capture_raw(air_jvm_image.raw + (node - air_jvm_image.nodes),
                            node->fun, info, f, data, ndata, regions, nr);
  // Checked graph validation has no exception edges. Use projected HCRT.
  if (nr) { node->why = "requires JVM exception table"; return; }
  AirJvmModuleCapture *m = &air_jvm_module;
  AirJvmCapture *c = &node->body;
  AirJvmRequest req = {.module_methods="image", .checked_memory=1, .image=1};
  const HcCHashFun *fun = node->fun;
  const char *name = air_jvm_image_name(fun);
  /* Temporary call indices for this routine only. Resolve by the compiler's
   * symbol identity, never by spellings found in comments, macros or locals. */
  int ids[JVM_MODULE_LIMIT];
  m->nmethods = 0;
  for (unsigned i = 0; i < ndata; ++i) {
    const DataItem *d = data + i;
    if (!d->misc || (d->kind != DK_SHORT && d->kind != DK_RELOC)) continue;
    const HcCHash *h = (const HcCHash *)(uintptr_t)CL_MiscHi(d->misc);
    if (!h || !(h->type & HC_HTT_FUN) || !air_jvm_bucket_has(m->table, h)) continue;
    const HcCHashFun *dest = (const HcCHashFun *)h;
    const char *label = air_jvm_image_name(dest);
    if (!label) continue;
    int slot = air_jvm_named(label, m->methods, m->nmethods);
    if (slot >= 0) {
      if (air_jvm_image.nodes[ids[slot]].fun != dest) node->why = "ambiguous binding";
      continue;
    }
    fprintf(air_jvm_image.report, "ref\t%s\t%s\n", name, label);
    if (h->type & HC_HTF_IMPORT ||
        air_jvm_named(label, m->import_names, m->nimports) >= 0) continue;
    if (m->nmethods == JVM_MODULE_LIMIT) { node->why = "too many references"; break; }
    int id = air_jvm_image_id(dest);
    if (id < 0) return;
    ids[m->nmethods] = id;
    m->methods[m->nmethods++] = label;
  }
  if (!node->why) node->why = air_jvm_check_holyc(&req, fun, info, f);
  if (!node->why && !air_jvm_image_abi(NULL, fun)) node->why = "unknown HolyC type";
  if (node->why) return;
  const HcCMemberLst *arg = fun->base.member_lst_and_root;
  int callbacks = 0;
  for (unsigned i = 0; i < f->argc; ++i, arg = arg->next) {
    if (arg->flags & HC_MLF_FUN) {
      if (f->argc > 16 || !(node->callbacks[i] = air_jvm_image_callback(arg)) ||
          air_jvm_holyc_raw(fun->return_class) == RT_PTR) {
        node->why = "unsupported callback ABI"; return;
      }
      callbacks = 1;
    }
    if (arg->member_class->ptr_stars_cnt == 2) {
      if (f->argc != 1) { node->why = "unproven pointer cursor"; return; }
      node->checked = 2;
    } else if (arg->member_class->ptr_stars_cnt) node->checked = 1;
  }
  if (!air_jvm_clone_function(&c->f, f)) node->why = "unsupported AIR body";
  else if (!air_jvm_module_bind(c, data, ndata, callbacks)) node->why = "cannot bind symbols";
  else if (node->checked == 2 && !air_jvm_image_cursor(c)) node->why = "unproven pointer cursor";
  else if (c->nglobals) node->why = "needs guest data";
  else node->why = air_jvm_image_varargs(node, ids);
  /* A void function with only private-frame spills and no calls has no
   * observable implementation (including Cmp's prologues for empty bodies).
   * Never present it as a working API merely because it compiled. */
  if (!node->why && !c->ncalls && !c->nmanaged_calls && air_jvm_holyc_raw(fun->return_class) == RT_U0 &&
      !air_jvm_local_frame_only(&(AirJvmMethod){.function=&c->f}))
    node->why = "void body has no observable effect";
  if (node->why) return;
  // CIR has already materialized the typed argc/argv pair as two
  // ordinary words. Adapt this clone only, leaving native code unchanged.
  if (c->f.is_vararg) {
    if (air_jvm_holyc_raw(fun->return_class) == RT_PTR) {
      node->why = "variadic result may escape temporary argv storage"; return;
    }
    c->f.is_vararg = 0;
  }
  if (c->nblobs && (node->why = air_jvm_image_literals(c))) return;
  c->symbol = fun;
  if (air_jvm_holyc_raw(fun->return_class) == RT_PTR) {
    const HcCHashClass *result = fun->return_class;
    if (result->ptr_stars_cnt != 1 || node->checked == 2 ||
        result[-1].size <= 0 || result[-1].size > 65536) {
      node->why = "unknown guest pointer result type"; return;
    }
    node->owns_result = !node->checked && !callbacks && !node->argv_ops &&
        !(fun->base.flags & HC_F_DOT_DOT_DOT) && air_jvm_image_owned(c,ids);
    node->checked = 1;
    if (!node->owns_result) {
      int *parents = calloc(f->nb+1,sizeof *parents);
      if (!parents || !air_jvm_image_parents(c,parents)) node->why = "unproven guest pointer result";
      if (!node->why) node->why = air_jvm_image_lower_data(c);
      if (!node->why) node->why = air_jvm_image_lower_results(c,parents,(unsigned)result[-1].size);
      free(parents);
    }
  } else node->why = air_jvm_image_lower_data(c);
  if (!node->why && callbacks) node->why = air_jvm_lower_callbacks(node,ids);
  if (node->why) return;
  for (size_t i = 0; i < c->ncalls; ++i) {
    unsigned local = c->calls[i].index;
    c->calls[i].index = local < m->nmethods ? (unsigned)ids[local] :
                       (unsigned)(JVM_IMAGE_LIMIT + local - m->nmethods);
  }
}

/* Build each rooted subgraph using the ordinary AIR module emitter. The
 * original capture stays immutable except for the idempotent F64 adaptation.
 * Group-local method indices are assigned only after the closure is known. */
static int air_jvm_image_emit(unsigned root) {
  AirJvmImage *img = &air_jvm_image;
  AirJvmModuleCapture *m = &air_jvm_module;
  unsigned ids[JVM_MODULE_LIMIT] = {root};
  unsigned imports[JVM_MODULE_LIMIT];
  unsigned globals[JVM_MODULE_LIMIT];
  char names[JVM_MODULE_LIMIT][168];
  unsigned callbacks[JVM_MODULE_LIMIT];
  size_t nc = 0;
  AirJvmImport linked[3*JVM_MODULE_LIMIT+4];
  size_t n = 1, ni = 0, ng = 0;
  int pointer_dependency = 0, guard = 0, argv = 0;
  const char *allocator = NULL;
  int checked = img->nodes[root].checked;
  const char *name = air_jvm_image_name(img->nodes[root].fun);
  const char *why = NULL, *bad = NULL;
  for (size_t i = 0; !why && i < n; ++i) {
    AirJvmImageNode *node = img->nodes + ids[i];
    AirJvmCapture *c = &node->body;
    bad = air_jvm_image_name(node->fun);
    if (node->why) why = node->why;
    else if (!c->symbol) why = "no captured definition";
    else if (air_jvm_lookup_local(m->table, bad, HC_HTT_FUN) != &node->fun->base.base.base ||
             node->entry != node->fun->exe_addr)
      why = "rebound method";
    else if (node->checked) pointer_dependency = 1;
    if (node->argv_ops) argv = 1;
    if (!why && node->owns_result) {
      if (i || n != 1) { why = "owned result requires an independent call scope"; break; }
      AirJvmImageNode *leaf = img->nodes + c->calls[0].index;
      allocator = air_jvm_image_name(leaf->fun);
      if (!leaf->seen || !air_jvm_image_allocator(leaf->fun) ||
          air_jvm_lookup_local(m->table,allocator,HC_HTT_FUN) != &leaf->fun->base.base.base ||
          leaf->entry != leaf->fun->exe_addr) why = "rebound allocator";
      else linked[0] = (AirJvmImport){"aiwnios/runtime/LiveDataMemory$Checked","allocateResult","(JJ)J",0};
      continue;
    }
    for (size_t k = 0; !why && k < c->naddresses; ++k) {
      if (c->addresses[k].index > JVM_IMAGE_LIMIT && c->addresses[k].index < JVM_LITERAL_BASE) {
        unsigned id = c->addresses[k].index - JVM_IMAGE_LIMIT;
        size_t p = 0;
        while (p < nc && callbacks[p] != id) ++p;
        if (p == nc) callbacks[nc++] = id;
        continue;
      }
      if (c->addresses[k].index == JVM_IMAGE_LIMIT) { guard = 1; continue; }
      unsigned index = c->addresses[k].index;
      if (index < JVM_LITERAL_BASE) {
        int resolved = air_jvm_image_data_id(index);
        if (resolved < 0 || !img->available[resolved]) { why = "missing or rebound guest global"; break; }
        c->addresses[k].index = index = (unsigned)resolved;
      }
      size_t p = 0;
      while (p < ng && globals[p] != index) ++p;
      if (p == ng) {
        if (ng == JVM_MODULE_LIMIT) why = "too many guest globals";
        else globals[ng++] = index;
      }
    }
    for (size_t k = 0; !why && k < c->ncalls; ++k) {
      unsigned target = c->calls[k].index;
      if (target >= JVM_IMAGE_LIMIT) {
        unsigned idx = target - JVM_IMAGE_LIMIT;
        const HcCHash *h = m->import_symbols[idx];
        const HcCHashFun *fun = air_jvm_import_decl(h);
        int heap = checked && air_jvm_image_heap_import(fun, &m->imports[idx]) &&
                   (checked == 2 || air_jvm_image_data_operand(img->nodes[root].fun));
        if (!fun || air_jvm_lookup_local(m->table, m->import_names[idx], HC_HTT_FUN) != h ||
            !(m->imports[idx].class_name == air_jvm_memory_owner
              ? air_jvm_image_memory_import(fun,m->imports+idx)
              : heap || air_jvm_import_signature(fun, m->imports[idx].descriptor, 0)))
          why = "incompatible host import";
        else {
          size_t p = 0;
          while (p < ni && imports[p] != idx) ++p;
          if (p == ni) { imports[ni] = idx; linked[ni++] = m->imports[idx]; }
        }
      } else {
        size_t p = 0;
        while (p < n && ids[p] != target) ++p;
        if (p == n) {
          if (n == JVM_MODULE_LIMIT) why = "closure too large";
          else ids[n++] = target;
        }
      }
    }
  }
  if (!why && ng && checked == 2) why = "pointer cursor also uses guest globals";
  if (ng || argv) checked = 1;
  if (!why && pointer_dependency && !checked) why = "pointer dependency without storage";
  for (size_t i = 0; !why && checked && i < ni; ++i)
    if (strcmp(linked[i].class_name, "java/lang/Math") &&
        !(checked == 1 && linked[i].class_name == air_jvm_memory_owner) &&
        !air_jvm_image_heap_import(air_jvm_import_decl(m->import_symbols[imports[i]]), linked+i))
      why = "checked body requires pure or checked imports";
  for (size_t i = 0; !why && !checked && i < ni; ++i)
    if (linked[i].class_name == air_jvm_memory_owner) why = "memory import without checked operands";
  for (size_t i = 0; !why && i < ng; ++i) {
    if (globals[i] >= JVM_LITERAL_BASE)
      snprintf(names[i],sizeof names[i],"global_$%u",globals[i]-JVM_LITERAL_BASE);
    else snprintf(names[i],sizeof names[i],"global_%s",img->data[globals[i]].symbol->str);
    linked[ni+i] = (AirJvmImport){"aiwnios/runtime/HcrtSymbols", names[i], "()J", 0};
  }
  if (!why && guard)
    linked[ni+ng] = (AirJvmImport){"aiwnios/runtime/LiveDataMemory$Checked","borrowResult","(JJJ)J",0};
  for (size_t i = 0; !why && i < nc; ++i) {
    const AirJvmCallback *cb = img->callbacks+callbacks[i];
    linked[ni+ng+guard+i] = (AirJvmImport){"aiwnios/runtime/HcrtSymbols",cb->name,cb->descriptor,0};
  }
  if (!why && argv) {
    linked[ni+ng+guard+nc] = (AirJvmImport){"aiwnios/runtime/LiveDataMemory$Checked","beginArgv","(J)J",0};
    linked[ni+ng+guard+nc+1] = (AirJvmImport){"aiwnios/runtime/LiveDataMemory$Checked","endArgv","(J)V",0};
    linked[ni+ng+guard+nc+2] = (AirJvmImport){"aiwnios/runtime/LiveDataMemory$Checked","requireArgv","(JJ)V",0};
  }
  AirJvmMethod methods[JVM_MODULE_LIMIT] = {{0}};
  AirMachineCode code = {0};
  AirCompileError diagnostic = {0};
  if (!why) {
    m->nmethods = n;
    for (size_t i = 0; i < n; ++i) m->body[i].symbol = img->nodes[ids[i]].fun;
    for (size_t i = 0; !why && i < n; ++i) {
      AirJvmCapture c = img->nodes[ids[i]].body;
      bad = air_jvm_image_name(c.symbol);
      size_t count = c.ncalls + c.naddresses + img->nodes[ids[i]].argv_ops;
      c.calls = count ? calloc(count,sizeof *c.calls) : NULL;
      if (count && !c.calls) { img->failed = 1; why = "allocation failure"; break; }
      if (c.ncalls) memcpy(c.calls,img->nodes[ids[i]].body.calls,c.ncalls*sizeof *c.calls);
      for (size_t k = 0; k < c.ncalls; ++k) {
        unsigned target = c.calls[k].index;
        if (target >= JVM_IMAGE_LIMIT) c.calls[k].index = (unsigned)n + target - JVM_IMAGE_LIMIT;
        else for (unsigned p = 0; p < n; ++p) if (ids[p] == target) { c.calls[k].index = p; break; }
      }
      if (allocator) c.calls[0].index = (unsigned)n;
      else why = air_jvm_link_f64(m, &c);
      for (size_t k = 0; k < c.ncalls; ++k) {
        unsigned target = c.calls[k].index;
        if (target >= n) for (unsigned p = 0; p < ni; ++p)
          if (imports[p] == target - n) { c.calls[k].index = (unsigned)n + p; break; }
      }
      for (size_t k = 0; k < c.naddresses; ++k) {
        unsigned p = 0;
        if (c.addresses[k].index > JVM_IMAGE_LIMIT && c.addresses[k].index < JVM_LITERAL_BASE) {
          while (p < nc && callbacks[p] != c.addresses[k].index-JVM_IMAGE_LIMIT) ++p;
          p += (unsigned)ng + guard;
        } else while (p < ng && globals[p] != c.addresses[k].index) ++p;
        c.calls[c.ncalls++] = (AirJvmBinding){c.addresses[k].value, (unsigned)(n+ni+p)};
      }
      if (img->nodes[ids[i]].argv_ops) for (unsigned id = 0; id < c.f.nv; ++id) {
        int op = air_jvm_argv_op(&c.f,id);
        if (op) c.calls[c.ncalls++] = (AirJvmBinding){id,(unsigned)(n+ni+ng+guard+nc+(op==JVM_REQUIRE_ARGV ? 2 : op==JVM_END_ARGV))};
      }
      methods[i] = (AirJvmMethod){.name=bad, .function=&img->nodes[ids[i]].body.f,
          .calls=c.calls, .ncalls=c.ncalls,
          .returns_void=air_jvm_holyc_raw(c.symbol->return_class)==RT_U0};
      if (!why && !checked) why = air_jvm_local_frame_only(&methods[i]);
    }
  }
  char owner[192], file[4096];
  snprintf(owner, sizeof owner, "HcrtAuto_%s", name);
  if (!why) {
    bad = NULL;
    int ok = checked ?
      air_compile_jvm_module_checked(owner,methods,n,linked,ni+ng+guard+nc+3*argv+(allocator != NULL),"aiwnios/runtime/LiveDataMemory$Checked",
                                     &code,&diagnostic) :
      air_compile_jvm_module_linked(owner,methods,n,NULL,0,NULL,0,linked,ni,1,&code,&diagnostic);
    if (!ok) why = diagnostic.message ? diagnostic.message : "cannot emit class";
  }
  if (!why && (snprintf(file,sizeof file,"%s/%s.class",img->dir,owner) >= (int)sizeof file ||
               air_jvm_write(file,&code))) img->failed = 1;
  if (why) fprintf(img->report,"skip\t%s\t%s\t%s\n",name,bad ? bad : "-",why);
  else {
    air_jvm_image_abi(img->symbols, img->nodes[root].fun);
    air_jvm_image_calls(img->nodes + root);
    for (unsigned i = 0; i < 16; ++i) if (img->nodes[root].callbacks[i])
      fprintf(img->symbols,"callback\t%s\t%u\t%s\n",name,i,
              img->callbacks[img->nodes[root].callbacks[i]].name);
    for (size_t i = 0; i < ng; ++i) {
      /* '$' is valid in a JVM method but cannot name a HolyC global. */
      const char *key = names[i]+sizeof("global_")-1;
      if (globals[i] >= JVM_LITERAL_BASE) {
        unsigned id = globals[i]-JVM_LITERAL_BASE;
        if (!img->literals[id]) {
          const AirJvmBlob *literal = m->blobs+id;
          fprintf(img->symbols, "literal\t%s\t%zu\t", key, literal->size);
          for (size_t j = 0; j < literal->size; ++j) fprintf(img->symbols,"%02x",literal->bytes[j]);
          fputc('\n',img->symbols);
          img->literals[id] = 1;
        }
      }
      fprintf(img->symbols, "use\t%s\t%s\n", name, key);
    }
    fprintf(img->report,"emit\t%s\t%d\t",name,checked);
    for (size_t i = n; i > 0; --i) fprintf(img->report,"%s%s",methods[i-1].name,i==1?"":",");
    fprintf(img->report,"\t");
    if (allocator) fprintf(img->report,"%s",allocator);
    for (size_t i = 0; i < ni; ++i) fprintf(img->report,"%s%s",i?",":"",m->import_names[imports[i]]);
    fprintf(img->report,"\n");
  }
  for (size_t i = 0; i < n; ++i) free((void *)methods[i].calls);
  free(code.bytes);
  return !why;
}

static int64_t air_jvm_image_scope(void *table, int64_t op) {
  AirJvmImage *img = &air_jvm_image;
  AirJvmModuleCapture *m = &air_jvm_module;
  if (!op) {
    if (!table || m->table || !AiwnIsBootstrapBuild()) return 0;
    m->table = table;
    m->image_address = air_jvm_image_address;
    img->dir = getenv("AIWN_AIR_JVM_IMAGE");
    const char *excluded = getenv("AIWN_AIR_JVM_EXCLUDE");
    char path[4096];
    int ok = 1;
    if (!img->dir || !excluded || !(img->excludes = strdup(excluded)) ||
        snprintf(path,sizeof path,"%s/image.tsv",img->dir) >= (int)sizeof path ||
        !(img->report = fopen(path,"wx")) ||
        snprintf(path,sizeof path,"%s/symbols.tsv",img->dir) >= (int)sizeof path ||
        !(img->symbols = fopen(path,"wx")) ||
        !(img->init = calloc(JVM_IMAGE_LIMIT,sizeof *img->init)) ||
        !(img->data = calloc(JVM_IMAGE_LIMIT,sizeof *img->data)) ||
        !(img->nodes = calloc(JVM_IMAGE_LIMIT,sizeof *img->nodes)) ||
        !(img->raw = calloc(JVM_IMAGE_LIMIT,sizeof *img->raw)) ||
        air_jvm_read_imports(m,air_jvm_config()->module_imports,0)) img->failed = 1;
    if (!img->failed) {
      img->nexcluded = air_jvm_split(img->excludes,img->excluded,1,&ok);
      if (!ok || !air_jvm_image_memory_open(img,m)) img->failed = 1;
      fprintf(img->symbols,"AIWNIOS-AIR-SYMBOLS-1\n");
      fprintf(img->report,"AIWNIOS-AIR-IMAGE-1\n");
    }
    return 1;
  }
  if (m->table != table) return 1;
  size_t emitted = 0, seen = 0;
  if (op==1 && !img->failed && m->nblobs && !(img->literals=calloc(m->nblobs,1)))
    img->failed = 1;
  if (op==1 && !img->failed && !air_jvm_image_memory_seal(img,m)) img->failed = 1;
  if (op==1 && !img->failed) air_jvm_image_seal_data();
  for (size_t i = 0; op==1 && !img->failed && i < img->count; ++i)
    if (img->nodes[i].seen) { ++seen; emitted += air_jvm_image_emit((unsigned)i); }
  if (op==1 && !img->failed) air_jvm_image_emit_kernel();
  if (op==1 && !img->failed) air_jvm_seal_records();
  if (img->symbols) {
    if (op==1 && !img->failed) fprintf(img->symbols,"end\n");
    if (ferror(img->symbols)) img->failed = 1;
    if (fclose(img->symbols)) img->failed = 1;
  }
  if (img->report) {
    if (op==1 && !img->failed) fprintf(img->report,"end\t%zu\t%zu\n",seen,emitted);
    if (ferror(img->report)) img->failed = 1;
    if (fclose(img->report)) img->failed = 1;
  }
  int ok = !img->failed && op == 1;
  if (!ok) fprintf(stderr,"air-jvm: incomplete AOT image, discard generated files\n");
  else fprintf(stderr,"air-jvm: Cmp captured %zu bodies and emitted %zu classes\n",seen,emitted);
  for (size_t i = 0; i < img->count; ++i) {
    air_jvm_drop_body(&img->nodes[i].body);
    if (img->raw) air_jvm_drop_raw(&img->raw[i]);
  }
  for (size_t i = 0; i < img->ndata; ++i) free(img->init[i].v);
  free(img->init); free(img->data); free(img->nodes); free(img->raw); free(img->excludes); free(img->literals);
  *img = (AirJvmImage){0};
  air_jvm_module_drop();
  return ok;
}


static void air_jvm_install_bridge(void) {
  static _Thread_local int checked;
  if (checked) return;
  checked = 1;
  if (getenv("AIWN_AIR_JVM_IMAGE")) AiwnJvmRegisterBridge(air_jvm_image_scope, air_jvm_image_global);
  else if (air_jvm_config()->module_methods)
    AiwnJvmRegisterBridge(air_jvm_module_scope, air_jvm_module_global);
}

