/* Developer-only census of actual AIR bodies emitted by the self-hosted HCRT
 * AOT compiler. Report symbolic edges; never serialize host pointers. */
static const DataItem *hcrt_call_data(const AirLower *al, const AirValue *call) {
  const AirFunction *f = &al->f;
  const AirCall *sig = &f->calls[call->aux];
  unsigned idx;
  if (sig->is_short) {
    idx = (unsigned)sig->short_data_idx;
  } else {
    const AirValue *v = &f->v[call->a];
    // Native AOT calls through an eight-byte relocation slot.
    if (v->op == AIR_LOAD && (v->aux & ~16) == 8) v = &f->v[v->a];
    if ((v->op != AIR_SHORT_ADDR && v->op != AIR_DATA_ADDR) || v->imm) return NULL;
    idx = (unsigned)v->aux;
  }
  return idx < (unsigned)al->ndata ? &al->data[idx] : NULL;
}

static void hcrt_task_census(CCmpCtrl *cc, const CLIrArray *ir,
                             const CLFuncInfo *info, const AirLower *al) {
  static _Thread_local int enabled = -1;
  if (enabled < 0) enabled = aiwn_env_flag("AIWN_HCRT_TASK_CENSUS", 1);
  if (!enabled || !info->is_aot || !cc->backend_user_data4) return;
  const HcCHashFun *fun = (const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
  const char *name = (const char *)fun->base.base.base.str;
  if (!name || !*name) return;
  unsigned long long rip = (uint64_t)cc->backend_user_data3;
  const AirFunction *f = &al->f;
  unsigned cir = 0;
  for (int i = 1; i < ir->n_order; ++i) if (ir->order[i]) ++cir;
  unsigned char *call_slots = al->ndata ? calloc((size_t)al->ndata, 1) : NULL;
  if (al->ndata && !call_slots) abort();
  fprintf(stderr, "hcrt-deps: fn %llx %s %u %u %u %u %d %d %u %d\n", rip, name,
          cir, f->nv, f->nb, f->argc, f->frame_size, f->npins, f->nasms, f->is_vararg);
  for (unsigned i = 0; i < f->nv; ++i) {
    const AirValue *v = &f->v[i];
    if (v->op != AIR_CALL) continue;
    const AirCall *sig = &f->calls[v->aux];
    const DataItem *d = hcrt_call_data(al, v);
    const char *symbol = d && d->misc ? CL_RelocName(d->misc) : "";
    if (d) call_slots[d-al->data] = 1;
    fprintf(stderr, "hcrt-deps: call %u %u %s %s\n", i, sig->nargs,
            *symbol ? (d->kind == DK_SHORT ? "short" : "relocation") : "indirect",
            *symbol ? symbol : "-");
  }
  for (int i = 0; i < al->ndata; ++i) {
    const DataItem *d = &al->data[i];
    if (call_slots[i]) continue;
    if (d->kind == DK_BYTES)
      fprintf(stderr, "hcrt-deps: blob %zu %zu\n", d->len, d->align);
    else if (d->misc && (d->kind == DK_RELOC || d->kind == DK_SHORT) &&
             CL_RelocName(d->misc) && *CL_RelocName(d->misc))
      fprintf(stderr, "hcrt-deps: address %s\n", CL_RelocName(d->misc));
  }
  free(call_slots);
  if (!strcmp(name, "TaskInit")) {
    AirMachineCode code = {0};
    AirCompileError diagnostic = {0};
    int ok = air_compile_jvm_unsafe(f, "HcrtTaskDryRun", name, &code, &diagnostic);
    fprintf(stderr, "hcrt-deps: emit %s\n", ok ? "ok" :
            diagnostic.message ? diagnostic.message : "unknown failure");
    free(code.bytes);
  }
  fprintf(stderr, "hcrt-deps: end\n");
}
