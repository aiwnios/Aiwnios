// Process-wide backend options and per-thread compiler diagnostics.

#if defined(__GNUC__) || defined(__clang__)
#  define AIWN_ENV_FIRST(init)                                                 \
    __builtin_expect_with_probability(!(init), 0, 0.999)
#else
#  define AIWN_ENV_FIRST(init) (!(init))
#endif

typedef struct AiwnEnv {
  int block_trace, block_licm, block_ssa;
  int verify, no_avx;
  int tier_enable, tier_threshold, tier_trace, tier_live_pgo, tier3, sched_mode;
  /* AIR tier-policy knobs. Every field defaults to the historical behaviour:
   * zero thresholds/caps mean "AIR default", and the Tier-3 hooks stay off
   * until an explicit environment request. */
  int tier_t2_threshold, tier_telemetry;
  int air_graph_regalloc, air_t3_thread, air_t3_remat;
  int vectorize_loops, vectorize_unroll, vectorize_max_values;
  int hcrt_llvm_route, hcrt_llvm_early_capture, hcrt_llvm_lean;
  int holyc_regva;
} AiwnEnv;

static int aiwn_env_flag(const char *name, int zero_is_false) {
  const char *v = getenv(name);
  return v != NULL && (!zero_is_false || strcmp(v, "0"));
}

static AiwnEnv aiwn_env_snapshot(void) {
  static AiwnEnv env;
  static int inited; /* 0 = uninit, 1 = initializing, 2 = ready */
  int st = __atomic_load_n(&inited, __ATOMIC_ACQUIRE);
  if (AIWN_ENV_FIRST(st == 2)) {
    int expected = 0;
    if (__atomic_compare_exchange_n(&inited, &expected, 1, 0, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE)) {
      AiwnEnv tmp = {0};
      tmp.verify = aiwn_env_flag("AIWN_VERIFY_CODE", 1);
      tmp.no_avx = aiwn_env_flag("AIWN_NO_AVX", 1);
      tmp.block_trace = aiwn_env_flag("AIWN_BLOCK_TRACE", 1);
      const char *ssa = getenv("AIWN_BLOCK_SSA");
      tmp.block_ssa = (!ssa || strcmp(ssa, "0") != 0) ? 1 : 0;
      const char *licm = getenv("AIWN_BLOCK_LICM");
      if (licm && strcmp(licm, "0"))
        tmp.block_licm = !strcmp(licm, "3") ? 3 : !strcmp(licm, "2") ? 2 : 1;
      /* Tiered JIT (Tier-0 fast baseline -> Tier-1 optimizing + scheduled) is
       * enabled by default for runtime JIT; AIWN_TIERED_JIT=0 disables it. */
      const char *tier = getenv("AIWN_TIERED_JIT");
      tmp.tier_enable = (!tier || strcmp(tier, "0") != 0) ? 1 : 0;
      const char *thresh = getenv("AIWN_TIER_THRESHOLD");
      int tval = thresh ? atoi(thresh) : 16;
      tmp.tier_threshold = tval > 0 ? tval : 16;
      tmp.tier_trace = aiwn_env_flag("AIWN_TIER_TRACE", 1);
      const char *live_pgo = getenv("AIWN_TIER_LIVE_PGO");
      tmp.tier_live_pgo = (!live_pgo || strcmp(live_pgo, "0") != 0) ? 1 : 0;
      tmp.tier3 = aiwn_env_flag("AIWN_TIER3", 1);
      const char *sched = getenv("AIWN_AIR_SCHED");
      tmp.sched_mode = sched ? atoi(sched) : -1;
      const char *t2thr = getenv("AIWN_TIER_T2_THRESHOLD");
      tmp.tier_t2_threshold = t2thr ? atoi(t2thr) : 0;
      if (tmp.tier_t2_threshold < 0) tmp.tier_t2_threshold = 0;
      tmp.tier_telemetry = aiwn_env_flag("AIWN_TIER_TELEMETRY", 1);
      tmp.air_graph_regalloc = aiwn_env_flag("AIWN_AIR_GRAPH_REGALLOC", 1);
      tmp.air_t3_thread = aiwn_env_flag("AIWN_AIR_T3_THREAD", 1);
      tmp.air_t3_remat = aiwn_env_flag("AIWN_AIR_T3_REMAT", 1);
      const char *vec = getenv("AIWN_AIR_VECTORIZE");
      tmp.vectorize_loops = vec ? atoi(vec) : 0;
      const char *vec_u = getenv("AIWN_AIR_VECTORIZE_UNROLL");
      tmp.vectorize_unroll = vec_u ? atoi(vec_u) : 0;
      const char *vec_m = getenv("AIWN_AIR_VECTORIZE_MAX_VALUES");
      tmp.vectorize_max_values = vec_m ? atoi(vec_m) : 0;
      const char *lto_dir = getenv("AIWN_HCRT_LLVM_LTO_DIR");
      tmp.hcrt_llvm_route = (lto_dir && *lto_dir) ? 1 : 0;
      tmp.hcrt_llvm_early_capture = aiwn_env_flag("AIWN_HCRT_LLVM_EARLY_CAPTURE", 1);
      tmp.hcrt_llvm_lean = aiwn_env_flag("AIWN_HCRT_LLVM_LEAN", 1);
      const char *regva = getenv("AIWN_HOLYC_REGVA");
      tmp.holyc_regva = (!regva || strcmp(regva, "0") != 0) ? 1 : 0;
      env = tmp;
      __atomic_store_n(&inited, 2, __ATOMIC_RELEASE);
    } else {
      while (__atomic_load_n(&inited, __ATOMIC_ACQUIRE) != 2)
        PAUSE;
    }
  }
  return env;
}

