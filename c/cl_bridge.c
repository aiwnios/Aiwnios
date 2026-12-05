// C <-> Rust bridge for the Cranelift backend. See cl_bridge.h.
#include "cl_bridge.h"
#include "aiwn_code_ptr.h"
#include "aiwn_hash.h"
#include "aiwn_lexparser.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include "aiwn_arch.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CL_IS_SET(p) ((p) && (void *)(p) != INVALID_PTR)
extern int64_t DoNothing();

// The C and Rust PODs must stay byte-identical: CL_AsmRelocAt copies between
// them field-by-field, but the backend relies on the sizes being equal.
_Static_assert(sizeof(CAsmReloc) == sizeof(AsmRelocOut),
               "CAsmReloc size changed");
_Static_assert(__builtin_offsetof(CAsmReloc, addend) ==
                   __builtin_offsetof(AsmRelocOut, addend),
               "CAsmReloc addend offset changed");
_Static_assert(__builtin_offsetof(CAsmReloc, name) ==
                   __builtin_offsetof(AsmRelocOut, name),
               "CAsmReloc name offset changed");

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
int32_t CL_FunArityByName(const char *name) {
  CHash *h = HashFind((char *)name, Fs->hash_table, HTT_FUN, 1);
  if (!h)
    return -1;
  return (int32_t)((CHashFun *)h)->argc;
}
//
// Resolve a symbol to its current value (fun_ptr/data_addr) for the JIT
// backend, mirroring what the stock x86 backend did for DEFINED symbols
// (emit the absolute address; only undefined symbols get reloc slots).
// Returns NULL when the symbol is unknown or still undefined (EXTERN).
//
void *CL_SymValByName(const char *name) {
  CHash *h;
  if (!name)
    return NULL;
  // Mirror the module loader's lookup: naked C imports (PrsAddSymbolNaked)
  // only create an HTT_EXPORT_SYS_SYM entry, so that mask must be included.
  h = HashFind((char *)name, Fs->hash_table,
               HTT_FUN | HTT_GLBL_VAR | HTT_EXPORT_SYS_SYM, 1);
  if (!h)
    return NULL;
  if (h->type & HTT_FUN) {
    CHashFun *fun = (CHashFun *)h;
    if (!fun->fun_ptr || fun->fun_ptr == &DoNothing ||
        fun->fun_ptr == INVALID_PTR)
      return NULL;
    return fun->fun_ptr;
  }
  if (h->type & HTT_GLBL_VAR) {
    CHashGlblVar *glbl = (CHashGlblVar *)h;
    if (!glbl->data_addr)
      return NULL;
    return glbl->data_addr;
  }
  if (h->type & HTT_EXPORT_SYS_SYM) {
    CHashExport *exp = (CHashExport *)h;
    if (!exp->val || (void *)exp->val == &DoNothing ||
        (void *)exp->val == INVALID_PTR)
      return NULL;
    return exp->val;
  }
  return NULL;
}
// ---- inline-asm relocation accessors ---------------------------------------
// Rust never reads C's CAsmReloc layout directly: it copies each record into
// the cbindgen-generated AsmRelocOut POD through this accessor.
int32_t CL_AsmRelocCount(void *relocs) {
  CAsmRelocArray *a = (CAsmRelocArray *)relocs;
  return a ? a->n : 0;
}

void CL_AsmRelocAt(void *relocs, int32_t i, AsmRelocOut *out) {
  CAsmRelocArray *a = (CAsmRelocArray *)relocs;
  if (!a || i < 0 || i >= a->n || !out)
    return;
  out->off = a->v[i].off;
  out->width = a->v[i].width;
  out->kind = a->v[i].kind;
  out->flags = a->v[i].flags;
  out->pad = a->v[i].pad;
  out->addend = a->v[i].addend;
  memcpy(out->name, a->v[i].name, AIWN_ASM_RELOC_NAME_MAX);
}

// Publish a label defined inside an inline-asm blob as a resolved export so
// later code (and the AOT writer, once it consumes these records) can find it.
void CL_AsmAddExport(const char *name, uint64_t val, int32_t is_export) {
  CHashExport *e;
  if (!name || !*name)
    return;
  if (HashFind((char *)name, Fs->hash_table, HTT_EXPORT_SYS_SYM, 1))
    return;
  e = calloc(1, sizeof *e);
  e->base.str = strdup(name);
  e->base.type = HTT_EXPORT_SYS_SYM | (uint32_t)is_export;
  e->val = (char *)val;
  HashAdd(&e->base, Fs->hash_table);
}

// AOT asm relocation side-table. Rust leaves AOT symbol patch sites zeroed and
// records (site exec addr, name, IET type) here; the HolyC AOT writer drains it
// into CAOTImportExport entries. Scalar-only API keeps the struct boundary.
typedef struct CL_AotAsmReloc {
  struct CL_AotAsmReloc *next;
  void *site;
  char *name;
  int64_t offset;
  int64_t type;
  int64_t width;
} CL_AotAsmReloc;
static _Thread_local CL_AotAsmReloc *aot_ar_head, *aot_ar_tail;
static _Thread_local int64_t aot_ar_count;
static _Thread_local CL_AotAsmReloc *aot_ar_cursor;
static _Thread_local int64_t aot_ar_next_idx;
// AIWN: enclosing-function name of an AOT statement compile.  The HolyC code
// generator sets it through CL_AotSetFunName (bound as a C symbol in main.c);
// the Rust inliner uses it as the stable identity of a candidate body.
const char *CL_AotFunName(CCmpCtrl *cc) {
  if (!cc || !cc->backend_user_data0)
    return NULL;
  return (const char *)(uintptr_t)cc->backend_user_data0;
}

