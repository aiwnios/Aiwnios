// C <-> AIR bridge: zero-copy IR view, function metadata, CCodeMisc, globals,
// symbol lookup, inline-asm relocs, runtime hooks, and FFI thunks (merged TU).

// ---- Zero-copy IR view, function metadata, CCodeMisc, globals, reloc names --
#ifdef __e2k__
#  include "../e2kconfig.h"
#endif

static CMemberLst *member_nth(CMemberLst *m, int64_t i) {
  while (m && i-- > 0)
    m = m->next;
  return m;
}

static int32_t member_raw(const CMemberLst *m, int32_t missing) {
  return (m && m->member_class) ? m->member_class->raw_type : missing;
}

// Only a directly observed entry qualifies. Never dereference a raw immediate
// or look up a body by name. AOT, by-reference imports, computed expressions
// and unresolved symbols must retain their ordinary relocation/call semantics.
int32_t CL_KnownCallsEnabled(void) {
  return aiwn_env_snapshot().cir_known_calls;
}

int32_t CL_IsKnownCallEntry(const CLFlatNode *nd, uintptr_t addr) {
  P(!addr || addr == UINTPTR_MAX ||
        addr == (uintptr_t)CL_DoNothingAddr(), 0);
  P(nd->op == IC_I64, nd->length == 0x4B43414C && nd->integer == (int64_t)addr);
  if (nd->op == IC_GLOBAL && CL_NODE_MISC(nd)) {
    CHashGlblVar *g = (CHashGlblVar *)CL_NODE_MISC(nd);
    return CL_GlobalKind(g) == 1 && !(((CHash *)g)->type & HTF_IMPORT) &&
           !(CL_GlobalFunFlags(g) & (CLSF_CIMPORT | CLSF_FUNPTR)) &&
           (uintptr_t)CL_GlobalPtr(g) == addr;
  }
  return 0;
}

// Assign no registers here. Both backends consume the same declaration identity
// and declared type. FRAME remains a correct fallback for old consumers.
// Keep the prototype bounded and fail closed for frame observation / aliases.
static void finish_typed_locals(CCmpCtrl *cc, CIRArray *a) {
  const AiwnEnv env = aiwn_env_snapshot();
  PV(!env.cir_typed_locals ||
     !CL_BackendOwnsOptimizations(!!(cc->flags & CCF_AOT_COMPILE)) ||
     a->n_order > 4096);
  int any = 0, nbp = 0, max_off = 0;
  int32_t bp_idx[512];
  unsigned char bad[128] = {0};
  int ends[128] = {0}, types[128] = {0};
  for (int e = 1; e < a->n_order; ++e) {
    int32_t idx = a->order[e];
    CIRNode *n = CIR_AT(a, idx);
    int32_t op = n->op;
    if (op == IC_RAW_BYTES || op == IC_LOCK || op == IC_SUB_CALL ||
        op == IC_SUB_RET || op == IC_SUB_PROLOG || op == IC_GET_VARGS_PTR ||
        (n->flags & ICF_LOCK_EXPR))
      return;
    if (op == IC_ADDR_OF) {
      CIRNode *prev = e > 1 ? CIR_AT(a, a->order[e - 1]) : NULL;
      if (prev && prev->op == IC_BASE_PTR) {
        if (prev->local_id < 0 && prev->local_id >= -2047)
          bad[(-prev->local_id) >> 4] = 1;
      } else if (prev && prev->op == IC_DEREF) {
        /* &ptr->field or &arr[i]: dereferenced address, not a scalar local slot. */
      } else if (prev && prev->op == IC_TYPECAST && e > 2) {
        CIRNode *p2 = CIR_AT(a, a->order[e - 2]);
        if (p2->op == IC_BASE_PTR) {
          if (p2->local_id < 0 && p2->local_id >= -2047)
            bad[(-p2->local_id) >> 4] = 1;
        } else {
          return;
        }
      } else {
        return;
      }
    } else if (op == IC_TYPECAST) {
      CIRNode *prev = e > 1 ? CIR_AT(a, a->order[e - 1]) : NULL;
      if (prev && prev->op == IC_BASE_PTR &&
          prev->local_id < 0 && prev->local_id >= -2047)
        bad[(-prev->local_id) >> 4] = 1;
    } else if (op == IC_BASE_PTR) {
      if (n->local_id < 0) any = 1;
      if (n->integer > max_off && n->integer <= 4096) max_off = (int)n->integer;
      if (nbp < 512) bp_idx[nbp++] = idx;
      else nbp = 513; // overflow sentinel: fall back to full scan
    }
  }
  PV(!any);
  // Zero only the actually-used frame byte span [0..max_off] instead of 4 KiB.
  unsigned char bytes[4097];
  memset(bytes, 0, (size_t)max_off + 1);
  // Byte ownership by declaration prevents an untagged/overlapping view of a
  // local from disagreeing with its SSA value. No unbounded frame allocation.
  int use_compact = (nbp <= 512);
  int count = use_compact ? nbp : a->n_order - 1;
  for (int i = 0; i < count; ++i) {
    CIRNode *n = CIR_AT(a, use_compact ? bp_idx[i] : a->order[i + 1]);
    if (!use_compact && n->op != IC_BASE_PTR) continue;
    int64_t off = n->integer;
    int tag = (n->local_id < 0 && n->local_id >= -2047) ? -n->local_id : 0;
    int id = tag >> 4, raw = tag & 15;
    if (!id && off <= 0) continue; // caller arguments cannot overlap private slots
    if (off <= 0 || off > 4096) return;
    if (id) {
      if (raw != n->raw || raw < RT_I64i || raw > RT_F64 || off < 8 ||
          (ends[id] && (ends[id] != off || types[id] != raw)))
        bad[id] = 1;
      ends[id] = (int)off;
      types[id] = raw;
    }
    int w = atomic_width(n->raw); // conservatively treats unknown views as 8B
    for (int k = 0; k < w && off - k > 0; ++k) {
      int old = bytes[off - k], owner = id ? id : 255;
      if (old && old != owner) {
        if (id) bad[id] = 1;
        if (old < 128) bad[old] = 1;
        bytes[off - k] = 255;
      } else {
        bytes[off - k] = (unsigned char)owner;
      }
    }
  }
  int uses = 0;
  for (int i = 0; i < count; ++i) {
    CIRNode *n = CIR_AT(a, use_compact ? bp_idx[i] : a->order[i + 1]);
    if (n->op == IC_BASE_PTR && n->local_id < 0 && n->local_id >= -2047) {
      int id = (-n->local_id) >> 4;
      if (id && !bad[id]) {
        n->local_id = 0x544c0000 | id;
        ++uses;
      }
    }
  }
  if (env.cir_typed_trace && uses)
    fprintf(stderr, "typed-cir: %s %d uses\n", CL_CurFuncName(cc), uses);
}

// ---- Zero-copy IR view ------------------------------------------------------
// No snapshot, no translation, no second graph: hand the backend the borrowed
// CIRArray's chunk table and execution-order list.  CL_IrNode()/CL_IrLink()
// in aiwn_backend.h resolve nodes in place; the arena stays owned by HolyC (or by
// the C code context) for the whole compile.  There is no per-thread scratch
// buffer and no generation map to clear, so the cost is independent of the
// arena's lifetime size (it reaches ~500k slots over a bootstrap).
CLIrArray CL_IrArrayBuild(CCmpCtrl *cc) {
  CIRArray *a = cc->code_ctrl->ir;
  P(!a || !a->chunk || !a->order,
    ((CLIrArray){NULL, NULL, 0, 0})); // let the backend report it loudly
  finish_typed_locals(cc, a);
  return (CLIrArray){(const CLFlatNode *const *)a->chunk, a->order, a->n,
                     a->n_order};
}

static int64_t CountProArgs(CCmpCtrl *cc) {
  CIRArray *a = cc->code_ctrl->ir;
  int64_t n = 0;
  P(!a, 0);
  // Only nodes in the active code context's execution order are arguments;
  // HolyC shares one arena across nested compiles, so stale arena slots must
  // not be counted.
  DOr(e, 1, a->n_order,
      CIRNode *nd = CIR_AT(a, a->order[e]);
      if (nd->op == __IC_ARG || nd->op == IC_GET_VARGS_PTR) n++);
  return n;
}

#include "hc_ir_mirror.h"

