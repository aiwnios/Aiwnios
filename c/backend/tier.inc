/* Three-tiered JIT compilation (Tier 0 -> Tier 1 -> Tier 2) with runtime PGO.
 *
 * Tier 0 (Fast Baseline):
 *   Zero-overhead compile (no SSA, LICM, inlining, e-graph, or scheduling).
 *   Entry stub (`mov r11, &te->target; jmp [r11]`) dispatches to `tier0_entry`,
 *   which decrements `te->counter` and calls `aiwn_tier_up_c` on threshold.
 *
 * Tier 1 (Warm Optimizing):
 *   Fast SSA + JIT leaf inlining + fast Apter-64 list scheduling (no e-graph).
 *   Atomically replaces `te->target` with `tier1_entry`, which decrements
 *   `te->t1_counter` and promotes to Tier 2 if the function stays hot.
 *
 * Tier 2 (Hot Peak Optimizing + E-Graph + PGO):
 *   Synthesizes PGO block_counts from observed call/loop hotness and runs
 *   full CFG analysis, global SSA, multi-pass LICM, e-graph equality saturation
 *   & target-cost extraction, and bidirectional pressure+latency scheduling.
 *   Atomically replaces `te->target` with `tier2_code` (zero counter overhead
 *   forever after) and frees the IR snapshot.
 *
 * Safety invariants:
 *   - Immutable RX pages (100% W^X safe): only RW heap pointer `te->target`
 *     is ever updated after initial code publication.
 *   - Multi-core wait-free: atomic CAS on `te->state` ensures exactly one
 *     thread compiles each promotion while concurrent callers keep executing
 *     the current tier without blocking.
 *   - Exact ABI preservation: out-of-line slowpath dynamically aligns `rsp`
 *     to 16 bytes via `rbp`, saves all GPR/XMM argument registers via `movups`,
 *     and tail-jumps directly to the returned code pointer.
 */
#if AIWN_BLOCK_NATIVE && !AIWN_BLOCK_RISC && !AIWN_BLOCK_S390X

enum {
  AIWN_TIER_STATE_T0 = 0,
  AIWN_TIER_STATE_COMPILING_T1 = 1,
  AIWN_TIER_STATE_T1 = 2,
  AIWN_TIER_STATE_COMPILING_T2 = 3,
  AIWN_TIER_STATE_T2 = 4,
  AIWN_TIER_STUB_BYTES = 16,
  AIWN_TIER_PREFIX_BYTES = 32,
  AIWN_TIER_CODE_OFF = 48 /* 16-byte aligned start of Tier-0 body */
};

typedef struct AiwnTierData {
  int kind;
  size_t len, align, off;
  unsigned char *bytes;
  void *misc;
} AiwnTierData;

typedef struct AiwnTierEntry {
  void *volatile target;      /* Atomic dispatch pointer read by entry stub. */
  int32_t counter;            /* Tier-0 -> Tier-1 countdown. */
  int32_t t1_counter;         /* Tier-1 -> Tier-2 countdown. */
  int32_t state;              /* AIWN_TIER_STATE_* (atomic CAS). */
  int32_t t0_calls;           /* Initial T0 threshold (for PGO entry count). */
  int32_t t1_calls;           /* Initial T1 threshold (for PGO entry count). */
  void *tier0_code;           /* Raw Tier-0 body (no counter prefix). */
  void *tier1_code;           /* Raw Tier-1 body (no counter prefix). */
  CHeapCtrl *heap;            /* Target code heap for promoted tiers. */
  AirFunction f;              /* Deep-copied pre-opt AIR snapshot. */
  AiwnTierData *data;
  int ndata;
  int has_loop;
  char name[64];
} AiwnTierEntry;

static int air_has_backedge(const AirFunction *f) {
  for (unsigned k = 0; k < f->nb; k++) {
    const AirBlock *b = &f->block[k];
    if ((b->exit == AIR_JMP || b->exit == AIR_JNZ) && b->target <= k)
      return 1;
  }
  return 0;
}

