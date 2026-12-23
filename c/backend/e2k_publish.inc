/* AIR e2k byte publication. The backend emits guest ABI entries, never
 * directly callable native C functions. Complete validation before adding
 * AOT fixups so a rejected compile cannot leak partial relocation state. */
#include "air/e2k.h"
#include "../e2kconfig.h"

static int air_e2k_env_bool(const char *name, int defval) {
  const char *opt = getenv(name);
  if (!opt || !*opt) return defval;
  if (!strcmp(opt, "0") || !strcmp(opt, "off") || !strcmp(opt, "false")) return 0;
  if (!strcmp(opt, "1") || !strcmp(opt, "on") || !strcmp(opt, "true")) return 1;
  return defval;
}

static uint32_t air_e2k_opt_flags(void) {
  static _Thread_local int cached;
  static _Thread_local uint32_t flags;
  if (!cached) {
    uint32_t f = 0;
    if (air_e2k_env_bool("AIWN_E2K_ALLOC_RR", AIWN_E2K_DEFAULT_ALLOC_RR))
      f |= AIR_E2K_OPT_ALLOC_RR;
    if (air_e2k_env_bool("AIWN_E2K_GREG_SPILL", AIWN_E2K_DEFAULT_GREG_SPILL))
      f |= AIR_E2K_OPT_GREG_SPILL;
    if (air_e2k_env_bool("AIWN_E2K_V5_PIPES", AIWN_E2K_DEFAULT_V5_PIPES))
      f |= AIR_E2K_OPT_V5_PIPES;
    {
      const char *opt = getenv("AIWN_E2K_SCHED_LEVEL");
      int lvl = AIWN_E2K_DEFAULT_SCHED_LEVEL;
      if (opt && *opt) {
        if (!strcmp(opt, "0") || !strcmp(opt, "off")) lvl = 0;
        else if (!strcmp(opt, "1")) lvl = 1;
        else if (!strcmp(opt, "2")) lvl = 2;
      }
      if (lvl >= 1) f |= AIR_E2K_OPT_SCHED_L1;
      if (lvl >= 2) f |= AIR_E2K_OPT_SCHED_L2;
    }
    if (air_e2k_env_bool("AIWN_E2K_IFCONV", AIWN_E2K_DEFAULT_IFCONV))
      f |= AIR_E2K_OPT_IFCONV;
    if (air_e2k_env_bool("AIWN_E2K_IPD_POLICY", AIWN_E2K_DEFAULT_IPD_POLICY))
      f |= AIR_E2K_OPT_IPD_POLICY;
    if (air_e2k_env_bool("AIWN_E2K_ADDR_FOLD", AIWN_E2K_DEFAULT_ADDR_FOLD))
      f |= AIR_E2K_OPT_ADDR_FOLD;
    if (air_e2k_env_bool("AIWN_E2K_FP_OPT", AIWN_E2K_DEFAULT_FP_OPT))
      f |= AIR_E2K_OPT_FP_OPT;
    if (air_e2k_env_bool("AIWN_E2K_CALLEE_SAVED", AIWN_E2K_DEFAULT_CALLEE_SAVED))
      f |= AIR_E2K_OPT_CALLEE_SAVED;
    if (air_e2k_env_bool("AIWN_E2K_TCO", AIWN_E2K_DEFAULT_TCO))
      f |= AIR_E2K_OPT_TCO;
    if (air_e2k_env_bool("AIWN_E2K_PLS_PRED", AIWN_E2K_DEFAULT_PLS_PRED))
      f |= AIR_E2K_OPT_PLS_PRED;
    if (air_e2k_env_bool("AIWN_E2K_HW_LOOP", AIWN_E2K_DEFAULT_HW_LOOP))
      f |= AIR_E2K_OPT_HW_LOOP;
    flags = f;
    cached = 1;
  }
  return flags;
}

static int air_e2k_stats_enabled(void) {
  static _Thread_local int enabled;
  if (!enabled) {
    const char *opt = getenv("AIWN_E2K_STATS");
    enabled = opt && !strcmp(opt, "1") ? 1 : -1;
#if AIWN_E2K_DEFAULT_TRACE
    if (!opt) enabled=1;
#endif
  }
  return enabled == 1;
}