void CL_GetFuncInfo(CCmpCtrl *cc, CLFuncInfo *out) {
  ZERO_OBJ(*out);
  out->has_cur_fun = !!cc->cur_fun;
  out->strings_on_heap = !!(cc->flags & CCF_STRINGS_ON_HEAP);
  out->is_aot = !!(cc->flags & CCF_AOT_COMPILE);
  if (cc->cur_fun) {
    out->frame_size = cc->cur_fun->base.sz;
    out->param_count = cc->cur_fun->argc;
    out->is_vargs = !!(cc->cur_fun->base.flags & CLSF_VARGS);
    out->has_explicit_reg = !!(cc->cur_fun->base.flags & CLSF_EXPLICIT_REG);
    out->has_frame_addr_taken = 1;
    return;
  }
  const HcCHashFun *hfun =
      (const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
  if (hfun) {
    out->has_explicit_reg = !!(hfun->base.flags & HC_CF_EXPLICIT_REG);
    out->has_frame_addr_taken = !!(hfun->base.flags & HC_CF_FRAME_ADDR_TAKEN);
  } else {
    out->has_frame_addr_taken = 1;
  }
  CIRArray *a = cc->code_ctrl->ir;
  PV(!a);
  // One pass gathers frame size, argument count and vargs presence.
  DOr(e, 1, a->n_order,
      CIRNode *nd = CIR_AT(a, a->order[e]);
      if (nd->op == __IC_SET_FRAME_SIZE && out->frame_size == 0)
        out->frame_size = nd->integer;
      if (nd->op == __IC_ARG || nd->op == IC_GET_VARGS_PTR)
        out->param_count++;
      if (nd->op == IC_GET_VARGS_PTR)
        out->is_vargs = 1);
}

static _Atomic uint64_t aiwn_census_params_total, aiwn_census_params_direct;
static _Atomic uint64_t aiwn_census_rej_barrier, aiwn_census_rej_addr,
    aiwn_census_rej_cast;
static void aiwn_dump_mem_origin_census(void) {
  fprintf(stderr,
          "AIWN_MEM_ORIGIN_CENSUS params=%llu direct=%llu rej_addr=%llu rej_cast=%llu rej_barrier=%llu\n",
          (unsigned long long)atomic_load_explicit(&aiwn_census_params_total, memory_order_acquire),
          (unsigned long long)atomic_load_explicit(&aiwn_census_params_direct, memory_order_acquire),
          (unsigned long long)atomic_load_explicit(&aiwn_census_rej_addr, memory_order_acquire),
          (unsigned long long)atomic_load_explicit(&aiwn_census_rej_cast, memory_order_acquire),
          (unsigned long long)atomic_load_explicit(&aiwn_census_rej_barrier, memory_order_acquire));
}

// An incoming argument's virtual slot is defined by the backend's ABI ARG,
// never by an IR guess at a machine register. The proven mask is per-compile;
// no frame offsets or declaration tags are rewritten by this check.
uint64_t CL_PrepareValueArgs(CCmpCtrl *cc, const CLFuncInfo *info) {
  const AiwnEnv env = aiwn_env_snapshot();
  P(!env.cir_value_args || info->is_vargs || info->param_count <= 0 ||
        info->param_count > CIR_VALUE_ARG_LIMIT ||
        !CL_BackendOwnsOptimizations(info->is_aot), 0);
  CIRArray *a = cc->code_ctrl->ir;
  P(!a || a->n_order > 4096, 0);
  struct ArgHome {
    int64_t end;
    int32_t raw, tag;
    int has_frame;
    const CIRNode *prologue_dest;
  } home[CIR_VALUE_ARG_LIMIT] = {{0}};
  const int count = (int)info->param_count;
  int i = 0;
  if (cc->cur_fun) {
    // During C bootstrap a definition is transiently HTF_EXTERN for self-relocs.
    if ((cc->cur_fun->base.flags & (CLSF_VARGS | CLSF_FUNPTR | CLSF_CIMPORT |
                                    CLSF_CIMPORT_NAKED)) ||
        (cc->cur_fun->base.base.type & HTF_IMPORT))
      return 0;
    for (CMemberLst *m = cc->cur_fun->base.members_lst; m && i < count;
         m = m->next, ++i) {
      home[i] = (struct ArgHome){
          .end = m->off,
          .raw = (m->member_class->ptr_star_cnt || m->fun_ptr)
                     ? RT_PTR
                     : m->member_class->raw_type,
          .tag = (int32_t)m->opt_idx,
          .has_frame = m->reg == REG_NONE,
      };
    }
  } else {
    CIRNode *prev = NULL;
    for (int e = 1; e < a->n_order && i < count; ++e) {
      if (!a->order[e]) continue;
      CIRNode *n = CIR_AT(a, a->order[e]);
      if (n->op == __IC_ARG) {
        if (!prev || n->integer != i) return 0;
        home[i++] = (struct ArgHome){
            .end = prev->integer, .raw = prev->raw, .tag = prev->local_id,
            .has_frame = prev->op == IC_BASE_PTR, .prologue_dest = prev,
        };
      }
      prev = n;
    }
  }
  P(i != count, 0);

  uint64_t ok = 0;
  DOi(j, count,
      const struct ArgHome *h = &home[j];
      if (!h->has_frame) continue;
      P(!AIWN_BETWEEN(h->end, -4096, 4096), 0);
      const int decl_raw = -(int64_t)h->tag & 15;
      if (AIWN_BETWEEN(h->raw, RT_I64i, RT_F64) &&
          AIWN_BETWEEN(decl_raw, RT_I64i, RT_F64) &&
          CIR_ValueArgIndex(h->tag) == j &&
          (h->prologue_dest || h->raw == decl_raw))
        ok |= UINT64_C(1) << j);
  P(!ok, 0);
  // The C bootstrap holds its prologue homes in the member list rather
  // than the CIR, so also check those accesses, even for an unused arg.
  for (i = 0; cc->cur_fun && i < count; ++i) {
    if (!home[i].has_frame) continue;
    for (uint64_t r = ok & ~(UINT64_C(1) << i); r; r &= r - 1) {
      int id = __builtin_ctzll(r);
      if (home[i].end - atomic_width(home[i].raw) < home[id].end &&
          home[id].end - 8 < home[i].end)
        ok &= ~(UINT64_C(1) << id);
    }
  }

  const int census_on = env.mem_origin_census;
  if (census_on) {
    static int census_reg;
    if (!__atomic_load_n(&census_reg, __ATOMIC_ACQUIRE)) {
      int exp = 0;
      if (__atomic_compare_exchange_n(&census_reg, &exp, 1, 0,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        atexit(aiwn_dump_mem_origin_census);
    }
    atomic_fetch_add_explicit(&aiwn_census_params_total, (uint64_t)count,
                              memory_order_acq_rel);
  }

  for (int e = 1; ok && e < a->n_order; ++e) {
    if (!a->order[e]) continue;
    const CIRNode *n = CIR_AT(a, a->order[e]);
    // No implicit frame observers: skip asm/pins, locks, raw stores and subroutines.
    if (n->op == IC_RAW_BYTES || n->op == IC_IREG || n->op == IC_FREG ||
        n->op == IC_LOCK || n->op == IC_STORE || n->op == IC_SUB_CALL ||
        n->op == IC_SUB_RET || n->op == IC_SUB_PROLOG ||
        n->op == IC_GET_VARGS_PTR || (n->flags & ICF_LOCK_EXPR)) {
      if (census_on)
        atomic_fetch_add_explicit(&aiwn_census_rej_barrier,
                                  (uint64_t)__builtin_popcountll(ok),
                                  memory_order_acq_rel);
      return 0;
    }
    // Per-parameter address-of & lvalue typecast exclusion (d.txt P1):
    // &local, &ptr->field, or (U8*)(expr) must NOT disqualify unrelated params.
    if (n->op == IC_ADDR_OF) {
      const CIRNode *prev = e > 1 && a->order[e - 1] ? CIR_AT(a, a->order[e - 1]) : NULL;
      if (prev && prev->op == IC_BASE_PTR) {
        int s = CIR_ValueArgIndex(prev->local_id);
        if (s >= 0 && (ok & (UINT64_C(1) << s))) {
          ok &= ~(UINT64_C(1) << s);
          if (census_on) atomic_fetch_add_explicit(&aiwn_census_rej_addr, 1, memory_order_acq_rel);
        } else if (s < 0) {
          int pw = atomic_width(prev->raw);
          for (uint64_t r = ok; r; r &= r - 1) {
            int id = __builtin_ctzll(r);
            if (prev->integer - pw < home[id].end && home[id].end - 8 < prev->integer) {
              ok &= ~(UINT64_C(1) << id);
              if (census_on) atomic_fetch_add_explicit(&aiwn_census_rej_addr, 1, memory_order_acq_rel);
            }
          }
        }
        continue;
      } else if (prev && prev->op == IC_DEREF) {
        /* &ptr->field or &arr[i]: dereferenced address, not a param home. */
        continue;
      } else if (prev && prev->op == IC_TYPECAST && e > 2 && a->order[e - 2]) {
        const CIRNode *p2 = CIR_AT(a, a->order[e - 2]);
        if (p2->op == IC_BASE_PTR) {
          int s = CIR_ValueArgIndex(p2->local_id);
          if (s >= 0 && (ok & (UINT64_C(1) << s))) {
            ok &= ~(UINT64_C(1) << s);
            if (census_on) atomic_fetch_add_explicit(&aiwn_census_rej_addr, 1, memory_order_acq_rel);
          }
          continue;
        }
      }
      if (census_on)
        atomic_fetch_add_explicit(&aiwn_census_rej_addr,
                                  (uint64_t)__builtin_popcountll(ok),
                                  memory_order_acq_rel);
      return 0;
    }
    if (n->op == IC_TYPECAST) {
      const CIRNode *prev = e > 1 && a->order[e - 1] ? CIR_AT(a, a->order[e - 1]) : NULL;
      if (prev && prev->op == IC_BASE_PTR) {
        int s = CIR_ValueArgIndex(prev->local_id);
        if (s >= 0 && (ok & (UINT64_C(1) << s))) {
          ok &= ~(UINT64_C(1) << s);
          if (census_on) atomic_fetch_add_explicit(&aiwn_census_rej_cast, 1, memory_order_acq_rel);
        }
      }
      continue;
    }
    if (n->op != IC_BASE_PTR) continue;
    const int64_t end = n->integer;
    if (end < -4096 || end > 4096) return 0;
    const int width = atomic_width(n->raw);
    const int source = CIR_ValueArgIndex(n->local_id);
    for (uint64_t r = ok; r; r &= r - 1) {
      const int id = __builtin_ctzll(r);
      const struct ArgHome *h = &home[id];
      if (n->local_id == h->tag) {
        // The self-hosted prologue's old storage/ABI raw is retained.
        // All ordinary uses must match the declared source raw exactly.
        if (end == h->end &&
            (n == h->prologue_dest || n->raw == (-(int64_t)h->tag & 15)))
          continue;
      } else if (source != id &&
                 (end - width >= h->end || h->end - 8 >= end)) {
        continue;
      }
      // Either a different view overlaps the home, or this declaration
      // name arrived with a different extent/type. Keep the original home.
      ok &= ~(UINT64_C(1) << id);
    }
  }
  if (census_on && ok)
    atomic_fetch_add_explicit(&aiwn_census_params_direct,
                              (uint64_t)__builtin_popcountll(ok),
                              memory_order_acq_rel);
  if (env.cir_value_args_trace && ok) {
    const char *name = cc->cur_fun ? CL_CurFuncName(cc) : CL_AotFunName(cc);
    fprintf(stderr, "value-cir: %s %016llx\n", name && *name ? name : "<jit>",
            (unsigned long long)ok);
  }
  return ok;
}

int64_t CL_FunMemberCount(CCmpCtrl *cc) {
  return cc->cur_fun ? cc->cur_fun->base.member_cnt : 0;
}
int32_t CL_FunMemberSlot(CCmpCtrl *cc, int64_t i, int64_t *out) {
  CMemberLst *m = member_nth(cc->cur_fun->base.members_lst, i);
  if (!m) {
    *out = 0;
    return -1;
  }
  if (m->reg >= 0) {
    *out = m->reg;
    return m->member_class->raw_type == RT_F64 ? 2 : 1;
  }
  *out = m->off;
  return 0;
}
int32_t CL_FunMemberRaw(CCmpCtrl *cc, int64_t i) {
  CMemberLst *m = member_nth(cc->cur_fun->base.members_lst, i);
  return m ? m->member_class->raw_type : RT_U0;
}
int32_t CL_FunMemberParams(CCmpCtrl *cc, unsigned argc, int *raw_out,
                           int *kind_out, int64_t *off_out) {
  P(!cc->cur_fun, 0);
  CHashFun *fun = cc->cur_fun;
  if (fun->param_slots_ready && argc <= 16) {
    DO(argc,
       if (raw_out) raw_out[i] = fun->param_slots[i].raw;
       if (kind_out) kind_out[i] = fun->param_slots[i].kind;
       if (off_out) off_out[i] = fun->param_slots[i].off);
    return 1;
  }
  CMemberLst *m = fun->base.members_lst;
  for (unsigned i = 0; i < argc; i++) {
    int raw = m ? member_raw(m, RT_U0) : RT_U0;
    if (raw_out) raw_out[i] = raw;
    if (!m) {
      if (kind_out) kind_out[i] = -1;
      if (off_out) off_out[i] = 0;
    } else if (m->reg >= 0) {
      if (kind_out) kind_out[i] = (raw == RT_F64) ? 2 : 1;
      if (off_out) off_out[i] = m->reg;
    } else {
      if (kind_out) kind_out[i] = 0;
      if (off_out) off_out[i] = m->off;
    }
    if (m) m = m->next;
  }
  return 1;
}
const char *CL_CurFuncName(CCmpCtrl *cc) {
  return (cc->cur_fun && cc->cur_fun->base.base.str)
             ? cc->cur_fun->base.base.str
             : "";
}
int64_t CL_ProArgCount(CCmpCtrl *cc) { return CountProArgs(cc); }
uint32_t CL_ProArgIndex(CCmpCtrl *cc, int64_t i) {
  CIRArray *a = cc->code_ctrl->ir;
  int64_t n = CountProArgs(cc), k = 0;
  P(i < 0 || i >= n || !a, CL_NODE_NONE);
  // order[] is execution order; its slot index is the backend's node handle.
  // The i-th __IC_ARG node in that order is the i-th incoming argument.
  for (int32_t e = 1; e < a->n_order; e++) {
    CIRNode *nd = CIR_AT(a, a->order[e]);
    P((nd->op == __IC_ARG || nd->op == IC_GET_VARGS_PTR) && k++ == i, (uint32_t)e);
  }
  return CL_NODE_NONE;
}

int64_t CL_MiscLo(CCodeMisc *m) { return m->lo; }
int64_t CL_MiscHi(CCodeMisc *m) { return m->hi; }
int64_t CL_MiscInteger(CCodeMisc *m) { return m->integer; }
int64_t CL_MiscStrLen(CCodeMisc *m) { return m->str_len; }
char *CL_MiscStr(CCodeMisc *m) { return m->str; }
CCodeMisc *CL_MiscDft(CCodeMisc *m) { return m ? m->dft_lab : NULL; }
/* Negative count denotes a legacy dense table (e.g. assembler clients).
 * New parsers store sorted intervals, including a zero-count default-only switch. */
int64_t CL_MiscRangeCount(CCodeMisc *m) {
  P(!m || !(m->flags & CMF_SWITCH_RANGES) || !m->jmp_tab, -1);
  return ((const CSwitchRangeTable *)(const void *)m->jmp_tab)->count;
}
CCodeMisc *CL_MiscRangeAt(CCodeMisc *m, int64_t i, int64_t *lo, int64_t *hi) {
  P(i < 0 || i >= CL_MiscRangeCount(m), NULL);
  const CSwitchRangeTable *t = (const void *)m->jmp_tab;
  *lo = t->ranges[i].lo;
  *hi = t->ranges[i].hi;
  return (CCodeMisc *)(uintptr_t)t->ranges[i].label;
}
int64_t CL_MiscJmpCount(CCodeMisc *m) {
  P(!m || !m->jmp_tab || (m->flags & CMF_SWITCH_RANGES), 0);
  return m->hi - m->lo + 1;
}
CCodeMisc *CL_MiscJmpAt(CCodeMisc *m, int64_t i) {
  P(!m || !m->jmp_tab || (m->flags & CMF_SWITCH_RANGES), NULL);
  return (CCodeMisc *)(uintptr_t)m->jmp_tab[i];
}
void CL_MiscStealStr(CCodeMisc *m) {
  /* Mark ownership transferred to JIT code without clearing m->str so that
   * deduplicated IC_STR nodes sharing the same CCodeMisc still read the same
   * heap string address during lowering. CodeCtrlDel honors CMF_STR_STOLEN. */
  if (m) m->flags |= CMF_STR_STOLEN;
}
int32_t CL_GlobalKind(CHashGlblVar *g) {
  P(!g, 0);
  return (g->base.type & HTT_FUN) ? 1 : (g->base.type & HTT_GLBL_VAR) ? 2 : 0;
}
void *CL_GlobalPtr(CHashGlblVar *g) {
  if (g->base.type & HTT_FUN) {
    void *f = ((CHashFun *)g)->fun_ptr;
    return (!f || f == (void *)&DoNothing || f == INVALID_PTR) ? NULL : f;
  }
  return g->data_addr;
}
void *CL_GlobalOrigPtr(CHashGlblVar *g) {
  return (g->base.type & HTT_FUN) ? ((CHashFun *)g)->orig_fun_ptr : NULL;
}
int32_t CL_GlobalRawType(CHashGlblVar *g) {
  if (g->base.type & HTT_FUN) return RT_FUNC;
  return g->var_class ? g->var_class->raw_type : RT_UNDEF;
}
int32_t CL_GlobalIsScalar(CHashGlblVar *g) {
  P(!g || (g->base.type & HTT_FUN) || !g->var_class, 0);
  return g->var_class->ptr_star_cnt == 0 && g->var_class->member_cnt == 0 &&
         g->dim.next == NULL && g->dim.total_cnt <= 1;
}
int32_t CL_GlobalFunFlags(CHashGlblVar *g) {
  return (g->base.type & HTT_FUN) ? (int32_t)((CHashFun *)g)->base.flags : 0;
}
int32_t CL_GlobalFunArity(CHashGlblVar *g) {
  return (g->base.type & HTT_FUN) ? (int32_t)((CHashFun *)g)->argc : 0;
}
int32_t CL_GlobalFunArgRaw(CHashGlblVar *g, int64_t i) {
  P(!(g->base.type & HTT_FUN), RT_UNDEF);
  return member_raw(member_nth(((CHashFun *)g)->base.members_lst, i), RT_U0);
}
int32_t CL_GlobalFunArgIsF64(CHashGlblVar *g, int64_t i) {
  P(!(g->base.type & HTT_FUN) || i < 0, 0);
  P(i < 64, (((CHashFun *)g)->f64_arg_mask & (UINT64_C(1) << i)) != 0);
  return CL_GlobalFunArgRaw(g, i) == RT_F64;
}
int32_t CL_GlobalFunRetRaw(CHashGlblVar *g) {
  P(!(g->base.type & HTT_FUN), RT_UNDEF);
  CHashClass *rc = ((CHashFun *)g)->return_class;
  return rc ? rc->raw_type : RT_U0;
}
const char *CL_GlobalName(CHashGlblVar *g) {
  P(!g, "");
  return (g->base.type & HTT_FUN) ? ((CHashFun *)g)->base.base.str : g->base.str;
}
CCodeMisc *CL_RelocMiscForName(CCmpCtrl *cc, const char *name) {
  return AddRelocMisc(cc, (char *)name);
}
CCodeMisc *CL_GlobalRelocMisc(CCmpCtrl *cc, CHashGlblVar *g) {
  return AddRelocMisc(cc, (char *)CL_GlobalName(g));
}
const char *CL_RelocName(CCodeMisc *m) { return m && m->str ? m->str : ""; }
void *CL_RelocJitTarget(CCodeMisc *m) {
  // .STATIC_N is scoped to the creating compile/module. Its generated load
  // must use the slot the frontend patches, even if the loaded HCRT has a
  // globally visible symbol with the same spelling.
  P(!m || (m->flags & CMF_STATIC) || !m->str || !*m->str, NULL);
  return CL_SymValByName(m->str);
}
/* HolyC-only tail of class CCodeMisc (KernelA.HH:1807): the self-hosted
   compiler's array-element initializers store the element byte offset in
   ->offset (PrsVar.HC: cm->offset=dst-*_base).  HolyC packs class fields to
   their own size only, so the tail's I64s are 4-mod-8 aligned: the offset
   lives at byte 156 (verified live against the initializer thunks, whose
   addends are 4,8,12,...).  The C struct ends before the tail, so read it raw.
   AOT code that loads a global address through a relocation slot must add this
   to the slot value (native does the same via the IET_REL_* offset word). */
#define HC_MISC_OFFSET_BYTE 156
_Static_assert(HC_MISC_OFFSET_BYTE >= sizeof(CCodeMisc),
               "HolyC tail overlaps the C CCodeMisc");
int64_t CL_RelocAddend(CCodeMisc *m) {
  return m ? *(int64_t *)((char *)m + HC_MISC_OFFSET_BYTE) : 0;
}

/* ---- Shared builtin/intrinsic classifier ------------------------------- */
static const char *cl_builtin_by_addr(uint64_t addr, const char *const *names,
                                      size_t count) {
  P(!addr, NULL);
  DO(count,
     void *p = CL_SymValByName(names[i]);
     P(p && (uint64_t)(uintptr_t)p == addr, names[i]));
  return NULL;
}

const char *CL_MemBuiltinName(uint64_t addr) {
  static const char *const names[] = {"MemCpy", "MemMove", "MemSet", "MemCmp"};
  return cl_builtin_by_addr(addr, names, ARRAY_LEN(names));
}

static int cl_is_mem_name(const char *nm) {
  return nm && (!strcmp(nm, "MemCpy") || !strcmp(nm, "MemMove") ||
                !strcmp(nm, "MemSet") || !strcmp(nm, "MemCmp"));
}

int CL_ClassifyBuiltinCall(const CLIrArray *ir, uint32_t call_node,
                           const char *cname, int is_cimport, int is_aot,
                           int nargs, const uint32_t *arg_origins,
                           CLBuiltinInfo *out) {
  *out = (CLBuiltinInfo){.kind = CL_BI_NONE, .const_size = -1, .const_byte = -1};
  P(!ir || !ir->chunks || !ir->order || call_node >= (uint32_t)ir->n_order, 0);
  const CLFlatNode *call_nd = CL_IrNode(ir, call_node);
  uint32_t fidx = CL_IrLink(ir, call_nd->callee);
  const CLFlatNode *fnode = (fidx != CL_NODE_NONE && fidx < (uint32_t)ir->n_order)
                                ? CL_IrNode(ir, fidx)
                                : NULL;
  const char *name = (cname && *cname) ? cname : NULL;
  /* Enable small-memory lowering for AOT reloc calls (e.g. HCRT2.BIN) too so
   * fixed-size <=128B MemCpy/MemSet/MemCmp lower to inline ops / WASM
   * memory.copy / memory.fill instead of FFI trampolines. */
  int is_aot_reloc = is_aot && fnode &&
                     (fnode->op == IC_RELOC || fnode->op == IC_SHORT_ADDR);
  int resolved_mem = (is_cimport || is_aot_reloc) && cl_is_mem_name(name);
  if (!resolved_mem && !is_cimport && !is_aot && fnode && fnode->op == IC_I64 &&
      nargs >= 3) {
    const char *mn = CL_MemBuiltinName((uint64_t)fnode->integer);
    if (mn) {
      name = mn;
      resolved_mem = 1;
    }
  }
  if (resolved_mem && nargs >= 3) {
    out->kind = !strcmp(name, "MemCmp") ? CL_BI_MEMCMP
              : !strcmp(name, "MemSet") ? CL_BI_MEMSET
                                        : CL_BI_MEMCPY;
    if (arg_origins && arg_origins[2] != CL_NODE_NONE &&
        arg_origins[2] < (uint32_t)ir->n_order) {
      const CLFlatNode *sn = CL_IrNode(ir, arg_origins[2]);
      if (sn->op == IC_I64 && sn->integer >= 0) out->const_size = sn->integer;
    }
    if (out->kind == CL_BI_MEMSET && out->const_size != 0 && arg_origins &&
        arg_origins[1] != CL_NODE_NONE &&
        arg_origins[1] < (uint32_t)ir->n_order) {
      const CLFlatNode *cn = CL_IrNode(ir, arg_origins[1]);
      if (cn->op == IC_CHR || cn->op == IC_I64)
        out->const_byte = (int32_t)(uint8_t)cn->integer;
    }
    if (out->kind == CL_BI_MEMCMP && call_node + 1 < (uint32_t)ir->n_order) {
      const CLFlatNode *n1 = CL_IrNode(ir, call_node + 1);
      if (n1->op == IC_LNOT || n1->op == IC_TO_BOOL || n1->op == IC_GOTO_IF) {
        out->cmp_bool_only = 1;
      } else if (call_node + 2 < (uint32_t)ir->n_order && n1->op == IC_I64 &&
                 n1->integer == 0) {
        int op2 = CL_IrNode(ir, call_node + 2)->op;
        if (op2 == IC_EQ_EQ || op2 == IC_NE) out->cmp_bool_only = 1;
      }
    }
    return 1;
  }
  P(nargs != 1 && nargs != 2 && nargs != 3 && nargs != 4 && nargs != 5 && nargs != 6 && nargs != 7 && nargs != 8, 0);
  static const char *const scalar_names[] = {
      "Floor", "Ceil", "Trunc", "Abs", "Sqrt", "Sqr", "Bsf", "Bsr", "BCnt",
      "Clamp", "Mat4x4MulXYZ", "Mat4x4MulMat4x4Equ", "QSortI64",
      "QueIns", "QueRem", "Sha256", "Sha512", "Sha3_256", "Sha3_512",
      "Shake256", "HmacSha256", "Aes128GcmEncrypt", "Aes128GcmDecrypt",
      "X25519", "Ed25519Sign", "StrCpy",
      "MatMulF32", "MatMulF64", "VecAddF32", "VecReluF32", "VecGeluF32", "SoftmaxF32", "Mat4x4BatchI32"};
  static const int scalar_kinds[] = {
      CL_BI_FLOOR, CL_BI_CEIL, CL_BI_TRUNC, CL_BI_ABS, CL_BI_SQRT, CL_BI_SQR,
      CL_BI_BSF, CL_BI_BSR, CL_BI_BCNT, CL_BI_CLAMP, CL_BI_MAT4X4_MUL_XYZ,
      CL_BI_MAT4X4_MUL_MAT4X4, CL_BI_QSORT_I64, CL_BI_QUE_INS, CL_BI_QUE_REM,
      CL_BI_SHA256, CL_BI_SHA512, CL_BI_SHA3_256, CL_BI_SHA3_512,
      CL_BI_SHAKE256, CL_BI_HMAC_SHA256, CL_BI_AES128_GCM_ENC,
      CL_BI_AES128_GCM_DEC, CL_BI_X25519, CL_BI_ED25519_SIGN, CL_BI_STRCPY,
      CL_BI_MATMUL_F32, CL_BI_MATMUL_F64, CL_BI_VEC_ADD_F32,
      CL_BI_VEC_RELU_F32, CL_BI_VEC_GELU_F32, CL_BI_SOFTMAX_F32, CL_BI_MAT4X4_BATCH_I32};
  if (!name && !is_aot && fnode && fnode->op == IC_I64)
    name = cl_builtin_by_addr((uint64_t)fnode->integer, scalar_names,
                              ARRAY_LEN(scalar_names));
  P(!name, 0);
  if (nargs == 1) {
    if (!strcmp(name, "QueRem")) { out->kind = CL_BI_QUE_REM; return 1; }
    DO(9, if (!strcmp(name, scalar_names[i])) { out->kind = scalar_kinds[i]; return 1; });
    return 0;
  }
  if (nargs == 2) {
    if (!strcmp(name, "QueIns")) { out->kind = CL_BI_QUE_INS; return 1; }
    if (!strcmp(name, "StrCpy")) { out->kind = CL_BI_STRCPY; return 1; }
    return 0;
  }
  if (nargs == 4) {
    if (!strcmp(name, "Mat4x4MulXYZ")) { out->kind = CL_BI_MAT4X4_MUL_XYZ; return 1; }
    if (!strcmp(name, "Shake256"))     { out->kind = CL_BI_SHAKE256; return 1; }
    if (!strcmp(name, "VecAddF32"))    { out->kind = CL_BI_VEC_ADD_F32; return 1; }
    if (!strcmp(name, "SoftmaxF32"))   { out->kind = CL_BI_SOFTMAX_F32; return 1; }
    return 0;
  }
  if (nargs == 6) {
    if (!strcmp(name, "MatMulF32")) { out->kind = CL_BI_MATMUL_F32; return 1; }
    if (!strcmp(name, "MatMulF64")) { out->kind = CL_BI_MATMUL_F64; return 1; }
    return 0;
  }
  if (nargs == 7) {
    if (!strcmp(name, "Mat4x4BatchI32")) { out->kind = CL_BI_MAT4X4_BATCH_I32; return 1; }
    return 0;
  }
  if (nargs == 5) {
    if (!strcmp(name, "HmacSha256"))  { out->kind = CL_BI_HMAC_SHA256; return 1; }
    if (!strcmp(name, "Ed25519Sign")) { out->kind = CL_BI_ED25519_SIGN; return 1; }
    return 0;
  }
  if (nargs == 8) {
    if (!strcmp(name, "Aes128GcmEncrypt")) { out->kind = CL_BI_AES128_GCM_ENC; return 1; }
    if (!strcmp(name, "Aes128GcmDecrypt")) { out->kind = CL_BI_AES128_GCM_DEC; return 1; }
    return 0;
  }
  if (nargs == 3) {
    if (!strcmp(name, "Clamp"))              { out->kind = CL_BI_CLAMP; return 1; }
    if (!strcmp(name, "Mat4x4MulMat4x4Equ")) { out->kind = CL_BI_MAT4X4_MUL_MAT4X4; return 1; }
    if (!strcmp(name, "Sha256"))             { out->kind = CL_BI_SHA256; return 1; }
    if (!strcmp(name, "Sha512"))             { out->kind = CL_BI_SHA512; return 1; }
    if (!strcmp(name, "Sha3_256"))           { out->kind = CL_BI_SHA3_256; return 1; }
    if (!strcmp(name, "Sha3_512"))           { out->kind = CL_BI_SHA3_512; return 1; }
    if (!strcmp(name, "X25519"))             { out->kind = CL_BI_X25519; return 1; }
    if (!strcmp(name, "VecReluF32"))         { out->kind = CL_BI_VEC_RELU_F32; return 1; }
    if (!strcmp(name, "VecGeluF32"))         { out->kind = CL_BI_VEC_GELU_F32; return 1; }
    if (!strcmp(name, "QSortI64") && !is_aot && arg_origins &&
        arg_origins[2] != CL_NODE_NONE && arg_origins[2] < (uint32_t)ir->n_order) {
      const CLFlatNode *cn = CL_IrNode(ir, arg_origins[2]);
      const char *cmp_name = NULL;
      static const char *const cmp_names[] = {
          "CmpI64Asc", "ProfCompare", "CmpI64Desc", "CmpU64Asc", "CmpU64Desc"};
      if (cn->op == IC_I64)
        cmp_name = cl_builtin_by_addr((uint64_t)cn->integer, cmp_names, ARRAY_LEN(cmp_names));
      else if (cn->op == IC_GLOBAL && cn->misc2)
        cmp_name = ((CHash *)cn->misc2)->str;
      if (cmp_name) {
        if (!strcmp(cmp_name, "CmpI64Asc") || !strcmp(cmp_name, "ProfCompare"))
          out->const_byte = 0;
        else if (!strcmp(cmp_name, "CmpI64Desc")) out->const_byte = 1;
        else if (!strcmp(cmp_name, "CmpU64Asc"))  out->const_byte = 2;
        else if (!strcmp(cmp_name, "CmpU64Desc")) out->const_byte = 3;
        if (out->const_byte >= 0) { out->kind = CL_BI_QSORT_I64; return 1; }
      }
    }
    return 0;
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Symbol lookup and declared HolyC signature queries.
// ---------------------------------------------------------------------------
static CHashFun *FunByName(const char *name) {
  P(!name || !*name || !Fs || !Fs->hash_table, NULL);
  CHash *h = HashFind((char *)name, Fs->hash_table, HTT_FUN, 1);
  return h ? (CHashFun *)h : NULL;
}

static int32_t chash_cimport_kind(const CHash *h) {
  P(!h, 0);
  if (h->type & HTT_FUN) {
    const CHashFun *f = (const CHashFun *)h;
    return (f->base.flags & CLSF_CIMPORT_NAKED) ? 2
         : (f->base.flags & CLSF_CIMPORT)       ? 1 : 0;
  }
  if (h->type & HTT_EXPORT_SYS_SYM) {
    const CHashExport *e = (const CHashExport *)h;
    return (!e->oval || (void *)e->val == (void *)e->oval) ? 2 : 1;
  }
  return 0;
}

/* Single-HashFind resolver for named call sites: avoids 4-15 redundant hash
 * lookups and repeated members_lst walks per call site in block_lower.inc. */
void CL_FunNamedLookup(const char *name, CLFunNamedInfo *out) {
  ZERO_OBJ(*out);
  out->arity = -1;
  PV(!name || !*name || !Fs || !Fs->hash_table);
  // Mirror the module loader's lookup: naked C imports (PrsAddSymbolNaked)
  // only create an HTT_EXPORT_SYS_SYM entry, so that mask must be included.
  CHash *h = HashFind((char *)name, Fs->hash_table,
                      HTT_FUN | HTT_GLBL_VAR | HTT_EXPORT_SYS_SYM, 1);
  PV(!h);
  if (h->type & HTT_FUN) {
    CHashFun *fun = (CHashFun *)h;
    out->found = 1;
    out->fun = fun;
    out->arity = (int32_t)fun->argc;
    out->is_vargs = !!(fun->base.flags & CLSF_VARGS);
    if (!(fun->base.flags & HC_FF_INTERNAL) && fun->fun_ptr &&
        fun->fun_ptr != &DoNothing && fun->fun_ptr != INVALID_PTR) {
      out->sym_val = fun->fun_ptr;
      out->cimport_kind = chash_cimport_kind(h);
      return;
    }
    // _intern / unresolved extern HTT_FUN entries must not mask the C FFI
    // export entry (e.g. Sqrt -> STK_sqrt thunk rather than opcode 0x6E).
    CHash *exp_h = HashFind((char *)name, Fs->hash_table, HTT_EXPORT_SYS_SYM, 1);
    if (!exp_h) return;
    h = exp_h;
  }
  if (h->type & HTT_GLBL_VAR) {
    out->sym_val = ((CHashGlblVar *)h)->data_addr;
    return;
  }
  if (h->type & HTT_EXPORT_SYS_SYM) {
    CHashExport *e = (CHashExport *)h;
    if (e->val && (void *)e->val != &DoNothing && (void *)e->val != INVALID_PTR)
      out->sym_val = e->val;
    out->cimport_kind = chash_cimport_kind(h);
  }
}

void *CL_SymValByName(const char *name) {
  CLFunNamedInfo info;
  CL_FunNamedLookup(name, &info);
  return info.sym_val;
}

int32_t CL_FunArityByName(const char *name) {
  CHashFun *f = FunByName(name);
  return f ? (int32_t)f->argc : -1;
}

int32_t CL_FunVargsByName(const char *name) {
  CHashFun *f = FunByName(name);
  return f ? !!(f->base.flags & CLSF_VARGS) : 0;
}

int32_t CL_FunArgRawByName(const char *name, int64_t i) {
  CHashFun *f = FunByName(name);
  return f ? member_raw(member_nth(f->base.members_lst, i), RT_U0) : RT_UNDEF;
}

int32_t CL_FunCImportKindByName(const char *name) {
  CHashFun *f = FunByName(name);
  if (f && !(f->base.flags & HC_FF_INTERNAL) && f->fun_ptr &&
      f->fun_ptr != &DoNothing && f->fun_ptr != INVALID_PTR)
    return chash_cimport_kind(&f->base.base);
  if (!name || !*name || !Fs || !Fs->hash_table) return 0;
  return chash_cimport_kind(
      HashFind((char *)name, Fs->hash_table, HTT_EXPORT_SYS_SYM, 1));
}

// O(1) reverse-address cache for unnamed (address-only) HolyC callees.
// The self-hosted compiler emits calls by resolved code-heap address with no
// symbol name; previously CL_FunCImportKindByAddr / CL_FunArgRawByAddr /
// CL_FunVargsByAddr each did a full O(N) HashTableForEach scan (~13% of
// bootstrap time).  This open-addressed cache indexes (fun_ptr, orig_fun_ptr,
// val) -> CHash* in one pass per HashTableGen bump and caches negative misses.
extern uint64_t HashTableGen(CHashTable *table);

typedef struct { void *addr; CHash *h; uint64_t miss_gen; } CL_AddrSlot;
typedef struct {
  CL_AddrSlot *slots;
  size_t cap, used;
  CHashTable *ht;
  uint64_t scanned_gen;
} CL_AddrCache;
static _Thread_local CL_AddrCache cl_addr_cache;

static inline size_t cl_mix_u64(uint64_t x) {
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ULL;
  return (size_t)(x ^ (x >> 33));
}

static void cl_addr_cache_grow(CL_AddrCache *c, size_t new_cap) {
  CL_AddrSlot *ns = (CL_AddrSlot *)calloc(new_cap, sizeof(CL_AddrSlot));
  if (!ns) return;
  size_t mask = new_cap - 1, used = 0;
  if (c->slots) {
    for (size_t i = 0; i < c->cap; i++) {
      if (c->slots[i].addr && c->slots[i].h) {
        size_t idx = cl_mix_u64((uintptr_t)c->slots[i].addr) & mask;
        while (ns[idx].addr) idx = (idx + 1) & mask;
        ns[idx] = c->slots[i];
        used++;
      }
    }
    free(c->slots);
  }
  c->slots = ns;
  c->cap = new_cap;
  c->used = used;
}

static void cl_addr_cache_put(CL_AddrCache *c, void *addr, CHash *h,
                              uint64_t miss_gen) {
  PV(!addr);
  if (!c->slots) cl_addr_cache_grow(c, 16384);
  else if (c->used * 2 >= c->cap) cl_addr_cache_grow(c, c->cap * 2);
  PV(!c->slots);
  size_t mask = c->cap - 1, idx = cl_mix_u64((uintptr_t)addr) & mask;
  while (c->slots[idx].addr) {
    if (c->slots[idx].addr == addr) {
      // Prefer HTT_FUN over HTT_EXPORT_SYS_SYM if both share an address,
      // and always overwrite a negative miss with a real entry.
      if (!c->slots[idx].h || (h && (h->type & HTT_FUN))) {
        c->slots[idx].h = h;
        c->slots[idx].miss_gen = miss_gen;
      }
      return;
    }
    idx = (idx + 1) & mask;
  }
  c->slots[idx] = (CL_AddrSlot){addr, h, miss_gen};
  c->used++;
}

static void cl_addr_populate_cb(CHash *h, void *ud) {
  CL_AddrCache *c = (CL_AddrCache *)ud;
  if (h->type & HTT_FUN) {
    CHashFun *f = (CHashFun *)h;
    if (f->fun_ptr) cl_addr_cache_put(c, (void *)f->fun_ptr, h, 0);
    if (f->orig_fun_ptr && f->orig_fun_ptr != f->fun_ptr)
      cl_addr_cache_put(c, (void *)f->orig_fun_ptr, h, 0);
  } else if (h->type & HTT_EXPORT_SYS_SYM) {
    CHashExport *e = (CHashExport *)h;
    if (e->val) cl_addr_cache_put(c, (void *)e->val, h, 0);
  }
}

static int cl_addr_entry_valid(CHash *h, void *addr) {
  if (h->type & HTT_FUN) {
    CHashFun *f = (CHashFun *)h;
    return (void *)f->fun_ptr == addr || (void *)f->orig_fun_ptr == addr;
  }
  P(h->type & HTT_EXPORT_SYS_SYM, (void *)((CHashExport *)h)->val == addr);
  return 0;
}

static CHash *CL_AddrLookup(void *addr) {
  P(!addr || !Fs || !Fs->hash_table, NULL);
  CL_AddrCache *c = &cl_addr_cache;
  CHashTable *ht = Fs->hash_table;
  uint64_t gen = HashTableGen(ht);
  if (c->ht != ht) {
    if (c->slots) { memset(c->slots, 0, c->cap * sizeof(CL_AddrSlot)); c->used = 0; }
    c->ht = ht;
    c->scanned_gen = 0;
  }
  if (c->slots) {
    size_t mask = c->cap - 1, idx = cl_mix_u64((uintptr_t)addr) & mask;
    while (c->slots[idx].addr) {
      if (c->slots[idx].addr == addr) {
        CHash *h = c->slots[idx].h;
        if (h && cl_addr_entry_valid(h, addr)) return h;
        if (!h && c->slots[idx].miss_gen == gen) return NULL;
        break;
      }
      idx = (idx + 1) & mask;
    }
  }
  if (c->scanned_gen != gen) {
    if (c->slots) { memset(c->slots, 0, c->cap * sizeof(CL_AddrSlot)); c->used = 0; }
    HashTableForEach(ht, cl_addr_populate_cb, c);
    c->scanned_gen = gen;
    if (c->slots) {
      size_t mask = c->cap - 1, idx = cl_mix_u64((uintptr_t)addr) & mask;
      while (c->slots[idx].addr) {
        if (c->slots[idx].addr == addr) return c->slots[idx].h;
        idx = (idx + 1) & mask;
      }
    }
  }
  cl_addr_cache_put(c, addr, NULL, gen);
  return NULL;
}

int32_t CL_FunCImportKindByAddr(void *addr) {
  return chash_cimport_kind(CL_AddrLookup(addr));
}
int32_t CL_FunArgRawByAddr(void *addr, int64_t i) {
  CHash *h = CL_AddrLookup(addr);
  P(!h || !(h->type & HTT_FUN), RT_UNDEF);
  return member_raw(member_nth(((CHashFun *)h)->base.members_lst, i), RT_UNDEF);
}
int32_t CL_FunVargsByAddr(void *addr) {
  CHash *h = CL_AddrLookup(addr);
  return (h && (h->type & HTT_FUN))
             ? !!(((CHashFun *)h)->base.flags & CLSF_VARGS)
             : 0;
}

/* Single linear walk to fill default argument values for indices [start, end). */
int32_t CL_FunArgDefaults(CHashFun *f, int32_t start, int32_t end, int64_t *out) {
  P(!f || start >= end, 0);
  CMemberLst *m = member_nth(f->base.members_lst, start);
  DOr(i, start, end,
      int64_t val = 0;
      if (m) {
        if (m->flags & MLF_DFT_AVAILABLE) {
          if (m->member_class && m->member_class->raw_type == RT_F64) {
#if AIWN_F64_IS_BF32
            float f = (float)m->dft_val_flt;
            val = (int64_t)(uint32_t)AIWN_LOAD_AS(uint32_t, &f);
#else
            double d = m->dft_val_flt;
            val = AIWN_LOAD_AS(int64_t, &d);
#endif
          } else {
            val = m->dft_val;
          }
        }
        m = m->next;
      }
      out[i - start] = val);
  return 1;
}

int32_t CL_FunArgDefaultByName(const char *name, int64_t i, int64_t *out) {
  CHashFun *f = FunByName(name);
  P(!f, -1);
  CMemberLst *m = member_nth(f->base.members_lst, i);
  P(!m || !(m->flags & MLF_DFT_AVAILABLE), 0);
  return CL_FunArgDefaults(f, (int32_t)i, (int32_t)i + 1, out);
}

int32_t CL_FunNodeArity(CHashFun *fun) { return fun ? (int32_t)fun->argc : -1; }
int32_t CL_FunNodeFlags(CHashFun *fun) {
  return fun ? (int32_t)fun->base.flags : 0;
}

// ---------------------------------------------------------------------------
// Inline-asm relocation accessors and AOT asm relocation side-table.
// ---------------------------------------------------------------------------
int32_t CL_AsmRelocCount(void *relocs) {
  CAsmRelocArray *a = (CAsmRelocArray *)relocs;
  return a ? a->n : 0;
}

void CL_AsmRelocAt(void *relocs, int32_t i, AsmRelocOut *out) {
  CAsmRelocArray *a = (CAsmRelocArray *)relocs;
  PV(!a || i < 0 || i >= a->n || !out);
  memcpy(out, &a->v[i], sizeof *out);
}

void CL_AsmAddExport(const char *name, uint64_t val, int32_t is_export) {
  PV(!name || !*name ||
     HashFind((char *)name, Fs->hash_table, HTT_EXPORT_SYS_SYM, 1));
  CHashExport *e = calloc(1, sizeof *e);
  e->base.str = strdup(name);
  e->base.type = HTT_EXPORT_SYS_SYM | (uint32_t)is_export;
  e->val = (char *)val;
  HashAdd(&e->base, Fs->hash_table);
}

typedef struct CL_AotAsmReloc {
  struct CL_AotAsmReloc *next;
  void *site;
  char *name;
  int64_t offset, type, width;
} CL_AotAsmReloc;
static _Thread_local CL_AotAsmReloc *aot_ar_head, *aot_ar_tail, *aot_ar_cursor;
static _Thread_local int64_t aot_ar_count, aot_ar_next_idx;

const char *CL_AotFunName(CCmpCtrl *cc) {
  return (cc && cc->backend_user_data0)
             ? (const char *)(uintptr_t)cc->backend_user_data0
             : NULL;
}

void CL_AotAsmRelocClear(void) {
  for (CL_AotAsmReloc *p = aot_ar_head, *n; p; p = n) {
    n = p->next;
    free(p->name);
    free(p);
  }
  aot_ar_head = aot_ar_tail = aot_ar_cursor = NULL;
  aot_ar_count = aot_ar_next_idx = 0;
}

void CL_AotAsmRelocAdd(void *site, const char *name, int64_t offset,
                       int64_t type, int64_t width) {
  int module_literal = type == AIWN_IET_E2K_MODULE64;
  int e2k_literal = module_literal || type == AIWN_IET_E2K_LITERAL64;
  if (e2k_literal &&
      (!site || !name || width != 8 || offset > INT32_MAX ||
       (module_literal ? *name || offset < 0 : !*name || offset < INT32_MIN))) {
    fprintf(stderr, "Invalid e2k AOT literal relocation (type %lld, offset %lld)\n",
            (long long)type, (long long)offset);
    abort();
  }
  PV(!name || (!*name && !module_literal));
  CL_AotAsmReloc *p = calloc(1, sizeof *p);
  if (!p) {
    if (e2k_literal) abort(); // Never publish an e2k image with a missing relocation.
    return;
  }
  p->site = site;
  p->name = strdup(name);
  if (e2k_literal && !p->name) abort();
  p->offset = offset;
  p->type = type;
  p->width = width;
  if (aot_ar_tail) aot_ar_tail->next = p;
  else aot_ar_head = p;
  aot_ar_tail = p;
  aot_ar_count++;
  aot_ar_cursor = NULL;
}

int64_t CL_AotAsmRelocCount(void) { return aot_ar_count; }

void CL_AotAsmRelocAt(int64_t i, void **site, char **name, int64_t *offset,
                      int64_t *type) {
  // The HolyC drain walks 0,1,2,...; keep a cursor so the drain is O(N).
  CL_AotAsmReloc *p = (aot_ar_cursor && i == aot_ar_next_idx)
                          ? aot_ar_cursor
                          : aot_ar_head;
  if (p != aot_ar_cursor)
    for (int64_t k = 0; p && k < i; k++)
      p = p->next;
  aot_ar_cursor = p ? p->next : NULL;
  aot_ar_next_idx = i + 1;
  PV(!p);
  if (site) *site = p->site;
  if (name) *name = p->name;
  if (offset) *offset = p->offset;
  if (type) *type = p->type;
}

// ---------------------------------------------------------------------------
// Code heap allocation, relocation finalization, debug info, and math helpers.
// ---------------------------------------------------------------------------
void *CL_CodeAlloc(CHeapCtrl *heap, int64_t sz) {
  return A_CALLOC(sz > 0 ? sz : 1, heap ? heap : Fs->code_heap);
}
void *CL_CodeWritePtr(void *exec) { return MemGetWritePtr(exec); }

static void finalize_reloc_ex(CCodeMisc *m, void *exec_slot, int32_t is_aot,
                              int force) {
  void *e = aiwn_publish_code_ptr(exec_slot);
  if (AiwnClDebugCached())
    fprintf(stderr, "reloc slot %s at %p (aot=%d)\n", m->str ? m->str : "?", e,
            is_aot);
  PV(!force && CL_IS_SET(m->addr));
  m->addr = e;
  if (m->patch_addr) *m->patch_addr = e;
  if (is_aot) {
#if AIWN_ARCH_RISCV64 || AIWN_ARCH_S390X
    // Register the slot with the AOT writer directly; the HolyC misc ref walk
    // misses relocs in nested compile contexts.
    if (m->str && *m->str)
      CL_AotAsmRelocAdd(exec_slot, m->str, 0, 11 /* IET_IMM_I64 */, 8);
#endif
    return;
  }
  // JIT static locals are patched by their own frontend context, not global
  // import resolution.
  PV(m->flags & CMF_STATIC);
  CHashImport *imp = A_CALLOC(sizeof(CHashImport), NULL);
  // m->addr carries EXEC; SysSymImportsResolve writes through ->address (RW).
  *imp = (CHashImport){
      .base = {.type = HTT_IMPORT_SYS_SYM,
               .str = A_STRDUP(m->str ? m->str : "", NULL)},
      .address = (char **)MemGetWritePtr(e),
  };
  HashAdd(&imp->base, Fs->hash_table);
}

void CL_FinalizeRelocEx(CCodeMisc *m, void *exec_slot, int32_t is_aot) {
  finalize_reloc_ex(m, exec_slot, is_aot, 0);
}
void CL_FinalizeShortReloc(CCodeMisc *m, void *exec_slot) {
  /* WASM uses a table-index import instead of a native rel32 site, so force
     creation of the forward-symbol record even when m->addr is preset. */
  finalize_reloc_ex(m, exec_slot, 0, 1);
}
void CL_AddShortRef(CCodeMisc *m, void *exec_addr) {
  CodeMiscAddRef(m, (int32_t *)aiwn_publish_code_ptr(exec_addr));
}
int64_t CL_DbgInfoSlots(void *dbg_info) {
  return dbg_info ? MSize(dbg_info) / 8 : 0;
}
void CL_FinalizeJmpTab(CCodeMisc *m, void *exec_addr) {
  void *e = aiwn_publish_code_ptr(exec_addr);
  m->addr = e;
  if (m->patch_addr) *m->patch_addr = e;
}
#if AIWN_F64_IS_BF32
aiwn_f64_t CL_Sin(aiwn_f64_t x) { return sinf(x); }
aiwn_f64_t CL_Cos(aiwn_f64_t x) { return cosf(x); }
aiwn_f64_t CL_Tan(aiwn_f64_t x) { return tanf(x); }
aiwn_f64_t CL_Atan(aiwn_f64_t x) { return atanf(x); }
aiwn_f64_t CL_Pow(aiwn_f64_t x, aiwn_f64_t y) { return powf(x, y); }
#else
aiwn_f64_t CL_Sin(aiwn_f64_t x) { return sin(x); }
aiwn_f64_t CL_Cos(aiwn_f64_t x) { return cos(x); }
aiwn_f64_t CL_Tan(aiwn_f64_t x) { return tan(x); }
aiwn_f64_t CL_Atan(aiwn_f64_t x) { return atan(x); }
aiwn_f64_t CL_Pow(aiwn_f64_t x, aiwn_f64_t y) { return pow(x, y); }
#endif

// The sole code-generation entrypoint called by Compile().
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
  if (res && *sz_ptr > 0) AIWN_CLEAR_CACHE(res, res + *sz_ptr);
#endif
#if defined(__APPLE__) && AIWN_ARCH_AARCH64
  SetWriteNP(old);
#endif
  return res;
}

// ---------------------------------------------------------------------------
// FFI dispatch and target-specific C-import call thunks.
// ---------------------------------------------------------------------------
#if AIWN_ARCH_E2K
#  include "e2k_runtime.h"
#  include "e2k_bridge.h"
#endif

/* Process-global O(1) registry of all non-naked FFI thunk addresses emitted by
 * CL_MakeFFIThunk() / AiwnE2kBindImport().  FFI thunks read ALL incoming
 * arguments from integer GPRs and pack them into int64_t args[] for STK_*
 * wrappers, whereas AIR passes F64 arguments to HolyC/naked functions in FPRs. */
typedef struct CLFfiThunkTable {
  struct CLFfiThunkTable *retired_next;
  size_t mask;
  uint64_t addrs[];
} CLFfiThunkTable;

static atomic_flag cl_ffi_thunk_lock = ATOMIC_FLAG_INIT;
static _Atomic(CLFfiThunkTable *) cl_ffi_thunk_table = NULL;
static CLFfiThunkTable *cl_ffi_thunk_retired = NULL;
static size_t cl_ffi_thunk_used = 0;

static CLFfiThunkTable *cl_ffi_thunk_alloc_table(size_t cap) {
  CLFfiThunkTable *t = (CLFfiThunkTable *)calloc(
      1, sizeof(CLFfiThunkTable) + cap * sizeof(uint64_t));
  if (t) t->mask = cap - 1;
  return t;
}

static void cl_ffi_thunk_grow_locked(CLFfiThunkTable *old, size_t new_cap) {
  CLFfiThunkTable *nt = cl_ffi_thunk_alloc_table(new_cap);
  PV(!nt);
  size_t mask = nt->mask;
  if (old) {
    DO(old->mask + 1,
       uint64_t a = old->addrs[i];
       if (!a) continue;
       size_t idx = cl_mix_u64(a) & mask;
       while (nt->addrs[idx]) idx = (idx + 1) & mask;
       nt->addrs[idx] = a);
    /* Keep retired snapshots reachable (no reader UAF, LSan-clean). */
    old->retired_next = cl_ffi_thunk_retired;
    cl_ffi_thunk_retired = old;
  }
  atomic_store_explicit(&cl_ffi_thunk_table, nt, memory_order_release);
}

void CL_RegisterFFIThunk(void *addr) {
  uint64_t a = (uint64_t)(uintptr_t)addr;
  PV(!a);
  while (atomic_flag_test_and_set_explicit(&cl_ffi_thunk_lock, memory_order_acquire))
    PAUSE;
  CLFfiThunkTable *tbl =
      atomic_load_explicit(&cl_ffi_thunk_table, memory_order_relaxed);
  if (!tbl || cl_ffi_thunk_used * 2 >= tbl->mask + 1) {
    cl_ffi_thunk_grow_locked(tbl, tbl ? (tbl->mask + 1) * 2 : 512);
    tbl = atomic_load_explicit(&cl_ffi_thunk_table, memory_order_relaxed);
  }
  if (tbl && cl_ffi_thunk_used + 1 < tbl->mask + 1) {
    size_t mask = tbl->mask, idx = cl_mix_u64(a) & mask;
    while (tbl->addrs[idx] && tbl->addrs[idx] != a) idx = (idx + 1) & mask;
    if (!tbl->addrs[idx]) {
      __atomic_store_n(&tbl->addrs[idx], a, __ATOMIC_RELEASE);
      cl_ffi_thunk_used++;
    }
  }
  atomic_flag_clear_explicit(&cl_ffi_thunk_lock, memory_order_release);
}

int64_t CL_IsFFIThunk(uint64_t addr) {
  P(!addr, 0);
  const CLFfiThunkTable *tbl =
      atomic_load_explicit(&cl_ffi_thunk_table, memory_order_acquire);
  P(!tbl, 0);
  size_t mask = tbl->mask, idx = cl_mix_u64(addr) & mask;
  for (;;) {
    uint64_t v = __atomic_load_n(&tbl->addrs[idx], __ATOMIC_ACQUIRE);
    P(v == addr, 1);
    P(!v, 0);
    idx = (idx + 1) & mask;
  }
}

int64_t CL_FFI_Dispatch(void *fptr, int64_t nargs, int64_t *args) {
  (void)nargs;
  return fptr ? ((int64_t (*)(int64_t *))fptr)(args) : 0;
}
void *CL_Addr_FFIDispatch(void) { return (void *)&CL_FFI_Dispatch; }
void *CL_DoNothingAddr(void) {
#if AIWN_ARCH_E2K
  return (void *)air_e2k_guest_zero;
#else
  return (void *)&DoNothing;
#endif
}

#define CL_FFI_BODY_OFF 32

#if AIWN_ARCH_E2K
void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  void *exec = AiwnE2kStackThunk(heap, fptr, arity);
  CL_RegisterFFIThunk(exec);
  return exec;
}
#elif AIWN_ARCH_AARCH64
// AAPCS64 C-import thunk: packs x0..x7 into int64_t[], calls CL_FFI_Dispatch,
// dual-publishes x0 into d0, and keeps x29/x30 backchain for Caller().
static void cl_emit_movz_movk(uint32_t **q, unsigned reg, uint64_t v) {
  // Always emit MOVZ so MOVK never retains caller bits when imm16 == 0.
  *(*q)++ = 0xD2800000u | ((uint32_t)(v & 0xffff) << 5) | reg;
  for (unsigned hw = 1; hw < 4; hw++) {
    uint32_t imm = (uint32_t)((v >> (16 * hw)) & 0xffff);
    if (imm) *(*q)++ = 0xF2800000u | (imm << 5) | (hw << 21) | reg;
  }
}
void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  fptr = aiwn_publish_code_ptr(fptr);
  int n = (int)AIWN_CLAMP(arity, 0, 8);
  int frame = AIWN_MAX((8 * n + 15) & ~15, 16);
  size_t total = 128;
  void *exec = CL_CodeAlloc(heap, (int64_t)total);
  P(!exec, NULL);
#  if defined(__APPLE__)
  int old = SetWriteNP(0);
#  endif
  uint8_t *base = (uint8_t *)CL_CodeWritePtr(exec);
  memset(base, 0, total);
  uint32_t *q = (uint32_t *)(void *)base;
  *q++ = 0xA9BF7BFDu; // stp x29,x30,[sp,#-16]!
  *q++ = 0x910003FDu; // mov x29,sp
  *q++ = 0xD10003FFu | ((uint32_t)frame << 10); // sub sp,sp,#frame
  for (int i = 0; i < n; i++)
    *q++ = 0xF9000000u | ((uint32_t)i << 10) | (31u << 5) | (uint32_t)i;
  *q++ = 0x910003E2u; // mov x2,sp
  cl_emit_movz_movk(&q, 0, (uint64_t)(uintptr_t)fptr);
  *q++ = 0x52800000u | ((uint32_t)n << 5) | 1u; // w1 = nargs
  cl_emit_movz_movk(&q, 3, (uint64_t)(uintptr_t)&CL_FFI_Dispatch);
  *q++ = 0xD63F0060u; // blr x3
  *q++ = 0x9E670000u; // fmov d0,x0
  *q++ = 0x910003FFu | ((uint32_t)frame << 10); // add sp,sp,#frame
  *q++ = 0xA8C17BFDu; // ldp x29,x30,[sp],#16
  *q++ = 0xD65F03C0u; // ret
  while ((size_t)((uint8_t *)q - base) < total) *q++ = 0xD503201Fu;
  AIWN_CLEAR_CACHE(exec, (char *)exec + total);
#  if defined(__APPLE__)
  SetWriteNP(old);
#  endif
  static int a64_fault_trace = -1;
  if (aiwn_env_once_set(&a64_fault_trace, "AIWN_A64_FAULT"))
    fprintf(stderr, "AIWN_FFI_THUNK fptr=%p arity=%d at=%p\n", fptr, n, exec);
  CL_RegisterFFIThunk(exec);
  return exec;
}
#elif AIWN_ARCH_RISCV64
// RISC-V SysV C-import thunk: packs a0-a7 into int64_t[], calls CL_FFI_Dispatch,
// dual-publishes a0 into fa0, and keeps s0/ra backchain for Caller().
static void rv_movi64(uint32_t **q, unsigned rd, uint64_t v) {
  uint32_t lo2 = (uint32_t)v;
  uint32_t hi2 = (uint32_t)((v - (uint64_t)(int64_t)(int32_t)lo2) >> 32);
  uint32_t hi20lo = (lo2 + 0x800u) >> 12, hi20hi = (hi2 + 0x800u) >> 12;
  int32_t lo12lo = (int32_t)lo2 - ((int32_t)hi20lo << 12);
  int32_t lo12hi = (int32_t)hi2 - ((int32_t)hi20hi << 12);
  *(*q)++ = (hi20lo << 12) | (rd << 7) | 0x37;
  *(*q)++ = ((uint32_t)lo12lo << 20) | (rd << 15) | (rd << 7) | 0x13;
  *(*q)++ = (hi20hi << 12) | (6u << 7) | 0x37;
  *(*q)++ = ((uint32_t)lo12hi << 20) | (6u << 15) | (6u << 7) | 0x13;
  *(*q)++ = (32u << 20) | (1u << 12) | (6u << 15) | (6u << 7) | 0x13;
  *(*q)++ = (6u << 20) | (rd << 15) | (rd << 7) | 0x33;
}
void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  fptr = aiwn_publish_code_ptr(fptr);
  int n = (int)AIWN_CLAMP(arity, 0, 8);
  int frame = AIWN_MAX((8 * n + 15) & ~15, 16);
  size_t total = 192;
  void *exec = CL_CodeAlloc(heap, (int64_t)total);
  P(!exec, NULL);
  uint8_t *base = (uint8_t *)CL_CodeWritePtr(exec);
  memset(base, 0, total);
  uint32_t *q = (uint32_t *)(void *)base;
  *q++ = 0xff010113u; // addi sp,sp,-16
  *q++ = 0x00813023u; // sd s0,0(sp)
  *q++ = 0x00113423u; // sd ra,8(sp)
  *q++ = 0x00010413u; // mv s0,sp
  *q++ = 0x00010113u | ((uint32_t)(-frame) << 20);
  for (int i = 0; i < n; i++) {
    uint32_t off = (uint32_t)(8 * i);
    *q++ = ((off & 0xfe0u) << 20) | ((uint32_t)(10 + i) << 20) |
           (2u << 15) | (3u << 12) | ((off & 0x1fu) << 7) | 0x23;
  }
  rv_movi64(&q, 10, (uint64_t)(uintptr_t)fptr);
  *q++ = ((uint32_t)n << 20) | (11u << 7) | 0x13; // addi a1,zero,n
  *q++ = 0x00010613u; // mv a2,sp
  rv_movi64(&q, 5, (uint64_t)(uintptr_t)&CL_FFI_Dispatch);
  *q++ = 0x000280e7u; // jalr ra,0(t0)
  *q++ = (0x79u << 25) | (10u << 15) | (10u << 7) | 0x53; // fmv.d.x fa0,a0
  *q++ = 0x00010113u | ((uint32_t)frame << 20);
  *q++ = 0x00013403u; // ld s0,0(sp)
  *q++ = 0x00813083u; // ld ra,8(sp)
  *q++ = 0x01010113u; // addi sp,sp,16
  *q++ = 0x00008067u; // ret
  while ((uint8_t *)q - base < (ptrdiff_t)total) *q++ = 0x00000013u;
  AIWN_CLEAR_CACHE(exec, (char *)exec + total);
  CL_RegisterFFIThunk(exec);
  return exec;
}
#elif AIWN_ARCH_S390X
// Linux s390x ELF C-import thunk: packs r2..r6 + stack args into int64_t[],
// calls CL_FFI_Dispatch, dual-publishes r2 into f0, keeps r11/r15 backchain.
static void s390_put16(uint8_t **pp, uint16_t v) {
  (*pp)[0] = (uint8_t)(v >> 8);
  (*pp)[1] = (uint8_t)v;
  *pp += 2;
}
static void s390_put32(uint8_t **pp, uint32_t v) {
  (*pp)[0] = (uint8_t)(v >> 24);
  (*pp)[1] = (uint8_t)(v >> 16);
  (*pp)[2] = (uint8_t)(v >> 8);
  (*pp)[3] = (uint8_t)v;
  *pp += 4;
}
static void s390_rxy(uint8_t **pp, uint8_t op1, uint8_t op2, unsigned r1,
                     unsigned r3_or_x2, unsigned b2, int32_t disp20) {
  uint32_t d = (uint32_t)disp20 & 0xfffffu;
  uint8_t *p = *pp;
  p[0] = op1;
  p[1] = (uint8_t)((r1 << 4) | (r3_or_x2 & 0xfu));
  p[2] = (uint8_t)((b2 << 4) | ((d >> 8) & 0xfu));
  p[3] = (uint8_t)(d & 0xffu);
  p[4] = (uint8_t)((d >> 12) & 0xffu);
  p[5] = op2;
  *pp = p + 6;
}
static void s390_movi64(uint8_t **pp, unsigned reg, uint64_t v) {
  s390_put16(pp, (uint16_t)(0xc008u | (reg << 4))); /* iihf */
  s390_put32(pp, (uint32_t)(v >> 32));
  s390_put16(pp, (uint16_t)(0xc009u | (reg << 4))); /* iilf */
  s390_put32(pp, (uint32_t)v);
}
void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  fptr = aiwn_publish_code_ptr(fptr);
  int n = (int)AIWN_CLAMP(arity, 0, 12);
  int frame = 160 + ((8 * n + 15) & ~15);
  size_t total = 256;
  void *exec = CL_CodeAlloc(heap, (int64_t)total);
  P(!exec, NULL);
  uint8_t *base = (uint8_t *)CL_CodeWritePtr(exec), *p = base;
  memset(base, 0, total);
  s390_rxy(&p, 0xebu, 0x24u, 6, 15, 15, 48);      /* stmg r6,r15,48(r15) */
  s390_put32(&p, 0xb904000fu);                    /* lgr r0, r15 */
  s390_put16(&p, 0xa7fbu);
  s390_put16(&p, (uint16_t)(int16_t)(-frame));    /* aghi r15, -frame */
  s390_rxy(&p, 0xe3u, 0x24u, 0, 0, 15, 0);        /* stg r0, 0(r15) */
  s390_put32(&p, 0xb90400bfu);                    /* lgr r11, r15 */
  for (int i = 0; i < n && i < 5; i++)
    s390_rxy(&p, 0xe3u, 0x24u, (unsigned)(2 + i), 0, 15, 160 + 8 * i);
  for (int i = 5; i < n; i++) {
    s390_rxy(&p, 0xe3u, 0x04u, 1, 0, 15, frame + 160 + 8 * (i - 5));
    s390_rxy(&p, 0xe3u, 0x24u, 1, 0, 15, 160 + 8 * i);
  }
  s390_movi64(&p, 2, (uint64_t)(uintptr_t)fptr);
  s390_put16(&p, 0xa739u);
  s390_put16(&p, (uint16_t)n);                    /* lghi r3, n */
  s390_rxy(&p, 0xe3u, 0x71u, 4, 0, 15, 160);      /* lay r4, 160(r15) */
  s390_movi64(&p, 1, (uint64_t)(uintptr_t)&CL_FFI_Dispatch);
  s390_put16(&p, 0x0de1u);                        /* basr r14, r1 */
  s390_put32(&p, 0xb3c10002u);                    /* ldgr f0, r2 */
  s390_rxy(&p, 0xebu, 0x04u, 6, 15, 11, frame + 48);
  s390_put16(&p, 0x07feu);                        /* br r14 */
  AIWN_CLEAR_CACHE(exec, (char *)exec + total);
  CL_RegisterFFIThunk(exec);
  return exec;
}
#else
#  define CL_EMIT(pp, ...)                                                     \
    do {                                                                       \
      const uint8_t _b[] = {__VA_ARGS__};                                      \
      memcpy(*(pp), _b, sizeof _b);                                            \
      *(pp) += sizeof _b;                                                      \
    } while (0)