void CL_AotAsmRelocClear(void) {
  CL_AotAsmReloc *p = aot_ar_head, *n;
  while (p) {
    n = p->next;
    free(p->name);
    free(p);
    p = n;
  }
  aot_ar_head = aot_ar_tail = NULL;
  aot_ar_count = 0;
  aot_ar_cursor = NULL;
  aot_ar_next_idx = 0;
}
void CL_AotAsmRelocAdd(void *site, const char *name, int64_t offset,
                       int64_t type, int64_t width) {
  if (!name || !*name)
    return;
  CL_AotAsmReloc *p = calloc(1, sizeof *p);
  if (!p)
    return;
  p->site = site;
  p->name = strdup(name);
  p->offset = offset;
  p->type = type;
  p->width = width;
  if (aot_ar_tail)
    aot_ar_tail->next = p;
  else
    aot_ar_head = p;
  aot_ar_tail = p;
  aot_ar_count++;
  aot_ar_cursor = NULL;
}
int64_t CL_AotAsmRelocCount(void) {
  return aot_ar_count;
}
void CL_AotAsmRelocAt(int64_t i, void **site, char **name, int64_t *offset,
                      int64_t *type) {
  CL_AotAsmReloc *p;
  // The HolyC drain walks 0,1,2,...; keep a cursor so the whole drain is
  // O(N) instead of re-walking the list from the head for every element.
  if (aot_ar_cursor && i == aot_ar_next_idx)
    p = aot_ar_cursor;
  else {
    p = aot_ar_head;
    for (int64_t k = 0; p && k < i; k++)
      p = p->next;
  }
  aot_ar_cursor = p ? p->next : NULL;
  aot_ar_next_idx = i + 1;
  if (!p)
    return;
  if (site)
    *site = p->site;
  if (name)
    *name = p->name;
  if (offset)
    *offset = p->offset;
  if (type)
    *type = p->type;
}

