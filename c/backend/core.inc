// Process-wide backend options, diagnostics, shared lowering types, call
// signature cache, and WASM AOT bundle registry (merged into backend TU).

#if defined(__GNUC__) || defined(__clang__)
#  define AIWN_ENV_FIRST(init)                                                 \
    __builtin_expect_with_probability(!(init), 0, 0.999)
#else
#  define AIWN_ENV_FIRST(init) (!(init))
#endif

#if AIWN_ARCH_E2K
#  include "air/ir.h"
#  include "air/e2k.h"
#  include "../e2kconfig.h"
#endif

typedef struct AiwnEnv {
  int block_trace, block_licm, block_ssa;
  int verify, no_avx;
  int tier_enable, tier_threshold, tier_trace, tier_live_pgo, tier3;
  int tier_skip_t0, sched_mode;
  /* AIR tier-policy knobs. Every field defaults to the historical behaviour:
   * zero thresholds/caps mean "AIR default", and the Tier-3 hooks stay off
   * until an explicit environment request. */
  int tier_t2_threshold, tier_telemetry, tier_diag;
  int air_t3_thread, air_t3_remat;
  int air_vector_aa, air_tbaa;
  int air_ssa_residency, air_icache_exact, air_pass_stats;
  uint64_t air_features_mask; /* bitmask of AIR_OPT_FEATURE_* IDs (0..63) */
  int air_features_set;       /* 1 if AIWN_AIR_FEATURES env was explicitly given */
  int air_features_tier;      /* 0=all, 1=T1+, 2=T2+, 3=T3 only */
  int vectorize_loops, vectorize_unroll, vectorize_max_values;
  const char *march;
  int hcrt_llvm_route, hcrt_llvm_early_capture, hcrt_llvm_lean;
  int holyc_regva;
  int cir_known_calls, cir_typed_locals, cir_typed_trace;
  int cir_value_args, cir_value_args_trace, cir_struct_addr;
  int mem_origin_census;
#if AIWN_ARCH_E2K
  uint32_t e2k_opt_flags_aot, e2k_opt_flags_jit;
  int e2k_stats, e2k_ssa, e2k_packed, e2k_packed_banks;
  int e2k_unroll, e2k_jit_unroll;
#endif
} AiwnEnv;

static int aiwn_env_flag(const char *name, int zero_is_false) {
  const char *v = getenv(name);
  return v != NULL && (!zero_is_false || strcmp(v, "0"));
}

static int aiwn_env_bool(const char *name, int defval) {
  const char *v = getenv(name);
  P(!v, defval);
  return strcmp(v, "0") != 0 ? 1 : 0;
}

static int aiwn_env_int(const char *name, int defval) {
  const char *v = getenv(name);
  return v ? atoi(v) : defval;
}

