// Compile orchestration: AIR is the sole backend for native, WASM, and JVM.

static char *compile_impl(CCmpCtrl *cc, int64_t *res_sz, char **dbg_info,
                          CHeapCtrl *heap) {
  CLFuncInfo info;
  CL_GetFuncInfo(cc, &info);
  CLIrArray arr = CL_IrArrayBuild(cc);
  if (!arr.order || !arr.chunks || arr.n_order <= 0)
    FAIL("IR view empty");
#if AIWN_BLOCK_WASM
  if (info.is_aot && CL_AotBundleActive()) {
    const char *why = NULL;
    char *entry = air_try_wasm_aot(cc, &arr, &info, res_sz, dbg_info, &why);
    if (entry)
      return entry;
    const char *name = CL_AotFunName(cc);
    FAIL("AIR Wasm AOT failed on '%s': %s", name && *name ? name : "<anon>",
         why ? why : "unknown");
  }
#  if defined(__EMSCRIPTEN__)
  if (!info.is_aot) {
    const char *why = NULL;
    char *result = air_try_wasm(cc, &arr, &info, res_sz, dbg_info, &why);
    if (result)
      return result;
    const char *name =
        aiwn_compile_dbg_name(CL_CurFuncName(cc), &arr, (uint32_t)arr.n_order);
    FAIL("AIR Wasm JIT failed on '%s': %s", name, why ? why : "unknown");
  }
#  endif
#endif
#if AIWN_BLOCK_E2K
  {
    const char *why = NULL;
    char *entry = air_try_e2k(cc, &arr, &info, res_sz, dbg_info, heap, &why);
    if (entry) return entry;
    const char *fn = info.is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
    FAIL("AIR e2k failed on '%s' (aot=%d nodes=%d): %s",
         fn && *fn ? fn : "<anon>", info.is_aot, arr.n_order - 1,
         why ? why : "unknown");
  }
#elif AIWN_BLOCK_NATIVE
  {
    const char *block_reason = NULL;
    char *entry = air_try_compile(cc, &arr, &info, res_sz, dbg_info, heap,
                                  &block_reason);
    if (aiwn_env_snapshot().block_trace) {
      const char *fn = info.is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
      fprintf(stderr, "air-backend %s fun='%s' entry=%p nodes=%d bytes=%lld%s%s\n",
              entry ? "owned" : "failed", fn && *fn ? fn : "<anon>",
              (void *)entry, arr.n_order - 1,
              (long long)(entry && res_sz ? *res_sz : 0),
              block_reason ? " reason=" : "", block_reason ? block_reason : "");
    }
    if (entry)
      return entry;
    const char *fn = info.is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
    FAIL("AIR backend failed on '%s' (aot=%d nodes=%d): %s",
         fn && *fn ? fn : "<anon>", info.is_aot, arr.n_order - 1,
         block_reason ? block_reason : "unknown");
  }
#else
  (void)res_sz;
  (void)dbg_info;
  (void)heap;
  FAIL("Unsupported target architecture for AIR backend");
#endif
aiwn_fail:
  return NULL;
}