int32_t CL_FunVargsByName(const char *name) {
  CHash *h = HashFind((char *)name, Fs->hash_table, HTT_FUN, 1);
  if (!h)
    return 0;
  return !!(((CHashFun *)h)->base.flags & CLSF_VARGS);
}
// AIWN: declared parameter/return raw types by stable symbol name.  The
// backend needs the *declared* signature (not the raw type of an individual
// expression) to type F64 arguments/returns as F64, which is what puts them
// in XMM registers under the host ABI.  AOT statement compiles have no
// CCmpCtrl::cur_fun, so the same name-based lookup serves both worlds.
static CHashFun *FunByName(const char *name) {
  if (!name || !*name || !Fs || !Fs->hash_table)
    return NULL;
  CHash *h = HashFind((char *)name, Fs->hash_table, HTT_FUN, 1);
  return h ? (CHashFun *)h : NULL;
}
int32_t CL_FunArgRawByName(const char *name, int64_t i) {
  CHashFun *f = FunByName(name);
  if (!f)
    return RT_UNDEF;
  CMemberLst *m = f->base.members_lst;
  while (m && i-- > 0)
    m = m->next;
  return m && m->member_class ? m->member_class->raw_type : RT_U0;
}
// AIWN: 1 = non-naked C import (bound to an FFI thunk that still takes every
// argument as an i64 in a GPR), 2 = naked C import (the raw host function),
// 0 = an ordinary HolyC function.  AOT short calls resolve a C import by name
// just like JIT calls, so the backend needs this to keep feeding the legacy
// thunks their GPR bit patterns until the c/ FFI_CALL_TOS_* call sites are
// migrated to direct host-ABI calls.
int32_t CL_FunCImportKindByName(const char *name) {
  CHashFun *f = FunByName(name);
  if (f)
    return (f->base.flags & CLSF_CIMPORT) != 0 ? 1 : 0;
  if (!name || !*name || !Fs || !Fs->hash_table)
    return 0;
  CHash *h = HashFind((char *)name, Fs->hash_table, HTT_EXPORT_SYS_SYM, 1);
  if (!h)
    return 0;
  CHashExport *e = (CHashExport *)h;
  // PrsBindCSymbol stores the raw C function in ->oval.  A naked import's
  // ->val is that same function; a non-naked one's ->val is the FFI thunk.
  // AOT-resolved exports have no `oval`: their ->val is the raw host function.
  return (!e->oval || (void *)e->val == (void *)e->oval) ? 2 : 1;
}
// AIWN: the self-hosted compiler emits calls by their resolved code-heap
// address with no symbol name.  FFI thunks live in that same heap, so identify
// them by address: the backend must keep passing GPR bit patterns to a legacy
// (non-naked) thunk while using the host ABI for real HolyC code.
typedef struct {
  void *addr;
  int32_t kind;
} CL_CImportScan;
static void CL_CImportScanCb(CHash *h, void *ud) {
  CL_CImportScan *s = ud;
  if (s->kind)
    return;
  if (h->type & HTT_FUN) {
    CHashFun *f = (CHashFun *)h;
    if ((f->base.flags & CLSF_CIMPORT) && (void *)f->fun_ptr == s->addr)
      s->kind = 1;
  } else if (h->type & HTT_EXPORT_SYS_SYM) {
    CHashExport *e = (CHashExport *)h;
    if ((void *)e->val == s->addr)
      s->kind = (!e->oval || (void *)e->val == (void *)e->oval) ? 2 : 1;
  }
}
int32_t CL_FunCImportKindByAddr(void *addr) {
  CL_CImportScan s = {addr, 0};
  if (!addr || !Fs || !Fs->hash_table)
    return 0;
  HashTableForEach(Fs->hash_table, CL_CImportScanCb, &s);
  return s.kind;
}
// AIWN: declared parameter raw type of an unnamed (address-only) HolyC call.
// The self-hosted compiler resolves callees by address, so this is how the
// backend learns that an F64-typed HolyC parameter takes an F64 in XMM0.
typedef struct {
  void *addr;
  int64_t idx;
  int32_t raw;
} CL_FunRawScan;
static void CL_FunRawScanCb(CHash *h, void *ud) {
  CL_FunRawScan *s = ud;
  if (s->raw != RT_UNDEF || !(h->type & HTT_FUN))
    return;
  CHashFun *f = (CHashFun *)h;
  if ((void *)f->fun_ptr != s->addr && (void *)f->orig_fun_ptr != s->addr)
    return;
  CMemberLst *m = f->base.members_lst;
  while (m && s->idx-- > 0)
    m = m->next;
  if (m && m->member_class)
    s->raw = m->member_class->raw_type;
}
int32_t CL_FunArgRawByAddr(void *addr, int64_t i) {
  CL_FunRawScan s = {addr, i, RT_UNDEF};
  if (!addr || !Fs || !Fs->hash_table)
    return RT_UNDEF;
  HashTableForEach(Fs->hash_table, CL_FunRawScanCb, &s);
  return s.raw;
}
// AIWN: varargs flag of an unnamed (address-only) HolyC callee.
typedef struct {
  void *addr;
  int32_t vargs;
} CL_FunVargsScan;
static void CL_FunVargsScanCb(CHash *h, void *ud) {
  CL_FunVargsScan *s = ud;
  if (s->vargs || !(h->type & HTT_FUN))
    return;
  CHashFun *f = (CHashFun *)h;
  if ((void *)f->fun_ptr == s->addr || (void *)f->orig_fun_ptr == s->addr)
    s->vargs = !!(f->base.flags & CLSF_VARGS);
}
int32_t CL_FunVargsByAddr(void *addr) {
  CL_FunVargsScan s = {addr, 0};
  if (!addr || !Fs || !Fs->hash_table)
    return 0;
  HashTableForEach(Fs->hash_table, CL_FunVargsScanCb, &s);
  return s.vargs;
}
int32_t CL_FunArgDefaultByName(const char *name, int64_t i, int64_t *out) {
  CHash *h = HashFind((char *)name, Fs->hash_table, HTT_FUN, 1);
  CMemberLst *m;
  if (!h)
    return -1;
  m = ((CHashFun *)h)->base.members_lst;
  while (m && i-- > 0)
    m = m->next;
  if (!m)
    return 0;
  if (m->flags & MLF_DFT_AVAILABLE) {
    if (m->member_class->raw_type == RT_F64) {
      double d = m->dft_val_flt;
      memcpy(out, &d, 8);
    } else
      *out = m->dft_val;
    return 1;
  }
  return 0;
}

int32_t CL_FunNodeArity(CHashFun *fun) {
  if (!fun)
    return -1;
  return (int32_t)fun->argc;
}
//
// Allocate the executable blob from the caller's heap.  Callers that know
// their heap (the C frontend's `ccmp->final_hc`, the Src compiler's explicit
// argument) pass it so each task's own code heap is used; NULL still means
// `Fs->code_heap` for the boot/AOT path that never had one.
//
void *CL_CodeAlloc(CHeapCtrl *heap, int64_t sz) {
  if (sz <= 0)
    sz = 1;
  return A_CALLOC(sz, heap ? heap : Fs->code_heap);
}
void *CL_CodeWritePtr(void *exec) {
  return MemGetWritePtr(exec);
}