#if AIWN_ARCH_E2K
static int aiwn_e2k_env_bool(const char *name, int defval) {
  const char *opt = getenv(name);
  P(!opt || !*opt, defval);
  P(!strcmp(opt, "0") || !strcmp(opt, "off") || !strcmp(opt, "false"), 0);
  P(!strcmp(opt, "1") || !strcmp(opt, "on") || !strcmp(opt, "true"), 1);
  return defval;
}
static unsigned aiwn_e2k_hard_factor(const char *opt) {
  P(!opt, 0);
  P(!strcmp(opt, "hard2"), 2);
  P(!strcmp(opt, "hard4"), 4);
  P(!strcmp(opt, "hard8"), 8);
  P(!strcmp(opt, "hard16"), 16);
  P(!strcmp(opt, "hard32"), 32);
  return 0;
}
#endif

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
      tmp.block_ssa = aiwn_env_bool("AIWN_BLOCK_SSA", 1);
      const char *licm = getenv("AIWN_BLOCK_LICM");
      if (licm && strcmp(licm, "0"))
        tmp.block_licm = !strcmp(licm, "3") ? 3 : !strcmp(licm, "2") ? 2 : 1;
      /* Tiered JIT (Tier-0 fast baseline -> Tier-1 optimizing + scheduled) is
       * enabled by default for runtime JIT; AIWN_TIERED_JIT=0 disables it. */
      tmp.tier_enable = aiwn_env_bool("AIWN_TIERED_JIT", 1);
      int tval = aiwn_env_int("AIWN_TIER_THRESHOLD", 16);
      tmp.tier_threshold = tval > 0 ? tval : 16;
      tmp.tier_trace = aiwn_env_flag("AIWN_TIER_TRACE", 1);
      tmp.tier_live_pgo = aiwn_env_bool("AIWN_TIER_LIVE_PGO", 1);
      /* Supported Tier-1 -> Tier-2 -> Tier-3 pipeline: skip unoptimized Tier-0
       * baseline and enable Tier 3 (AIR_X64_OPT_AGGRESSIVE_AOT) by default;
       * both remain opt-out via AIWN_TIER_SKIP_T0=0 / AIWN_TIER3=0. */
      tmp.tier_skip_t0 = aiwn_env_bool("AIWN_TIER_SKIP_T0", 1);
      tmp.tier3 = aiwn_env_bool("AIWN_TIER3", 1);
      tmp.sched_mode = aiwn_env_int("AIWN_AIR_SCHED", -1);
      tmp.tier_t2_threshold = aiwn_env_int("AIWN_TIER_T2_THRESHOLD", 0);
      if (tmp.tier_t2_threshold < 0) tmp.tier_t2_threshold = 0;
      tmp.tier_telemetry = aiwn_env_flag("AIWN_TIER_TELEMETRY", 1);
      tmp.tier_diag = aiwn_env_flag("AIWN_TIER_DIAG", 1);
      tmp.air_t3_thread = aiwn_env_bool("AIWN_AIR_T3_THREAD", 1);
      tmp.air_t3_remat = aiwn_env_bool("AIWN_AIR_T3_REMAT", 1);
      tmp.air_vector_aa = aiwn_env_bool("AIWN_AIR_VECTOR_AA", 1);
      tmp.air_tbaa = aiwn_env_flag("AIWN_AIR_TBAA", 1);
      /* Unified sparse SSA residency + cached AirFlow/X64RegionFreq + narrow
       * SSA LICM alongside legacy LICM (3) and exact incremental I-cache layout
       * (selective 16B loop alignment) default ON for x86-64 SysV AOT/T2+. */
      tmp.air_ssa_residency = aiwn_env_int("AIWN_AIR_SSA_RESIDENCY", 3);
      tmp.air_icache_exact = aiwn_env_bool("AIWN_AIR_ICACHE_EXACT", 1);
      tmp.air_pass_stats = aiwn_env_flag("AIWN_AIR_PASS_STATS", 1);
      tmp.air_features_tier = aiwn_env_int("AIWN_AIR_FEATURES_TIER", 2);
      const char *af = getenv("AIWN_AIR_FEATURES");
      if (af) {
        static const struct { const char *name; uint64_t mask; } feats[] = {
            {"vector_ssa", UINT64_C(1) << 5},
            {"keep_x", UINT64_C(1) << 6},
            {"stripe_tile", UINT64_C(1) << 7},
            {"cross_edge", UINT64_C(1) << 20},
            {"narrow_store_load", UINT64_C(1) << 24},
            {"unroll_jam", UINT64_C(1) << 25},
            {"bucket_layout", UINT64_C(1) << 30},
            {"dominated_facts", UINT64_C(1) << 34},
            {"scalar_fp_mem", UINT64_C(1) << 37},
        };
        tmp.air_features_set = 1;
        uint64_t m = 0;
        if (strcmp(af, "0") != 0 && strcmp(af, "none") != 0) {
          int all = strstr(af, "all") != NULL;
          DO(ARRAY_LEN(feats),
             if (all || strstr(af, feats[i].name)) m |= feats[i].mask);
          if (strstr(af, "cross_all"))
            m |= UINT64_C(0x10000f); /* bits 0,1,2,3,20 */
        }
        tmp.air_features_mask = m;
      }
      /* Default to Tier-2+ VPlan vectorization (2): keeps Tier-1 compile time
       * lean (-42..-63%) and preserves 100% live-PGO counters into Tier 2,
       * where VPlan remaps live counts onto vectorized loops. */
      tmp.vectorize_loops = aiwn_env_int("AIWN_AIR_VECTORIZE", 2);
      tmp.vectorize_unroll = aiwn_env_int("AIWN_AIR_VECTORIZE_UNROLL", 0);
      tmp.vectorize_max_values = aiwn_env_int("AIWN_AIR_VECTORIZE_MAX_VALUES", 0);
      tmp.march = getenv("AIWN_MARCH");
      const char *lto_dir = getenv("AIWN_HCRT_LLVM_LTO_DIR");
      tmp.hcrt_llvm_route = (lto_dir && *lto_dir) ? 1 : 0;
      tmp.hcrt_llvm_early_capture = aiwn_env_flag("AIWN_HCRT_LLVM_EARLY_CAPTURE", 1);
      tmp.hcrt_llvm_lean = aiwn_env_flag("AIWN_HCRT_LLVM_LEAN", 1);
      tmp.holyc_regva = aiwn_env_bool("AIWN_HOLYC_REGVA", 1);
#if (AIWN_ARCH_X86_64 || AIWN_ARCH_AARCH64) && !AIWN_WIN64 && !AIWN_ARCH_WASM && !AIWN_ARCH_E2K
      tmp.cir_known_calls = aiwn_env_bool("AIWN_CIR_KNOWN_CALLS", 1);
#else
      {
        const char *kc = getenv("AIWN_CIR_KNOWN_CALLS");
        tmp.cir_known_calls = (kc && !strcmp(kc, "1")) ? 1 : 0;
      }
#endif
      const char *tl = getenv("AIWN_CIR_TYPED_LOCALS");