static void cl_emit32(uint8_t **pp, uint32_t v) { AIWN_STORE_AS(uint32_t, *pp, v); *pp += 4; }
static void cl_emit64(uint8_t **pp, uint64_t v) { AIWN_STORE_AS(uint64_t, *pp, v); *pp += 8; }

// x86-64 C-import thunk (two real rbp frames so Caller()/__CallerBP() walk
// the backchain; callers maintain rsp%16==8 at call sites).
void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  fptr = aiwn_publish_code_ptr(fptr);
  int n = (int)AIWN_CLAMP(arity, 0, 6);
#  if defined(_WIN32) || defined(WIN32)
  int nreg = n < 4 ? n : 4, nstack = n > 4 ? n - 4 : 0;
  int frame = (8 * n + 32 + 15) & ~15;
  size_t body_len = (size_t)(8 + 5 * nreg + 9 * nstack + 42);
#  else
  int frame = (8 * n + 15) & ~15;
  size_t body_len = (size_t)(11 + 5 * n + 42);
#  endif
  size_t total = (CL_FFI_BODY_OFF + body_len + 15) & ~(size_t)15;
  void *exec = CL_CodeAlloc(heap, (int64_t)total);
  if (!exec) return NULL;
  uint8_t *base = (uint8_t *)CL_CodeWritePtr(exec), *p = base;
  memset(base, 0x90, total);
  CL_EMIT(&p, 0x55, 0x48, 0x89, 0xe5); // push rbp; mov rbp,rsp