static void finalize_reloc_ex(CCodeMisc *m, void *exec_slot, int32_t is_aot,
                              int force) {
  void *e = aiwn_publish_code_ptr(exec_slot);
  CHashImport *imp;
  if (AiwnClDebugCached())
    fprintf(stderr, "reloc slot %s at %p (aot=%d)\n", m->str ? m->str : "?", e,
            is_aot);
  if (!force && CL_IS_SET(m->addr))
    return;
  m->addr = e;
  if (m->patch_addr)
    *m->patch_addr = e;
  if (is_aot) {
#if AIWN_ARCH_RISCV64
    // AIWN: register the slot with the AOT writer directly.  The HolyC misc
    // ref walk does not see every reloc misc (some live in nested compile
    // contexts), which left GOT slots holding stale compile-time addresses.
    if (m->str && *m->str)
      CL_AotAsmRelocAdd(exec_slot, m->str, 0, 11 /* IET_IMM_I64 */, 8);
#endif
    return; // the HCRT module loader fills this slot in
  }
  imp = A_CALLOC(sizeof(CHashImport), NULL);
  // AIWN: m->addr / the IET patch table carry the EXEC address; SysSymImportsResolve
  // writes through ->address, which must be the RW alias on OpenBSD/NetBSD.
  *imp = (CHashImport){
      .base = {.type = HTT_IMPORT_SYS_SYM,
               .str = A_STRDUP(m->str ? m->str : "", NULL)},
      .address = (char **)MemGetWritePtr(e),
  };
  HashAdd(imp, Fs->hash_table);
}

void CL_FinalizeRelocEx(CCodeMisc *m, void *exec_slot, int32_t is_aot) {
  finalize_reloc_ex(m, exec_slot, is_aot, 0);
}

void CL_FinalizeShortReloc(CCodeMisc *m, void *exec_slot) {
  /* Native short refs deliberately preset m->addr to their label.  WASM uses a
     table-index import instead of a native rel32 site, so it must still create
     the forward-symbol record and patch the slot when the definition arrives. */
  finalize_reloc_ex(m, exec_slot, 0, 1);
}

void CL_AddShortRef(CCodeMisc *m, void *exec_addr) {
  CodeMiscAddRef(m, (int32_t *)aiwn_publish_code_ptr(exec_addr));
}

int64_t CL_FFI_Dispatch(void *fptr, int64_t nargs, int64_t *args) {
  (void)nargs;
  if (!fptr)
    return 0;
  return ((int64_t (*)(int64_t *))fptr)(args);
}

void *CL_Addr_FFIDispatch(void) {
  return (void *)&CL_FFI_Dispatch;
}
void *CL_DoNothingAddr(void) {
  return (void *)&DoNothing;
}

// ---- C-import thunk: hand-emitted x86-64 stub -------------------------------
//
// PrsAddSymbol binds each C import to a callable address using the HolyC
// register ABI: up to six i64 args in rdi,rsi,rdx,rcx,r8,r9 and an i64 result
// in rax.  The stub stores those registers into an int64_t[] and calls
// CL_FFI_Dispatch(fptr, nargs, args), which invokes the STK_* wrapper.  This
// used to be a full Cranelift compile per import (532 per bootstrap); now it
// is ~90 bytes of machine code emitted here in C.
//
// The two-frame rbp chain is deliberate: Caller()/__CallerBP() in Src/KDbg.HC
// walk it, and AOT import slots are patched with this address, so the ABI must
// stay identical to the old generated thunk.
//
//   +0:  push rbp; mov rbp,rsp; call body; mov rsp,rbp; pop rbp; ret
//   +32: push rbp; mov rbp,rsp; sub rsp,frame; stores; dispatch; epilogue
//
// Generated frames leave rsp%16==0 at every call site (push rbp = 8 plus a
// 16-aligned frame), and fresh tasks seed rsp%16==8 in Src/KTask.HC, so the
// old `and rsp,-16` was a no-op on all in-tree callers and is no longer
// emitted.  The two rbp frames stay -- Caller()/__CallerBP() walk them.

#define CL_FFI_BODY_OFF 32

#if AIWN_ARCH_AARCH64
// ---- AAPCS64 C-import thunk -------------------------------------------------
//
// AOT code produced by the self-hosted HolyC compiler calls a C import with
// the HolyC argument convention (x0..x7, result x0 and v0).  The thunk is the
// ADDRESS stored in AOT reloc slots, so it must pack those registers into the
// int64_t[] the STK_* wrapper expects -- exactly like the x86 thunk.  The JIT
// path calls STK_* directly with an args array and never enters this thunk.
// x29/x30 form the Caller() backchain; x28 (TLS) is untouched; SP stays
// 16-byte aligned across the dispatch call.
static void cl_emit_movz_movk(uint32_t **q, unsigned reg, uint64_t v) {
  // Always emit MOVZ, even when imm16==0: MOVK only patches one halfword and
  // would otherwise leave the caller's argument value in the other bits.
  *(*q)++ = 0xD2800000u | ((uint32_t)(v & 0xffff) << 5) | reg; // movz
  for (unsigned hw = 1; hw < 4; hw++) {
    uint32_t imm = (uint32_t)((v >> (16 * hw)) & 0xffff);
    if (imm)
      *(*q)++ = 0xF2800000u | (imm << 5) | (hw << 21) | reg; // movk
  }
}