#if (AIWN_ARCH_E2K && AIWN_E2K_DEFAULT_TYPED_LOCALS) || AIWN_ARCH_WASM
      tmp.cir_typed_locals = (!tl || !*tl || !strcmp(tl, "1") || !strcmp(tl, "on")) ? 1 : 0;
#else
      tmp.cir_typed_locals = (tl && !strcmp(tl, "1")) ? 1 : 0;
#endif
      tmp.cir_typed_trace = getenv("AIWN_CIR_TYPED_TRACE") != NULL;
      const char *va = getenv("AIWN_CIR_VALUE_ARGS");
#if AIWN_ARCH_E2K && !AIWN_E2K_DEFAULT_VALUE_ARGS
      tmp.cir_value_args = (va && (!strcmp(va, "1") || !strcmp(va, "on"))) ? 1 : 0;
#else
      tmp.cir_value_args = (!va || !*va || !strcmp(va, "1") || !strcmp(va, "on")) ? 1 : 0;
#endif
      tmp.cir_value_args_trace = getenv("AIWN_CIR_VALUE_ARGS_TRACE") != NULL;
      const char *sa = getenv("AIWN_CIR_STRUCT_ADDR");
      tmp.cir_struct_addr = (sa && !strcmp(sa, "1")) ? 1 : 0;
      tmp.mem_origin_census = aiwn_env_flag("AIWN_MEM_ORIGIN_CENSUS", 1);
