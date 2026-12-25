/* Development probe only, built with -DAIWN_JVM_HCRT_PROBE=ON. HCRT still
 * builds normally. The driver matches these live AIR bodies to the native
 * image's first IET_MAIN records by code offset + relocation name + addend. */
/* IET_MAIN returns are ignored by the native loader. Preserve the actual
 * TaskInit call (and its return type) but expose this thunk as Java void.
 * Nothing here defines or emulates the imported TaskInit body. */
static void hcrt_jvm_emit_task_record(const char *path, unsigned long long rip,
                                      const AirLower *al) {
  const AirFunction *f = &al->f;
  const AirValue *v = f->v;
  const AirCall *call = &f->calls[0];
  if (!call->is_short || call->is_vararg || call->ret_f64 ||
      call->has_vargc_val || call->vargc_imm ||
      call->nargs != 2 || call->arg_start != 0 || f->ncall_args != 2 ||
      f->call_args[0].val != 4 || f->call_args[1].val != 3 ||
      f->call_args[0].is_f64 || f->call_args[1].is_f64 ||
      v[0].imm || call->short_data_idx != v[0].aux || v[1].op != AIR_DATA_ADDR ||
      v[1].imm || (unsigned)v[1].aux >= (unsigned)al->ndata ||
      v[2].op != AIR_LOAD || v[2].a != 1 || v[2].aux != 24 ||
      v[3].op != AIR_IMM || v[3].imm ||
      v[4].op != AIR_LOAD || v[4].a != 2 || v[4].aux != 8 ||
      v[5].op != AIR_CALL || v[5].aux != 0 || v[5].a != 0 ||
      f->block[0].result == 0) return;
  const DataItem *d = al->data + v[1].aux;
  if (d->kind != DK_RELOC || !d->misc || strcmp(CL_RelocName(d->misc), "adam_task") ||
      CL_RelocAddend(d->misc)) return;

  AirValue values[6];
  memcpy(values, v, sizeof values);
  // A short call carries its target in AirCall and then the AIR binding;
  // the companion address value is dead and must not become a host address.
  values[0] = (AirValue){.op=AIR_NOP, .type=AIR_I64, .line=v[0].line};
  // Embedding supplies the existing live relocation cell, not a copied
  // task pointer. Keep both original loads, the zero and the original call.
  values[1] = (AirValue){.op=AIR_ARG, .type=AIR_I64, .line=v[1].line};
  uint8_t param = 0;
  AirFunction linked = *f;
  linked.v = values; linked.vcap = linked.nv;
  linked.argc = linked.param_cap = 1; linked.param_f64 = &param;
  const AirJvmImport import = {"aiwnios/runtime/HcrtTaskRuntime", "taskInit", "(JJ)J"};
  const AirJvmBinding binding = {5, 1};
  const AirJvmMethod method = {.name="run", .function=&linked,
                               .calls=&binding, .ncalls=1, .returns_void=1};
  char cls[64], file[4096];
  snprintf(cls, sizeof cls, "HcrtInit%llx", rip);
  if (snprintf(file, sizeof file, "%s/%s.class", path, cls) >= (int)sizeof file) return;
  AirMachineCode code = {0};
  AirCompileError err = {0};
  if (!air_compile_jvm_module_linked(cls, &method, 1, NULL, 0, NULL, 0,
                                    &import, 1, 1, &code, &err)) {
    fprintf(stderr, "hcrt-jvm: task-record failed %llx: %s\n", rip,
            err.message ? err.message : "cannot emit");
    return;
  }
  FILE *out = fopen(file, "wbx");
  if (out) {
    int ok = fwrite(code.bytes, 1, code.size, out) == code.size;
    if (fclose(out) || !ok) remove(file);
    else fprintf(stderr, "hcrt-jvm: task-record %llx adam_task 0 TaskInit (JJ)J\n", rip);
  } else fprintf(stderr, "hcrt-jvm: duplicate or unwritable task record at %llx\n", rip);
  free(code.bytes);
}