void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  fptr = aiwn_publish_code_ptr (fptr); /* AIWN: W^X-safe callee */
  int n = (int)arity;
  if (n < 0)
    n = 0;
  if (n > 8)
    n = 8; // AAPCS64 has eight integer argument registers
  int frame = (8 * n + 15) & ~15;
  if (frame < 16)
    frame = 16;
  // Worst case (8 args, 4 movk words each for fptr and dispatch): 2 prologue
  // + sub + 8 stores + mov + 4 + 1 + 4 + blr + fmov + add + ldp + ret = 26
  // words = 104 bytes.  Round up to 128 so the NOP padding never runs past the
  // allocation (the old 48-byte size let later code-heap users overwrite ret).
  size_t total = 128;
  void *exec = CL_CodeAlloc(heap, (int64_t)total);
  if (!exec)
    return NULL;
#if defined(__APPLE__)
  int old = SetWriteNP(0);
#endif
  uint8_t *base = (uint8_t *)CL_CodeWritePtr(exec);
  memset(base, 0, total);
  uint32_t *q = (uint32_t *)(void *)base;
  *q++ = 0xA9BF7BFDu; // stp x29,x30,[sp,#-16]!
  *q++ = 0x910003FDu; // mov x29,sp
  *q++ = 0xD10003FFu | ((uint32_t)frame << 10); // sub sp,sp,#frame
  for (int i = 0; i < n; i++)
    // STR (unsigned immediate) encodes the SCALED offset: imm12 = byte/8.
    *q++ = 0xF9000000u | ((uint32_t)i << 10) | (31u << 5) |
           (uint32_t)i; // str xI,[sp,#8*I]
  *q++ = 0x910003E2u; // mov x2,sp  (int64_t args[])
  cl_emit_movz_movk(&q, 0, (uint64_t)(uintptr_t)fptr); // x0 = fptr
  *q++ = 0x52800000u | ((uint32_t)n << 5) | 1u;        // w1 = nargs
  cl_emit_movz_movk(&q, 3, (uint64_t)(uintptr_t)&CL_FFI_Dispatch);
  *q++ = 0xD63F0060u;          // blr x3
  *q++ = 0x9E670000u;          // fmov d0,x0 (dual publication)
  *q++ = 0x910003FFu | ((uint32_t)frame << 10); // add sp,sp,#frame
  *q++ = 0xA8C17BFDu;          // ldp x29,x30,[sp],#16
  *q++ = 0xD65F03C0u;          // ret
  while ((size_t)((uint8_t *)q - base) < total)
    *q++ = 0xD503201Fu; // nop padding
  // AIWN: invalidate the EXEC alias: on OpenBSD/NetBSD the RW alias used for
  // emission is a different virtual address from the one the CPU fetches.
  AIWN_CLEAR_CACHE(exec, (char *)exec + total);
#if defined(__APPLE__)
  SetWriteNP(old);