#if AIWN_ARCH_E2K
      {
        static const struct { const char *name; int def; uint32_t bit; } e2k_flags[] = {
            {"AIWN_E2K_ALLOC_RR", AIWN_E2K_DEFAULT_ALLOC_RR, AIR_E2K_OPT_ALLOC_RR},
            {"AIWN_E2K_GREG_SPILL", AIWN_E2K_DEFAULT_GREG_SPILL, AIR_E2K_OPT_GREG_SPILL},
            {"AIWN_E2K_V5_PIPES", AIWN_E2K_DEFAULT_V5_PIPES, AIR_E2K_OPT_V5_PIPES},
            {"AIWN_E2K_IFCONV", AIWN_E2K_DEFAULT_IFCONV, AIR_E2K_OPT_IFCONV},
            {"AIWN_E2K_IPD_POLICY", AIWN_E2K_DEFAULT_IPD_POLICY, AIR_E2K_OPT_IPD_POLICY},
            {"AIWN_E2K_ADDR_FOLD", AIWN_E2K_DEFAULT_ADDR_FOLD, AIR_E2K_OPT_ADDR_FOLD},
            {"AIWN_E2K_FP_OPT", AIWN_E2K_DEFAULT_FP_OPT, AIR_E2K_OPT_FP_OPT},
            {"AIWN_E2K_CALLEE_SAVED", AIWN_E2K_DEFAULT_CALLEE_SAVED, AIR_E2K_OPT_CALLEE_SAVED},
            {"AIWN_E2K_TCO", AIWN_E2K_DEFAULT_TCO, AIR_E2K_OPT_TCO},
            {"AIWN_E2K_PLS_PRED", AIWN_E2K_DEFAULT_PLS_PRED, AIR_E2K_OPT_PLS_PRED},
            {"AIWN_E2K_HW_LOOP", AIWN_E2K_DEFAULT_HW_LOOP, AIR_E2K_OPT_HW_LOOP},
            {"AIWN_E2K_DAM", AIWN_E2K_DEFAULT_DAM, AIR_E2K_OPT_DAM},
            {"AIWN_E2K_AAU", AIWN_E2K_DEFAULT_AAU, AIR_E2K_OPT_AAU},
        };
        uint32_t f = 0;
        DO(ARRAY_LEN(e2k_flags),
           if (aiwn_e2k_env_bool(e2k_flags[i].name, e2k_flags[i].def))
             f |= e2k_flags[i].bit);
        /* Type-9 ctcond (%MLOCK || [~]%cmpN) runs natively on real Elbrus
         * silicon (v3..v6, relcc2 predicates.md:433) but hits a TCG crash in
         * community qemu-e2k (translate.c:6032). Auto-detect real silicon via
         * /proc/cpuinfo; explicit AIWN_E2K_T9_BRANCH=0/1 always overrides. */
        int t9_def = 0;
        if (AIWN_E2K_DEFAULT_T9_BRANCH) {
          FILE *ci = fopen("/proc/cpuinfo", "rb");
          if (ci) {
            char buf[512];
            size_t nr = fread(buf, 1, sizeof(buf) - 1, ci);
            fclose(ci);
            buf[nr] = '\0';
            if (strstr(buf, "Elbrus") || strstr(buf, "E8C") ||
                strstr(buf, "E16C") || strstr(buf, "E2C") ||
                strstr(buf, "E12C") || strstr(buf, "MCST"))
              t9_def = 1;
          }
        }
        if (aiwn_e2k_env_bool("AIWN_E2K_T9_BRANCH", t9_def))
          f |= AIR_E2K_OPT_T9_BRANCH;
        const char *sched_opt = getenv("AIWN_E2K_SCHED_LEVEL");
        int lvl = AIWN_E2K_DEFAULT_SCHED_LEVEL;
        if (sched_opt && *sched_opt) {
          if (!strcmp(sched_opt, "0") || !strcmp(sched_opt, "off")) lvl = 0;
          else if (!strcmp(sched_opt, "1")) lvl = 1;
          else if (!strcmp(sched_opt, "2")) lvl = 2;
        }
        if (lvl >= 1) f |= AIR_E2K_OPT_SCHED_L1;
        if (lvl >= 2) f |= AIR_E2K_OPT_SCHED_L2;
        tmp.e2k_opt_flags_aot = f;
        /* Tier-1 JIT: use single-pass list scheduling (SCHED_L1) unless
         * AIWN_E2K_SCHED_LEVEL is explicitly set; AOT keeps multi-pass L2.
         * Keep IFCONV enabled on both (faster to compile and 4.2% smaller). */
        tmp.e2k_opt_flags_jit = f;
        if (!sched_opt || !*sched_opt)
          tmp.e2k_opt_flags_jit &= ~(uint32_t)AIR_E2K_OPT_SCHED_L2;
        const char *st_env = getenv("AIWN_E2K_STATS");
        tmp.e2k_stats = (st_env && !strcmp(st_env, "1")) ? 1 : (!st_env && AIWN_E2K_DEFAULT_TRACE) ? 1 : 0;
        const char *ssa_o = getenv("AIWN_E2K_SSA");
        tmp.e2k_ssa = (ssa_o && ssa_o[0] == '1' && !ssa_o[1]) ? 1
                    : (!ssa_o && AIWN_E2K_DEFAULT_AOT_SSA) ? 1 : 0;
        const char *pk = getenv("AIWN_E2K_PACKED");
        unsigned pk_h = aiwn_e2k_hard_factor(pk);
        tmp.e2k_packed = pk_h ? (int)pk_h
                       : (pk && !strcmp(pk, "1")) ? 1
                       : (!pk ? AIWN_E2K_DEFAULT_PACKED : 0);
        const char *pkb = getenv("AIWN_E2K_PACKED_BANKS");
        tmp.e2k_packed_banks = (pkb && !strcmp(pkb, "1")) ? 1
                             : (pkb && !strcmp(pkb, "2")) ? 2
                             : (pkb && !strcmp(pkb, "4")) ? 4
                             : (!pkb ? AIWN_E2K_DEFAULT_PACKED_BANKS : 0);
#if AIR_EXPERIMENTAL_E2K_UNROLL
        const char *unr = getenv("AIWN_E2K_UNROLL");
        int up = (unr && !strcmp(unr, "exact2")) ? AIR_E2K_UNROLL_EXACT2
               : (unr && !strcmp(unr, "exact4")) ? AIR_E2K_UNROLL_EXACT4
               : (unr && !strcmp(unr, "2")) ? 2
               : (unr && !strcmp(unr, "4")) ? 4 : -1;
#if AIR_EXPERIMENTAL_E2K_PACKED
        if (up < 0) {
          unsigned uh = aiwn_e2k_hard_factor(unr);
          if (uh) up = (int)(AIR_E2K_UNROLL_HARD | uh);
        }
#endif
        if (!unr && AIWN_E2K_DEFAULT_AOT_UNROLL) up = -2;
        tmp.e2k_unroll = up;
        const char *junr = getenv("AIWN_E2K_JIT_UNROLL");
        tmp.e2k_jit_unroll = (junr && !strcmp(junr, "1")) ? 1
                           : (!junr && AIWN_E2K_DEFAULT_JIT_UNROLL) ? 1 : 0;
#endif
      }
#endif
      env = tmp;
      __atomic_store_n(&inited, 2, __ATOMIC_RELEASE);
    } else {
      while (__atomic_load_n(&inited, __ATOMIC_ACQUIRE) != 2)
        PAUSE;
    }
  }
  return env;
}

