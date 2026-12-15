// Process-wide backend options and per-thread compiler diagnostics.

// ---------------------------------------------------------------------------
// Options / environment (one-time reads, like the Rust OnceLock caches)
// ---------------------------------------------------------------------------
// every knob is read at most once per process.  The 0.999 probability
// tells GCC/Clang to move the getenv initialization to the end of the function
// (a cold block), leaving the hot path as one cached load + predictable branch.
#if defined(__GNUC__) || defined(__clang__)
#  define AIWN_ENV_FIRST(init)                                                 \
    __builtin_expect_with_probability(!(init), 0, 0.999)
#else
#  define AIWN_ENV_FIRST(init) (!(init))
#endif
// all knobs are gathered in one place, once per process.  Call sites
// read plain struct fields; no getenv() and no per-knob lazy state remains in
// the backend.  The 0.999 probability keeps the one-time initialization in a
// cold block so the hot path is a single cached load + predictable branch.
typedef struct AiwnEnv {
  int block_backend, block_trace, block_strict, block_licm, block_ssa;
  int cl_debug, cl_dump, cl_dump_fail, verify, no_avx, flatdump, scdbg,
      blobdbg;
  const char *cl_dump_fn, *gendump;
} AiwnEnv;

static int aiwn_env_flag(const char *name, int zero_is_false) {
  const char *v = getenv(name);
  return v != NULL && (!zero_is_false || strcmp(v, "0"));
}

static AiwnEnv aiwn_env_snapshot(void) {
  static AiwnEnv env;
  static int inited;
  if (AIWN_ENV_FIRST(inited)) {
    env.cl_debug = aiwn_env_flag("AIWN_CL_DEBUG", 0);
    env.cl_dump = aiwn_env_flag("AIWN_CL_DUMP", 0);
    env.cl_dump_fn = getenv("AIWN_CL_DUMP_FN");
    env.cl_dump_fail = aiwn_env_flag("AIWN_CL_DUMP_FAIL", 0);
    env.verify = aiwn_env_flag("AIWN_VERIFY_CODE", 1);
    env.no_avx = aiwn_env_flag("AIWN_NO_AVX", 1);
    env.block_backend = aiwn_env_flag("AIWN_BLOCK_BACKEND", 1);
    env.block_trace = aiwn_env_flag("AIWN_BLOCK_TRACE", 1);
    env.block_strict = aiwn_env_flag("AIWN_BLOCK_STRICT", 1);
    env.block_ssa = aiwn_env_flag("AIWN_BLOCK_SSA", 1);
    const char *licm = getenv("AIWN_BLOCK_LICM");
    if (licm && strcmp(licm, "0"))
      env.block_licm = !strcmp(licm, "3") ? 3 : !strcmp(licm, "2") ? 2 : 1;
    if (env.block_strict)
      env.block_backend = 1;
    env.flatdump = aiwn_env_flag("AIWN_FLATDUMP", 0);
    env.scdbg = aiwn_env_flag("AIWN_SCDBG", 0);
    env.gendump = getenv("AIWN_GENDUMP");
    env.blobdbg = aiwn_env_flag("AIWN_BLOBDBG", 0);
    inited = 1;
  }
  return env;
}

#define AIWN_ENV_FLAG_FN(fn, field)                                            \
  static int fn(void) { return aiwn_env_snapshot().field; }
#define AIWN_ENV_STR_FN(fn, field)                                             \
  static const char *fn(void) { return aiwn_env_snapshot().field; }
AIWN_ENV_FLAG_FN(cl_debug, cl_debug)
AIWN_ENV_FLAG_FN(aiwn_env_cl_dump, cl_dump)
AIWN_ENV_STR_FN(aiwn_env_cl_dump_fn, cl_dump_fn)
AIWN_ENV_FLAG_FN(cl_dump_fail, cl_dump_fail)
AIWN_ENV_FLAG_FN(aiwn_env_verify, verify)
AIWN_ENV_FLAG_FN(aiwn_env_no_avx, no_avx)
AIWN_ENV_FLAG_FN(aiwn_env_flatdump, flatdump)
AIWN_ENV_FLAG_FN(aiwn_env_scdbg, scdbg)
AIWN_ENV_STR_FN(aiwn_env_gendump, gendump)
AIWN_ENV_FLAG_FN(aiwn_env_blobdbg, blobdbg)

// AIWN_CL_DUMP_FN=<name> restricts AIWN_CL_DUMP to one function.
static int cl_dump_for(const char *fn) {
  if (!aiwn_env_cl_dump())
    return 0;
  const char *f = aiwn_env_cl_dump_fn();
  if (!f || !*f)
    return 1;
  return fn && !strcmp(f, fn);
}