#endif
  if (getenv("AIWN_A64_FAULT"))
    fprintf(stderr, "AIWN_FFI_THUNK fptr=%p arity=%d at=%p\n", fptr, n, exec);
  return exec;
}
#elif AIWN_ARCH_RISCV64
// ---- RISC-V SysV C-import thunk --------------------------------------------
//
// AOT HolyC code calls a C import with a0-a7 holding integer arguments and
// fa0-fa7 holding doubles.  The thunk is the ADDRESS in the reloc slot, so it
// must pack a0-a7 into the int64_t[] the STK_* wrapper expects and call
// CL_FFI_Dispatch(fptr, nargs, args) with the psABI argument registers.  The
// result is dual-published in a0 and fa0.  s0 (x8) is the frame pointer that
// Caller()/Misc_Caller walk, so establish it before the dispatch call.
static void rv_put32(uint32_t **q, uint32_t w) {
  *(*q)++ = w;
}
static void rv_movi64(uint32_t **q, unsigned rd, uint64_t v) {
  // Full 64-bit materialization; JIT/AOT code-heap addresses are far above
  // the signed 32-bit range.  t1 (x6) is caller-saved and not an argument.
  uint32_t lo2 = (uint32_t) v, hi2 = (uint32_t) (v >> 32);
  uint32_t hi20lo = (lo2 + 0x800u) >> 12;
  uint32_t hi20hi = (hi2 + 0x800u) >> 12;
  int32_t lo12lo = (int32_t) lo2 - ((int32_t) hi20lo << 12);
  int32_t lo12hi = (int32_t) hi2 - ((int32_t) hi20hi << 12);
  rv_put32(q, (hi20lo << 12) | (rd << 7) | 0x37);              /* lui rd,hi */
  rv_put32(q, ((uint32_t)lo12lo << 20) | (rd << 15) | (rd << 7) | 0x13); /* addi */
  rv_put32(q, (hi20hi << 12) | (6u << 7) | 0x37);              /* lui t1,hi */
  rv_put32(q, ((uint32_t)lo12hi << 20) | (6u << 15) | (6u << 7) | 0x13); /* addi */
  rv_put32(q, (32u << 20) | (1u << 12) | (6u << 15) | (6u << 7) | 0x13); /* slli t1,t1,32 */
  rv_put32(q, (6u << 20) | (rd << 15) | (rd << 7) | 0x33);     /* add rd,rd,t1 */
}
void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  int n = (int) arity;
  if (n < 0)
    n = 0;
  if (n > 8)
    n = 8; // RISC-V SysV has eight integer argument registers
  int frame = (8 * n + 15) & ~15;
  if (frame < 16)
    frame = 16;
  // Worst case: 3 prologue + sub + 8 stores + 2 fptr movi + 1 argc + 1 args
  // + 3 dispatch movi + jalr + fmv + 5 epilogue = ~31 words.  Round up so NOP
  // padding can never run into the next code-heap allocation.
  size_t total = 192;
  void *exec = CL_CodeAlloc(heap, (int64_t) total);
  if (!exec)
    return NULL;
  uint8_t *base = (uint8_t *) CL_CodeWritePtr(exec);
  memset(base, 0, total);
  uint32_t *q = (uint32_t *)(void *) base;
  rv_put32(&q, 0xff010113u); // addi sp,sp,-16
  rv_put32(&q, 0x00813023u); // sd s0,0(sp)
  rv_put32(&q, 0x00113423u); // sd ra,8(sp)
  rv_put32(&q, 0x00010413u); // mv s0,sp   (addi s0,sp,0)
  rv_put32(&q, 0x00010113u | ((uint32_t)(-frame) << 20)); // addi sp,sp,-frame
  for (int i = 0; i < n; i++) {
    uint32_t off = (uint32_t)(8 * i);
    // S-type immediates are split: imm[4:0] at bits 11:7 and imm[11:5]
    // at bits 31:25.  Folding the whole byte offset into bits 11:7 worked
    // only for a0-a3; a4's offset 32 changed funct3 and was never stored.
    rv_put32(&q, ((off & 0xfe0u) << 20) | ((uint32_t)(10 + i) << 20) |
                     (2u << 15) | (3u << 12) | ((off & 0x1fu) << 7) | 0x23);
  } // sd aI,8*I(sp)
  rv_movi64(&q, 10, (uint64_t)(uintptr_t) fptr); // a0 = fptr
  rv_put32(&q, ((uint32_t)n << 20) | (11u << 7) | 0x13); // addi a1,zero,n
  rv_put32(&q, 0x00010613u); // mv a2,sp   (addi a2,sp,0)
  rv_movi64(&q, 5, (uint64_t)(uintptr_t) &CL_FFI_Dispatch); // t0 = dispatch
  rv_put32(&q, 0x000280e7u); // jalr ra,0(t0)
  // AIWN: funct7 occupies bits 31:25, so 0x79 must be shifted by 25.
  rv_put32(&q, (0x79u << 25) | (10u << 15) | (10u << 7) | 0x53); // fmv.d.x fa0,a0
  rv_put32(&q, 0x00010113u | ((uint32_t)frame << 20)); // addi sp,sp,frame
  rv_put32(&q, 0x00013403u); // ld s0,0(sp)
  rv_put32(&q, 0x00813083u); // ld ra,8(sp) (funct3=3, rd=ra)
  rv_put32(&q, 0x01010113u); // addi sp,sp,16
  rv_put32(&q, 0x00008067u); // ret
  while ((uint8_t *)q - base < (ptrdiff_t)total)
    rv_put32(&q, 0x00000013u); // nop padding
  __builtin___clear_cache(base, base + total);
  return exec;
}
#else

static void cl_emit8(uint8_t **pp, uint8_t v) {
  *(*pp)++ = v;
}
static void cl_emit32(uint8_t **pp, uint32_t v) {
  memcpy(*pp, &v, 4);
  *pp += 4;
}
static void cl_emit64(uint8_t **pp, uint64_t v) {
  memcpy(*pp, &v, 8);
  *pp += 8;
}

