// Reusable MIR context and diagnostic function names.

// ---------------------------------------------------------------------------
// compile_impl
// ---------------------------------------------------------------------------
// AIWN: statement/expression compiles have no CCmpCtrl::cur_fun, so
// CL_CurFuncName is empty.  Give those compiles a stable synthetic name from
// their first IR source line for diagnostics only -- MIR's own function name
// stays "fn", and no generated code or symbol identity depends on this string.
static const char *aiwn_compile_dbg_name(const char *name,
                                         const CLIrArray *ir, uint32_t n) {
  static _Thread_local char buf[64];
  if (name && *name)
    return name;
  int64_t line = 0;
  for (uint32_t i = 1; i < n; i++)
    if (CL_IrNode(ir, i)->line) {
      line = CL_IrNode(ir, i)->line;
      break;
    }
  if (line)
    snprintf(buf, sizeof buf, "__stmt_%lld", (long long)line);
  else
    snprintf(buf, sizeof buf, "__stmt");
  return buf;
}

// AIWN: one long-lived MIR context for the whole process, like the Rust
// backend's per-thread ReuseState.  Per-compile MIR_init/MIR_finish freed the
// item memory that live reloc slots and import registrations point into
// (ASAN: heap-use-after-free in SysSymImportsResolve), and it paid context
// setup on every one of ~27k bootstrap compiles.
static _Thread_local MIR_context_t aiwn_tls_ctx;
static _Thread_local int aiwn_tls_ready;
static MIR_context_t aiwn_mir_ctx(void) {
  if (!aiwn_tls_ready) {
    aiwn_tls_ctx = MIR_init();
    MIR_set_error_func(aiwn_tls_ctx, aiwn_mir_error);
    MIR_gen_init(aiwn_tls_ctx);
    aiwn_tls_ready = 1;
  }
  return aiwn_tls_ctx;
}