// ---------------------------------------------------------------------------
// AOT enclosing-function identity
// ---------------------------------------------------------------------------
// an AOT body is compiled one statement at a time into a fresh CCmpCtrl
// (`Src/AIWNIOS_CodeGen.HC:AiwniosCompile`), so CL_CurFuncName(acc) is empty
// even though the parser still knows the enclosing CHashFun in `cc->htc.fun`.
// The self-hosted compiler tags `acc` through this bridge before __HC_Compile.
// It is bound lazily from the first CL_Compile: Fs->hash_table is live by then,
// and that first compile happens well before the compiler sources (which
// declare the import) are parsed in BootAiwnios.  The name lives in the
// C-only `backend_user_data0` slot -- the HolyC CCmpCtrl class has a different
// layout, so no cross-file struct field is needed.
static int64_t aiwn_stk_set_aot_fun_name(int64_t *stk) {
  CCmpCtrl *cc = (CCmpCtrl *)(uintptr_t)stk[0];
  const char *name = (const char *)(uintptr_t)stk[1];
  if (!cc)
    return 0;
  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0 =
      (name && *name) ? (int64_t)(uintptr_t)strdup(name) : 0;
  return 0;
}
static void aiwn_bind_aot_name_bridge(void) {
  // BootAiwnios binds its C symbols once after *each* bootstrap
  // statement, because `import` declarations create the HTT_FUN entry only
  // when they are parsed.  Binding once in CL_Compile would leave our import
  // pointing at DoNothing, so redo the idempotent bind/resolve here.
  PrsBindCSymbol("CL_AotSetFunName", (void *)aiwn_stk_set_aot_fun_name, 2);
}

static int32_t aiwn_verify_code;
static int32_t aiwn_opt_level[2] = {2, 1};

void CL_SetVerifyCode(int32_t on) {
  aiwn_verify_code = on != 0;
}
int32_t CL_GetVerifyCode(void) {
  return aiwn_verify_code || aiwn_env_verify();
}
void CL_SetOptLevel(int32_t which, int32_t level) {
  if (which >= 0 && which < 2 && level >= 0 && level <= 2)
    aiwn_opt_level[which] = level;
}
int32_t CL_GetOptLevel(int32_t which) {
  return (which >= 0 && which < 2) ? aiwn_opt_level[which] : -1;
}
int32_t CL_OptLevelFromName(const char *name) {
  if (!name)
    return -1;
  // match the oracle's case-insensitive option parsing (lib.rs:3637).
  char lower[16];
  size_t i = 0;
  for (; i < sizeof lower - 1 && name[i]; i++) {
    unsigned char ch = (unsigned char)name[i];
    lower[i] = (char)((ch >= 'A' && ch <= 'Z') ? ch + ('a' - 'A') : ch);
  }
  lower[i] = 0;
  if (!strcmp(lower, "none"))
    return 0;
  if (!strcmp(lower, "speed"))
    return 1;
  if (!strcmp(lower, "speed_and_size"))
    return 2;
  return -1;
}

// ---------------------------------------------------------------------------
// Explicit error propagation: no setjmp/longjmp.  FAIL records the message,
// sets a per-compile failure flag and jumps to that function's aiwn_fail
// label; callers use AIWN_PROPAGATE() to forward the failure.  MIR's own error
// callback cannot return a code (its signature is void), so it reports and
// aborts -- exactly as MIR's default handler would.
// ---------------------------------------------------------------------------
static _Thread_local int aiwn_failed;
static _Thread_local char aiwn_err_msg[512];
static _Thread_local MIR_context_t aiwn_open_ctx;
static _Thread_local MIR_item_t aiwn_open_func;

static void aiwn_set_error(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(aiwn_err_msg, sizeof aiwn_err_msg, fmt, ap);
  va_end(ap);
  aiwn_failed = 1;
}
static void __attribute__((noreturn)) aiwn_mir_error(MIR_error_type_t ty,
                                                     const char *fmt, ...) {
  (void)ty;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(aiwn_err_msg, sizeof aiwn_err_msg, fmt, ap);
  va_end(ap);
  fprintf(stderr, "MIR backend: %s\n", aiwn_err_msg);
  abort();
}
#define FAIL(...)                                                              \
  do {                                                                         \
    aiwn_set_error(__VA_ARGS__);                                               \
    goto aiwn_fail;                                                            \
  } while (0)
// forward an error recorded by a helper to the caller's cleanup path.
#define AIWN_PROPAGATE()                                                       \
  do {                                                                         \
    if (aiwn_failed)                                                           \
      goto aiwn_fail;                                                          \
  } while (0)