#  if defined(_WIN32) || defined(WIN32)
  CL_EMIT(&p, 0x48, 0x83, 0xec, 0x20, 0xe8); // sub rsp,32; call body
  cl_emit32(&p, (uint32_t)(CL_FFI_BODY_OFF - (int)((p - base) + 4)));
#  else
  CL_EMIT(&p, 0xe8);
  cl_emit32(&p, CL_FFI_BODY_OFF - 9); // call body
#  endif
  CL_EMIT(&p, 0x48, 0x89, 0xec, 0x5d, 0xc3); // mov rsp,rbp; pop rbp; ret

  p = base + CL_FFI_BODY_OFF;
  CL_EMIT(&p, 0x55, 0x48, 0x89, 0xe5); // push rbp; mov rbp,rsp
#  if defined(_WIN32) || defined(WIN32)
  CL_EMIT(&p, 0x48, 0x83, 0xec, (uint8_t)frame); // sub rsp,frame
  static const uint8_t argregs[4][4] = {
      {0x48, 0x89, 0x4c, 0x24}, {0x48, 0x89, 0x54, 0x24}, // rcx, rdx
      {0x4c, 0x89, 0x44, 0x24}, {0x4c, 0x89, 0x4c, 0x24}, // r8, r9
  };
  for (int i = 0; i < nreg; i++)
    CL_EMIT(&p, argregs[i][0], argregs[i][1], argregs[i][2], argregs[i][3],
            (uint8_t)(0x20 + 8 * i));
  for (int i = 4; i < n; i++) {
    uint8_t disp = (uint8_t)(0x20 + 8 * i);
    if (i == 4) CL_EMIT(&p, 0x4c, 0x8b, 0x55, 0x60, 0x4c, 0x89, 0x54, 0x24, disp);
    else        CL_EMIT(&p, 0x4c, 0x8b, 0x5d, 0x68, 0x4c, 0x89, 0x5c, 0x24, disp);
  }
  CL_EMIT(&p, 0x48, 0xb9); cl_emit64(&p, (uint64_t)(uintptr_t)fptr);
  CL_EMIT(&p, 0xba); cl_emit32(&p, (uint32_t)n);
  CL_EMIT(&p, 0x4c, 0x8d, 0x44, 0x24, 0x20); // lea r8,[rsp+0x20]
