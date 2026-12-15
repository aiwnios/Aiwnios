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
