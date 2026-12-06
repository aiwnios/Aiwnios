// Zero-copy IR view, function metadata, CCodeMisc, globals, and reloc names.

// ---- zero-copy IR view ------------------------------------------------------
// No snapshot, no translation, no second graph: hand the backend the borrowed
// CIRArray's chunk table and execution-order list.  CL_IrNode()/CL_IrLink()
// in cl_bridge.h resolve nodes in place; the arena stays owned by HolyC (or by
// the C code context) for the whole compile.  There is no per-thread scratch
// buffer and no generation map to clear, so the cost is independent of the
// arena's lifetime size (it reaches ~500k slots over a bootstrap).
CLIrArray CL_IrArrayBuild(CCmpCtrl *cc) {
  CIRArray *a = cc->code_ctrl->ir;
  if (!a || !a->chunk || !a->order)
    return (CLIrArray){NULL, NULL, 0, 0}; // let the backend report it loudly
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
void CL_GetFuncInfo(CCmpCtrl *cc, CLFuncInfo *out) {
  memset(out, 0, sizeof *out);
  out->has_cur_fun = !!cc->cur_fun;
  out->strings_on_heap = !!(cc->flags & CCF_STRINGS_ON_HEAP);
  out->is_aot = !!(cc->flags & CCF_AOT_COMPILE);
  if (cc->cur_fun) {
    out->frame_size = cc->cur_fun->base.sz;
    out->param_count = cc->cur_fun->argc;
    out->is_vargs = !!(cc->cur_fun->base.flags & CLSF_VARGS);
  } else {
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
int64_t CL_MiscJmpCount(CCodeMisc *m) {
  if (!m || !m->jmp_tab)
    return 0;
  return m->hi - m->lo + 1;
}
CCodeMisc *CL_MiscJmpAt(CCodeMisc *m, int64_t i) {
  if (!m || !m->jmp_tab)
    return NULL;
  return m->jmp_tab[i];
}
void CL_MiscStealStr(CCodeMisc *m) {
  m->str = NULL;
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