/* Link the actual nullary short startup thunk, not a synthetic Java call. */
static void hcrt_jvm_emit_boot_call(const char *path, unsigned long long rip,
                                    const AirFunction *f, const char *name, const char *method) {
  AirValue vals[2] = {{.op=AIR_NOP, .type=AIR_I64}, f->v[1]};
  AirFunction linked = *f;
  linked.v = vals; linked.vcap = linked.nv;
  const AirJvmImport imp = {"aiwnios/runtime/HcrtCompilerStartup", method, "()J"};
  const AirJvmBinding binding = {1,1};
  const AirJvmMethod thunk = {.name="run", .function=&linked, .calls=&binding, .ncalls=1, .returns_void=1};
  char cls[64], file[4096];
  snprintf(cls, sizeof cls, "HcrtInit%llx", rip);
  if (snprintf(file, sizeof file, "%s/%s.class", path, cls) >= (int)sizeof file) return;
  AirMachineCode code = {0};
  AirCompileError err = {0};
  if (!air_compile_jvm_module_linked(cls, &thunk, 1, NULL, 0, NULL, 0, &imp, 1, 1, &code, &err)) return;
  FILE *out = fopen(file, "wbx");
  if (out) {
    int ok = fwrite(code.bytes, 1, code.size, out) == code.size;
    if (fclose(out) || !ok) remove(file);
    else fprintf(stderr, "hcrt-jvm: boot-call %llx %s\n", rip, name);
  } else fprintf(stderr, "hcrt-jvm: duplicate or unwritable boot call at %llx\n", rip);
  free(code.bytes);
}

#include "../aiwn_sort.h"

#define HCRT_RIP_LESS(a, b) ((a) < (b))
AIWN_DEFINE_SORT(hcrt_rip_sort, uint64_t, HCRT_RIP_LESS)

