// Zero-copy IR view, function metadata, CCodeMisc, globals, and reloc names.
#ifdef __e2k__
#include "../e2kconfig.h"
#endif

// Only a directly observed entry qualifies. Never dereference a raw immediate
// or look up a body by name. AOT, by-reference imports, computed expressions
// and unresolved symbols must retain their ordinary relocation/call semantics.
int32_t CL_KnownCallsEnabled(void) {
  return aiwn_env_snapshot().cir_known_calls;
}

int32_t CL_IsKnownCallEntry(const CLFlatNode *nd, uintptr_t addr) {
  if (!addr || addr == UINTPTR_MAX ||
      addr == (uintptr_t)CL_DoNothingAddr()) return 0;
  if (nd->op == IC_I64)
    return nd->length == 0x4B43414C && nd->integer == addr;
  if (nd->op == IC_GLOBAL && CL_NODE_MISC(nd)) {
    CHashGlblVar *g=(CHashGlblVar *)CL_NODE_MISC(nd);
    return CL_GlobalKind(g)==1 && !(((CHash *)g)->type & HTF_IMPORT) &&
           !(CL_GlobalFunFlags(g) & (CLSF_CIMPORT|CLSF_FUNPTR)) &&
           (uintptr_t)CL_GlobalPtr(g)==addr;
  }
  return 0;
}

// Assign no registers here. Both backends consume the same declaration identity
// and declared type. FRAME remains a correct fallback for old consumers.
// Keep the prototype bounded and fail closed for frame observation / aliases.
static void finish_typed_locals(CCmpCtrl *cc, CIRArray *a) {
  const AiwnEnv env = aiwn_env_snapshot();
  const int trace = env.cir_typed_trace;
  if (!env.cir_typed_locals || !CL_BackendOwnsOptimizations(!!(cc->flags&CCF_AOT_COMPILE)) ||
      a->n_order > 4096) return;
  int any = 0, nbp = 0, max_off = 0;
  int32_t bp_idx[512];
  unsigned char bad[128] = {0};
  int ends[128] = {0}, types[128] = {0};
  for (int e=1; e<a->n_order; ++e) {
    int32_t idx = a->order[e];
    CIRNode *n = CIR_AT(a, idx);
    int32_t op = n->op;
    if (op==IC_RAW_BYTES || op==IC_LOCK ||
        op==IC_SUB_CALL || op==IC_SUB_RET ||
        op==IC_SUB_PROLOG || op==IC_GET_VARGS_PTR ||
        (n->flags&ICF_LOCK_EXPR)) return;
    if (op==IC_ADDR_OF) {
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
        } else return;
      } else {
        return;
      }
    } else if (op==IC_TYPECAST) {
      CIRNode *prev = e > 1 ? CIR_AT(a, a->order[e - 1]) : NULL;
      if (prev && prev->op == IC_BASE_PTR &&
          prev->local_id < 0 && prev->local_id >= -2047)
        bad[(-prev->local_id) >> 4] = 1;
    } else if (op==IC_BASE_PTR) {
      if (n->local_id < 0) any = 1;
      int64_t off = n->integer;
      if (off > max_off && off <= 4096) max_off = (int)off;
      if (nbp < 512) bp_idx[nbp++] = idx;
      else nbp = 513; // overflow sentinel: fall back to full scan
    }
  }
  if (!any) return;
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
    int64_t off=n->integer;
    int tag=n->local_id < 0 && n->local_id >= -2047 ? -n->local_id : 0;
    int id=tag>>4, raw=tag&15;
    if (!id && off<=0) continue; // caller arguments cannot overlap private slots
    if(off<=0 || off>4096) return;
    if(id) {
      if(raw!=n->raw || raw<RT_I64i || raw>RT_F64 ||
         off<8 || (ends[id] && (ends[id]!=off || types[id]!=raw))) bad[id]=1;
      ends[id]=off; types[id]=raw;
    }
    int w=8; // conservatively treat unknown views as eight bytes
    if (n->raw==RT_I8i || n->raw==RT_U8i) w=1;
    if (n->raw==RT_I16i || n->raw==RT_U16i) w=2;
    if (n->raw==RT_I32i || n->raw==RT_U32i) w=4;
    for(int k=0;k<w && off-k>0;++k) {
      int old=bytes[off-k], owner=id?id:255;
      if(old && old!=owner) {
        if(id) bad[id]=1;
        if(old<128) bad[old]=1;
        bytes[off-k]=255;
      } else bytes[off-k]=owner;
    }
  }
  int uses=0;
  for (int i = 0; i < count; ++i) {
    CIRNode *n = CIR_AT(a, use_compact ? bp_idx[i] : a->order[i + 1]);
    if(n->op==IC_BASE_PTR && n->local_id<0 && n->local_id>=-2047) {
      int id=(-n->local_id)>>4;
      if(id && !bad[id]) {n->local_id=0x544c0000|id; ++uses;}
    }
  }
  if(trace && uses) fprintf(stderr,"typed-cir: %s %d uses\n",CL_CurFuncName(cc),uses);
}