#  else
  CL_EMIT(&p, 0x48, 0x81, 0xec); cl_emit32(&p, (uint32_t)frame);
  static const uint8_t argregs[6][4] = {
      {0x48, 0x89, 0x7c, 0x24}, {0x48, 0x89, 0x74, 0x24}, // rdi, rsi
      {0x48, 0x89, 0x54, 0x24}, {0x48, 0x89, 0x4c, 0x24}, // rdx, rcx
      {0x4c, 0x89, 0x44, 0x24}, {0x4c, 0x89, 0x4c, 0x24}, // r8, r9
  };
  for (int i = 0; i < n; i++)
    CL_EMIT(&p, argregs[i][0], argregs[i][1], argregs[i][2], argregs[i][3],
            (uint8_t)(i * 8));
  CL_EMIT(&p, 0x48, 0xbf); cl_emit64(&p, (uint64_t)(uintptr_t)fptr);
  CL_EMIT(&p, 0xbe); cl_emit32(&p, (uint32_t)n);
  CL_EMIT(&p, 0x48, 0x8d, 0x54, 0x24, 0x00); // lea rdx,[rsp]
#  endif
  CL_EMIT(&p, 0x48, 0xb8); cl_emit64(&p, (uint64_t)(uintptr_t)&CL_FFI_Dispatch);
  CL_EMIT(&p, 0xff, 0xd0,                           // call rax
          0x66, 0x48, 0x0f, 0x6e, 0xc0,             // movq xmm0,rax
          0x48, 0x89, 0xec, 0x5d, 0xc3);            // mov rsp,rbp; pop rbp; ret
  if ((size_t)(p - base) > total) abort();
  CL_RegisterFFIThunk(exec);
  return exec;
}
#  undef CL_EMIT
#endif