static int air_tier_eligible(const AirLower *al, int bootstrap, char **dbg,
                             const char *fn_name) {
  AiwnEnv env = aiwn_env_snapshot();
  if (!env.tier_enable || bootstrap || al->is_aot || CL_GetVerifyCode())
    return 0;
  /* Reusable HolyC functions have either a C-parser name, a non-NULL debug-info
   * table (passed by HolyC's PrsFun), or explicit parameters. One-shot top-level
   * statements have none of these and stay stub-free. */
  int is_reusable_fn = (fn_name && *fn_name) || (dbg != NULL) || (al->f.argc > 0);
  if (!is_reusable_fn) return 0;
  if (!air_can_schedule(&al->f)) return 0;
  if (al->f.is_vararg || al->f.bc_fail_fn) return 0;
  if (al->f.nv < 4 || al->f.nv > 4096 || al->ndata > 128) return 0;
  for (int i = 0; i < al->ndata; i++) {
    int k = al->data[i].kind;
    if (k == DK_RELOC || k == DK_JMPTAB || k == DK_SHORT)
      return 0;
  }
  return 1;
}

static void air_tier_free_air(AirFunction *f) {
  free(f->v); free(f->block); free(f->switches); free(f->switch_cases);
  free(f->vars); free(f->calls); free(f->call_args); free(f->param_f64);
  memset(f, 0, sizeof *f);
}

static void air_tier_free_snapshot(AiwnTierEntry *te) {
  air_tier_free_air(&te->f);
  if (te->data) {
    for (int i = 0; i < te->ndata; i++) free(te->data[i].bytes);
    free(te->data);
    te->data = NULL;
    te->ndata = 0;
  }
}

static void *air_dup_mem(const void *src, size_t n) {
  if (!n) return NULL;
  void *p = malloc(n);
  if (p) memcpy(p, src, n);
  return p;
}

static int air_tier_clone_air(const AirFunction *src, AirFunction *dst) {
  *dst = *src;
  dst->v = NULL; dst->block = NULL; dst->switches = NULL;
  dst->switch_cases = NULL; dst->vars = NULL; dst->calls = NULL;
  dst->call_args = NULL; dst->param_f64 = NULL; dst->asms = NULL;
  dst->block_counts = NULL; dst->branch_prob = NULL;
  int ok = 1;
  if (src->nv) { dst->v = (AirValue *)air_dup_mem(src->v, src->nv * sizeof *src->v); dst->vcap = src->nv; ok &= dst->v != NULL; }
  if (src->nb) { dst->block = (AirBlock *)air_dup_mem(src->block, src->nb * sizeof *src->block); dst->bcap = src->nb; ok &= dst->block != NULL; }
  if (src->nswitches) { dst->switches = (AirSwitch *)air_dup_mem(src->switches, src->nswitches * sizeof *src->switches); dst->switchcap = src->nswitches; ok &= dst->switches != NULL; }
  if (src->nswitch_cases) { dst->switch_cases = (AirSwitchCase *)air_dup_mem(src->switch_cases, src->nswitch_cases * sizeof *src->switch_cases); dst->switch_casecap = src->nswitch_cases; ok &= dst->switch_cases != NULL; }
  if (src->nvars) { dst->vars = (AirVar *)air_dup_mem(src->vars, src->nvars * sizeof *src->vars); dst->varcap = src->nvars; ok &= dst->vars != NULL; }
  if (src->ncalls) { dst->calls = (AirCall *)air_dup_mem(src->calls, src->ncalls * sizeof *src->calls); dst->callcap = src->ncalls; ok &= dst->calls != NULL; }
  if (src->ncall_args) { dst->call_args = (AirCallArg *)air_dup_mem(src->call_args, src->ncall_args * sizeof *src->call_args); dst->call_argcap = src->ncall_args; ok &= dst->call_args != NULL; }
  if (src->argc) { dst->param_f64 = (uint8_t *)air_dup_mem(src->param_f64, src->argc); dst->param_cap = src->argc; ok &= dst->param_f64 != NULL; }
  if (!ok) air_tier_free_air(dst);
  return ok;
}