static int hcrt_rip_compare(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

static void hcrt_jvm_probe(CCmpCtrl *cc, const CLFuncInfo *info,
                           const AirLower *al) {
  static _Thread_local int checked;
  static _Thread_local const char *path;
  static _Thread_local uint64_t offsets[32768];
  static _Thread_local unsigned count;
  if (!info->is_aot || cc->backend_user_data4) return;
  if (!checked) {
    checked = 1;
    path = getenv("AIWN_HCRT_JVM_PROBE_DIR");
    if (path && *path) {
      char file[4096];
      if (snprintf(file, sizeof file, "%s/request.txt", path) >= (int)sizeof file) return;
      FILE *in = fopen(file, "r");
      if (!in) return;
      unsigned long long rip;
      while (count < sizeof offsets / sizeof offsets[0] && fscanf(in, "%llx", &rip) == 1)
        offsets[count++] = rip;
      fclose(in);
      hcrt_rip_sort(offsets, count);
    }
  }
  if (!count) return;
  unsigned long long rip = (uint64_t)cc->backend_user_data3;
  uint64_t key = rip;
  if (!bsearch(&key, offsets, count, sizeof *offsets, hcrt_rip_compare)) return;

  // Closed patterns for the isolated startup test. No arbitrary calls,
  // native Aiwnios process addresses or changing ordinary compilation.
  const AirFunction *f = &al->f;
  if (f->argc || f->nb != 1 || f->nvars || f->nasms || f->npins ||
      f->block[0].exit != AIR_RET || f->block[0].start ||
      f->block[0].end != f->nv || f->is_vararg) return;
  const AirValue *v = f->v;
  unsigned indexes[2] = {0, 0}, argc = 1;
  unsigned literal_width = 0;
  unsigned long long literal_bits = 0;
  const DataItem *blob = NULL;
  const char *want0 = NULL, *want1 = NULL;
  if (f->nv == 2 && f->ncalls == 1 && f->calls[0].is_short && !f->calls[0].nargs &&
      v[0].op == AIR_SHORT_ADDR && v[1].op == AIR_CALL && !v[1].aux &&
      (unsigned)v[0].aux < (unsigned)al->ndata) {
    const DataItem *d = al->data + v[0].aux;
    if (d->kind == DK_SHORT && d->misc) {
      const char *name = CL_RelocName(d->misc);
      if (!name) return;
      static int compiler_records = -1;
      const char *method = !strcmp(name, "CmpLoadDefines") ? "loadDefines" :
                           !strcmp(name, "CmpFillTables") ? "fillTables" :
                           !strcmp(name, "CMiscInit") ? "initMisc" : NULL;
      if (method && aiwn_env_once_set(&compiler_records, "AIWN_HCRT_COMPILER_RECORDS") && !v[0].imm && !v[1].a &&
          !f->calls[0].is_vararg && !f->calls[0].has_vargc_val && !f->calls[0].vargc_imm &&
          !f->calls[0].ret_f64 && !f->ncall_args && f->calls[0].short_data_idx==v[0].aux)
        hcrt_jvm_emit_boot_call(path, rip, f, name, method);
      else fprintf(stderr, "hcrt-jvm: unresolved-startup-call %llx %s\n", rip, name);
    }
    return;
  }
  enum { MAX_VALUES = 64 };
  if (f->nv == 4 && f->ncalls == 1 && f->calls[0].nargs == 1 &&
      !f->calls[0].is_short && !f->calls[0].is_vararg && !f->calls[0].has_vargc_val &&
      !f->calls[0].vargc_imm && !f->calls[0].ret_f64 && !f->calls[0].arg_start &&
      f->ncall_args == 1 && !f->call_args[0].is_f64 &&
      v[0].op == AIR_DATA_ADDR && !v[0].imm && (unsigned)v[0].aux < (unsigned)al->ndata &&
      v[1].op == AIR_LOAD && v[1].a == 0 && v[1].aux == 24 &&
      v[2].op == AIR_SHORT_ADDR && !v[2].imm && (unsigned)v[2].aux < (unsigned)al->ndata &&
      v[3].op == AIR_CALL && v[3].a == 1 && !v[3].aux && f->call_args[0].val == 2) {
    const DataItem *d = al->data + v[0].aux, *target = al->data + v[2].aux;
    if (d->kind != DK_RELOC || !d->misc || target->kind != DK_SHORT || !target->misc ||
        CL_RelocAddend(d->misc) || CL_MiscLo(target->misc)) return;
    const char *service = CL_RelocName(d->misc), *guest = CL_RelocName(target->misc);
    if (!service || !guest) return;
    static int kb_record = -1, ms_record = -1;
    if ((!strcmp(service, "SetKBCallback") && !strcmp(guest, "KBCb") &&
         aiwn_env_once_set(&kb_record, "AIWN_HCRT_KEYBOARD_RECORD")) ||
        (!strcmp(service, "SetMSCallback") && !strcmp(guest, "HMSSet4") &&
         aiwn_env_once_set(&ms_record, "AIWN_HCRT_MOUSE_RECORD"))) {
      // Preserve the relocation load and original indirect call. Only the
      // external service and symbolic guest address become managed handles.
      indexes[1] = 2;
      argc = 2;
      want0 = service; want1 = guest;
    } else {
      fprintf(stderr, "hcrt-jvm: unresolved-callback %llx %s %s\n", rip, service, guest);
      return;
    }
  } else if (f->nv == 9 && f->ncalls) {
    // SetGs(&cpu_structs[0]): raw AIR has a long-carrier indirect call.
    if (f->ncalls != 1 || f->ncall_args != 1 || f->call_args[0].val != 7 ||
        f->call_args[0].is_f64 || f->calls[0].is_short || f->calls[0].is_vararg ||
        f->calls[0].nargs != 1 || f->calls[0].arg_start != 0 ||
        v[3].op != AIR_LOAD || v[3].a != 2 || v[3].aux != 24 ||
        v[4].op != AIR_IMM || v[4].imm || v[5].op != AIR_IMM || v[5].imm != 272 ||
        v[6].op != AIR_MUL || v[6].a != 4 || v[6].b != 5 ||
        v[7].op != AIR_ADD || v[7].a != 3 || v[7].b != 6 ||
        v[8].op != AIR_CALL || v[8].a != 1 || v[8].aux != 0) return;
    indexes[1] = 2;
    argc = 2;
    want0 = "SetGs"; want1 = "cpu_structs";
  } else if (f->nv == 8 && f->ncalls) {
    // aiwnios_boot_task=__CAlloc(sizeof CTask), with the default heap (0).
    // Only the two relocation cells may change. In particular do not replace
    // the real size, the AIR_CALL, or the store of its result.
    if (f->ncalls != 1 || f->ncall_args != 2 || f->calls[0].is_short ||
        f->calls[0].is_vararg || f->calls[0].ret_f64 || f->calls[0].nargs != 2 ||
        f->calls[0].arg_start != 0 || f->call_args[0].val != 4 ||
        f->call_args[1].val != 5 || f->call_args[0].is_f64 || f->call_args[1].is_f64 ||
        v[3].op != AIR_LOAD || v[3].a != 2 || v[3].aux != 24 ||
        v[4].op != AIR_IMM || v[4].imm != 3126 || v[5].op != AIR_IMM || v[5].imm ||
        v[6].op != AIR_CALL || v[6].a != 3 || v[6].aux != 0 ||
        v[7].op != AIR_STORE || v[7].a != 1 || v[7].b != 6 || v[7].aux != 8) return;
    indexes[1] = 2;
    argc = 2;
    want0 = "aiwnios_boot_task"; want1 = "__CAlloc";
  } else if (f->nv == 6 && !f->ncalls && v[0].op == AIR_DATA_ADDR &&
             v[2].op == AIR_DATA_ADDR && v[3].op == AIR_LOAD && v[3].a == 2 &&
             v[4].op == AIR_LOAD && v[4].a == 3 && v[5].op == AIR_STORE &&
             v[5].a == 1 && v[5].b == 4) {
    if (v[3].aux != 24 || v[4].aux != 8 || v[5].aux != 8) return;
    indexes[1] = 2;
    argc = 2;
    want0 = "adam_task"; want1 = "aiwnios_boot_task";
  } else if (f->nv == 6 && f->ncalls == 1) {
    if (f->calls[0].is_short && v[0].op == AIR_SHORT_ADDR &&
        v[0].aux >= 0 && v[0].aux < al->ndata && al->data[v[0].aux].kind == DK_SHORT &&
        al->data[v[0].aux].misc && CL_RelocName(al->data[v[0].aux].misc) &&
        !strcmp(CL_RelocName(al->data[v[0].aux].misc), "TaskInit")) {
      fprintf(stderr, "hcrt-jvm: task-init %llx\n", rip);
      if (aiwn_env_flag("AIWN_HCRT_TASK_RECORD", 1))
        hcrt_jvm_emit_task_record(path, rip, al);
      return;
    }
    if (f->ncall_args != 1 || f->call_args[0].val != 4 ||
        f->call_args[0].is_f64 || f->calls[0].is_short || f->calls[0].is_vararg ||
        f->calls[0].nargs != 1 || f->calls[0].arg_start != 0 ||
        v[3].op != AIR_LOAD || v[3].a != 2 || v[3].aux != 24 ||
        v[4].op != AIR_LOAD || v[4].a != 3 || v[4].aux != 8 ||
        v[5].op != AIR_CALL || v[5].a != 1 || v[5].aux != 0) return;
    indexes[1] = 2;
    argc = 2;
    want0 = "SetFs"; want1 = "adam_task";
  } else {
    // One store containing a closed expression, possibly a pointer to a literal.
    if (f->nv < 4 || f->nv > MAX_VALUES || f->ncalls) return;
    unsigned store_idx = f->nv - 1;
    if (f->nv >= 5 && v[f->nv - 1].op == AIR_BITCAST_F2I &&
        v[f->nv - 2].op == AIR_STORE && v[f->nv - 1].a == v[f->nv - 2].b)
      store_idx = f->nv - 2;
    const AirValue *store = v + store_idx;
    if (store->op != AIR_STORE || store->a != 1 || store->b != store_idx - 1) return;
    if (store_idx == 3 && f->nv == 4 && store->aux == 8 && v[2].op == AIR_DATA_ADDR && !v[2].imm &&
        v[2].aux >= 0 && v[2].aux < al->ndata && al->data[v[2].aux].kind == DK_BYTES) {
      blob = al->data + v[2].aux;
      if (!blob->bytes || !blob->len || blob->len > 4096 ||
          blob->align != 1 || blob->bytes[blob->len-1]) return;
      indexes[1] = 2;
      argc = 2;
    } else {
      unsigned raw_aux = (unsigned)store->aux;
      literal_width = raw_aux & 15u;
      if ((raw_aux & ~47u) ||
          (literal_width != 1 && literal_width != 2 && literal_width != 4 && literal_width != 8))
        return;
      // This computes diagnostic bits ONLY. The emitted body retains every
      // operator, and the JVM store is checked against an independent source oracle.
      uint64_t bits[MAX_VALUES];
      for (unsigned i = 2; i < store_idx; ++i) {
        const AirValue *t = v+i;
        if (t->op == AIR_IMM) bits[i] = (uint64_t)t->imm;
        else {
          if (t->a < 2 || t->a >= i) return;
          if (t->op == AIR_NEG && t->type == AIR_I64) bits[i] = 0-bits[t->a];
          else if (t->op == AIR_BITCAST_F2I && t->type == AIR_I64) bits[i] = bits[t->a];
          else if (t->op == AIR_BITCAST_I2F && t->type == AIR_F64) bits[i] = bits[t->a];
          else if ((t->op == AIR_ZEXT || t->op == AIR_SEXT) && t->type == AIR_I64 && !t->b) {
            uint64_t x = bits[t->a];
            if (t->aux == 1)
              bits[i] = t->op == AIR_ZEXT ? (uint64_t)(uint8_t)x : (uint64_t)(int64_t)(int8_t)x;
            else if (t->aux == 2)
              bits[i] = t->op == AIR_ZEXT ? (uint64_t)(uint16_t)x : (uint64_t)(int64_t)(int16_t)x;
            else if (t->aux == 4)
              bits[i] = t->op == AIR_ZEXT ? (uint64_t)(uint32_t)x : (uint64_t)(int64_t)(int32_t)x;
            else return;
          } else {
            if (t->b < 2 || t->b >= i || t->type != AIR_I64) return;
            if (t->op == AIR_ADD) bits[i] = bits[t->a]+bits[t->b];
            else if (t->op == AIR_OR) bits[i] = bits[t->a]|bits[t->b];
            else if (t->op == AIR_SHL && bits[t->b] < 64) bits[i] = bits[t->a] << bits[t->b];
            else return;
          }
        }
      }
      literal_bits = bits[store_idx - 1];
      if (literal_width < 8) literal_bits &= (1ULL << (literal_width*8)) - 1;
    }
  }
  if (v[1].op != AIR_LOAD || v[1].a || (v[1].aux != 8 && v[1].aux != 24)) return;
  const char *names[2];
  long long adds[2];
  AirValue vals[MAX_VALUES];
  memcpy(vals, v, f->nv * sizeof *v);
  for (unsigned i = 0; i < argc; ++i) {
    unsigned id = indexes[i];
    int callback = want1 && (!strcmp(want1, "KBCb") || !strcmp(want1, "HMSSet4")) && i == 1;
    AirOp addr = callback ? AIR_SHORT_ADDR : AIR_DATA_ADDR;
    if (v[id].op != addr || v[id].imm || v[id].aux < 0 ||
        v[id].aux >= al->ndata) return;
    const DataItem *d = al->data + v[id].aux;
    if (blob && i == 1) {
      if (blob != d) return;
      names[i] = NULL;
      adds[i] = 0;
    } else {
      if (d->kind != (callback ? DK_SHORT : DK_RELOC) || !d->misc) return;
      names[i] = CL_RelocName(d->misc);
      if (!names[i] || !*names[i]) return;
      adds[i] = (long long)(callback ? CL_MiscLo(d->misc) : CL_RelocAddend(d->misc));
    }
    // Only the relocation cell changes to a Java-owned argument. The
    // original load, address expressions, calls and stores remain intact.
    vals[id] = (AirValue){.op=AIR_ARG, .type=AIR_I64, .imm=i, .line=v[id].line};
  }
  // The driver validates every symbol, addend and exact blob bytes against
  // both the native patch stream and the original source declarations.
  if (blob && adds[0] < 0) return;
  if (argc == 2 && !blob) {
    if (!want0 || !want1 || strcmp(names[0], want0) || strcmp(names[1], want1) || adds[0] || adds[1]) return;
  }
  uint8_t param[2] = {0};
  AirFunction linked = *f;
  linked.v = vals; linked.vcap = linked.nv;
  linked.argc = linked.param_cap = argc; linked.param_f64 = param;
  char cls[64], file[4096];
  snprintf(cls, sizeof cls, "HcrtInit%llx", rip);
  if (snprintf(file, sizeof file, "%s/%s.class", path, cls) >= (int)sizeof file) return;
  AirMachineCode code = {0};
  AirCompileError err = {0};
  if (!air_compile_jvm_unsafe(&linked, cls, "run", &code, &err)) {
    fprintf(stderr, "hcrt-jvm: %s: %s\n", cls, err.message ? err.message : "cannot emit");
    return;
  }
  FILE *out = fopen(file, "wbx");
  if (out) {
    int ok = fwrite(code.bytes, 1, code.size, out) == code.size;
    if (fclose(out) || !ok) remove(file);
    else {
      fprintf(stderr, "hcrt-jvm: emitted %llx %s %lld", rip, names[0], adds[0]);
      if (argc == 2 && !blob) fprintf(stderr, " %s %lld", names[1], adds[1]);
      fputc('\n', stderr);
      if (literal_width)
        fprintf(stderr, "hcrt-jvm: literal %llx %u %016llx\n", rip, literal_width, literal_bits);
      if (blob) {
        fprintf(stderr, "hcrt-jvm: static-data %llx ", rip);
        for (size_t i = 0; i < blob->len; ++i) fprintf(stderr, "%02x", blob->bytes[i]);
        fputc('\n', stderr);
      }
    }
  } else fprintf(stderr, "hcrt-jvm: duplicate or unwritable class at %llx\n", rip);
  free(code.bytes);
}