// ---- zero-copy IR view ------------------------------------------------------
// No snapshot, no translation, no second graph: hand the backend the borrowed
// CIRArray's chunk table and execution-order list.  CL_IrNode()/CL_IrLink()
// in aiwn_backend.h resolve nodes in place; the arena stays owned by HolyC (or by
// the C code context) for the whole compile.  There is no per-thread scratch
// buffer and no generation map to clear, so the cost is independent of the
// arena's lifetime size (it reaches ~500k slots over a bootstrap).
CLIrArray CL_IrArrayBuild(CCmpCtrl *cc) {
  CIRArray *a = cc->code_ctrl->ir;
  if (!a || !a->chunk || !a->order)
    return (CLIrArray){NULL, NULL, 0, 0}; // let the backend report it loudly
  finish_typed_locals(cc, a);
  return (CLIrArray){(const CLFlatNode *const *)a->chunk, a->order, a->n,
                     a->n_order};
}

static int64_t CountProArgs(CCmpCtrl *cc) {
  CIRArray *a = cc->code_ctrl->ir;
  int64_t n = 0;
  if (!a)
    return 0;
  // Only nodes in the active code context's execution order are arguments;
  // HolyC shares one arena across nested compiles, so stale arena slots must
  // not be counted.
  for (int32_t e = 1; e < a->n_order; e++) {
    CIRNode *nd = CIR_AT(a, a->order[e]);
    if (nd->op == __IC_ARG || nd->op == IC_GET_VARGS_PTR)
      n++;
  }
  return n;
}
#include "hc_ir_mirror.h"
void CL_GetFuncInfo(CCmpCtrl *cc, CLFuncInfo *out) {
  memset(out, 0, sizeof *out);
  out->has_cur_fun = !!cc->cur_fun;
  out->strings_on_heap = !!(cc->flags & CCF_STRINGS_ON_HEAP);
  out->is_aot = !!(cc->flags & CCF_AOT_COMPILE);
  if (cc->cur_fun) {
    out->frame_size = cc->cur_fun->base.sz;
    out->param_count = cc->cur_fun->argc;
    out->is_vargs = !!(cc->cur_fun->base.flags & CLSF_VARGS);
    out->has_explicit_reg = !!(cc->cur_fun->base.flags & CLSF_EXPLICIT_REG);
    out->has_frame_addr_taken = 1;
  } else {
    const HcCHashFun *hfun =
        (const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
    if (hfun) {
      out->has_explicit_reg = !!(hfun->base.flags & HC_CF_EXPLICIT_REG);
      out->has_frame_addr_taken = !!(hfun->base.flags & HC_CF_FRAME_ADDR_TAKEN);
    } else {
      out->has_frame_addr_taken = 1;
    }
    CIRArray *a = cc->code_ctrl->ir;
    out->frame_size = 0;
    if (a) {
      // One pass gathers frame size, argument count and vargs presence.
      for (int32_t e = 1; e < a->n_order; e++) {
        CIRNode *nd = CIR_AT(a, a->order[e]);
        if (nd->op == __IC_SET_FRAME_SIZE && out->frame_size == 0)
          out->frame_size = nd->integer;
        if (nd->op == __IC_ARG || nd->op == IC_GET_VARGS_PTR)
          out->param_count++;
        if (nd->op == IC_GET_VARGS_PTR)
          out->is_vargs = 1;
      }
    }
  }
}

// An incoming argument's virtual slot is defined by the backend's ABI ARG,
// never by an IR guess at a machine register. The proven mask is per-compile;
// no frame offsets or declaration tags are rewritten by this check.
static int value_arg_width(int raw) {
  switch (raw) {
  case RT_I8i: case RT_U8i: return 1;
  case RT_I16i: case RT_U16i: return 2;
  case RT_I32i: case RT_U32i: return 4;
  default: return 8;
  }
}

static _Atomic uint64_t aiwn_census_params_total, aiwn_census_params_direct;
static _Atomic uint64_t aiwn_census_rej_barrier, aiwn_census_rej_addr, aiwn_census_rej_cast;
static void aiwn_dump_mem_origin_census(void) {
  fprintf(stderr,
          "AIWN_MEM_ORIGIN_CENSUS params=%llu direct=%llu rej_addr=%llu rej_cast=%llu rej_barrier=%llu\n",
          (unsigned long long)atomic_load_explicit(&aiwn_census_params_total, memory_order_acquire),
          (unsigned long long)atomic_load_explicit(&aiwn_census_params_direct, memory_order_acquire),
          (unsigned long long)atomic_load_explicit(&aiwn_census_rej_addr, memory_order_acquire),
          (unsigned long long)atomic_load_explicit(&aiwn_census_rej_cast, memory_order_acquire),
          (unsigned long long)atomic_load_explicit(&aiwn_census_rej_barrier, memory_order_acquire));
}

uint64_t CL_PrepareValueArgs(CCmpCtrl *cc, const CLFuncInfo *info) {
  const AiwnEnv env = aiwn_env_snapshot();
  const int trace = env.cir_value_args_trace;
  if (!env.cir_value_args || info->is_vargs || info->param_count <= 0 ||
      info->param_count > CIR_VALUE_ARG_LIMIT ||
      !CL_BackendOwnsOptimizations(info->is_aot))
    return 0;

  CIRArray *a = cc->code_ctrl->ir;
  if (!a || a->n_order > 4096) return 0;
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
          .raw = (m->member_class->ptr_star_cnt || m->fun_ptr) ? RT_PTR : m->member_class->raw_type,
          .tag = (int32_t)m->opt_idx, .has_frame = m->reg == REG_NONE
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
            .has_frame = prev->op == IC_BASE_PTR, .prologue_dest = prev
        };
      }
      prev = n;
    }
  }
  if (i != count) return 0;

  uint64_t ok = 0;
  for (i = 0; i < count; ++i) {
    const struct ArgHome *h = &home[i];
    if (!h->has_frame) continue;
    if (h->end < -4096 || h->end > 4096) return 0;
    const int decl_raw = -(int64_t)h->tag & 15;
    if (h->raw >= RT_I64i && h->raw <= RT_F64 &&
        decl_raw >= RT_I64i && decl_raw <= RT_F64 &&
        CIR_ValueArgIndex(h->tag) == i &&
        (h->prologue_dest || h->raw == decl_raw))
      ok |= UINT64_C(1) << i;
  }
  if (!ok) return 0;
  // The C bootstrap holds its prologue homes in the member list rather
  // than the CIR, so also check those accesses, even for an unused arg.
  for (i = 0; cc->cur_fun && i < count; ++i) {
    if (!home[i].has_frame) continue;
    for (uint64_t r = ok & ~(UINT64_C(1) << i); r; r &= r - 1) {
      int id = __builtin_ctzll(r);
      if (home[i].end - value_arg_width(home[i].raw) < home[id].end &&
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
    atomic_fetch_add_explicit(&aiwn_census_params_total, (uint64_t)count, memory_order_acq_rel);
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
        atomic_fetch_add_explicit(&aiwn_census_rej_barrier, (uint64_t)__builtin_popcountll(ok), memory_order_acq_rel);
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
          int pw = value_arg_width(prev->raw);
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
        atomic_fetch_add_explicit(&aiwn_census_rej_addr, (uint64_t)__builtin_popcountll(ok), memory_order_acq_rel);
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
    const int width = value_arg_width(n->raw);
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
    atomic_fetch_add_explicit(&aiwn_census_params_direct, (uint64_t)__builtin_popcountll(ok), memory_order_acq_rel);
  if (trace && ok) {
    const char *name = cc->cur_fun ? CL_CurFuncName(cc) : CL_AotFunName(cc);
    fprintf(stderr, "value-cir: %s %016llx\n", name && *name ? name : "<jit>",
            (unsigned long long)ok);
  }
  return ok;
}

static CMemberLst *MemberAt(CCmpCtrl *cc, int64_t i) {
  CMemberLst *m = cc->cur_fun->base.members_lst;
  while (m && i-- > 0)
    m = m->next;
  return m;
}
int64_t CL_FunMemberCount(CCmpCtrl *cc) {
  return cc->cur_fun ? cc->cur_fun->base.member_cnt : 0;
}
int32_t CL_FunMemberSlot(CCmpCtrl *cc, int64_t i, int64_t *out) {
  CMemberLst *m = MemberAt(cc, i);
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
  CMemberLst *m = MemberAt(cc, i);
  return m ? m->member_class->raw_type : RT_U0;
}
int32_t CL_FunMemberParams(CCmpCtrl *cc, unsigned argc, int *raw_out,
                           int *kind_out, int64_t *off_out) {
  if (!cc->cur_fun) return 0;
  CHashFun *fun = cc->cur_fun;
  if (fun->param_slots_ready && argc <= 16) {
    for (unsigned i = 0; i < argc; i++) {
      if (raw_out) raw_out[i] = fun->param_slots[i].raw;
      if (kind_out) kind_out[i] = fun->param_slots[i].kind;
      if (off_out) off_out[i] = fun->param_slots[i].off;
    }
    return 1;
  }
  CMemberLst *m = fun->base.members_lst;
  for (unsigned i = 0; i < argc; i++) {
    if (!m) {
      if (raw_out) raw_out[i] = RT_U0;
      if (kind_out) kind_out[i] = -1;
      if (off_out) off_out[i] = 0;
      continue;
    }
    int raw = m->member_class ? (int)m->member_class->raw_type : RT_U0;
    if (raw_out) raw_out[i] = raw;
    if (m->reg >= 0) {
      if (kind_out) kind_out[i] = (raw == RT_F64) ? 2 : 1;
      if (off_out) off_out[i] = m->reg;
    } else {
      if (kind_out) kind_out[i] = 0;
      if (off_out) off_out[i] = m->off;
    }
    m = m->next;
  }
  return 1;
}
const char *CL_CurFuncName(CCmpCtrl *cc) {
  if (!cc->cur_fun || !cc->cur_fun->base.base.str)
    return "";
  return cc->cur_fun->base.base.str;
}

int64_t CL_ProArgCount(CCmpCtrl *cc) {
  return CountProArgs(cc);
}

uint32_t CL_ProArgIndex(CCmpCtrl *cc, int64_t i) {
  CIRArray *a = cc->code_ctrl->ir;
  int64_t n = CountProArgs(cc), k = 0;
  if (i < 0 || i >= n || !a)
    return CL_NODE_NONE;
  // order[] is execution order; its slot index is the backend's node handle.
  // The i-th __IC_ARG node in that order is the i-th incoming argument.
  for (int32_t e = 1; e < a->n_order; e++) {
    CIRNode *nd = CIR_AT(a, a->order[e]);
    if (nd->op == __IC_ARG || nd->op == IC_GET_VARGS_PTR) {
      if (k++ == i)
        return (uint32_t)e;
    }
  }
  return CL_NODE_NONE;
}

int64_t CL_MiscLo(CCodeMisc *m) {
  return m->lo;
}
int64_t CL_MiscHi(CCodeMisc *m) {
  return m->hi;
}
int64_t CL_MiscInteger(CCodeMisc *m) {
  return m->integer;
}
int64_t CL_MiscStrLen(CCodeMisc *m) {
  return m->str_len;
}
char *CL_MiscStr(CCodeMisc *m) {
  return m->str;
}
CCodeMisc *CL_MiscDft(CCodeMisc *m) {
  return m->dft_lab;
}
/* Negative count denotes a legacy dense table (e.g. assembler clients).
 * New parsers store sorted intervals, including a zero-count default-only switch. */
int64_t CL_MiscRangeCount(CCodeMisc *m) {
  if (!m || !(m->flags & CMF_SWITCH_RANGES) || !m->jmp_tab) return -1;
  return ((const CSwitchRangeTable *)(const void *)m->jmp_tab)->count;
}
CCodeMisc *CL_MiscRangeAt(CCodeMisc *m, int64_t i, int64_t *lo, int64_t *hi) {
  if (i < 0 || i >= CL_MiscRangeCount(m)) return NULL;
  const CSwitchRangeTable *t = (const void *)m->jmp_tab;
  *lo = t->ranges[i].lo;
  *hi = t->ranges[i].hi;
  return (CCodeMisc *)(uintptr_t)t->ranges[i].label;
}
int64_t CL_MiscJmpCount(CCodeMisc *m) {
  if (!m || !m->jmp_tab || (m->flags & CMF_SWITCH_RANGES))
    return 0;
  return m->hi - m->lo + 1;
}
CCodeMisc *CL_MiscJmpAt(CCodeMisc *m, int64_t i) {
  if (!m || !m->jmp_tab || (m->flags & CMF_SWITCH_RANGES))
    return NULL;
  return (CCodeMisc *)(uintptr_t)m->jmp_tab[i];
}
void CL_MiscStealStr(CCodeMisc *m) {
  /* Mark ownership transferred to JIT code without clearing m->str so that
   * deduplicated IC_STR nodes sharing the same CCodeMisc still read the same
   * heap string address during lowering. CodeCtrlDel honors CMF_STR_STOLEN. */
  if (m)
    m->flags |= CMF_STR_STOLEN;
}
int32_t CL_GlobalKind(CHashGlblVar *g) {
  if (!g)
    return 0;
  if (g->base.type & HTT_FUN)
    return 1;
  if (g->base.type & HTT_GLBL_VAR)
    return 2;
  return 0;
}
void *CL_GlobalPtr(CHashGlblVar *g) {
  if (g->base.type & HTT_FUN) {
    void *f = ((CHashFun *)g)->fun_ptr;
    if (!f || f == (void *)&DoNothing || f == INVALID_PTR)
      return NULL;
    return f;
  }
  return g->data_addr;
}
void *CL_GlobalOrigPtr(CHashGlblVar *g) {
  if (g->base.type & HTT_FUN)
    return ((CHashFun *)g)->orig_fun_ptr;
  return NULL;
}
int32_t CL_GlobalRawType(CHashGlblVar *g) {
  if (g->base.type & HTT_FUN)
    return RT_FUNC;
  return g->var_class ? g->var_class->raw_type : RT_UNDEF;
}
int32_t CL_GlobalIsScalar(CHashGlblVar *g) {
  if (!g || (g->base.type & HTT_FUN) || !g->var_class)
    return 0;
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
  CMemberLst *m;
  if (!(g->base.type & HTT_FUN))
    return RT_UNDEF;
  m = ((CHashFun *)g)->base.members_lst;
  while (m && i-- > 0)
    m = m->next;
  return m && m->member_class ? m->member_class->raw_type : RT_U0;
}
int32_t CL_GlobalFunArgIsF64(CHashGlblVar *g, int64_t i) {
  if (!(g->base.type & HTT_FUN) || i < 0)
    return 0;
  if (i < 64)
    return (((CHashFun *)g)->f64_arg_mask & (UINT64_C(1) << i)) != 0;
  return CL_GlobalFunArgRaw(g, i) == RT_F64;
}
int32_t CL_GlobalFunRetRaw(CHashGlblVar *g) {
  if (!(g->base.type & HTT_FUN))
    return RT_UNDEF;
  CHashClass *rc = ((CHashFun *)g)->return_class;
  return rc ? rc->raw_type : RT_U0;
}
const char *CL_GlobalName(CHashGlblVar *g) {
  if (!g)
    return "";
  if (g->base.type & HTT_FUN)
    return ((CHashFun *)g)->base.base.str;
  return g->base.str;
}

CCodeMisc *CL_RelocMiscForName(CCmpCtrl *cc, const char *name) {
  return AddRelocMisc(cc, (char *)name);
}
CCodeMisc *CL_GlobalRelocMisc(CCmpCtrl *cc, CHashGlblVar *g) {
  return AddRelocMisc(cc, (char *)CL_GlobalName(g));
}
const char *CL_RelocName(CCodeMisc *m) {
  return m && m->str ? m->str : "";
}
void *CL_RelocJitTarget(CCodeMisc *m) {
  // .STATIC_N is scoped to the creating compile/module. Its generated load
  // must use the slot the frontend patches, even if the loaded HCRT has a
  // globally visible symbol with the same spelling.
  if (!m || (m->flags & CMF_STATIC) || !m->str || !*m->str)
    return NULL;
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
const char *CL_MemBuiltinName(uint64_t addr) {
  static const char *const names[] = {"MemCpy", "MemMove", "MemSet", "MemCmp"};
  if (!addr)
    return NULL;
  for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
    void *p = CL_SymValByName(names[i]);
    if (p && (uint64_t)(uintptr_t)p == addr)
      return names[i];
  }
  return NULL;
}

static const char *cl_scalar_builtin_name(uint64_t addr) {
  static const char *const names[] = {
      "Floor", "Ceil", "Trunc", "Abs", "Sqrt", "Sqr", "Bsf", "Bsr", "BCnt",
      "Clamp"};
  if (!addr)
    return NULL;
  for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
    void *p = CL_SymValByName(names[i]);
    if (p && (uint64_t)(uintptr_t)p == addr)
      return names[i];
  }
  return NULL;
}

static int cl_is_mem_name(const char *nm) {
  return nm && (!strcmp(nm, "MemCpy") || !strcmp(nm, "MemMove") ||
                !strcmp(nm, "MemSet") || !strcmp(nm, "MemCmp"));
}

int CL_ClassifyBuiltinCall(const CLIrArray *ir, uint32_t call_node,
                           const char *cname, int is_cimport, int is_aot,
                           int nargs, const uint32_t *arg_origins,
                           CLBuiltinInfo *out) {
  out->kind = CL_BI_NONE;
  out->cmp_bool_only = 0;
  out->const_size = -1;
  out->const_byte = -1;
  if (!ir || !ir->chunks || !ir->order || call_node >= (uint32_t)ir->n_order)
    return 0;

  const CLFlatNode *call_nd = CL_IrNode(ir, call_node);
  uint32_t fidx = CL_IrLink(ir, call_nd->callee);
  const CLFlatNode *fnode =
      (fidx != CL_NODE_NONE && fidx < (uint32_t)ir->n_order)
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
    if (!strcmp(name, "MemCmp"))
      out->kind = CL_BI_MEMCMP;
    else if (!strcmp(name, "MemSet"))
      out->kind = CL_BI_MEMSET;
    else
      out->kind = CL_BI_MEMCPY;

    if (arg_origins && arg_origins[2] != CL_NODE_NONE &&
        arg_origins[2] < (uint32_t)ir->n_order) {
      const CLFlatNode *sn = CL_IrNode(ir, arg_origins[2]);
      if (sn->op == IC_I64 && sn->integer >= 0)
        out->const_size = sn->integer;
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
        if (op2 == IC_EQ_EQ || op2 == IC_NE)
          out->cmp_bool_only = 1;
      }
    }
    return 1;
  }

  if (nargs != 1 && nargs != 3)
    return 0;
  if (!name && !is_aot && fnode && fnode->op == IC_I64)
    name = cl_scalar_builtin_name((uint64_t)fnode->integer);
  if (!name)
    return 0;

  if (nargs == 1) {
    if (!strcmp(name, "Floor")) out->kind = CL_BI_FLOOR;
    else if (!strcmp(name, "Ceil")) out->kind = CL_BI_CEIL;
    else if (!strcmp(name, "Trunc")) out->kind = CL_BI_TRUNC;
    else if (!strcmp(name, "Abs")) out->kind = CL_BI_ABS;
    else if (!strcmp(name, "Sqrt")) out->kind = CL_BI_SQRT;
    else if (!strcmp(name, "Sqr")) out->kind = CL_BI_SQR;
    else if (!strcmp(name, "Bsf")) out->kind = CL_BI_BSF;
    else if (!strcmp(name, "Bsr")) out->kind = CL_BI_BSR;
    else if (!strcmp(name, "BCnt")) out->kind = CL_BI_BCNT;
  } else if (nargs == 3 && !strcmp(name, "Clamp")) {
    out->kind = CL_BI_CLAMP;
  }
  return out->kind != CL_BI_NONE;
}