static AiwnTierEntry *air_tier_snapshot(const AirLower *al, CHeapCtrl *heap,
                                        const char *fn_name, int has_loop) {
  AiwnTierEntry *te = (AiwnTierEntry *)calloc(1, sizeof *te);
  if (!te) return NULL;
  te->heap = heap;
  te->has_loop = has_loop;
  if (fn_name) snprintf(te->name, sizeof te->name, "%s", fn_name);
  int ok = air_tier_clone_air(&al->f, &te->f);
  if (ok && al->ndata > 0) {
    te->data = (AiwnTierData *)calloc((size_t)al->ndata, sizeof *te->data);
    if (!te->data) ok = 0;
    else {
      te->ndata = al->ndata;
      for (int i = 0; i < al->ndata && ok; i++) {
        te->data[i].kind = al->data[i].kind;
        te->data[i].len = al->data[i].len;
        te->data[i].align = al->data[i].align;
        te->data[i].misc = al->data[i].misc;
        if (al->data[i].bytes && al->data[i].len) {
          te->data[i].bytes = (unsigned char *)air_dup_mem(al->data[i].bytes, al->data[i].len);
          if (!te->data[i].bytes) ok = 0;
        }
      }
    }
  }
  if (!ok) {
    air_tier_free_snapshot(te);
    free(te);
    return NULL;
  }
  return te;
}

static size_t air_tier_emit_slowpath(unsigned char *dst, AiwnTierEntry *te,
                                     void *(*helper)(AiwnTierEntry *));

/* Publish compiled x86-64 code + data blob; if `with_t1_counter` is set,
 * prepend a 32-byte countdown prefix that triggers `tier2_helper`. */
