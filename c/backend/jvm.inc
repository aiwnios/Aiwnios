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

static int air_jvm_holyc_result(CCmpCtrl *cc) {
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

#include "backend/jvm_module.inc"
