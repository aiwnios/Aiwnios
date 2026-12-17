// Code heap allocation, relocation finalization, debug info, and math helpers.

// `Fs->code_heap` for the boot/AOT path that never had one.
//
void *CL_CodeAlloc(CHeapCtrl *heap, int64_t sz) {
  if (sz <= 0)
    sz = 1;
  return A_CALLOC(sz, heap ? heap : Fs->code_heap);
}
void *CL_CodeWritePtr(void *exec) {
  return MemGetWritePtr(exec);
}

static void finalize_reloc_ex(CCodeMisc *m, void *exec_slot, int32_t is_aot,
                              int force) {
  void *e = aiwn_publish_code_ptr(exec_slot);
  CHashImport *imp;
  if (AiwnClDebugCached())
    fprintf(stderr, "reloc slot %s at %p (aot=%d)\n", m->str ? m->str : "?", e,
            is_aot);
  if (!force && CL_IS_SET(m->addr))
    return;
  m->addr = e;
  if (m->patch_addr)
    *m->patch_addr = e;
  if (is_aot) {
#if AIWN_ARCH_RISCV64
    // register the slot with the AOT writer directly.  The HolyC misc
    // ref walk does not see every reloc misc (some live in nested compile
    // contexts), which left GOT slots holding stale compile-time addresses.
    if (m->str && *m->str)
      CL_AotAsmRelocAdd(exec_slot, m->str, 0, 11 /* IET_IMM_I64 */, 8);
#endif
    return; // the HCRT module loader fills this slot in
  }
  // JIT static locals are patched by their own frontend context, not by
  // global import resolution. A later same-named symbol must not rebind them.
  if (m->flags & CMF_STATIC)
    return;
  imp = A_CALLOC(sizeof(CHashImport), NULL);
  // m->addr / the IET patch table carry the EXEC address; SysSymImportsResolve
  // writes through ->address, which must be the RW alias on OpenBSD/NetBSD.
  *imp = (CHashImport){
      .base = {.type = HTT_IMPORT_SYS_SYM,
               .str = A_STRDUP(m->str ? m->str : "", NULL)},
      .address = (char **)MemGetWritePtr(e),
  };
  HashAdd(imp, Fs->hash_table);
}

void CL_FinalizeRelocEx(CCodeMisc *m, void *exec_slot, int32_t is_aot) {
  finalize_reloc_ex(m, exec_slot, is_aot, 0);
}

void CL_FinalizeShortReloc(CCodeMisc *m, void *exec_slot) {
  /* Native short refs deliberately preset m->addr to their label.  WASM uses a
     table-index import instead of a native rel32 site, so it must still create
     the forward-symbol record and patch the slot when the definition arrives. */
  finalize_reloc_ex(m, exec_slot, 0, 1);
}

void CL_AddShortRef(CCodeMisc *m, void *exec_addr) {
  CodeMiscAddRef(m, (int32_t *)aiwn_publish_code_ptr(exec_addr));
}


int64_t CL_DbgInfoSlots(void *dbg_info) {
  if (!dbg_info)
    return 0;
  return MSize(dbg_info) / 8;
}
void CL_FinalizeJmpTab(CCodeMisc *m, void *exec_addr) {
  void *e = aiwn_publish_code_ptr(exec_addr);
  m->addr = e;
  if (m->patch_addr)
    *m->patch_addr = e;
}
double CL_Sin(double x) {
  return sin(x);
}
double CL_Cos(double x) {
  return cos(x);
}
double CL_Tan(double x) {
  return tan(x);
}
double CL_Atan(double x) {
  return atan(x);
}
double CL_Pow(double x, double y) {
  return pow(x, y);
}

//
// The only code generator.  `OptPassFinal` is what `Compile()` calls; the
// custom x86 emitter used to live here was removed (ABI-incompatible with the
// unified int64 ABI the Cranelift backend implements).
//
char *OptPassFinal(CCmpCtrl *cctrl, int64_t *res_sz, char **dbg_info,
                   CHeapCtrl *heap) {
  int64_t local_sz = 0;
  int64_t *sz_ptr = res_sz ? res_sz : &local_sz;
  if (cctrl && cctrl->code_ctrl && cctrl->code_ctrl->ir &&
      !CIR_IsBorrowed(cctrl->code_ctrl->ir) &&
      cctrl->code_ctrl->ir->n_order <= 1 && cctrl->code_ctrl->ir->n > 0)
    CIR_RebuildOrder(cctrl->code_ctrl);
#if defined(__APPLE__) && AIWN_ARCH_AARCH64
  int old = SetWriteNP(0);
#endif
  char *res = CL_Compile(cctrl, sz_ptr, dbg_info, heap);
#if !AIWN_ARCH_WASM
  if (res && *sz_ptr > 0)
    AIWN_CLEAR_CACHE(res, res + *sz_ptr);
#endif
#if defined(__APPLE__) && AIWN_ARCH_AARCH64
  SetWriteNP(old);
#endif
  return res;
}