/* Indices 0..31 are part of the CL_TierGetStats ABI. */
enum {
  AIWN_STAT_TIER0_COMPILES = 0,
  AIWN_STAT_TIER1_COMPILES = 1,
  AIWN_STAT_TIER0_TO_1_UPS = 2,
  AIWN_STAT_TIER1_TO_2_UPS = 3,
  AIWN_STAT_SCHED_REORDERED = 4,
  AIWN_STAT_EGRAPH_REWRITES = 5,
  AIWN_STAT_APTER64_REGIONS = 6,
  AIWN_STAT_CSR_REGIONS = 7,
  AIWN_STAT_TIER2_TO_3_UPS = 8,
  AIWN_STAT_T0_COMPILE_NS = 9,
  AIWN_STAT_T1_COMPILE_NS = 10,
  AIWN_STAT_T2_COMPILE_NS = 11,
  AIWN_STAT_T3_COMPILE_NS = 12,
  AIWN_STAT_PGO_LIVE_HITS = 13,
  AIWN_STAT_PGO_PROFILE_HITS = 14,
  AIWN_STAT_PGO_STATIC_FALLBACKS = 15,
  AIWN_STAT_PGO_DROPS_NB_MISMATCH = 16,
  AIWN_STAT_PGO_DROPS_INLINE = 17,
  AIWN_STAT_PGO_DROPS_UNROLL = 18,
  AIWN_STAT_VECTORIZED_LOOPS = 19,
  AIWN_STAT_UNROLLED_LOOPS = 20,
  AIWN_STAT_SLP_WIDENINGS = 21,
  AIWN_STAT_INLINED_CALLS = 22,
  AIWN_STAT_LICM_HOISTS = 23,
  AIWN_STAT_SSA_FOLDS = 24,
  AIWN_STAT_CFG_THREADS = 25,
  AIWN_STAT_VSSA_REWRITES = 26,
  AIWN_STAT_RELOC_DIRECT_CALLS = 27,
  AIWN_STAT_RELOC_VENEER_CALLS = 28,
  AIWN_STAT_STUB_T2_PATCHES = 29,
  AIWN_STAT_BAIL_SCHED = 30,
  AIWN_STAT_BAIL_TINY_LEAF = 31,
  AIWN_STAT_BAIL_ANON = 32,
  AIWN_STAT_BAIL_OTHER = 33,
  AIWN_STAT_COUNT = 34,
};

static int64_t aiwn_tier_stats[AIWN_STAT_COUNT];
#define AIWN_STAT_ADD(k, v)                                                    \
  __atomic_fetch_add(&aiwn_tier_stats[(k)], (int64_t)(v), __ATOMIC_RELAXED)
#define AIWN_STAT_LOAD(k)                                                      \
  __atomic_load_n(&aiwn_tier_stats[(k)], __ATOMIC_RELAXED)

int64_t CL_TierGetStats(int64_t which) {
  return (which >= 0 && which < 32) ? AIWN_STAT_LOAD(which) : 0;
}

static inline void aiwn_tier_dump_diag_stderr(void) {
  fprintf(stderr,
          "[tier-diag] compiles: t0=%lld eager=%lld | promos: T0->1=%lld T1->2=%lld T2->3=%lld\n"
          "[tier-diag] time(ms): t0=%.2f t1=%.2f t2=%.2f t3=%.2f\n"
          "[tier-diag] pgo: live=%lld profile=%lld static=%lld | drops: nb=%lld inline=%lld unroll=%lld\n"
          "[tier-diag] opts: vplan=%lld unroll=%lld slp=%lld inline=%lld licm=%lld ssa_folds=%lld cfg_thr=%lld vssa=%lld\n"
          "[tier-diag] sched: reord=%lld eg_rw=%lld apter=%lld csr=%lld | calls: direct=%lld veneer=%lld stub_patch=%lld\n"
          "[tier-diag] bails: anon=%lld sched=%lld tiny_leaf=%lld other=%lld\n",
          (long long)AIWN_STAT_LOAD(AIWN_STAT_TIER0_COMPILES),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_TIER1_COMPILES),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_TIER0_TO_1_UPS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_TIER1_TO_2_UPS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_TIER2_TO_3_UPS),
          (double)AIWN_STAT_LOAD(AIWN_STAT_T0_COMPILE_NS) / 1e6,
          (double)AIWN_STAT_LOAD(AIWN_STAT_T1_COMPILE_NS) / 1e6,
          (double)AIWN_STAT_LOAD(AIWN_STAT_T2_COMPILE_NS) / 1e6,
          (double)AIWN_STAT_LOAD(AIWN_STAT_T3_COMPILE_NS) / 1e6,
          (long long)AIWN_STAT_LOAD(AIWN_STAT_PGO_LIVE_HITS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_PGO_PROFILE_HITS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_PGO_STATIC_FALLBACKS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_PGO_DROPS_NB_MISMATCH),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_PGO_DROPS_INLINE),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_PGO_DROPS_UNROLL),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_VECTORIZED_LOOPS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_UNROLLED_LOOPS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_SLP_WIDENINGS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_INLINED_CALLS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_LICM_HOISTS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_SSA_FOLDS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_CFG_THREADS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_VSSA_REWRITES),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_SCHED_REORDERED),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_EGRAPH_REWRITES),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_APTER64_REGIONS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_CSR_REGIONS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_RELOC_DIRECT_CALLS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_RELOC_VENEER_CALLS),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_STUB_T2_PATCHES),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_BAIL_ANON),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_BAIL_SCHED),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_BAIL_TINY_LEAF),
          (long long)AIWN_STAT_LOAD(AIWN_STAT_BAIL_OTHER));
}

static inline void aiwn_tier_register_diag_atexit(void) {
  static int registered;
  if (!__atomic_exchange_n(&registered, 1, __ATOMIC_ACQ_REL))
    atexit(aiwn_tier_dump_diag_stderr);
}