#if AIWN_ARCH_X86_64 && !AIWN_ARCH_WASM
typedef struct { CHeapCtrl *heap; void *target; void *stub; } CLNearStubEnt;
static CLNearStubEnt cl_near_stub_cache[64];
static size_t cl_near_stub_cnt = 0;
static int cl_near_stub_lock = 0;

void CL_InvalidateNearJumpStubs(CHeapCtrl *heap) {
  PV(!heap);
  while (__atomic_test_and_set(&cl_near_stub_lock, __ATOMIC_ACQUIRE)) PAUSE;
  size_t out = 0;
  DO(cl_near_stub_cnt,
     if (cl_near_stub_cache[i].heap != heap)
       cl_near_stub_cache[out++] = cl_near_stub_cache[i]);
  cl_near_stub_cnt = out;
  __atomic_clear(&cl_near_stub_lock, __ATOMIC_RELEASE);
}

void *CL_MakeNearJumpStub(CHeapCtrl *heap, void *target) {
  /* Emit a 14-byte PLT-style `jmp qword ptr [rip+0]` stub for high targets
   * unreachable by 32-bit PC-relative calls from the low-2GiB code heap. */
  P(!target || !heap || (uintptr_t)target < 0x70000000ULL, target);
#  if !AIWN_ARCH_WASM && !AIWN_ARCH_E2K
  __atomic_store_n(&aiwn_tier_release_heap_hook, aiwn_tier_release_heap,
                   __ATOMIC_RELEASE);
#  endif
  while (__atomic_test_and_set(&cl_near_stub_lock, __ATOMIC_ACQUIRE)) PAUSE;
  for (size_t i = 0; i < cl_near_stub_cnt; i++) {
    if (cl_near_stub_cache[i].heap == heap &&
        cl_near_stub_cache[i].target == target) {
      void *found = cl_near_stub_cache[i].stub;
      __atomic_clear(&cl_near_stub_lock, __ATOMIC_RELEASE);
      return found;
    }
  }
  uint8_t *exec = (uint8_t *)CL_CodeAlloc(heap, 16);
  if (!exec) {
    __atomic_clear(&cl_near_stub_lock, __ATOMIC_RELEASE);
    return target;
  }
  uint8_t code[16] = {0xff, 0x25, 0, 0, 0, 0};
  AIWN_STORE_AS(uint64_t, code + 6, (uint64_t)(uintptr_t)target);
  code[14] = code[15] = 0xcc;
  /* WriteProtectMemCpy handles single-mapping W^X regimes (e.g. Haiku). */
  WriteProtectMemCpy((char *)exec, (char *)code, 16);
  AIWN_CLEAR_CACHE(exec, exec + 16);
  if (cl_near_stub_cnt < ARRAY_LEN(cl_near_stub_cache))
    cl_near_stub_cache[cl_near_stub_cnt++] = (CLNearStubEnt){heap, target, exec};
  __atomic_clear(&cl_near_stub_lock, __ATOMIC_RELEASE);
  return exec;
}
#else
void CL_InvalidateNearJumpStubs(CHeapCtrl *heap) { (void)heap; }
void *CL_MakeNearJumpStub(CHeapCtrl *heap, void *target) {
  (void)heap;
  return target;
}
#endif