#if AIR_EXPERIMENTAL_E2K_SSA
static uint8_t air_e2k_ssa_flags(int aot) {
  static _Thread_local int enabled;
  if (!aot) return 0;
  if (!enabled) {
    const char *opt = getenv("AIWN_E2K_SSA");
    enabled = opt && opt[0] == '1' && !opt[1] ? 1 : -1;
#if AIWN_E2K_DEFAULT_AOT_SSA
    if (!opt) enabled=1;
#endif
  }
  return enabled == 1 ? AIR_E2K_SSA_FRAME : 0;
}
#endif

#if AIR_EXPERIMENTAL_E2K_PACKED
static unsigned air_e2k_hard_factor(const char *opt) {
  if (!opt) return 0;
  if (!strcmp(opt,"hard2")) return 2;
  if (!strcmp(opt,"hard4")) return 4;
  if (!strcmp(opt,"hard8")) return 8;
  if (!strcmp(opt,"hard16")) return 16;
  if (!strcmp(opt,"hard32")) return 32;
  return 0;
}
#if defined(__iset__) && __iset__ >= 5
static unsigned air_e2k_packed_policy(void) {
  static _Thread_local int policy;
  if (!policy) {
    const char *opt=getenv("AIWN_E2K_PACKED");
    unsigned hard=air_e2k_hard_factor(opt);
    policy=hard?(int)hard:opt && !strcmp(opt,"1")?1:-1;
#if AIWN_E2K_DEFAULT_PACKED
    if (!opt) policy=AIWN_E2K_DEFAULT_PACKED;
#endif
  }
  return policy<0?0u:(unsigned)policy;
}
static unsigned air_e2k_packed_banks(void) {
  static _Thread_local int policy;
  if (!policy) {
    const char *opt=getenv("AIWN_E2K_PACKED_BANKS");
    policy=opt && !strcmp(opt,"1")?1:opt && !strcmp(opt,"2")?2:
           opt && !strcmp(opt,"4")?4:-1;
#if AIWN_E2K_DEFAULT_PACKED_BANKS
    if (!opt) policy=AIWN_E2K_DEFAULT_PACKED_BANKS;
#endif
  }
  return policy<0?0u:(unsigned)policy;
}
#endif
#endif

#if AIR_EXPERIMENTAL_E2K_UNROLL
static unsigned air_e2k_unroll_factor(int aot) {
  static _Thread_local int policy;
  if (!policy) {
    const char *opt = getenv("AIWN_E2K_UNROLL");
    policy = opt && !strcmp(opt, "exact2") ? AIR_E2K_UNROLL_EXACT2 :
             opt && !strcmp(opt, "exact4") ? AIR_E2K_UNROLL_EXACT4 :
             opt && !strcmp(opt, "2") ? 2 : opt && !strcmp(opt, "4") ? 4 : -1;
#if AIR_EXPERIMENTAL_E2K_PACKED
    if (policy < 0) {
      unsigned hard=air_e2k_hard_factor(opt);
      if (hard) policy=(int)(AIR_E2K_UNROLL_HARD|hard);
    }
#endif
#if AIWN_E2K_DEFAULT_AOT_UNROLL
    if (!opt) policy=-2; /* Not an explicit request to keep it off. */
#endif
  }
#if AIWN_E2K_DEFAULT_AOT_UNROLL
  if (aot && policy==-2) return AIWN_E2K_DEFAULT_AOT_UNROLL;
#endif
#if AIR_EXPERIMENTAL_E2K_PACKED
  if (!aot && (policy<0 || policy==2 || policy==4 || (policy&AIR_E2K_UNROLL_HARD))) {
    static _Thread_local int jit_small;
    if (!jit_small) {
      const char *opt=getenv("AIWN_E2K_JIT_UNROLL");
      jit_small=opt && !strcmp(opt,"1")?1:-1;
#if AIWN_E2K_DEFAULT_JIT_UNROLL
      if (!opt) jit_small=1;
#endif
    }
    return jit_small>0?AIR_E2K_UNROLL_JIT_SMALL:0u;
  }
#else
  /* Allow explicit AIWN_E2K_UNROLL=2/4 in both AOT and JIT modes. */
#endif
  return policy < 0 ? 0u : (unsigned)policy;
}
#endif