static int64_t aiwn_stat_tier0_compiles;
static int64_t aiwn_stat_tier1_compiles;
static int64_t aiwn_stat_tier0_to_1_ups;
static int64_t aiwn_stat_tier1_to_2_ups;
static int64_t aiwn_stat_sched_reordered;
static int64_t aiwn_stat_egraph_rewrites;
static int64_t aiwn_stat_apter64_regions;
static int64_t aiwn_stat_csr_regions;

int64_t CL_TierGetStats(int64_t which) {
  switch (which) {
  case 0: return __atomic_load_n(&aiwn_stat_tier0_compiles, __ATOMIC_RELAXED);
  case 1: return __atomic_load_n(&aiwn_stat_tier1_compiles, __ATOMIC_RELAXED);
  case 2: return __atomic_load_n(&aiwn_stat_tier0_to_1_ups, __ATOMIC_RELAXED);
  case 3: return __atomic_load_n(&aiwn_stat_tier1_to_2_ups, __ATOMIC_RELAXED);
  case 4: return __atomic_load_n(&aiwn_stat_sched_reordered, __ATOMIC_RELAXED);
  case 5: return __atomic_load_n(&aiwn_stat_egraph_rewrites, __ATOMIC_RELAXED);
  case 6: return __atomic_load_n(&aiwn_stat_apter64_regions, __ATOMIC_RELAXED);
  case 7: return __atomic_load_n(&aiwn_stat_csr_regions, __ATOMIC_RELAXED);
  default: return 0;
  }
}

#define AIWN_ENV_FLAG_FN(fn, field)                                            \
  static int fn(void) { return aiwn_env_snapshot().field; }
AIWN_ENV_FLAG_FN(aiwn_env_verify, verify)
AIWN_ENV_FLAG_FN(aiwn_env_no_avx, no_avx)

#if defined(__EMSCRIPTEN__)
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
#endif

// ---------------------------------------------------------------------------
// AOT enclosing-function identity
// ---------------------------------------------------------------------------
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
  PrsBindCSymbol("CL_AotSetFunName", (void *)aiwn_stk_set_aot_fun_name, 2);
}

static int32_t aiwn_verify_code;
static int32_t aiwn_opt_level[2] = {2, 1};

void CL_SetVerifyCode(int32_t on) { aiwn_verify_code = on != 0; }
int32_t CL_GetVerifyCode(void) { return aiwn_verify_code || aiwn_env_verify(); }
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
// Explicit error propagation: no setjmp/longjmp.
// ---------------------------------------------------------------------------
static _Thread_local int aiwn_failed;
static _Thread_local char aiwn_err_msg[512];

static void aiwn_set_error(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(aiwn_err_msg, sizeof aiwn_err_msg, fmt, ap);
  va_end(ap);
  aiwn_failed = 1;
}
#define FAIL(...)                                                              \
  do {                                                                         \
    aiwn_set_error(__VA_ARGS__);                                               \
    goto aiwn_fail;                                                            \
  } while (0)
#define AIWN_PROPAGATE()                                                       \
  do {                                                                         \
    if (aiwn_failed)                                                           \
      goto aiwn_fail;                                                          \
  } while (0)