static int aiwn_env_verify(void) { return aiwn_env_snapshot().verify; }
static int aiwn_env_no_avx(void) { return aiwn_env_snapshot().no_avx; }

#if AIWN_ARCH_WASM
static const char *aiwn_compile_dbg_name(const char *name,
                                         const CLIrArray *ir, uint32_t n) {
  static _Thread_local char buf[64];
  P(name && *name, name);
  int64_t line = 0;
  DOr(i, 1, n,
      if (CL_IrNode(ir, i)->line) { line = CL_IrNode(ir, i)->line; break; });
  if (line)
    snprintf(buf, sizeof buf, "__stmt_%lld", (long long)line);
  else
    snprintf(buf, sizeof buf, "__stmt");
  return buf;
}
#endif

// AOT enclosing-function identity
static int64_t aiwn_stk_set_aot_fun_name(int64_t *stk) {
  CCmpCtrl *cc = (CCmpCtrl *)(uintptr_t)stk[0];
  const char *name = (const char *)(uintptr_t)stk[1];
  P(!cc, 0);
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
  P(!name, -1);
  char lower[16];
  size_t i = 0;
  for (; i < sizeof lower - 1 && name[i]; i++) {
    unsigned char ch = (unsigned char)name[i];
    lower[i] = (char)(AIWN_BETWEEN(ch, 'A', 'Z') ? ch + ('a' - 'A') : ch);
  }
  lower[i] = 0;
  P(!strcmp(lower, "none"), 0);
  P(!strcmp(lower, "speed"), 1);
  P(!strcmp(lower, "speed_and_size"), 2);
  return -1;
}

// Explicit error propagation: no setjmp/longjmp.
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

// ---------------------------------------------------------------------------
// Private data shared by the AIR lowering and code-generation passes.
// ---------------------------------------------------------------------------
#define AIWN_PINNED_R15  (-1001)
#define AIWN_REGVAR_BASE (-2000)

#if !AIWN_ARCH_WASM && (defined(_WIN32) || defined(_WIN64))
#  define AIWN_WIN64 1
#else
#  define AIWN_WIN64 0
#endif

#define AIWN_ASM_RELOC_ABS      0
#define AIWN_ASM_RELOC_REL      1
#define AIWN_ASM_RELOC_EXPORT   2
#define AIWN_ASM_RELOC_FRAME    3
#define AIWN_ASM_RELOC_LOCAL    4
#define AIWN_ASM_RELOC_F_EXPORT 1
#define AIWN_ASM_RELOC_F_REL    2

#define AIWN_IET_REL_I32   8
#define AIWN_IET_ASM_IMM32 13
#define AIWN_IET_ASM_IMM64 14

static void aiwn_flush_code(void *rw_site, size_t len) {
  void *exec = aiwn_publish_code_ptr(rw_site);
  AIWN_CLEAR_CACHE((char *)exec, (char *)exec + len);
}

typedef enum { DK_BYTES, DK_RELOC, DK_JMPTAB, DK_SHORT, DK_JIT_ENTRY, DK_PGO_PTR, DK_AOT_SYM } DataKind;
typedef struct {
  DataKind kind;
  unsigned char *bytes;
  size_t len, cap, align, off;
  CCodeMisc *misc;
  uint64_t pgo_byte_off;
  const char *sym_name;
} DataItem;

typedef struct {
  uint32_t off;
  uint8_t width, kind, flags;
  int64_t addend;
  char name[AIWN_ASM_RELOC_NAME_MAX];
} AsmReloc;

static int is_f64(int raw) { return raw == RT_F64; }

static int64_t f64_byte_offset(uint64_t bits, int *ok) {
  double d = AIWN_LOAD_AS(double, &bits);
  *ok = isfinite(d) && d == floor(d) && d >= (double)INT64_MIN &&
        d < 9223372036854775808.0;
  return *ok ? (int64_t)d : 0;
}

static int raw_unsigned(int raw) {
  return AIWN_IN(raw, RT_U8i, RT_U16i, RT_U32i, RT_U64i, RT_PTR);
}

static int atomic_width(int raw) {
  switch (raw) {
  case RT_I8i: case RT_U8i:   return 1;
  case RT_I16i: case RT_U16i: return 2;
  case RT_I32i: case RT_U32i: return 4;
  case RT_F64:                return AIWN_F64_IS_BF32 ? 4 : 8;
  default:                    return 8;
  }
}

static int raw_bytes(int raw) { return raw == RT_U0 ? 0 : atomic_width(raw); }

static size_t align_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

static int is_relcmp(int ty) {
  return AIWN_IN(ty, IC_LT, IC_GT, IC_LE, IC_GE);
}