static void *air_tier_publish_x64(AiwnTierEntry *te, const X64Stream *code,
                                  const AirOffsets *off, int with_t1_counter,
                                  void *(*tier2_helper)(AiwnTierEntry *),
                                  void **raw_body_out) {
  size_t cur = 0;
  for (int i = 0; i < te->ndata; i++) {
    cur = align_up(cur, te->data[i].align ? te->data[i].align : 8);
    te->data[i].off = cur;
    cur += te->data[i].len;
  }
  size_t data_total = align_up(cur, 16);
  size_t code_off = with_t1_counter ? AIWN_TIER_PREFIX_BYTES : 0;
  unsigned char slow_buf[320];
  size_t slow_off = 0, slow_len = 0;
  if (with_t1_counter) {
    slow_off = align_up(code_off + code->len, 16);
    slow_len = air_tier_emit_slowpath(slow_buf, te, tier2_helper);
  }
  size_t data_off = with_t1_counter ? align_up(slow_off + slow_len, 16)
                                    : align_up(code->len, 16);
  size_t total = data_off + data_total;
  size_t plain_total = total;
  size_t max_veneer = 0;
  for (int i = 0; i < te->ndata; i++) {
    if (te->data[i].kind == DK_JIT_ENTRY) {
      te->data[i].off = data_off + max_veneer;
      max_veneer += 14;
    }
  }
retry_pub:;
  void *raw_exec = CL_CodeAlloc(te->heap, (int64_t)(total + 24));
  if (!raw_exec) return NULL;
  unsigned char *raw_rw = (unsigned char *)CL_CodeWritePtr(raw_exec);
  size_t pad = (16 - ((uintptr_t)raw_rw & 15)) & 15;
  if (pad && pad < sizeof(int64_t)) pad += 16;
  unsigned char *base = raw_rw + pad;
  char *entry = (char *)aiwn_publish_code_ptr(base);
  if (max_veneer && total == plain_total) {
    for (unsigned i = 0; i < off->nblob_refs; i++) {
      const AiwnTierData *d = &te->data[off->blob_refs[i].data_idx];
      if (d->kind != DK_JIT_ENTRY) continue;
      size_t site = code_off + off->blob_refs[i].site;
      int64_t disp = (int64_t)(uintptr_t)d->misc - (int64_t)(uintptr_t)(entry + site + 4);
      if (disp < INT32_MIN || disp > INT32_MAX) {
        A_FREE(raw_exec);
        data_off = align_up(data_off + max_veneer, 16);
        total = data_off + data_total;
        goto retry_pub;
      }
    }
  }
  if (pad) ((int64_t *)base)[-1] = -(int64_t)pad;
  memset(base, 0, total);
  if (with_t1_counter) {
    memset(base, 0x90, AIWN_TIER_PREFIX_BYTES);
    base[0] = 0x49; base[1] = 0xbb;
    uint64_t cnt_addr = (uint64_t)(uintptr_t)&te->t1_counter;
    memcpy(base + 2, &cnt_addr, 8);
    base[10] = 0x41; base[11] = 0x83; base[12] = 0x2b; base[13] = 0x01;
    base[14] = 0x0f; base[15] = 0x8e;
    int32_t rel = (int32_t)((int64_t)slow_off - 20);
    memcpy(base + 16, &rel, 4);
    memcpy(base + code_off, code->bytes, code->len);
    memcpy(base + slow_off, slow_buf, slow_len);
  } else {
    memcpy(base, code->bytes, code->len);
  }
  unsigned char *data_blob = base + data_off;
  for (int i = 0; i < te->ndata; i++) {
    if (te->data[i].bytes && te->data[i].len)
      memcpy(data_blob + te->data[i].off, te->data[i].bytes, te->data[i].len);
  }
  for (unsigned i = 0; i < off->nblob_refs; i++) {
    const X64BlobRef *br = &off->blob_refs[i];
    const AiwnTierData *d = &te->data[br->data_idx];
    size_t site = code_off + br->site;
    if (br->is_short && d->kind == DK_JIT_ENTRY) {
      uint64_t dst = (uintptr_t)d->misc;
      int64_t disp = (int64_t)dst - (int64_t)(uintptr_t)(entry + site + 4);
      if (disp < INT32_MIN || disp > INT32_MAX) {
        static const uint8_t jmp_rip0[6] = {0xff, 0x25, 0, 0, 0, 0};
        memcpy(base + d->off, jmp_rip0, sizeof jmp_rip0);
        memcpy(base + d->off + 6, &dst, 8);
        disp = (int64_t)d->off - (int64_t)site - 4;
      }
      int32_t d32 = (int32_t)disp;
      memcpy(base + site, &d32, 4);
    } else if (!br->is_short) {
      int64_t tgt = (int64_t)data_off + (int64_t)d->off + br->extra;
      int32_t d32 = (int32_t)(tgt - ((int64_t)site + 4));
      memcpy(base + site, &d32, 4);
    }
  }
  aiwn_flush_code(base, total);
  AIWN_CLEAR_CACHE(entry, entry + total);
  if (raw_body_out) *raw_body_out = entry + code_off;
  return entry;
}