#if defined(_WIN32) || defined(WIN32)
// ---- Win64 (Microsoft x64 ABI) thunk ----------------------------------------
//
// Cranelift emits native-ABI calls, so on x86_64 Windows the generated caller
// passes args 1-4 in rcx,rdx,r8,r9 and args 5-6 on the stack.  With the
// caller's `push rbp; mov rbp,rsp` frame those stack args live at
// [rbp+0x30]/[rbp+0x38] (32-byte home space + 8-byte return address).  The
// caller also reserves the stub's 32-byte home space before the call.
//
// Layout (two real rbp frames, so Caller()/__CallerBP() in Src/KDbg.HC still
// walk a valid backchain):
//
//   +0:  push rbp; mov rbp,rsp; sub rsp,32; call body;
//        mov rsp,rbp; pop rbp; ret
//        (No `and rsp,-16` is needed: generated callers arrive with rsp%16==8
//         at the call, so push rbp leaves 0 and `sub rsp,32` keeps it there.
//         Fresh tasks seed rsp%16==8 in Src/KTask.HC.  Win32 APIs use aligned
//         SSE stores such as `movaps` that fault unless rsp+8 is 16-byte
//         aligned at every call boundary -- that invariant is now maintained
//         by the callers rather than repaired here.  sub rsp,32 reserves the
//         body's Win64 home space.)
//
//   +32: push rbp; mov rbp,rsp; sub rsp,frame
//          store rcx,rdx,r8,r9 -> int64_t args[0..3] at [rsp+0x20..]
//          load  [rbp+0x60]/[rbp+0x68] -> args[4]/args[5]
//            ( (= outer rbp - 48) + 0x30/0x38 : the body's push rbp and the
//              outer sub rsp,32 + call shift the original stack args by 48)
//          rcx=fptr; rdx=nargs; r8=&args[0]; call CL_FFI_Dispatch
//          mov rsp,rbp; pop rbp; ret
//
// CL_FFI_Dispatch is compiled by MINGW, so it is called with the Win64 ABI:
// rcx/rdx/r8 hold the three args, the 32-byte home space is [rsp+0..0x20] and
// rsp is 16-byte aligned at the call.  Only volatile regs (rax,rcx,rdx,r8,r9,
// r10,r11) are touched; rbx/rsi/rdi/r12-r15 and XMM6-XMM15 are preserved.
void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  fptr = aiwn_publish_code_ptr (fptr); /* AIWN: W^X-safe callee */
  int n = (int)arity;
  if (n < 0)
    n = 0;
  if (n > 6)
    n = 6; // all STK_* imports use at most six register arguments
  int nreg = n < 4 ? n : 4;
  int nstack = n > 4 ? n - 4 : 0;
  // args[] at [rsp+0x20] plus the 32-byte home space for CL_FFI_Dispatch.
  int frame = (8 * n + 32 + 15) & ~15;
  // body: prologue 8, register stores 5*nreg, stack stores 9*nstack,
  //       dispatch setup 10+5+5+10+2, epilogue 5.
  size_t body_len =
      (size_t)(8 + 5 * nreg + 9 * nstack + 10 + 5 + 5 + 10 + 2 + 5);
  size_t total = (CL_FFI_BODY_OFF + body_len + 15) & ~(size_t)15;
  void *exec = CL_CodeAlloc(heap, (int64_t)total);
  if (!exec)
    return NULL;
  uint8_t *base = (uint8_t *)CL_CodeWritePtr(exec);
  memset(base, 0x90, total);
  uint8_t *p = base;
  // Outer trampoline: keep the rbp chain, reserve the body's home space, call
  // it.
  cl_emit8(&p, 0x55); // push rbp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xe5); // mov rbp,rsp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x83);
  cl_emit8(&p, 0xec);
  cl_emit8(&p, 0x20); // sub rsp,32
  cl_emit8(&p, 0xe8); // call body
  cl_emit32(&p, (uint32_t)(CL_FFI_BODY_OFF - (int)((p - base) + 4)));
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xec); // mov rsp,rbp
  cl_emit8(&p, 0x5d); // pop rbp
  cl_emit8(&p, 0xc3); // ret

  p = base + CL_FFI_BODY_OFF;
  cl_emit8(&p, 0x55); // push rbp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xe5); // mov rbp,rsp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x83);
  cl_emit8(&p, 0xec);
  cl_emit8(&p, (uint8_t)frame); // sub rsp,frame
  // Win64 register args -> args[] at [rsp+0x20 + 8*i].
  static const uint8_t argregs[4][4] = {
      {0x48, 0x89, 0x4c, 0x24}, // [rsp+disp8] = rcx
      {0x48, 0x89, 0x54, 0x24}, // rdx
      {0x4c, 0x89, 0x44, 0x24}, // r8
      {0x4c, 0x89, 0x4c, 0x24}, // r9
  };
  for (int i = 0; i < nreg; i++) {
    memcpy(p, argregs[i], 4);
    p += 4;
    cl_emit8(&p, (uint8_t)(0x20 + 8 * i));
  }
  // Stack args 5 and 6: original [rbp_outer+0x30/+0x38] == [rbp+0x60/+0x68].
  for (int i = 4; i < n; i++) {
    if (i == 4) {
      cl_emit8(&p, 0x4c);
      cl_emit8(&p, 0x8b);
      cl_emit8(&p, 0x55);
      cl_emit8(&p, 0x60); // mov r10,[rbp+0x60]
      cl_emit8(&p, 0x4c);
      cl_emit8(&p, 0x89);
      cl_emit8(&p, 0x54);
      cl_emit8(&p, 0x24);
      cl_emit8(&p, (uint8_t)(0x20 + 8 * i)); // mov [rsp+..],r10
    } else {                                 // i == 5
      cl_emit8(&p, 0x4c);
      cl_emit8(&p, 0x8b);
      cl_emit8(&p, 0x5d);
      cl_emit8(&p, 0x68); // mov r11,[rbp+0x68]
      cl_emit8(&p, 0x4c);
      cl_emit8(&p, 0x89);
      cl_emit8(&p, 0x5c);
      cl_emit8(&p, 0x24);
      cl_emit8(&p, (uint8_t)(0x20 + 8 * i)); // mov [rsp+..],r11
    }
  }
  // Win64 call: rcx=fptr, rdx=nargs, r8=&args[0]; 32-byte home at
  // [rsp+0..0x20].
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0xb9);
  cl_emit64(&p, (uint64_t)(uintptr_t)fptr); // movabs rcx,fptr
  cl_emit8(&p, 0xba);
  cl_emit32(&p, (uint32_t)n); // mov edx,nargs
  cl_emit8(&p, 0x4c);
  cl_emit8(&p, 0x8d);
  cl_emit8(&p, 0x44);
  cl_emit8(&p, 0x24);
  cl_emit8(&p, 0x20); // lea r8,[rsp+0x20]
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0xb8);
  cl_emit64(&p, (uint64_t)(uintptr_t)&CL_FFI_Dispatch); // movabs rax,dispatch
  cl_emit8(&p, 0xff);
  cl_emit8(&p, 0xd0); // call rax
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xec); // mov rsp,rbp
  cl_emit8(&p, 0x5d); // pop rbp
  cl_emit8(&p, 0xc3); // ret
  return exec;
}
#else
void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  fptr = aiwn_publish_code_ptr (fptr); /* AIWN: W^X-safe callee */
  int n = (int)arity;
  if (n < 0)
    n = 0;
  if (n > 6)
    n = 6; // all STK_* imports use at most six register arguments
  int frame = (8 * n + 15) & ~15;
  // body: prologue 1+3+7, arg stores 4*n, rdi 10, rsi 5, rdx 4, dispatch 10+2,
  //       epilogue 3+1+1
  size_t body_len =
      (size_t)(1 + 3 + 7 + 4 * n + 10 + 5 + 4 + 10 + 2 + 3 + 1 + 1);
  size_t total = (CL_FFI_BODY_OFF + body_len + 15) & ~(size_t)15;
  void *exec = CL_CodeAlloc(heap, (int64_t)total);
  if (!exec)
    return NULL;
  uint8_t *base = (uint8_t *)CL_CodeWritePtr(exec);
  memset(base, 0x90, total);
  uint8_t *p = base;
  // Trampoline: keep the rbp chain and call the body.  Generated callers
  // already have rsp%16==0 here (see the header comment), so no realignment.
  cl_emit8(&p, 0x55); // push rbp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xe5); // mov rbp,rsp
  // disp = BODY_OFF - (bytes-before-disp + 4) = BODY_OFF - (5 + 4).
  cl_emit8(&p, 0xe8);
  cl_emit32(&p, CL_FFI_BODY_OFF - 9); // call body
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xec); // mov rsp,rbp
  cl_emit8(&p, 0x5d); // pop rbp
  cl_emit8(&p, 0xc3); // ret

  p = base + CL_FFI_BODY_OFF;
  cl_emit8(&p, 0x55); // push rbp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xe5); // mov rbp,rsp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x81);
  cl_emit8(&p, 0xec);
  cl_emit32(&p, (uint32_t)frame); // sub rsp,frame
  static const uint8_t argregs[6][4] = {
      {0x48, 0x89, 0x7c, 0x24}, // [rsp+disp8] = rdi
      {0x48, 0x89, 0x74, 0x24}, // rsi
      {0x48, 0x89, 0x54, 0x24}, // rdx
      {0x48, 0x89, 0x4c, 0x24}, // rcx
      {0x4c, 0x89, 0x44, 0x24}, // r8
      {0x4c, 0x89, 0x4c, 0x24}, // r9
  };
  for (int i = 0; i < n; i++) {
    memcpy(p, argregs[i], 4);
    p += 4;
    cl_emit8(&p, (uint8_t)(i * 8));
  }
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0xbf);
  cl_emit64(&p, (uint64_t)(uintptr_t)fptr); // movabs rdi,fptr
  cl_emit8(&p, 0xbe);
  cl_emit32(&p, (uint32_t)n); // mov esi,nargs
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x8d);
  cl_emit8(&p, 0x54);
  cl_emit8(&p, 0x24);
  cl_emit8(&p, 0); // lea rdx,[rsp]
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0xb8);
  cl_emit64(&p, (uint64_t)(uintptr_t)&CL_FFI_Dispatch); // movabs rax,dispatch
  cl_emit8(&p, 0xff);
  cl_emit8(&p, 0xd0); // call rax
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xec); // mov rsp,rbp
  cl_emit8(&p, 0x5d); // pop rbp
  cl_emit8(&p, 0xc3); // ret
  return exec;
}
#endif // _WIN32
#endif // AIWN_ARCH_AARCH64

int64_t CL_DbgInfoSlots(void *dbg_info) {
  if (!dbg_info)
    return 0;
  return MSize(dbg_info) / 8;
}
void CL_FinalizeJmpTab(CCodeMisc *m, void *exec_addr) {
  void *e = aiwn_publish_code_ptr(exec_addr);
  m->addr = e;
  if (m->patch_addr)
    *m->patch_addr = e;
}
double CL_Sin(double x) {
  return sin(x);
}
double CL_Cos(double x) {
  return cos(x);
}
double CL_Tan(double x) {
  return tan(x);
}
double CL_Atan(double x) {
  return atan(x);
}
double CL_Pow(double x, double y) {
  return pow(x, y);
}

//
// The only code generator.  `OptPassFinal` is what `Compile()` calls; the
// custom x86 emitter used to live here was removed (ABI-incompatible with the
// unified int64 ABI the Cranelift backend implements).
//
char *OptPassFinal(CCmpCtrl *cctrl, int64_t *res_sz, char **dbg_info,
                   CHeapCtrl *heap) {
  return CL_Compile(cctrl, res_sz, dbg_info, heap);
}
