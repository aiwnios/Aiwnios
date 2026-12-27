// Process-wide backend options and per-thread compiler diagnostics.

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
  int tier_enable, tier_threshold, tier_trace, tier_live_pgo, tier3, tier_skip_t0, sched_mode;
  /* AIR tier-policy knobs. Every field defaults to the historical behaviour:
   * zero thresholds/caps mean "AIR default", and the Tier-3 hooks stay off
   * until an explicit environment request. */
  int tier_t2_threshold, tier_telemetry, tier_diag;
  int air_graph_regalloc, air_global_regalloc, air_t3_thread, air_t3_remat;
  int air_vector_aa, air_tbaa;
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

#if AIWN_ARCH_E2K
static int aiwn_e2k_env_bool(const char *name, int defval) {
  const char *opt = getenv(name);
  if (!opt || !*opt) return defval;
  if (!strcmp(opt, "0") || !strcmp(opt, "off") || !strcmp(opt, "false")) return 0;
  if (!strcmp(opt, "1") || !strcmp(opt, "on") || !strcmp(opt, "true")) return 1;
  return defval;
}
static unsigned aiwn_e2k_hard_factor(const char *opt) {
  if (!opt) return 0;
  if (!strcmp(opt, "hard2")) return 2;
  if (!strcmp(opt, "hard4")) return 4;
  if (!strcmp(opt, "hard8")) return 8;
  if (!strcmp(opt, "hard16")) return 16;
  if (!strcmp(opt, "hard32")) return 32;
  return 0;
}
#endif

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
      /* Supported Tier-1 -> Tier-2 -> Tier-3 pipeline: skip unoptimized Tier-0
       * baseline and enable Tier 3 (AIR_X64_OPT_AGGRESSIVE_AOT) by default;
       * both remain opt-out via AIWN_TIER_SKIP_T0=0 / AIWN_TIER3=0. */
      const char *skip_t0 = getenv("AIWN_TIER_SKIP_T0");
      tmp.tier_skip_t0 = (!skip_t0 || strcmp(skip_t0, "0") != 0) ? 1 : 0;
      const char *t3 = getenv("AIWN_TIER3");
      tmp.tier3 = (!t3 || strcmp(t3, "0") != 0) ? 1 : 0;
      const char *sched = getenv("AIWN_AIR_SCHED");
      tmp.sched_mode = sched ? atoi(sched) : -1;
      const char *t2thr = getenv("AIWN_TIER_T2_THRESHOLD");
      tmp.tier_t2_threshold = t2thr ? atoi(t2thr) : 0;
      if (tmp.tier_t2_threshold < 0) tmp.tier_t2_threshold = 0;
      tmp.tier_telemetry = aiwn_env_flag("AIWN_TIER_TELEMETRY", 1);
      tmp.tier_diag = aiwn_env_flag("AIWN_TIER_DIAG", 1);
      tmp.air_graph_regalloc = aiwn_env_flag("AIWN_AIR_GRAPH_REGALLOC", 1);
      const char *glob_ra = getenv("AIWN_AIR_GLOBAL_REGALLOC");
      tmp.air_global_regalloc = (!glob_ra || strcmp(glob_ra, "0") != 0) ? 1 : 0;
      const char *t3_thr = getenv("AIWN_AIR_T3_THREAD");
      tmp.air_t3_thread = (!t3_thr || strcmp(t3_thr, "0") != 0) ? 1 : 0;
      const char *t3_rem = getenv("AIWN_AIR_T3_REMAT");
      tmp.air_t3_remat = (!t3_rem || strcmp(t3_rem, "0") != 0) ? 1 : 0;
      const char *vec_aa = getenv("AIWN_AIR_VECTOR_AA");
      tmp.air_vector_aa = (!vec_aa || strcmp(vec_aa, "0") != 0) ? 1 : 0;
      tmp.air_tbaa = aiwn_env_flag("AIWN_AIR_TBAA", 1);
      const char *aft = getenv("AIWN_AIR_FEATURES_TIER");
      tmp.air_features_tier = aft ? atoi(aft) : 2;
      const char *af = getenv("AIWN_AIR_FEATURES");
      if (af) {
        tmp.air_features_set = 1;
        uint64_t m = 0;
        if (strcmp(af, "0") != 0 && strcmp(af, "none") != 0) {
          if (strstr(af, "all")) {
            m |= (UINT64_C(1) << 5)  /* VECTOR_SSA */
               | (UINT64_C(1) << 6)  /* KEEP_X */
               | (UINT64_C(1) << 7)  /* STRIPE_TILE */
               | (UINT64_C(1) << 20) /* CROSS_EDGE_TRANSFERS */
               | (UINT64_C(1) << 24) /* NARROW_STORE_LOAD */
               | (UINT64_C(1) << 25) /* UNROLL_JAM */
               | (UINT64_C(1) << 28) /* REGIONAL_SPLIT */
               | (UINT64_C(1) << 30) /* X64_BUCKET_LAYOUT */
               | (UINT64_C(1) << 34) /* DOMINATED_FACTS */
               | (UINT64_C(1) << 37);/* X64_SCALAR_FP_MEM */
          }
          if (strstr(af, "vector_ssa"))       m |= UINT64_C(1) << 5;
          if (strstr(af, "keep_x"))           m |= UINT64_C(1) << 6;
          if (strstr(af, "stripe_tile"))      m |= UINT64_C(1) << 7;
          if (strstr(af, "cross_edge"))       m |= UINT64_C(1) << 20;
          if (strstr(af, "narrow_store_load"))m |= UINT64_C(1) << 24;
          if (strstr(af, "unroll_jam"))       m |= UINT64_C(1) << 25;
          if (strstr(af, "regional_split"))   m |= UINT64_C(1) << 28;
          if (strstr(af, "bucket_layout"))    m |= UINT64_C(1) << 30;
          if (strstr(af, "dominated_facts"))  m |= UINT64_C(1) << 34;
          if (strstr(af, "scalar_fp_mem"))    m |= UINT64_C(1) << 37;
          if (strstr(af, "cross_all"))
            m |= (UINT64_C(1) << 0) | (UINT64_C(1) << 1) |
                 (UINT64_C(1) << 2) | (UINT64_C(1) << 3) | (UINT64_C(1) << 20);
        }
        tmp.air_features_mask = m;
      }
      /* Default to Tier-2+ VPlan vectorization (2): keeps Tier-1 compile time
       * lean (-42..-63%) and preserves 100% live-PGO counters into Tier 2,
       * where VPlan remaps live counts onto vectorized loops. */
      const char *vec = getenv("AIWN_AIR_VECTORIZE");
      tmp.vectorize_loops = vec ? atoi(vec) : 2;
      const char *vec_u = getenv("AIWN_AIR_VECTORIZE_UNROLL");
      tmp.vectorize_unroll = vec_u ? atoi(vec_u) : 0;
      const char *vec_m = getenv("AIWN_AIR_VECTORIZE_MAX_VALUES");
      tmp.vectorize_max_values = vec_m ? atoi(vec_m) : 0;
      tmp.march = getenv("AIWN_MARCH");
      const char *lto_dir = getenv("AIWN_HCRT_LLVM_LTO_DIR");
      tmp.hcrt_llvm_route = (lto_dir && *lto_dir) ? 1 : 0;
      tmp.hcrt_llvm_early_capture = aiwn_env_flag("AIWN_HCRT_LLVM_EARLY_CAPTURE", 1);
      tmp.hcrt_llvm_lean = aiwn_env_flag("AIWN_HCRT_LLVM_LEAN", 1);
      const char *regva = getenv("AIWN_HOLYC_REGVA");
      tmp.holyc_regva = (!regva || strcmp(regva, "0") != 0) ? 1 : 0;
      {
        const char *kc = getenv("AIWN_CIR_KNOWN_CALLS");
#if (AIWN_ARCH_X86_64 || AIWN_ARCH_AARCH64) && !AIWN_WIN64 && !AIWN_ARCH_WASM && !AIWN_ARCH_E2K
        tmp.cir_known_calls = (!kc || strcmp(kc, "0") != 0) ? 1 : 0;
#else
        tmp.cir_known_calls = (kc && !strcmp(kc, "1")) ? 1 : 0;
#endif
        const char *tl = getenv("AIWN_CIR_TYPED_LOCALS");
#if (AIWN_ARCH_E2K && AIWN_E2K_DEFAULT_TYPED_LOCALS) || AIWN_ARCH_WASM
        tmp.cir_typed_locals = (!tl || !*tl) ? 1 : (!strcmp(tl, "1") || !strcmp(tl, "on")) ? 1 : 0;
#else
        tmp.cir_typed_locals = (tl && !strcmp(tl, "1")) ? 1 : 0;
#endif
        tmp.cir_typed_trace = getenv("AIWN_CIR_TYPED_TRACE") != NULL;
        const char *va = getenv("AIWN_CIR_VALUE_ARGS");
#if AIWN_ARCH_E2K && !AIWN_E2K_DEFAULT_VALUE_ARGS
        tmp.cir_value_args = (va && (!strcmp(va, "1") || !strcmp(va, "on"))) ? 1 : 0;
#else
        tmp.cir_value_args = (!va || !*va) ? 1 : (!strcmp(va, "1") || !strcmp(va, "on")) ? 1 : 0;
#endif
        tmp.cir_value_args_trace = getenv("AIWN_CIR_VALUE_ARGS_TRACE") != NULL;
        const char *sa = getenv("AIWN_CIR_STRUCT_ADDR");
        tmp.cir_struct_addr = (sa && !strcmp(sa, "1")) ? 1 : 0;
        tmp.mem_origin_census = aiwn_env_flag("AIWN_MEM_ORIGIN_CENSUS", 1);
      }