/* Tier 1 -> Tier 2 promotion: PGO + full SSA + LICM + E-Graph + Bidir Sched. */
static void *aiwn_tier2_up_c(AiwnTierEntry *te) {
  int expected = AIWN_TIER_STATE_T1;
  if (!__atomic_compare_exchange_n(&te->state, &expected, AIWN_TIER_STATE_COMPILING_T2,
                                   0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    if (expected == AIWN_TIER_STATE_T2)
      return __atomic_load_n(&te->target, __ATOMIC_ACQUIRE);
    return te->tier1_code ? te->tier1_code : te->tier0_code;
  }

  AirTarget target = AIWN_WIN64 ? AIR_TARGET_X64_WIN64 : AIR_TARGET_X64_SYSV;
  AirFunction *f = &te->f;
  AirAllocation alloc = {0};
  AirOffsets off = {0};
  X64Stream code = {0};
  X64Layout layout = {0};
  AirSchedStats sched_st = {0};
  uint32_t *pgo_counts = NULL;
  int ok = 1;

  if (f->ncalls)
    air_jit_inline_leaves(f, AiwnJitInlineCount());
  f->use_cfg_analysis = 1;
  ok = air_optimize_target(f, &alloc, 1);
  if (ok) {
    AirSsaStats ssa = air_global_ssa(f, &alloc);
    if (ssa.folds || ssa.dead)
      ok = air_optimize_target(f, &alloc, 1);
  }
  if (ok) {
    unsigned hoisted = 0;
    while (hoisted < 4 && air_licm(f, &alloc, 2)) {
      hoisted++;
      if (!air_optimize_target(f, &alloc, 1)) { ok = 0; break; }
    }
  }
  /* Synthesize runtime PGO block_counts from observed invocation hotness +
   * loop backedges so PGO-gated frame promotion, regalloc, and e-graph
   * scheduling focus full budget on hot loops. */
  if (ok && f->nb > 0) {
    pgo_counts = (uint32_t *)malloc(f->nb * sizeof *pgo_counts);
    if (pgo_counts) {
      uint32_t base_cnt = (uint32_t)(te->t0_calls + te->t1_calls);
      if (base_cnt < 16) base_cnt = 16;
      for (unsigned k = 0; k < f->nb; k++) pgo_counts[k] = base_cnt;
      for (unsigned k = 0; k < f->nb; k++) {
        const AirBlock *b = &f->block[k];
        if ((b->exit == AIR_JMP || b->exit == AIR_JNZ) && b->target <= k) {
          for (unsigned j = b->target; j <= k; j++)
            pgo_counts[j] = air_pgo_add_sat(pgo_counts[j], base_cnt * 8u);
        }
      }
      f->block_counts = pgo_counts;
    }
  }
  if (ok) {
    AiwnEnv env = aiwn_env_snapshot();
    AirSchedMode sm = env.sched_mode >= 0 ? (AirSchedMode)env.sched_mode : AIR_SCHED_MODE_EGRAPH;
    ok = air_schedule(f, &alloc, target, sm, &sched_st);
    if (ok) {
      if (sched_st.blocks_reordered)
        __atomic_fetch_add(&aiwn_stat_sched_reordered, sched_st.blocks_reordered, __ATOMIC_RELAXED);
      if (sched_st.egraph_rewrites)
        __atomic_fetch_add(&aiwn_stat_egraph_rewrites, sched_st.egraph_rewrites, __ATOMIC_RELAXED);
      if (sched_st.apter64_regions)
        __atomic_fetch_add(&aiwn_stat_apter64_regions, sched_st.apter64_regions, __ATOMIC_RELAXED);
      if (sched_st.csr_regions)
        __atomic_fetch_add(&aiwn_stat_csr_regions, sched_st.csr_regions, __ATOMIC_RELAXED);
    }
  }
  if (ok && f->ncalls) (void)air_mark_sibling_tail_calls(f);
  if (ok) ok = x64_allocate(f, &alloc, &layout);
  if (ok) ok = x64_generate(f, &alloc, &layout, &off, &code);

  void *published = (ok && code.bytes && code.len)
      ? air_tier_publish_x64(te, &code, &off, 0, NULL, NULL)
      : NULL;

  f->block_counts = NULL;
  free(pgo_counts);
  free(code.bytes);
  free(layout.arg_is_reg); free(layout.arg_loc);
  free(off.value); free(off.end); free(off.block);
  free(off.blob_refs); free(off.laddr_refs);
  free(alloc.last); free(alloc.reg); free(alloc.spill);
  free(alloc.var_reg); free(alloc.var_slot);
  air_tier_free_snapshot(te);

  void *fallback = te->tier1_code ? te->tier1_code : te->tier0_code;
  void *final_target = published ? published : fallback;
  __atomic_store_n(&te->target, final_target, __ATOMIC_RELEASE);
  __atomic_store_n(&te->state, AIWN_TIER_STATE_T2, __ATOMIC_RELEASE);
  if (published) {
    __atomic_fetch_add(&aiwn_stat_tier1_to_2_ups, 1, __ATOMIC_RELAXED);
    if (aiwn_env_snapshot().tier_trace) {
      fprintf(stderr, "[tier] T1->T2 '%s' -> %p (eg_rw=%u reordered=%u apter=%u gpr %u->%u)\n",
              te->name, published, sched_st.egraph_rewrites,
              sched_st.blocks_reordered, sched_st.apter64_regions,
              sched_st.peak_gpr_before, sched_st.peak_gpr_after);
    }
  }
  return final_target;
}

/* Tier 0 -> Tier 1 promotion: fast SSA + JIT inlining + fast Apter-64 sched. */
static void *aiwn_tier1_up_c(AiwnTierEntry *te) {
  int expected = AIWN_TIER_STATE_T0;
  if (!__atomic_compare_exchange_n(&te->state, &expected, AIWN_TIER_STATE_COMPILING_T1,
                                   0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    if (expected == AIWN_TIER_STATE_T1 || expected == AIWN_TIER_STATE_T2)
      return __atomic_load_n(&te->target, __ATOMIC_ACQUIRE);
    return te->tier0_code;
  }

  AirTarget target = AIWN_WIN64 ? AIR_TARGET_X64_WIN64 : AIR_TARGET_X64_SYSV;
  /* Clone snapshot so Tier 2 still gets clean pre-opt IR if function stays hot. */
  AirFunction f = {0};
  AirAllocation alloc = {0};
  AirOffsets off = {0};
  X64Stream code = {0};
  X64Layout layout = {0};
  AirSchedStats sched_st = {0};
  int ok = air_tier_clone_air(&te->f, &f);

  if (ok && f.ncalls)
    air_jit_inline_leaves(&f, AiwnJitInlineCount());
  if (ok) ok = air_optimize_target(&f, &alloc, 1);
  if (ok) {
    AirSsaStats ssa = air_global_ssa(&f, &alloc);
    if (ssa.folds || ssa.dead)
      ok = air_optimize_target(&f, &alloc, 1);
  }
  if (ok) {
    AiwnEnv env = aiwn_env_snapshot();
    AirSchedMode sm = env.sched_mode >= 0 ? (AirSchedMode)env.sched_mode : AIR_SCHED_MODE_FAST;
    ok = air_schedule(&f, &alloc, target, sm, &sched_st);
    if (ok) {
      if (sched_st.blocks_reordered)
        __atomic_fetch_add(&aiwn_stat_sched_reordered, sched_st.blocks_reordered, __ATOMIC_RELAXED);
      if (sched_st.apter64_regions)
        __atomic_fetch_add(&aiwn_stat_apter64_regions, sched_st.apter64_regions, __ATOMIC_RELAXED);
      if (sched_st.csr_regions)
        __atomic_fetch_add(&aiwn_stat_csr_regions, sched_st.csr_regions, __ATOMIC_RELAXED);
    }
  }
  if (ok && f.ncalls) (void)air_mark_sibling_tail_calls(&f);
  if (ok) ok = x64_allocate(&f, &alloc, &layout);
  if (ok) ok = x64_generate(&f, &alloc, &layout, &off, &code);

  void *raw_t1 = NULL;
  void *published = (ok && code.bytes && code.len)
      ? air_tier_publish_x64(te, &code, &off, 1, aiwn_tier2_up_c, &raw_t1)
      : NULL;

  air_tier_free_air(&f);
  free(code.bytes);
  free(layout.arg_is_reg); free(layout.arg_loc);
  free(off.value); free(off.end); free(off.block);
  free(off.blob_refs); free(off.laddr_refs);
  free(alloc.last); free(alloc.reg); free(alloc.spill);
  free(alloc.var_reg); free(alloc.var_slot);

  if (published) {
    te->tier1_code = raw_t1;
    __atomic_store_n(&te->target, published, __ATOMIC_RELEASE);
    __atomic_store_n(&te->state, AIWN_TIER_STATE_T1, __ATOMIC_RELEASE);
    __atomic_fetch_add(&aiwn_stat_tier0_to_1_ups, 1, __ATOMIC_RELAXED);
    if (aiwn_env_snapshot().tier_trace) {
      fprintf(stderr, "[tier] T0->T1 '%s' -> %p (reordered=%u apter=%u)\n",
              te->name, published, sched_st.blocks_reordered, sched_st.apter64_regions);
    }
    return raw_t1;
  }
  __atomic_store_n(&te->target, te->tier0_code, __ATOMIC_RELEASE);
  __atomic_store_n(&te->state, AIWN_TIER_STATE_T2, __ATOMIC_RELEASE);
  air_tier_free_snapshot(te);
  return te->tier0_code;
}

static size_t air_tier_emit_slowpath(unsigned char *dst, AiwnTierEntry *te,
                                     void *(*helper)(AiwnTierEntry *)) {
  unsigned char *p = dst;
#define EMIT_B(...) do { const unsigned char b_[] = {__VA_ARGS__}; memcpy(p, b_, sizeof b_); p += sizeof b_; } while (0)
#define EMIT_U64(v) do { uint64_t u_ = (uint64_t)(uintptr_t)(v); memcpy(p, &u_, 8); p += 8; } while (0)
  EMIT_B(0x55);                         /* push rbp */
  EMIT_B(0x48, 0x89, 0xe5);             /* mov rbp, rsp */
  EMIT_B(0x48, 0x83, 0xe4, 0xf0);       /* and rsp, -16 */
#if AIWN_WIN64
  EMIT_B(0x48, 0x81, 0xec, 0xa0, 0x00, 0x00, 0x00);
  EMIT_B(0x0f, 0x11, 0x44, 0x24, 0x20);
  EMIT_B(0x0f, 0x11, 0x4c, 0x24, 0x30);
  EMIT_B(0x0f, 0x11, 0x54, 0x24, 0x40);
  EMIT_B(0x0f, 0x11, 0x5c, 0x24, 0x50);
  EMIT_B(0x48, 0x89, 0x4c, 0x24, 0x60);
  EMIT_B(0x48, 0x89, 0x54, 0x24, 0x68);
  EMIT_B(0x4c, 0x89, 0x44, 0x24, 0x70);
  EMIT_B(0x4c, 0x89, 0x4c, 0x24, 0x78);
  EMIT_B(0x48, 0x89, 0x84, 0x24, 0x80, 0x00, 0x00, 0x00);
  EMIT_B(0x48, 0xb9); EMIT_U64(te);
  EMIT_B(0x48, 0xb8); EMIT_U64((void *)helper);
  EMIT_B(0xff, 0xd0);
  EMIT_B(0x49, 0x89, 0xc3);
  EMIT_B(0x48, 0x8b, 0x4c, 0x24, 0x60);
  EMIT_B(0x48, 0x8b, 0x54, 0x24, 0x68);
  EMIT_B(0x4c, 0x8b, 0x44, 0x24, 0x70);
  EMIT_B(0x4c, 0x8b, 0x4c, 0x24, 0x78);
  EMIT_B(0x48, 0x8b, 0x84, 0x24, 0x80, 0x00, 0x00, 0x00);
  EMIT_B(0x0f, 0x10, 0x44, 0x24, 0x20);
  EMIT_B(0x0f, 0x10, 0x4c, 0x24, 0x30);
  EMIT_B(0x0f, 0x10, 0x54, 0x24, 0x40);
  EMIT_B(0x0f, 0x10, 0x5c, 0x24, 0x50);
#else
  EMIT_B(0x48, 0x81, 0xec, 0xc0, 0x00, 0x00, 0x00);
  EMIT_B(0x0f, 0x11, 0x04, 0x24);
  EMIT_B(0x0f, 0x11, 0x44, 0x24, 0x10);
  EMIT_B(0x0f, 0x11, 0x4c, 0x24, 0x20);
  EMIT_B(0x0f, 0x11, 0x54, 0x24, 0x30);
  EMIT_B(0x0f, 0x11, 0x5c, 0x24, 0x40);
  EMIT_B(0x0f, 0x11, 0x64, 0x24, 0x50);
  EMIT_B(0x0f, 0x11, 0x6c, 0x24, 0x60);
  EMIT_B(0x0f, 0x11, 0x74, 0x24, 0x70);
  EMIT_B(0x48, 0x89, 0xbc, 0x24, 0x80, 0x00, 0x00, 0x00);
  EMIT_B(0x48, 0x89, 0xb4, 0x24, 0x88, 0x00, 0x00, 0x00);
  EMIT_B(0x48, 0x89, 0x94, 0x24, 0x90, 0x00, 0x00, 0x00);
  EMIT_B(0x48, 0x89, 0x8c, 0x24, 0x98, 0x00, 0x00, 0x00);
  EMIT_B(0x4c, 0x89, 0x84, 0x24, 0xa0, 0x00, 0x00, 0x00);
  EMIT_B(0x4c, 0x89, 0x8c, 0x24, 0xa8, 0x00, 0x00, 0x00);
  EMIT_B(0x48, 0x89, 0x84, 0x24, 0xb0, 0x00, 0x00, 0x00);
  EMIT_B(0x48, 0xbf); EMIT_U64(te);
  EMIT_B(0x48, 0xb8); EMIT_U64((void *)helper);
  EMIT_B(0xff, 0xd0);
  EMIT_B(0x49, 0x89, 0xc3);
  EMIT_B(0x48, 0x8b, 0xbc, 0x24, 0x80, 0x00, 0x00, 0x00);
  EMIT_B(0x48, 0x8b, 0xb4, 0x24, 0x88, 0x00, 0x00, 0x00);
  EMIT_B(0x48, 0x8b, 0x94, 0x24, 0x90, 0x00, 0x00, 0x00);
  EMIT_B(0x48, 0x8b, 0x8c, 0x24, 0x98, 0x00, 0x00, 0x00);
  EMIT_B(0x4c, 0x8b, 0x84, 0x24, 0xa0, 0x00, 0x00, 0x00);
  EMIT_B(0x4c, 0x8b, 0x8c, 0x24, 0xa8, 0x00, 0x00, 0x00);
  EMIT_B(0x48, 0x8b, 0x84, 0x24, 0xb0, 0x00, 0x00, 0x00);
  EMIT_B(0x0f, 0x10, 0x04, 0x24);
  EMIT_B(0x0f, 0x10, 0x44, 0x24, 0x10);
  EMIT_B(0x0f, 0x10, 0x4c, 0x24, 0x20);
  EMIT_B(0x0f, 0x10, 0x54, 0x24, 0x30);
  EMIT_B(0x0f, 0x10, 0x5c, 0x24, 0x40);
  EMIT_B(0x0f, 0x10, 0x64, 0x24, 0x50);
  EMIT_B(0x0f, 0x10, 0x6c, 0x24, 0x60);
  EMIT_B(0x0f, 0x10, 0x74, 0x24, 0x70);
#endif
  EMIT_B(0x48, 0x89, 0xec);             /* mov rsp, rbp */
  EMIT_B(0x5d);                         /* pop rbp */
  EMIT_B(0x41, 0xff, 0xe3);             /* jmp r11 */
#undef EMIT_B
#undef EMIT_U64
  return (size_t)(p - dst);
}

static void air_tier_emit_entry_and_prefix(unsigned char *base, AiwnTierEntry *te,
                                           size_t slow_off) {
  memset(base, 0x90, AIWN_TIER_CODE_OFF);
  base[0] = 0x49; base[1] = 0xbb;
  uint64_t tgt_addr = (uint64_t)(uintptr_t)&te->target;
  memcpy(base + 2, &tgt_addr, 8);
  base[10] = 0x41; base[11] = 0xff; base[12] = 0x23;

  unsigned char *p = base + AIWN_TIER_STUB_BYTES;
  p[0] = 0x49; p[1] = 0xbb;
  uint64_t cnt_addr = (uint64_t)(uintptr_t)&te->counter;
  memcpy(p + 2, &cnt_addr, 8);
  p[10] = 0x41; p[11] = 0x83; p[12] = 0x2b; p[13] = 0x01;
  p[14] = 0x0f; p[15] = 0x8e;
  int32_t rel = (int32_t)((int64_t)slow_off - (int64_t)(AIWN_TIER_STUB_BYTES + 20));
  memcpy(p + 16, &rel, 4);
}

#endif /* AIWN_BLOCK_NATIVE && x86-64 */