static void rpn_arity(int ty, int64_t len, int *pop, int *push) {
  *push = *pop = 0;
  switch (ty) {
  case IC_I64: case IC_F64: case IC_STR: case IC_CHR: case IC_STATIC:
  case IC_BASE_PTR: case IC_IREG: case IC_FREG: case IC_GLOBAL:
  case IC_RELOC: case IC_SHORT_ADDR: case IC_SCOPE_END:
    *push = 1;
    return;
  case IC_NOP: case __IC_SET_FRAME_SIZE: case IC_SUB_PROLOG:
  case __IC_SET_STATIC_DATA: case __IC_STATICS_SIZE: case IC_LABEL:
  case IC_GOTO: case IC_SUB_CALL: case IC_SUB_RET: case IC_LOCK:
  case IC_RAW_BYTES:
    return;
  case IC_RET: case IC_GOTO_IF: case __IC_ARG: case IC_GET_VARGS_PTR:
  case IC_BOUNDED_SWITCH: case IC_UNBOUNDED_SWITCH:
    *pop = 1;
    return;
  case IC_CALL: case __IC_CALL:
    *pop = (int)(len > 0 ? len : 0) + 1;
    *push = 1;
    return;
  case __IC_VARGS:
    *pop = (int)(len > 0 ? len : 0);
    *push = 1;
    return;
  case IC_STORE:
    *pop = 2;
    return;
  case IC_SELECT: case IC_BYTE_XLAT: case IC_GF2P8AFFINE:
    *pop = 3;
    *push = 1;
    return;
  case IC_CUSE: case IC_BLIT_KEY8:
    *pop = 4;
    *push = 1;
    return;
  case IC_NEG: case IC_POS: case IC_LNOT: case IC_BNOT: case IC_TO_I64:
  case IC_TO_F64: case IC_TO_BOOL: case IC_TYPECAST: case IC_SQRT: case IC_SQR:
  case IC_SQR_I64: case IC_SQR_U64: case IC_ABS: case IC_SIGN_I64:
  case IC_SIN: case IC_COS: case IC_TAN: case IC_ATAN: case IC_DEREF:
  case IC_ADDR_OF: case IC_POST_INC: case IC_POST_DEC: case IC_PRE_INC:
  case IC_PRE_DEC: case IC_LOAD: case IC_FS: case IC_GS: case IC_PREFETCH:
    *pop = 1;
    *push = 1;
    return;
  default:
    *pop = 2;
    *push = 1;
    return;
  }
}

// ---------------------------------------------------------------------------
// Call target and signature resolution helpers.
// ---------------------------------------------------------------------------
static int aiwn_valid_call_target(void *p, int wasm_aot) {
  P(!p || p == (void *)(uintptr_t)UINT64_MAX || p == CL_DoNothingAddr(), 0);
#if AIWN_ARCH_WASM
  if (wasm_aot) {
    uint64_t ip = (uint64_t)(uintptr_t)p;
    uint64_t base = CL_AotBundleBase();
    if (ip < 0x10000)
      return ip != 0; /* host C import slot */
    return ip >= base && ip < base + (uint64_t)AiwnWasmAotBundleCount();
  }
#else
  (void)wasm_aot;
#endif
  return 1;
}

static int fun_ret_f64(CHashFun *fn) {
  return fn && fn->return_class && fn->return_class->raw_type == RT_F64;
}
static int fun_is_vargs(CHashFun *fn) {
  return fn && (fn->base.flags & CLSF_VARGS) != 0;
}
static int fun_arg_raws(CHashFun *fn, int *out, int max) {
  int n = 0;
  P(!fn, 0);
  for (CMemberLst *m = fn->base.members_lst; m && n < max; m = m->next, n++)
    out[n] = m->member_class ? m->member_class->raw_type : RT_I64i;
  return n;
}

typedef struct {
  uint64_t addr;    // 0 means empty
  uint64_t f64mask; // bit i: parameter i is F64
  uint32_t nargs;
  uint8_t vararg;
} FnSig;
static _Thread_local FnSig *aiwn_fnsigs;
static _Thread_local size_t aiwn_fnsig_cap, aiwn_fnsig_n;

static size_t fnsig_hash(uint64_t addr, size_t mask) {
  uint64_t x = addr >> 4;
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ULL;
  return (size_t)((x ^ (x >> 33)) & (uint64_t)mask);
}

static void fnsig_grow(void) {
  size_t cap = aiwn_fnsig_cap ? aiwn_fnsig_cap * 2 : 64;
  FnSig *p = calloc(cap, sizeof *p);
  if (!p)
    FAIL("out of memory");
  DO(aiwn_fnsig_cap,
     FnSig s = aiwn_fnsigs[i];
     if (!s.addr) continue;
     size_t h = fnsig_hash(s.addr, cap - 1);
     while (p[h].addr) h = (h + 1) & (cap - 1);
     p[h] = s);
  free(aiwn_fnsigs);
  aiwn_fnsigs = p;
  aiwn_fnsig_cap = cap;
aiwn_fail:
  return;
}