#if AIWN_ARCH_E2K
      {
        uint32_t f = 0;
        const char *sched_opt = getenv("AIWN_E2K_SCHED_LEVEL");
        if (aiwn_e2k_env_bool("AIWN_E2K_ALLOC_RR", AIWN_E2K_DEFAULT_ALLOC_RR))
          f |= AIR_E2K_OPT_ALLOC_RR;
        if (aiwn_e2k_env_bool("AIWN_E2K_GREG_SPILL", AIWN_E2K_DEFAULT_GREG_SPILL))
          f |= AIR_E2K_OPT_GREG_SPILL;
        if (aiwn_e2k_env_bool("AIWN_E2K_V5_PIPES", AIWN_E2K_DEFAULT_V5_PIPES))
          f |= AIR_E2K_OPT_V5_PIPES;
        {
          int lvl = AIWN_E2K_DEFAULT_SCHED_LEVEL;
          if (sched_opt && *sched_opt) {
            if (!strcmp(sched_opt, "0") || !strcmp(sched_opt, "off")) lvl = 0;
            else if (!strcmp(sched_opt, "1")) lvl = 1;
            else if (!strcmp(sched_opt, "2")) lvl = 2;
          }
          if (lvl >= 1) f |= AIR_E2K_OPT_SCHED_L1;
          if (lvl >= 2) f |= AIR_E2K_OPT_SCHED_L2;
        }
        if (aiwn_e2k_env_bool("AIWN_E2K_IFCONV", AIWN_E2K_DEFAULT_IFCONV))
          f |= AIR_E2K_OPT_IFCONV;
        if (aiwn_e2k_env_bool("AIWN_E2K_IPD_POLICY", AIWN_E2K_DEFAULT_IPD_POLICY))
          f |= AIR_E2K_OPT_IPD_POLICY;
        if (aiwn_e2k_env_bool("AIWN_E2K_ADDR_FOLD", AIWN_E2K_DEFAULT_ADDR_FOLD))
          f |= AIR_E2K_OPT_ADDR_FOLD;
        if (aiwn_e2k_env_bool("AIWN_E2K_FP_OPT", AIWN_E2K_DEFAULT_FP_OPT))
          f |= AIR_E2K_OPT_FP_OPT;
        if (aiwn_e2k_env_bool("AIWN_E2K_CALLEE_SAVED", AIWN_E2K_DEFAULT_CALLEE_SAVED))
          f |= AIR_E2K_OPT_CALLEE_SAVED;
        if (aiwn_e2k_env_bool("AIWN_E2K_TCO", AIWN_E2K_DEFAULT_TCO))
          f |= AIR_E2K_OPT_TCO;
        if (aiwn_e2k_env_bool("AIWN_E2K_PLS_PRED", AIWN_E2K_DEFAULT_PLS_PRED))
          f |= AIR_E2K_OPT_PLS_PRED;
        if (aiwn_e2k_env_bool("AIWN_E2K_HW_LOOP", AIWN_E2K_DEFAULT_HW_LOOP))
          f |= AIR_E2K_OPT_HW_LOOP;
        tmp.e2k_opt_flags_aot = f;
        /* Tier-1 JIT: use single-pass list scheduling (SCHED_L1) unless
         * AIWN_E2K_SCHED_LEVEL is explicitly set; AOT keeps multi-pass L2.
         * Keep IFCONV enabled on both (faster to compile and 4.2% smaller). */
        tmp.e2k_opt_flags_jit = f;
        if (!sched_opt || !*sched_opt)
          tmp.e2k_opt_flags_jit &= ~(uint32_t)AIR_E2K_OPT_SCHED_L2;
        const char *st = getenv("AIWN_E2K_STATS");
        tmp.e2k_stats = (st && !strcmp(st, "1")) ? 1 : (!st && AIWN_E2K_DEFAULT_TRACE) ? 1 : 0;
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

static int64_t aiwn_stat_tier0_compiles;
static int64_t aiwn_stat_tier1_compiles;
static int64_t aiwn_stat_tier0_to_1_ups;
static int64_t aiwn_stat_tier1_to_2_ups;
static int64_t aiwn_stat_tier2_to_3_ups;
static int64_t aiwn_stat_sched_reordered;
static int64_t aiwn_stat_egraph_rewrites;
static int64_t aiwn_stat_apter64_regions;
static int64_t aiwn_stat_csr_regions;
static int64_t aiwn_stat_t0_compile_ns;
static int64_t aiwn_stat_t1_compile_ns;
static int64_t aiwn_stat_t2_compile_ns;
static int64_t aiwn_stat_t3_compile_ns;
static int64_t aiwn_stat_pgo_live_hits;
static int64_t aiwn_stat_pgo_profile_hits;
static int64_t aiwn_stat_pgo_static_fallbacks;
static int64_t aiwn_stat_pgo_drops_nb_mismatch;
static int64_t aiwn_stat_pgo_drops_inline;
static int64_t aiwn_stat_pgo_drops_unroll;
static int64_t aiwn_stat_vectorized_loops;
static int64_t aiwn_stat_unrolled_loops;
static int64_t aiwn_stat_slp_widenings;
static int64_t aiwn_stat_inlined_calls;
static int64_t aiwn_stat_licm_hoists;
static int64_t aiwn_stat_ssa_folds;
static int64_t aiwn_stat_cfg_threads;
static int64_t aiwn_stat_vssa_rewrites;
static int64_t aiwn_stat_reloc_direct_calls;
static int64_t aiwn_stat_reloc_veneer_calls;
static int64_t aiwn_stat_stub_t2_patches;
static int64_t aiwn_stat_bail_anon;
static int64_t aiwn_stat_bail_sched;
static int64_t aiwn_stat_bail_tiny_leaf;
static int64_t aiwn_stat_bail_other;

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
  case 8: return __atomic_load_n(&aiwn_stat_tier2_to_3_ups, __ATOMIC_RELAXED);
  case 9: return __atomic_load_n(&aiwn_stat_t0_compile_ns, __ATOMIC_RELAXED);
  case 10: return __atomic_load_n(&aiwn_stat_t1_compile_ns, __ATOMIC_RELAXED);
  case 11: return __atomic_load_n(&aiwn_stat_t2_compile_ns, __ATOMIC_RELAXED);
  case 12: return __atomic_load_n(&aiwn_stat_t3_compile_ns, __ATOMIC_RELAXED);
  case 13: return __atomic_load_n(&aiwn_stat_pgo_live_hits, __ATOMIC_RELAXED);
  case 14: return __atomic_load_n(&aiwn_stat_pgo_profile_hits, __ATOMIC_RELAXED);
  case 15: return __atomic_load_n(&aiwn_stat_pgo_static_fallbacks, __ATOMIC_RELAXED);
  case 16: return __atomic_load_n(&aiwn_stat_pgo_drops_nb_mismatch, __ATOMIC_RELAXED);
  case 17: return __atomic_load_n(&aiwn_stat_pgo_drops_inline, __ATOMIC_RELAXED);
  case 18: return __atomic_load_n(&aiwn_stat_pgo_drops_unroll, __ATOMIC_RELAXED);
  case 19: return __atomic_load_n(&aiwn_stat_vectorized_loops, __ATOMIC_RELAXED);
  case 20: return __atomic_load_n(&aiwn_stat_unrolled_loops, __ATOMIC_RELAXED);
  case 21: return __atomic_load_n(&aiwn_stat_slp_widenings, __ATOMIC_RELAXED);
  case 22: return __atomic_load_n(&aiwn_stat_inlined_calls, __ATOMIC_RELAXED);
  case 23: return __atomic_load_n(&aiwn_stat_licm_hoists, __ATOMIC_RELAXED);
  case 24: return __atomic_load_n(&aiwn_stat_ssa_folds, __ATOMIC_RELAXED);
  case 25: return __atomic_load_n(&aiwn_stat_cfg_threads, __ATOMIC_RELAXED);
  case 26: return __atomic_load_n(&aiwn_stat_vssa_rewrites, __ATOMIC_RELAXED);
  case 27: return __atomic_load_n(&aiwn_stat_reloc_direct_calls, __ATOMIC_RELAXED);
  case 28: return __atomic_load_n(&aiwn_stat_reloc_veneer_calls, __ATOMIC_RELAXED);
  case 29: return __atomic_load_n(&aiwn_stat_stub_t2_patches, __ATOMIC_RELAXED);
  case 30: return __atomic_load_n(&aiwn_stat_bail_sched, __ATOMIC_RELAXED);
  case 31: return __atomic_load_n(&aiwn_stat_bail_tiny_leaf, __ATOMIC_RELAXED);
  default: return 0;
  }
}

