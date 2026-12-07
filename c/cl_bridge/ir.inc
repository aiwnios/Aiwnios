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

/* ---- Shared builtin/intrinsic classifier (MIR + Cranelift) -------------- */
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
  int resolved_mem = is_cimport && cl_is_mem_name(name);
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