static void fnsig_add(uint64_t addr, int nargs, uint64_t f64mask, int vararg) {
  PV(!addr);
  if ((aiwn_fnsig_n + 1) * 10 >= aiwn_fnsig_cap * 7)
    fnsig_grow();
  size_t mask = aiwn_fnsig_cap - 1, h = fnsig_hash(addr, mask);
  while (aiwn_fnsigs[h].addr && aiwn_fnsigs[h].addr != addr)
    h = (h + 1) & mask;
  if (!aiwn_fnsigs[h].addr)
    aiwn_fnsig_n++;
  aiwn_fnsigs[h] = (FnSig){addr, f64mask, nargs > 0 ? (uint32_t)nargs : 0,
                           vararg != 0};
}

static const FnSig *fnsig_find(uint64_t addr) {
  P(!addr || !aiwn_fnsig_cap, NULL);
  size_t mask = aiwn_fnsig_cap - 1, h = fnsig_hash(addr, mask);
  while (aiwn_fnsigs[h].addr) {
    if (aiwn_fnsigs[h].addr == addr)
      return &aiwn_fnsigs[h];
    h = (h + 1) & mask;
  }
  return NULL;
}

// ---------------------------------------------------------------------------
// WASM bundle state and last-module export.
// ---------------------------------------------------------------------------
#if AIWN_WASM_EMIT
static uint8_t *aiwn_wasm_last_module;
static size_t aiwn_wasm_last_module_len;
uint8_t *AiwnWasmLastModuleBytes(void) { return aiwn_wasm_last_module; }
size_t AiwnWasmLastModuleLen(void) { return aiwn_wasm_last_module_len; }

static int aiwn_aot_bundle;
#define AIWN_WASM_BUNDLE_BASE UINT64_C(1048576)

typedef struct { char *name; uint64_t index; } AiwnWasmFun;
typedef struct { char *name; void *address; } AiwnWasmSlot;
static AiwnWasmFun *aiwn_funcs;
static int aiwn_funcs_n, aiwn_funcs_cap;
static AiwnWasmSlot *aiwn_slots;
static int aiwn_slots_n, aiwn_slots_cap;

static int aiwn_wasm_grow(void **ptr, int *cap, int n, size_t elem) {
  P(n < *cap, 1);
  int nc = *cap ? *cap * 2 : 64;
  void *np = realloc(*ptr, (size_t)nc * elem);
  P(!np, 0);
  *ptr = np;
  *cap = nc;
  return 1;
}

void CL_AotBundleBegin(void) {
  aiwn_aot_bundle = 1;
  aiwn_funcs_n = 0;
  AiwnWasmDataMark();
  AiwnWasmAotBundleBegin(AIWN_WASM_BUNDLE_BASE, 1);
}
int CL_AotBundleActive(void) { return aiwn_aot_bundle; }
uint64_t CL_AotBundleBase(void) { return AIWN_WASM_BUNDLE_BASE; }
void CL_AotFuncAdd(const char *name, uint64_t index) {
  PV(!name || !*name);
  DO(aiwn_funcs_n,
     if (!strcmp(aiwn_funcs[i].name, name)) {
       aiwn_funcs[i].index = index;
       return;
     });
  PV(!aiwn_wasm_grow((void **)&aiwn_funcs, &aiwn_funcs_cap, aiwn_funcs_n,
                     sizeof *aiwn_funcs));
  aiwn_funcs[aiwn_funcs_n++] = (AiwnWasmFun){strdup(name), index};
}
int CL_AotFuncCount(void) { return aiwn_funcs_n; }
const char *CL_AotFuncName(int k) {
  return k >= 0 && k < aiwn_funcs_n ? aiwn_funcs[k].name : "";
}
uint64_t CL_AotFuncIndex(int k) {
  return k >= 0 && k < aiwn_funcs_n ? aiwn_funcs[k].index : 0;
}
uint8_t *CL_AotBundleFinish(size_t *len, int *nfuncs) {
  aiwn_aot_bundle = 0;
  return AiwnWasmAotBundleFinish(
      (uint64_t)(uintptr_t)AiwnWasmDataBase() + AiwnWasmDataStart(),
      (uint8_t *)AiwnWasmDataBase() + AiwnWasmDataStart(),
      AiwnWasmDataUsed() - AiwnWasmDataStart(), len, nfuncs);
}

void CL_AotSlotReset(void) { aiwn_slots_n = 0; }
void CL_AotSlotAdd(const char *name, void *address) {
  PV(!address || !aiwn_wasm_grow((void **)&aiwn_slots, &aiwn_slots_cap,
                                 aiwn_slots_n, sizeof *aiwn_slots));
  aiwn_slots[aiwn_slots_n++] =
      (AiwnWasmSlot){name && *name ? strdup(name) : NULL, address};
}
int CL_AotSlotCount(void) { return aiwn_slots_n; }
const char *CL_AotSlotName(int k) {
  return k >= 0 && k < aiwn_slots_n && aiwn_slots[k].name ? aiwn_slots[k].name
                                                           : "";
}
void *CL_AotSlotAddress(int k) {
  return k >= 0 && k < aiwn_slots_n ? aiwn_slots[k].address : NULL;
}
#endif