static inline void aiwn_tier_dump_diag_stderr(void) {
  fprintf(stderr,
          "[tier-diag] compiles: t0=%lld eager=%lld | promos: T0->1=%lld T1->2=%lld T2->3=%lld\n"
          "[tier-diag] time(ms): t0=%.2f t1=%.2f t2=%.2f t3=%.2f\n"
          "[tier-diag] pgo: live=%lld profile=%lld static=%lld | drops: nb=%lld inline=%lld unroll=%lld\n"
          "[tier-diag] opts: vplan=%lld unroll=%lld slp=%lld inline=%lld licm=%lld ssa_folds=%lld cfg_thr=%lld vssa=%lld\n"
          "[tier-diag] sched: reord=%lld eg_rw=%lld apter=%lld csr=%lld | calls: direct=%lld veneer=%lld stub_patch=%lld\n"
          "[tier-diag] bails: anon=%lld sched=%lld tiny_leaf=%lld other=%lld\n",
          (long long)CL_TierGetStats(0), (long long)CL_TierGetStats(1),
          (long long)CL_TierGetStats(2), (long long)CL_TierGetStats(3),
          (long long)CL_TierGetStats(8),
          (double)CL_TierGetStats(9) / 1e6, (double)CL_TierGetStats(10) / 1e6,
          (double)CL_TierGetStats(11) / 1e6, (double)CL_TierGetStats(12) / 1e6,
          (long long)CL_TierGetStats(13), (long long)CL_TierGetStats(14),
          (long long)CL_TierGetStats(15), (long long)CL_TierGetStats(16),
          (long long)CL_TierGetStats(17), (long long)CL_TierGetStats(18),
          (long long)CL_TierGetStats(19), (long long)CL_TierGetStats(20),
          (long long)CL_TierGetStats(21), (long long)CL_TierGetStats(22),
          (long long)CL_TierGetStats(23), (long long)CL_TierGetStats(24),
          (long long)CL_TierGetStats(25), (long long)CL_TierGetStats(26),
          (long long)CL_TierGetStats(4), (long long)CL_TierGetStats(5),
          (long long)CL_TierGetStats(6), (long long)CL_TierGetStats(7),
          (long long)CL_TierGetStats(27), (long long)CL_TierGetStats(28),
          (long long)CL_TierGetStats(29),
          (long long)__atomic_load_n(&aiwn_stat_bail_anon, __ATOMIC_RELAXED),
          (long long)CL_TierGetStats(30), (long long)CL_TierGetStats(31),
          (long long)__atomic_load_n(&aiwn_stat_bail_other, __ATOMIC_RELAXED));
}

static inline void aiwn_tier_register_diag_atexit(void) {
  static int registered;
  if (!__atomic_exchange_n(&registered, 1, __ATOMIC_ACQ_REL))
    atexit(aiwn_tier_dump_diag_stderr);
}

#define AIWN_ENV_FLAG_FN(fn, field)                                            \
  static int fn(void) { return aiwn_env_snapshot().field; }
AIWN_ENV_FLAG_FN(aiwn_env_verify, verify)
AIWN_ENV_FLAG_FN(aiwn_env_no_avx, no_avx)

#if AIWN_ARCH_WASM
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