static void air_e2k_report_stats(CCmpCtrl *cc, int aot, const AirE2kStats *s) {
  const char *name = aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
  fprintf(stderr,
          "air-e2k-static mode=%s fn=%s bytes=%u packets=%u slots=%u pad=%u "
          "leaf=%u calls=%u returns=%u frame=%u gprs=%u window=%u "
          "spills=%u/%u live_calls=%u/%u return_pc=%u/%u caller_fp=%u/%u "
          "memory=%u/%u occupancy=%u,%u,%u,%u,%u,%u,%u\n",
          aot ? "aot" : "jit", name && *name ? name : "<anon>",
          s->code_bytes, s->packet_count, s->alu_slots, s->padding_bytes,
          s->is_leaf, s->call_sites, s->return_sites, s->frame_bytes,
          s->gpr_high_water, s->window_gprs, s->spills.loads, s->spills.stores,
          s->caller_saves.loads, s->caller_saves.stores,
          s->return_pc.loads, s->return_pc.stores, s->caller_fp.loads, s->caller_fp.stores,
          s->memory.loads, s->memory.stores,
          s->occupancy[0], s->occupancy[1], s->occupancy[2], s->occupancy[3],
          s->occupancy[4], s->occupancy[5], s->occupancy[6]);
}

static char *air_try_e2k(CCmpCtrl *cc, const CLIrArray *ir, CLFuncInfo *info,
                         int64_t *size, char **dbg, CHeapCtrl *heap,
                         const char **reason_out) {
  enum { CODE_PAGE = 4096, LITERAL_BYTES = 8, DATA_ALIGN = 16 };
  const char *why = "e2k code publication failed";
  AirCompileError detail = {0};
  AirMachineCode code = {0};
  AirRelocs relocs = {0};
  AirE2kStats stats = {0};
  AirE2kBlockMap blocks = {0};
  const int report_stats = air_e2k_stats_enabled();
  AirLower *al = air_get_ctx();
  void *allocation = NULL;
  const uint64_t image_off = info->is_aot ? (uint64_t)cc->backend_user_data3 : 0;
  if (!al) { why = "e2k lowering context allocation failed"; goto fail; }
  if (image_off > INT32_MAX || (image_off & 7)) {
    why = "e2k AOT entry offset is unsupported";
    goto fail;
  }

  air_reset_ctx(al);
  al->e2k_heap = heap;
  if (!air_lower_full(al, cc, ir, info, RT_UNDEF)) {
    why = al->err ? al->err : "e2k CIR lowering failed";
    goto fail;
  }
  if (al->f.bc_fail_fn) {
    // The JIT jumps to a guest entry, not the native AiwnBoundsFail address.
    // Share one void-returning STK gate across instrumented functions.
    void *reporter = CL_SymValByName("__air_e2k_bounds_fail");
    if (!reporter) { why = "missing e2k bounds reporter"; goto fail; }
    al->f.bc_fail_fn = (uintptr_t)reporter;
  }
  al->f.e2k_code_page_offset = (uint16_t)(image_off & (CODE_PAGE - 1));
  al->f.e2k_opt_flags = air_e2k_opt_flags();
  if (!info->is_aot) {
    /* Tier-1 JIT: use basic-block list scheduling (SCHED_L1) without
     * hyperblock if-conversion or multi-pass L2 scheduling unless explicitly
     * requested via environment; AOT and Tier-2+ keep full hyperblock opts. */
    if (!getenv("AIWN_E2K_IFCONV"))
      al->f.e2k_opt_flags &= ~(uint32_t)AIR_E2K_OPT_IFCONV;
    if (!getenv("AIWN_E2K_SCHED_LEVEL"))
      al->f.e2k_opt_flags &= ~(uint32_t)AIR_E2K_OPT_SCHED_L2;
  }
  al->f.use_cfg_analysis = info->is_aot;
#if AIR_EXPERIMENTAL_E2K_SSA
  al->f.e2k_ssa_flags = air_e2k_ssa_flags(info->is_aot);
#endif
#if AIR_EXPERIMENTAL_E2K_PACKED && defined(__iset__) && __iset__ >= 5
  /* Do not search cold interactive/JIT functions for source vectorization.
   * Auto packing still requires a private frame-span proof in AIR. */
  unsigned bulk=info->is_aot?air_e2k_packed_policy():0;
  al->f.e2k_packed_bulk=(uint8_t)bulk;
  al->f.e2k_packed_banks=(uint8_t)(bulk?air_e2k_packed_banks():0);
  al->f.e2k_packed_private=0;
  al->f.target_features&=~(unsigned)AIR_FEATURE_E2K_QP;
  if (bulk) al->f.target_features|=AIR_FEATURE_E2K_QP;
#endif
#if AIR_EXPERIMENTAL_E2K_UNROLL
  al->f.e2k_unroll_factor = (uint8_t)air_e2k_unroll_factor(info->is_aot);
#endif
  al->f.e2k_stats = report_stats ? &stats : NULL;
  al->f.e2k_blocks = NULL;
  // Anonymous compiler labels need no side table. Request original block
  // offsets only when the HolyC source declared a label that can be shown.
  for (int i = 0; dbg && i < al->nlabels; ++i) {
    CCodeMisc *m = al->labels[i].m;
    if (m->type != CMT_GOTO_LABEL || !m->str || !*m->str) continue;
    blocks.capacity = al->f.nb;
    blocks.offsets = malloc(sizeof(*blocks.offsets) * blocks.capacity);
    if (!blocks.offsets) { why = "e2k debug label allocation failed"; goto fail; }
    al->f.e2k_blocks = &blocks;
    break;
  }
  if (info->is_aot && AiwnIsBootstrapBuild() && AiwnPgoUseEnabled())
    AiwnPgoAttach(&al->f, CL_AotFunName(cc), &al->pgo_hints);
  if (!air_compile_detailed(AIR_TARGET_E2K, &al->f, &code, &relocs, &detail)) {
    al->f.block_counts = NULL;
    al->f.branch_prob = NULL;
    air_pgo_hints_free(&al->pgo_hints);
    why = detail.message ? detail.message : "e2k emission failed";
    goto fail;
  }
  al->f.block_counts = NULL;
  al->f.branch_prob = NULL;
  air_pgo_hints_free(&al->pgo_hints);
#if AIR_EXPERIMENTAL_E2K_PACKED
  if (report_stats && stats.packed_alu) {
    const char *name = info->is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
    fprintf(stderr, "air-e2k-packed mode=%s fn=%s ops=%u quad_loads=%u "
            "quad_stores=%u banks=%u window=%u spills=%u code=%u "
            "bulk=%u dual=%u peak_loads=%u peak_stores=%u\n",
            info->is_aot ? "aot" : "jit", name && *name ? name : "<anon>",
            stats.packed_alu, stats.packed_quad_loads, stats.packed_quad_stores,
            stats.packed_banks, stats.window_gprs, stats.spill_slots, stats.code_bytes,
            stats.packed_bulk, stats.packed_dual, stats.packed_peak_loads, stats.packed_peak_stores);
  }
#endif
#if AIR_EXPERIMENTAL_E2K_UNROLL
  if (report_stats && stats.unroll_factor) {
    const char *name = info->is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
    fprintf(stderr, "air-e2k-unroll mode=%s fn=%s nodes=%d factor=%u exact=%u "
            "body_packets=%u body_slots=%u body_nops=%u bytes=%u window=%u spills=%u\n",
            info->is_aot ? "aot" : "jit", name && *name ? name : "<anon>", ir->n_order,
            stats.unroll_factor, stats.unroll_exact_iterations, stats.unroll_body_packets,
            stats.unroll_body_alu_slots, stats.unroll_body_nop_cycles, stats.code_bytes,
            stats.window_gprs, stats.spill_slots);
  }
#endif
  if (!code.size || code.size > INT32_MAX - DATA_ALIGN) {
    why = "e2k emitted code size is unsupported";
    goto fail;
  }

  size_t end = code.size;
  if (al->ndata)
    end += (-(end + (size_t)image_off)) & (DATA_ALIGN - 1);
  for (int i = 0; i < al->ndata; ++i) {
    DataItem *d = &al->data[i];
    if (!d->align || d->align > DATA_ALIGN || (d->align & (d->align - 1)) ||
        d->kind == DK_JMPTAB || d->kind == DK_JIT_ENTRY) {
      why = "unsupported e2k data item layout";
      goto fail;
    }
    end += (-(end + (size_t)image_off)) & (d->align - 1);
    if (end > INT32_MAX || d->len > INT32_MAX - end) {
      why = "e2k data layout overflow";
      goto fail;
    }
    d->off = end;
    end += d->len;
  }

  for (size_t i = 0; i < relocs.count; ++i) {
    const AirReloc *r = &relocs.items[i];
    if (r->kind != AIR_RELOC_E2K_LITERAL64 || r->count != LITERAL_BYTES ||
        r->id >= (unsigned)al->ndata || (r->site & 3) ||
        r->site > code.size || code.size - r->site < LITERAL_BYTES) {
      why = "invalid e2k literal relocation";
      goto fail;
    }
    const DataItem *d = &al->data[r->id];
    int64_t offset;
    if (d->kind == DK_SHORT) {
      if (!info->is_aot || !d->misc || !CL_RelocName(d->misc) ||
          !*CL_RelocName(d->misc) ||
          __builtin_add_overflow(CL_MiscLo(d->misc), r->addend, &offset) ||
          offset < INT32_MIN || offset > INT32_MAX) {
        why = "invalid e2k symbol relocation";
        goto fail;
      }
    } else {
      if (__builtin_add_overflow((int64_t)d->off, r->addend, &offset) ||
          offset < 0 || (uint64_t)offset > end ||
          (info->is_aot && image_off + (uint64_t)offset > INT32_MAX)) {
        why = "invalid e2k module data relocation";
        goto fail;
      }
    }
  }

  /* Keep the same RX residue assumed during packet layout. The allocator's
   * negative-offset marker is only needed when the returned address moved.
   * Raw RW and RX aliases get the same padding, even if not the same VMA. */
  allocation = CL_CodeAlloc(heap, (int64_t)(end + CODE_PAGE + sizeof(int64_t)));
  if (!allocation) { why = "e2k code heap allocation failed"; goto fail; }
  unsigned char *rw = CL_CodeWritePtr(allocation);
  size_t pad = ((size_t)al->f.e2k_code_page_offset - (uintptr_t)allocation)
               & (CODE_PAGE - 1);
  if (pad && pad < sizeof(int64_t)) pad += CODE_PAGE;
  unsigned char *base = rw + pad;
  char *entry = aiwn_publish_code_ptr(base);
  if (((uintptr_t)entry & (CODE_PAGE - 1)) != al->f.e2k_code_page_offset) {
    why = "e2k RX placement does not match the emitter layout";
    goto fail;
  }
  if (pad) {
    int64_t marker = -(int64_t)pad;
    memcpy(base - sizeof marker, &marker, sizeof marker);
  }
  memcpy(base, code.bytes, code.size);
  memset(base + code.size, 0, end - code.size);
  for (int i = 0; i < al->ndata; ++i) {
    DataItem *d = &al->data[i];
    if (d->len && d->bytes) memcpy(base + d->off, d->bytes, d->len);
    if (info->is_aot && d->kind == DK_PGO_PTR) {
      CL_AotAsmRelocAdd(aiwn_publish_code_ptr(base + d->off),
                        "__aiwn_pgo_counters", (int64_t)d->pgo_byte_off,
                        11 /* IET_IMM_I64 */, 8);
    }
    if (info->is_aot && d->kind == DK_AOT_SYM && d->sym_name) {
      /* air_helper_addr() emits AIR_DATA_ADDR(slot) followed by a 64-bit load
       * from that slot. Patch the 8-byte data slot with IET_IMM_I64 so the
       * code literal below resolves to the slot's module address via
       * AIWN_IET_E2K_MODULE64 (patching the literal directly would dereference
       * the callee's first instruction word as a code pointer). */
      CL_AotAsmRelocAdd(aiwn_publish_code_ptr(base + d->off), d->sym_name,
                        0, 11 /* IET_IMM_I64 */, 8);
    }
    if (d->kind == DK_RELOC && d->misc) {
      if (!info->is_aot) {
        uint64_t fallback = (uintptr_t)CL_DoNothingAddr();
        memcpy(base + d->off, &fallback, sizeof fallback);
      }
      CL_FinalizeRelocEx(d->misc, base + d->off, info->is_aot);
    }
  }
  for (size_t i = 0; i < relocs.count; ++i) {
    const AirReloc *r = &relocs.items[i];
    DataItem *d = &al->data[r->id];
    unsigned char *site = base + r->site;
    if (d->kind == DK_SHORT) {
      CL_AotAsmRelocAdd(aiwn_publish_code_ptr(site), CL_RelocName(d->misc),
                        CL_MiscLo(d->misc) + r->addend, AIWN_IET_E2K_LITERAL64, LITERAL_BYTES);
    } else if (info->is_aot) {
      CL_AotAsmRelocAdd(aiwn_publish_code_ptr(site), "",
                        (int64_t)image_off + (int64_t)d->off + r->addend,
                        AIWN_IET_E2K_MODULE64, LITERAL_BYTES);
    } else {
      const uint64_t absolute = (uintptr_t)entry + (int64_t)d->off + r->addend;
      asm_write_patch(site, 4, absolute >> 32);
      asm_write_patch(site + 4, 4, (uint32_t)absolute);
    }
  }
  aiwn_flush_code(base, end);

  uint64_t f64mask = 0;
  for (unsigned i = 0; i < al->f.argc && i < 64; ++i)
    if (al->f.param_f64[i]) f64mask |= UINT64_C(1) << i;
  fnsig_add((uintptr_t)entry, al->f.argc, f64mask, al->f.is_vararg);
  if (size) *size = (int64_t)end;
  if (report_stats) air_e2k_report_stats(cc, info->is_aot, &stats);
#if AIR_EXPERIMENTAL_E2K_SSA
  if (report_stats && stats.ssa_slots) {
    const char *name = CL_AotFunName(cc);
    fprintf(stderr, "air-e2k-ssa mode=aot fn=%s homes=%u merges=%u loads=%u "
            "stores=%u dead_stores=%u bytes=%u packets=%u frame=%u window=%u spills=%u\n",
            name && *name ? name : "<anon>", stats.ssa_slots, stats.ssa_merge_live_ins,
            stats.ssa_loads, stats.ssa_stores, stats.ssa_dead_stores,
            stats.code_bytes, stats.packet_count, stats.frame_bytes, stats.window_gprs,
            stats.spill_slots);
  }
#endif
  al->f.e2k_stats = NULL;
  al->f.e2k_blocks = NULL;
  if (blocks.offsets) {
    for (int i = 0; i < al->nlabels; ++i) {
      CCodeMisc *m = al->labels[i].m;
      unsigned k = al->labels[i].block;
      // Do not resurrect dead blocks or use the nearest surviving label.
      if (m->type == CMT_GOTO_LABEL && m->str && *m->str && k < blocks.capacity &&
          blocks.offsets[k] < code.size && !(blocks.offsets[k] & 7))
        CL_FinalizeJmpTab(m, entry + blocks.offsets[k]);
    }
    free(blocks.offsets);
  }
  /* Keep the returned allocation size inclusive of data for the loader.
   * The e2k HolyC handoff uses its first debug word for the exclusive
   * end of text. Arbitrary static data can look like valid packets. */
  if (dbg) dbg[0] = entry + code.size;
  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0 = 0;
  air_machine_code_dispose(&code);
  air_relocs_dispose(&relocs);
  return entry;

fail:
  if (al) {
    al->f.e2k_stats = NULL;
    al->f.e2k_blocks = NULL;
  }
  free(blocks.offsets);
  if (allocation) A_FREE(allocation);
  air_machine_code_dispose(&code);
  air_relocs_dispose(&relocs);
  if (reason_out) *reason_out = why;
  return NULL;
}
