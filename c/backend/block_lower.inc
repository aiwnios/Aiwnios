/* HolyC CIR -> AirFunction lowering, native code generation, data-blob
 * finalization, relocation patching, and runtime registration.
 * Lowers HolyC CIR directly into AIR SSA IR across all targets. */
#if AIWN_BLOCK_E2K || (AIWN_BLOCK_WASM && !AIWN_BLOCK_NATIVE)
#include "air/air.h"
#include "air/block_ir.h"
#elif AIWN_BLOCK_RISC
#ifdef AIWN_AIR_RV_SSA_REGS
#define AIR_RV64_SSA_REGS AIWN_AIR_RV_SSA_REGS
#endif
#include "air/risc64_layout.h"
#elif AIWN_BLOCK_S390X
#include "air/s390x_layout.h"
#else
#define AIR_X64_WIN64 AIWN_WIN64
#define AIR_X64_TLS_FS_SEGMENT AIWN_CAP_TLS_FS_SEGMENT
#include "air/x64_layout.h"
#endif

#include "air/integer_lowering.h"
#include "air/isa_features.h"
#include "air/air_aa.h"
#include "air/block_cfg.h"
#include "air/block_inline.h"
#include "air/block_licm.h"
#include "air/block_renumber.h"
#include "air/block_ssa.h"
#include "air/block_sched.h"
#include "air/block_unroll.h"
#include "air/block_vectorize_counted.h"
#include "air/block_slp_f32.h"
#include "air/slp.h"
#include "air/block_tco.h"
#include "air/text.h"
#include "aot_inline_bridge.h"
#include "aiwn_pgo.h"
void AiwnAotInlineRemember(CCmpCtrl *, const AirFunction *, const void *, size_t);
unsigned AiwnJitInlineCount(void);
#if AIWN_BLOCK_NATIVE
/* Defined by the native tier bridge (tier.inc), which is included only when
 * AIWN_BLOCK_NATIVE. Non-native targets (WASM64, E2K) have no tier table. */
static void *aiwn_tier_resolve_t2(const void *addr);
#endif
int AiwnJitInlineApply(AirFunction *, unsigned, unsigned, uintptr_t, unsigned);
int AiwnAotInlineApply(CCmpCtrl *, AirFunction *, unsigned, unsigned, const char *, int);

#if (AIWN_ARCH_X86_64 || AIWN_ARCH_AARCH64) && !AIWN_BLOCK_WASM && !AIWN_BLOCK_E2K
static inline int air_direct_jit_target_ok(uint64_t target) {
#if AIWN_ARCH_AARCH64
  /* AArch64 BL is PC-relative (+/-128 MiB) and the relocation path emits a
   * 16-byte ldr/br veneer for out-of-range targets, so high mmap addresses are
   * valid; only x86-64 needs the low-2 GiB code-heap address assumption. */
  (void)target;
  return 1;
#else
  /* Preserve the x86-64 low-2 GiB code-heap target gate; high fallback
   * targets stay indirect calls instead of using rel32/veneer paths. */
  return target < UINT64_C(0x80000000);
#endif
}
#endif


typedef struct {
  AirFunction f;
  unsigned bootstrap_licm;
  uint64_t pgo_cfg_hash;
  int pgo_has_hash;
#if AIWN_BLOCK_NATIVE || AIWN_BLOCK_E2K
  AirPgoHints pgo_hints;
#endif
#if AIWN_BLOCK_E2K
  CHeapCtrl *e2k_heap;
#endif
#if AIWN_BLOCK_NATIVE || AIWN_BLOCK_WASM
  AirAllocation alloc;
  AirOptimizerScratch opt_scratch;
#endif
#if AIWN_BLOCK_NATIVE
#if AIWN_BLOCK_S390X
  AirS390xOffsets off;
  AirS390xCode code;
#else
  AirOffsets off;
#if AIWN_BLOCK_RISC
  AirRiscCode code;
#else
  X64Stream code;
  X64ArgScratch x64_args;
#endif
#endif
#endif
  /* Per-compile lowering tables */
  DataItem *data;
  int ndata, datacap;
  int *data_map, data_map_cap;
  size_t statics_idx;
  struct {
    int data_idx;
    AsmReloc r;
  } *asm_relocs;
  int nasm_relocs, asm_reloc_cap;
  AsmReloc *inline_relocs;
  int ninline_relocs, inline_reloc_cap;
  struct {
    CCodeMisc *m;
    unsigned block;
    int last_k;
  } *labels;
  int nlabels, labelcap;
  int *label_map, label_map_cap;
  struct {
    int64_t id;
    unsigned var;
  } *iregs, *fregs;
  int niregs, iregcap, nfregs, fregcap;
  unsigned cur_block;
  int sealed;
  int line;
  int dbg_min, dbg_max;
  int is_aot;
  int use_known_entries;
  int strings_on_heap;
  int ret_f64;
  unsigned sub_ret_var;
  unsigned argv_var;
  int has_argv_var;
  int has_reg_spec;
  int has_mem_asm;
  int jvm_image;
  const char *err;
} AirLower;

static _Thread_local AirLower *air_tls_ctx;

static AirLower *air_get_ctx(void) {
  if (!air_tls_ctx) {
    air_tls_ctx = (AirLower *)calloc(1, sizeof *air_tls_ctx);
  }
  return air_tls_ctx;
}

static void air_reset_ctx(AirLower *al) {
  for (int i = 0; i < al->ndata; i++) free(al->data[i].bytes);
  al->ndata = 0;
  if (al->data_map && al->data_map_cap)
    memset(al->data_map, 0, (size_t)al->data_map_cap * sizeof *al->data_map);
  al->statics_idx = SIZE_MAX;
  al->nasm_relocs = 0;
  al->ninline_relocs = 0;
  al->nlabels = 0;
  if (al->label_map && al->label_map_cap)
    memset(al->label_map, 0, (size_t)al->label_map_cap * sizeof *al->label_map);
  al->niregs = 0;
  al->nfregs = 0;
  AirValue *v_buf = al->f.v; unsigned vcap = al->f.vcap;
  AirBlock *b_buf = al->f.block; unsigned bcap = al->f.bcap;
  AirSwitch *sw_buf = al->f.switches; unsigned swcap = al->f.switchcap;
  AirSwitchCase *swc_buf = al->f.switch_cases; unsigned swccap = al->f.switch_casecap;
  AirVar *var_buf = al->f.vars; unsigned varcap = al->f.varcap;
  AirCall *call_buf = al->f.calls; unsigned callcap = al->f.callcap;
  AirCallArg *ca_buf = al->f.call_args; unsigned cacap = al->f.call_argcap;
  AirRawAsm *asm_buf = al->f.asms; unsigned asmcap = al->f.asmcap;
  uint8_t *pf64_buf = al->f.param_f64; unsigned pcap = al->f.param_cap;
  memset(&al->f, 0, sizeof al->f);
  al->f.v = v_buf; al->f.vcap = vcap;
  al->f.block = b_buf; al->f.bcap = bcap;
  al->f.switches = sw_buf; al->f.switchcap = swcap;
  al->f.switch_cases = swc_buf; al->f.switch_casecap = swccap;
  al->f.vars = var_buf; al->f.varcap = varcap;
  al->f.calls = call_buf; al->f.callcap = callcap;
  al->f.call_args = ca_buf; al->f.call_argcap = cacap;
  al->f.asms = asm_buf; al->f.asmcap = asmcap;
  al->f.param_f64 = pf64_buf; al->f.param_cap = pcap;
  al->f.skip_verify = !CL_GetVerifyCode();
#if AIWN_BLOCK_NATIVE || AIWN_BLOCK_E2K
  air_pgo_hints_free(&al->pgo_hints);
#endif
  al->pgo_cfg_hash = 0;
  al->pgo_has_hash = 0;
  al->has_reg_spec = 0;
  al->has_mem_asm = 0;
  al->cur_block = 0;
  al->sealed = 0;
  al->line = 0;
  al->dbg_min = 0;
  al->dbg_max = 0;
  al->has_argv_var = 0;
  al->jvm_image = 0;
  al->err = NULL;
}

/* ---- Growable IR builders ---- */
static unsigned air_new_var(AirLower *al, AirType ty) {
  AirFunction *f = &al->f;
  if (f->nvars == f->varcap) {
    unsigned nc = f->varcap ? f->varcap * 2 : 32;
    AirVar *p = (AirVar *)realloc(f->vars, nc * sizeof *p);
    if (!p) { al->err = "oom vars"; return 0; }
    f->vars = p;
    f->varcap = nc;
  }
  unsigned id = f->nvars++;
  f->vars[id].type = ty;
  f->vars[id].uses = 0;
  return id;
}

static unsigned air_new_block(AirLower *al) {
  AirFunction *f = &al->f;
  if (f->nb >= AIR_MAX_BLOCKS) { al->err = "too many blocks"; return 0; }
  if (f->nb == f->bcap) {
    unsigned nc = f->bcap ? f->bcap * 2 : 32;
    AirBlock *p = (AirBlock *)realloc(f->block, nc * sizeof *p);
    if (!p) { al->err = "oom blocks"; return 0; }
    f->block = p;
    f->bcap = nc;
  }
  unsigned id = f->nb++;
  memset(&f->block[id], 0, sizeof f->block[id]);
  f->block[id].start = f->nv;
  f->block[id].end = f->nv;
  f->block[id].exit = AIR_NEXT;
  return id;
}

static unsigned air_emit(AirLower *al, AirOp op, AirType ty,
                         unsigned a, unsigned b, unsigned c,
                         int aux, uint64_t imm) {
  AirFunction *f = &al->f;
  if (al->sealed) {
    /* Dead code after terminator: open an unreachable block so IR stays valid */
    f->block[al->cur_block].end = f->nv;
    al->cur_block = air_new_block(al);
    al->sealed = 0;
  }
  if (f->nv >= AIR_MAX_VALUES) { al->err = "too many values"; return 0; }
  if (f->nv == f->vcap) {
    unsigned nc = f->vcap ? f->vcap * 2 : 128;
    AirValue *p = (AirValue *)realloc(f->v, nc * sizeof *p);
    if (!p) { al->err = "oom values"; return 0; }
    f->v = p;
    f->vcap = nc;
  }
  unsigned id = f->nv++;
  AirValue *v = &f->v[id];
  *v = (AirValue){
      .op = op,
      .type = ty,
      .a = a,
      .b = b,
      .c = c,
      .aux = aux,
      .imm = imm,
      .line = al->line,
  };
  f->block[al->cur_block].end = f->nv;
  return id;
}

static inline unsigned air_imm(AirLower *al, uint64_t imm, AirType ty) {
  return air_emit(al, AIR_IMM, ty, 0, 0, 0, 0, imm);
}
static inline unsigned air_vget(AirLower *al, unsigned vid) {
  if (vid < al->f.nvars) al->f.vars[vid].uses++;
  return air_emit(al, AIR_VGET, al->f.vars[vid].type, 0, 0, 0, 0, vid);
}
static inline void air_vset(AirLower *al, unsigned vid, unsigned val) {
  if (vid < al->f.nvars) al->f.vars[vid].uses++;
  air_emit(al, AIR_VSET, al->f.vars[vid].type, val, 0, 0, 0, vid);
}

static void air_seal_exit(AirLower *al, AirExit exit, unsigned result, unsigned target) {
  if (al->sealed) return;
  AirBlock *b = &al->f.block[al->cur_block];
  b->end = al->f.nv;
  b->exit = exit;
  b->result = result;
  b->target = target;
  b->line = al->line;
  al->sealed = 1;
}

static unsigned air_start_block(AirLower *al) {
  AirBlock *b = &al->f.block[al->cur_block];
  b->end = al->f.nv;
  if (!al->sealed) b->exit = AIR_NEXT;
  al->cur_block = air_new_block(al);
  al->sealed = 0;
  return al->cur_block;
}

/* ---- Data items & labels ---- */
static inline uintptr_t air_data_hash(DataKind kind, const CCodeMisc *m) {
  return (((uintptr_t)m >> 4) ^ ((uintptr_t)kind * UINT64_C(2654435761))) *
         UINT64_C(2654435761);
}

static void air_data_map_insert(AirLower *al, DataKind kind, const CCodeMisc *m,
                                int idx) {
  uintptr_t mask = (uintptr_t)(al->data_map_cap - 1);
  uintptr_t h = air_data_hash(kind, m) & mask;
  while (al->data_map[h]) h = (h + 1) & mask;
  al->data_map[h] = idx + 1;
}

static void air_data_map_rebuild(AirLower *al, int new_cap) {
  int *nm = (int *)calloc((size_t)new_cap, sizeof *nm);
  if (!nm) return;
  free(al->data_map);
  al->data_map = nm;
  al->data_map_cap = new_cap;
  for (int i = 0; i < al->ndata; i++)
    air_data_map_insert(al, al->data[i].kind, al->data[i].misc, i);
}

static DataItem *air_data_add(AirLower *al, DataKind kind, size_t align, CCodeMisc *misc) {
  if (al->ndata == al->datacap) {
    int nc = al->datacap ? al->datacap * 2 : 16;
    DataItem *p = (DataItem *)realloc(al->data, (size_t)nc * sizeof *p);
    if (!p) { al->err = "oom data"; return NULL; }
    al->data = p;
    al->datacap = nc;
  }
  int idx = al->ndata++;
  DataItem *d = &al->data[idx];
  memset(d, 0, sizeof *d);
  d->kind = kind;
  d->align = align ? align : 1;
  d->misc = misc;
  if (al->ndata > 8) {
    if (!al->data_map || al->ndata * 2 > al->data_map_cap) {
      int nc = al->data_map_cap ? al->data_map_cap * 2 : 32;
      while (nc < al->ndata * 2) nc *= 2;
      air_data_map_rebuild(al, nc);
    } else {
      air_data_map_insert(al, kind, misc, idx);
    }
  } else if (al->data_map && al->data_map_cap) {
    air_data_map_insert(al, kind, misc, idx);
  }
  return d;
}

static int air_data_push(AirLower *al, DataItem *d, const void *src, size_t n) {
  if (!d) return 0;
  if (d->len + n > d->cap) {
    size_t nc = d->cap ? d->cap : 64;
    while (nc < d->len + n) nc *= 2;
    unsigned char *p = (unsigned char *)realloc(d->bytes, nc);
    if (!p) { al->err = "oom data bytes"; return 0; }
    d->bytes = p;
    d->cap = nc;
  }
  if (n) {
    if (src) memcpy(d->bytes + d->len, src, n);
    else memset(d->bytes + d->len, 0, n);
    d->len += n;
  }
  return 1;
}

static int air_find_data(AirLower *al, DataKind kind, CCodeMisc *m);
static int air_ensure_zero_data(AirLower *al, DataKind kind, CCodeMisc *m, size_t nbytes) {
  int idx = air_find_data(al, kind, m);
  if (idx >= 0) return idx;
  DataItem *d = air_data_add(al, kind, 8, m);
  if (!d) return -1;
  air_data_push(al, d, NULL, nbytes);
  return al->ndata - 1;
}

static int air_find_data(AirLower *al, DataKind kind, CCodeMisc *m) {
  if (al->ndata > 8 && al->data_map && al->data_map_cap) {
    uintptr_t mask = (uintptr_t)(al->data_map_cap - 1);
    uintptr_t h = air_data_hash(kind, m) & mask;
    while (al->data_map[h]) {
      int idx = al->data_map[h] - 1;
      if (al->data[idx].kind == kind && al->data[idx].misc == m)
        return idx;
      h = (h + 1) & mask;
    }
    return -1;
  }
  for (int i = 0; i < al->ndata; i++)
    if (al->data[i].kind == kind && al->data[i].misc == m)
      return i;
  return -1;
}

static int air_find_label(AirLower *al, CCodeMisc *m) {
  if (!m) return -1;
  if (al->label_map && al->label_map_cap) {
    uintptr_t mask = (uintptr_t)(al->label_map_cap - 1);
    uintptr_t h = (((uintptr_t)m >> 4) * 2654435761u) & mask;
    while (al->label_map[h]) {
      int idx = al->label_map[h] - 1;
      if (al->labels[idx].m == m) return idx;
      h = (h + 1) & mask;
    }
    return -1;
  }
  for (int i = 0; i < al->nlabels; i++)
    if (al->labels[i].m == m) return i;
  return -1;
}

static void air_label_map_insert(AirLower *al, CCodeMisc *m, int idx) {
  uintptr_t mask = (uintptr_t)(al->label_map_cap - 1);
  uintptr_t h = (((uintptr_t)m >> 4) * 2654435761u) & mask;
  while (al->label_map[h]) h = (h + 1) & mask;
  al->label_map[h] = idx + 1;
}

static unsigned air_reg_var(AirLower *al, int is_freg, int64_t id) {
  __typeof__(al->iregs) *arr = is_freg ? &al->fregs : &al->iregs;
  int *cnt = is_freg ? &al->nfregs : &al->niregs;
  int *cap = is_freg ? &al->fregcap : &al->iregcap;
  for (int i = 0; i < *cnt; i++)
    if ((*arr)[i].id == id) return (*arr)[i].var;
  if (*cnt == *cap) {
    int nc = *cap ? *cap * 2 : 16;
    void *p = realloc(*arr, (size_t)nc * sizeof **arr);
    if (!p) { al->err = is_freg ? "oom fregs" : "oom iregs"; return 0; }
    *arr = p;
    *cap = nc;
  }
  unsigned v = air_new_var(al, is_freg ? AIR_F64 : AIR_I64);
  (*arr)[(*cnt)++] = (__typeof__(**arr)){id, v};
  return v;
}

/* ---- Lowering stack value ---- */
typedef enum {
  AVK_RVALUE = 0,
  AVK_LVALUE,
  AVK_VAR,
  AVK_PINNED
} AirValKind;

typedef struct {
  AirValKind kind;
  unsigned val;        /* SSA id (for RVALUE/LVALUE addr) or var id (for VAR) */
  int is_f64_ssa;      /* 1 if RVALUE SSA is AIR_F64, else AIR_I64 */
  int is_frame;        /* 1 if LVALUE at HolyC frame offset */
  int64_t frame_off;   /* signed offset from frame_base (rbp + frame_base_disp + frame_off) */
  int addr_in_var;     /* 1 if LVALUE address was spilled to AirVar `val` */
  int pin_reg;         /* physical GPR index if PINNED */
  int pin_slot;        /* index in f->pin_regs[] if PINNED */
  int raw;
  uint8_t scalar_addr_bytes;
  uint8_t tbaa_declared; /* 1 for declared plain scalar globals (IC_GLOBAL) */
  uint8_t tbaa_untyped;  /* 1 after lvalue/pointer IC_TYPECAST (HolyC punning) */
  uint32_t origin;
  int64_t known_addr;
  int vargs_n;
  unsigned chain_hi;   /* SSA id of RHS for chained relcmp (0 if none) */
  int chain_hi_raw;
  unsigned chain_bool; /* SSA id of accumulated bool for chained relcmp */
  int chain_in_var;
} AirVal;

static inline AirVal av_make(AirValKind k, int raw, uint32_t origin) {
  AirVal v;
  memset(&v, 0, sizeof v);
  v.kind = k;
  v.raw = raw;
  v.origin = origin;
  v.vargs_n = -1;
  return v;
}
static inline AirVal av_r(unsigned id, int raw, int is_f64_ssa, uint32_t origin) {
  AirVal v = av_make(AVK_RVALUE, raw, origin);
  v.val = id;
  v.is_f64_ssa = is_f64_ssa;
  return v;
}
static inline AirVal av_l(unsigned addr, int raw, uint32_t origin) {
  AirVal v = av_make(AVK_LVALUE, raw, origin);
  v.val = addr;
  return v;
}
static inline AirVal av_frame(int64_t off, int raw, uint32_t origin) {
  AirVal v = av_make(AVK_LVALUE, raw, origin);
  v.is_frame = 1;
  v.frame_off = off;
  return v;
}
static inline AirVal av_var(unsigned var, int raw, uint32_t origin) {
  AirVal v = av_make(AVK_VAR, raw, origin);
  v.val = var;
  return v;
}
static inline AirVal av_pin(int reg, int slot, int raw, uint32_t origin) {
  AirVal v = av_make(AVK_PINNED, raw, origin);
  v.pin_reg = reg;
  v.pin_slot = slot;
  return v;
}

/* Spill any block-local SSA values sitting on the expression stack into AirVars
 * before closing a basic block mid-expression (e.g. short-circuit && / ||). */
static void air_spill_stack(AirLower *al, AirVal *stack, int sp, int jvm) {
  for (int i = 0; i < sp; i++) {
    AirVal *v = &stack[i];
    if (v->kind == AVK_RVALUE) {
      // The postfix stack can retain discarded U0 call results when a
      // later statement opens a block. JVM void calls have no value to
      // preserve. Keep the original SSA id: any real use still fails AIR
      // validation (a cross-block operand) or the JVM's void-use check.
      if (jvm && v->raw == RT_U0 && v->val < al->f.nv &&
          al->f.v[v->val].op == AIR_CALL) continue;
      unsigned var = air_new_var(al, v->is_f64_ssa ? AIR_F64 : AIR_I64);
      air_vset(al, var, v->val);
      v->kind = AVK_VAR;
      v->val = var;
      v->is_f64_ssa = 0;
    } else if (v->kind == AVK_LVALUE && !v->is_frame && !v->addr_in_var) {
      unsigned var = air_new_var(al, AIR_I64);
      air_vset(al, var, v->val);
      v->val = var;
      v->addr_in_var = 1;
    }
    if (v->chain_hi && !v->chain_in_var) {
      unsigned v1 = air_new_var(al, AIR_I64);
      unsigned v2 = air_new_var(al, AIR_I64);
      air_vset(al, v1, v->chain_hi);
      air_vset(al, v2, v->chain_bool);
      v->chain_hi = v1;
      v->chain_bool = v2;
      v->chain_in_var = 1;
    }
  }
}

static unsigned air_lval_addr(AirLower *al, const AirVal *v) {
  if (v->is_frame)
    return air_emit(al, AIR_FRAME_ADDR, AIR_I64, 0, 0, 0, 0, (uint64_t)v->frame_off);
  if (v->addr_in_var)
    return air_vget(al, v->val);
  return v->val;
}

static void air_emit_bounds(AirLower *al, unsigned addr, int width) {
  if (al->f.bc_base && !al->is_aot && width > 0)
    air_emit(al, AIR_BOUNDS_CHECK, AIR_I64, addr, 0, 0, width, 0);
}

static uint32_t air_holyc_tbaa_tag(const AirLower *al, int raw,
                                   int declared, int untyped) {
  if (untyped || al->has_reg_spec || al->has_mem_asm ||
      !aiwn_env_snapshot().air_tbaa)
    return 0;
  uint32_t cls = 0;
  switch (raw) {
  case RT_I16i: case RT_U16i: cls = AIR_AA_C_INT16; break;
  case RT_I32i: case RT_U32i: cls = AIR_AA_C_INT32; break;
  case RT_I64i: case RT_U64i: cls = AIR_AA_C_INT64; break;
  case RT_F64:                cls = AIR_AA_C_FLOAT64; break;
  default: return 0; /* I8/U8/U0/PTR/FUNC stay untagged (may alias anything). */
  }
  return AIR_AA_C_SCALAR_TAG | cls | (declared ? AIR_AA_C_DECLARED : 0u);
}

static unsigned air_load_mem_tag(AirLower *al, unsigned addr, int raw, uint32_t tag) {
  int w = raw_bytes(raw);
  if (w == 0) w = 8;
  int sgn = !raw_unsigned(raw);
  return air_emit(al, AIR_LOAD, AIR_I64, addr, 0, 0, w | (sgn << 4), tag);
}

static unsigned air_load_mem(AirLower *al, unsigned addr, int raw) {
  return air_load_mem_tag(al, addr, raw, 0);
}

static unsigned air_load_f64_tag(AirLower *al, unsigned addr, uint32_t tag) {
  return air_emit(al, AIR_LOAD, AIR_F64, addr, 0, 0, 8 | (1 << 5), tag);
}

static void air_store_mem_tag(AirLower *al, unsigned addr, int raw,
                              unsigned val, int val_is_f64, uint32_t tag) {
  if (raw == RT_U0) return;
  if (raw == RT_F64 && val_is_f64) {
    air_emit(al, AIR_STORE, AIR_F64, addr, val, 0, 8 | (1 << 5), tag);
    return;
  }
  if (val_is_f64)
    val = air_emit(al, AIR_BITCAST_F2I, AIR_I64, val, 0, 0, 0, 0);
  int w = raw_bytes(raw);
  if (w == 0) return;
  air_emit(al, AIR_STORE, AIR_I64, addr, val, 0, w, tag);
}

static void air_store_mem(AirLower *al, unsigned addr, int raw, unsigned val, int val_is_f64) {
  air_store_mem_tag(al, addr, raw, val, val_is_f64, 0);
}

static unsigned air_ensure_bits(AirLower *al, AirVal *v) {
  if (v->kind == AVK_RVALUE) {
    if (v->is_f64_ssa) {
      unsigned r = air_emit(al, AIR_BITCAST_F2I, AIR_I64, v->val, 0, 0, 0, 0);
      v->val = r;
      v->is_f64_ssa = 0;
      return r;
    }
    return v->val;
  }
  if (v->kind == AVK_VAR) {
    unsigned r = air_vget(al, v->val);
    if (air_is_f64_type(al->f.vars[v->val].type))
      r = air_emit(al, AIR_BITCAST_F2I, AIR_I64, r, 0, 0, 0, 0);
    return r;
  }
  if (v->kind == AVK_PINNED)
    return air_emit(al, AIR_PIN_GET, AIR_I64, 0, 0, 0, v->pin_reg, 0);
  unsigned addr = air_lval_addr(al, v);
  if (!v->is_frame) air_emit_bounds(al, addr, raw_bytes(v->raw));
  uint32_t tag = air_holyc_tbaa_tag(al, v->raw, v->tbaa_declared, v->tbaa_untyped);
  unsigned r = air_load_mem_tag(al, addr, v->raw, tag);
  v->kind = AVK_RVALUE;
  v->val = r;
  v->is_f64_ssa = 0;
  v->is_frame = 0;
  v->addr_in_var = 0;
  v->tbaa_declared = 0;
  v->tbaa_untyped = 0;
  return r;
}

static unsigned air_int_to_f64(AirLower *al, unsigned bits, int raw) {
  return air_emit(al, raw_unsigned(raw) ? AIR_U2F : AIR_I2F, AIR_F64, bits, 0, 0, 0, 0);
}

static unsigned air_f64_to_int(AirLower *al, unsigned fval, int raw) {
  return air_emit(al, raw_unsigned(raw) ? AIR_F2U : AIR_F2I, AIR_I64, fval, 0, 0, 0, 0);
}

static unsigned air_ensure_f64(AirLower *al, AirVal *v) {
  if (!is_f64(v->raw))
    return air_int_to_f64(al, air_ensure_bits(al, v), v->raw);
  if (v->kind == AVK_RVALUE) {
    if (v->is_f64_ssa) return v->val;
    return air_emit(al, AIR_BITCAST_I2F, AIR_F64, v->val, 0, 0, 0, 0);
  }
  if (v->kind == AVK_VAR) {
    unsigned r = air_vget(al, v->val);
    if (!air_is_f64_type(al->f.vars[v->val].type))
      r = air_emit(al, AIR_BITCAST_I2F, AIR_F64, r, 0, 0, 0, 0);
    return r;
  }
  if (v->kind == AVK_LVALUE) {
    unsigned addr = air_lval_addr(al, v);
    if (!v->is_frame) air_emit_bounds(al, addr, 8);
    uint32_t tag = air_holyc_tbaa_tag(al, RT_F64, v->tbaa_declared, v->tbaa_untyped);
    unsigned r = air_load_f64_tag(al, addr, tag);
    v->kind = AVK_RVALUE;
    v->val = r;
    v->is_f64_ssa = 1;
    v->is_frame = 0;
    v->addr_in_var = 0;
    v->tbaa_declared = 0;
    v->tbaa_untyped = 0;
    return r;
  }
  unsigned b = air_ensure_bits(al, v);
  return air_emit(al, AIR_BITCAST_I2F, AIR_F64, b, 0, 0, 0, 0);
}

static unsigned air_as_f64(AirLower *al, unsigned bits, int raw) {
  return is_f64(raw)
             ? air_emit(al, AIR_BITCAST_I2F, AIR_F64, bits, 0, 0, 0, 0)
             : air_int_to_f64(al, bits, raw);
}

static unsigned air_box_float(AirLower *al, unsigned fval, int dest_raw) {
  return is_f64(dest_raw)
             ? air_emit(al, AIR_BITCAST_F2I, AIR_I64, fval, 0, 0, 0, 0)
             : air_f64_to_int(al, fval, dest_raw);
}

static unsigned air_narrow_int(AirLower *al, unsigned val, int raw) {
  int w = raw_bytes(raw);
  if ((w != 1 && w != 2 && w != 4) || is_f64(raw)) return val;
  /* Fold compile-time integer immediates directly so narrow static/table
   * initializers remain plain AIR_IMM constants (preserving JVM boot-table
   * literal matching and avoiding redundant runtime ZEXT/SEXT ops). */
  if (val < al->f.nv && al->f.v[val].op == AIR_IMM) {
    uint64_t imm = al->f.v[val].imm;
    uint64_t folded;
    if (raw_unsigned(raw)) {
      folded = w == 1 ? (uint64_t)(uint8_t)imm
             : w == 2 ? (uint64_t)(uint16_t)imm
                      : (uint64_t)(uint32_t)imm;
    } else {
      folded = w == 1 ? (uint64_t)(int64_t)(int8_t)imm
             : w == 2 ? (uint64_t)(int64_t)(int16_t)imm
                      : (uint64_t)(int64_t)(int32_t)imm;
    }
    return folded == imm ? val : air_imm(al, folded, AIR_I64);
  }
  return air_emit(al, raw_unsigned(raw) ? AIR_ZEXT : AIR_SEXT,
                  AIR_I64, val, 0, 0, w, 0);
}

static void air_store_lvalue(AirLower *al, const AirVal *v, int raw,
                             unsigned val, int val_is_f64) {
  if (v->kind == AVK_VAR) {
    int var_f64 = air_is_f64_type(al->f.vars[v->val].type);
    if (var_f64 && !val_is_f64)
      val = air_emit(al, AIR_BITCAST_I2F, AIR_F64, val, 0, 0, 0, 0);
    else if (!var_f64 && val_is_f64)
      val = air_emit(al, AIR_BITCAST_F2I, AIR_I64, val, 0, 0, 0, 0);
    air_vset(al, v->val, val);
  } else if (v->kind == AVK_PINNED) {
    if (val_is_f64)
      val = air_emit(al, AIR_BITCAST_F2I, AIR_I64, val, 0, 0, 0, 0);
    air_emit(al, AIR_PIN_SET, AIR_I64, val, 0, 0, v->pin_reg, 0);
  } else if (v->kind == AVK_LVALUE) {
    unsigned addr = air_lval_addr(al, v);
    if (!v->is_frame) air_emit_bounds(al, addr, raw_bytes(raw));
    uint32_t tag = air_holyc_tbaa_tag(al, raw, v->tbaa_declared, v->tbaa_untyped);
    air_store_mem_tag(al, addr, raw, val, val_is_f64, tag);
  } else {
    al->err = "store to non-lvalue";
  }
}

static unsigned air_boolify(AirLower *al, AirVal *v) {
  if (is_f64(v->raw)) {
    unsigned f = air_ensure_f64(al, v);
    unsigned z = air_imm(al, 0, AIR_F64);
    return air_emit(al, AIR_FCMP, AIR_I64, f, z, 0, AIR_CC_NE, 0);
  }
  unsigned b = air_ensure_bits(al, v);
  unsigned z = air_imm(al, 0, AIR_I64);
  return air_emit(al, AIR_ICMP, AIR_I64, b, z, 0, AIR_CC_NE, 0);
}

static unsigned air_fmod_inline(AirLower *al, unsigned a, unsigned c, int dest_raw) {
  unsigned q = air_emit(al, AIR_FDIV, AIR_F64, a, c, 0, 0, 0);
  unsigned qi = air_f64_to_int(al, q, RT_I64i);
  unsigned qf = air_emit(al, AIR_I2F, AIR_F64, qi, 0, 0, 0, 0);
  unsigned pr = air_emit(al, AIR_FMUL, AIR_F64, qf, c, 0, 0, 0);
  unsigned rm = air_emit(al, AIR_FSUB, AIR_F64, a, pr, 0, 0, 0);
  return air_box_float(al, rm, dest_raw);
}

static unsigned air_emit_cmp(AirLower *al, int ty, unsigned lb, int lr,
                             unsigned rb, int rr) {
  if (is_f64(lr) || is_f64(rr)) {
    unsigned a = air_as_f64(al, lb, lr);
    unsigned c = air_as_f64(al, rb, rr);
    AirCc cc = ty == IC_EQ_EQ ? AIR_CC_EQ : ty == IC_NE ? AIR_CC_NE
             : ty == IC_LT    ? AIR_CC_SLT : ty == IC_GT ? AIR_CC_SGT
             : ty == IC_LE    ? AIR_CC_SLE : AIR_CC_SGE;
    return air_emit(al, AIR_FCMP, AIR_I64, a, c, 0, cc, 0);
  }
  int uns = raw_unsigned(lr) || raw_unsigned(rr);
  AirCc cc = ty == IC_EQ_EQ ? AIR_CC_EQ : ty == IC_NE ? AIR_CC_NE
           : ty == IC_LT    ? (uns ? AIR_CC_ULT : AIR_CC_SLT)
           : ty == IC_GT    ? (uns ? AIR_CC_UGT : AIR_CC_SGT)
           : ty == IC_LE    ? (uns ? AIR_CC_ULE : AIR_CC_SLE)
                            : (uns ? AIR_CC_UGE : AIR_CC_SGE);
  return air_emit(al, AIR_ICMP, AIR_I64, lb, rb, 0, cc, 0);
}

/* On big-endian targets, HolyC's Bt/Bts/Btr/Btc(&scalar, bit) expects bit 0 to
 * address the scalar's LSB, whereas byte-addressed AIR_BITOP addresses byte 0
 * first (the MSB of a big-endian multi-byte scalar). When the address comes
 * directly from taking the address of a 2/4/8-byte scalar (recorded via
 * scalar_addr_bytes in Stage 0 or ic_flags[22:21] in Stage 1), flip the byte
 * index within the scalar via bit ^= (sbytes - 1) << 3. */
static unsigned air_emit_bitop(AirLower *al, const CLIrArray *ir, uint32_t n,
                               int op, int lock, const AirVal *addr_v,
                               unsigned addr, unsigned bit) {
#if AIWN_BIG_ENDIAN
  uint8_t sbytes = addr_v->scalar_addr_bytes;
  if (!sbytes && addr_v->origin < n) {
    uint32_t tag = ((uint32_t)CL_IrNode(ir, addr_v->origin)->flags >> 21) & 3u;
    if (tag == 1u) sbytes = 2;
    else if (tag == 2u) sbytes = 4;
    else if (tag == 3u) sbytes = 8;
  }
  if (sbytes > 1) {
    uint64_t flip = (uint64_t)(sbytes - 1) << 3;
    bit = air_emit(al, AIR_XOR, AIR_I64, bit,
                   air_imm(al, flip, AIR_I64), 0, 0, 0);
  }
#else
  (void)ir; (void)n; (void)addr_v;
#endif
  return air_emit(al, AIR_BITOP, AIR_I64, addr, bit, 0, (op << 1) | lock, 0);
}

static unsigned air_compound(AirLower *al, int ty, unsigned old, int lr,
                             unsigned rhs, int rr) {
  if (ty == IC_EQ) return rhs;
  int f = is_f64(lr) || is_f64(rr);
  switch (ty) {
  case IC_ADD_EQ: case IC_SUB_EQ: case IC_MUL_EQ: case IC_DIV_EQ:
    if (f) {
      AirOp op = ty == IC_ADD_EQ ? AIR_FADD : ty == IC_SUB_EQ ? AIR_FSUB
               : ty == IC_MUL_EQ ? AIR_FMUL : AIR_FDIV;
      unsigned a = air_as_f64(al, old, lr), c = air_as_f64(al, rhs, rr);
      unsigned d = air_emit(al, op, AIR_F64, a, c, 0, 0, 0);
      return air_box_float(al, d, lr);
    } else {
      AirOp op = ty == IC_ADD_EQ ? AIR_ADD : ty == IC_SUB_EQ ? AIR_SUB
               : ty == IC_MUL_EQ ? AIR_MUL
               : (raw_unsigned(lr) || raw_unsigned(rr)) ? AIR_UDIV : AIR_SDIV;
      return air_emit(al, op, AIR_I64, old, rhs, 0, 0, 0);
    }
  case IC_LSH_EQ: return air_emit(al, AIR_SHL, AIR_I64, old, rhs, 0, 0, 0);
  case IC_RSH_EQ: return air_emit(al, raw_unsigned(lr) ? AIR_SHR : AIR_SAR, AIR_I64, old, rhs, 0, 0, 0);
  case IC_AND_EQ: return air_emit(al, AIR_AND, AIR_I64, old, rhs, 0, 0, 0);
  case IC_OR_EQ:  return air_emit(al, AIR_OR,  AIR_I64, old, rhs, 0, 0, 0);
  case IC_XOR_EQ: return air_emit(al, AIR_XOR, AIR_I64, old, rhs, 0, 0, 0);
  case IC_MOD_EQ:
    if (f) return air_fmod_inline(al, air_as_f64(al, old, lr), air_as_f64(al, rhs, rr), lr);
    return air_emit(al, (raw_unsigned(lr) || raw_unsigned(rr)) ? AIR_UMOD : AIR_SMOD,
                    AIR_I64, old, rhs, 0, 0, 0);
  default:
    al->err = "bad compound op";
    return 0;
  }
}

static unsigned air_helper_addr(AirLower *al, CCmpCtrl *cc, const char *name,
                                void *host, unsigned arity) {
  if (!al->is_aot) {
#if AIWN_BLOCK_E2K
    void *guest = CL_SymValByName(name);
    if (!guest || guest == host)
      guest = AiwnE2kNativeThunk(al->e2k_heap, host, arity);
    if (!guest) { al->err = "e2k native helper has no valid guest thunk"; return 0; }
    host = guest;
#else
    (void)arity;
#endif
    return air_imm(al, (uint64_t)(uintptr_t)host, AIR_I64);
  }
  if (al->is_aot && cc && cc->backend_user_data5 && name && *name) {
    /* HolyC direct-handoff AOT compiles drain CL_AotAsmRelocCount(), not the C
     * backend's code_misc queue.  Record an IET_IMM_I64 slot directly. */
    int idx = -1;
    for (int i = 0; i < al->ndata; i++) {
      if (al->data[i].kind == DK_AOT_SYM && al->data[i].sym_name &&
          !strcmp(al->data[i].sym_name, name)) {
        idx = i;
        break;
      }
    }
    if (idx < 0) {
      DataItem *d = air_data_add(al, DK_AOT_SYM, 8, NULL);
      if (!d || !air_data_push(al, d, NULL, 8)) {
        al->err = "helper aot slot oom";
        return 0;
      }
      d->sym_name = name;
      idx = al->ndata - 1;
    }
    unsigned slot = air_emit(al, AIR_DATA_ADDR, AIR_I64, 0, 0, 0, idx, 0);
    return air_load_mem(al, slot, RT_I64i);
  }
  CCodeMisc *m = CL_RelocMiscForName(cc, name);
  if (!m) { al->err = "helper reloc misc missing"; return 0; }
  int idx = air_ensure_zero_data(al, DK_RELOC, m, 8);
  unsigned slot = air_emit(al, AIR_DATA_ADDR, AIR_I64, 0, 0, 0, idx, 0);
  return air_load_mem(al, slot, RT_I64i);
}

static unsigned air_emit_call(AirLower *al, unsigned callee, int is_short,
                              int short_data_idx, const AirCallArg *args,
                              unsigned nargs, int ret_f64, int is_vararg,
                              int has_vargc_val, int vargc_imm, unsigned vargc_val) {
  AirFunction *f = &al->f;
  if (f->ncalls == f->callcap) {
    unsigned nc = f->callcap ? f->callcap * 2 : 16;
    AirCall *p = (AirCall *)realloc(f->calls, nc * sizeof *p);
    if (!p) { al->err = "oom calls"; return 0; }
    f->calls = p;
    f->callcap = nc;
  }
  if (f->ncall_args + nargs > f->call_argcap) {
    unsigned nc = f->call_argcap ? f->call_argcap * 2 : 32;
    while (nc < f->ncall_args + nargs) nc *= 2;
    AirCallArg *p = (AirCallArg *)realloc(f->call_args, nc * sizeof *p);
    if (!p) { al->err = "oom call_args"; return 0; }
    f->call_args = p;
    f->call_argcap = nc;
  }
  unsigned cid = f->ncalls++;
  AirCall *c = &f->calls[cid];
  *c = (AirCall){
      .arg_start = f->ncall_args,
      .nargs = nargs,
      .ret_f64 = (uint8_t)(ret_f64 != 0),
      .is_vararg = (uint8_t)(is_vararg != 0),
      .is_short = (uint8_t)is_short,
      .has_vargc_val = (uint8_t)(has_vargc_val != 0),
      .short_data_idx = short_data_idx,
      .vargc_imm = vargc_imm,
      .vargc_val = vargc_val,
      .sysv_ret_abi = 0,
      .sysv_ret_offset = 0,
  };
  if (nargs) {
    memcpy(&f->call_args[f->ncall_args], args, nargs * sizeof *args);
    f->ncall_args += nargs;
  }
  return air_emit(al, AIR_CALL, ret_f64 ? AIR_F64 : AIR_I64,
                  is_short ? 0 : callee, 0, 0, (int)cid, 0);
}

/* These calls are generated by the backend, not resolved from a user
 * expression. CL_Sin/CL_Cos/CL_Tan/CL_Atan/CL_Pow never write caller memory
 * or frame slots in either AOT or JIT. */
static void air_mark_bootstrap_read_only(AirLower *al, unsigned call,
                                          const char *name) {
  if (al->err) return;
  AirCall *c = &al->f.calls[al->f.v[call].aux];
  if (!al->is_aot || (al->bootstrap_licm == 3 && AiwnBootstrapReadOnlyImport(name))) {
    c->frame_read_only = 1;
    c->mem_read_only = 1;
  }
}

static int al_wasm_mode(const AirLower *al) {
  return AIWN_ARCH_WASM || (AIWN_WASM_HCRT_C && al->is_aot);
}

static unsigned air_alloc_extra_frame(AirLower *al, int bytes) {
  int aligned = (bytes + 15) & ~15;
  if (aligned < 16) aligned = 16;
  int off = al->f.extra_frame;
  al->f.extra_frame += aligned;
  /* Extra frame lives directly above HolyC neg_span: offset from frame_base is
     +neg_span_aligned + off. Wait: in x64_layout.h:
     extra_base_disp = -(saved + pins + vars + spills + extra_aligned)
     frame_base_disp = extra_base_disp - h_neg
     So extra_base_disp - frame_base_disp = +h_neg!
     We compute offset relative to frame_base AFTER neg_span is known (which IS
     known during pre-scan before lowering starts!). */
  if (al_wasm_mode(al)) {
    /* Aux == 1 is a temporary tag, normalized before AIR emission. */
    return air_emit(al, AIR_FRAME_ADDR, AIR_I64, 0, 0, 0, 1, (uint64_t)off);
  }
  int h_neg = (al->f.neg_span + 16 + 15) & ~15;
  return air_emit(al, AIR_FRAME_ADDR, AIR_I64, 0, 0, 0, 0, (uint64_t)(int64_t)(h_neg + off));
}

#if AIWN_BLOCK_NATIVE
int64_t CL_TierOwnerGeneration(const void *entry, const void *heap);
#endif
#include "x64_holyc_regva.inc"
#include "hcrt_llvm_lto.inc"


static int air_pin_slot_for(const AirLower *al, int target) {
  if (target < 0) return -1;
  for (int p = 0; p < al->f.npins; p++)
    if (al->f.pin_regs[p] == target) return p;
  return -1;
}

static AirVal air_select_val(AirLower *al, unsigned cond, AirVal *tv, AirVal *fv,
                             int raw, uint32_t origin) {
  if (is_f64(raw)) {
    unsigned tf = air_ensure_f64(al, tv), ff = air_ensure_f64(al, fv);
    return av_r(air_emit(al, AIR_SELECT, AIR_F64, cond, tf, ff, 1, 0),
                RT_F64, 1, origin);
  }
  unsigned ti = air_ensure_bits(al, tv), fi = air_ensure_bits(al, fv);
  return av_r(air_emit(al, AIR_SELECT, AIR_I64, cond, ti, fi, 1, 0),
              raw ? raw : RT_I64i, 0, origin);
}

static unsigned air_load_lval_or_bits(AirLower *al, AirVal *lhs, int raw) {
  if (lhs->kind == AVK_LVALUE) {
    unsigned addr = air_lval_addr(al, lhs);
    if (!lhs->is_frame) air_emit_bounds(al, addr, raw_bytes(raw));
    return air_load_mem(al, addr, raw);
  }
  return air_ensure_bits(al, lhs);
}

static void air_extract_vargc(AirLower *al, const CLIrArray *ir, uint32_t n,
                              const AirVal *pv, const unsigned *ba,
                              int orig_nargs, int *has_val, int *imm,
                              unsigned *val, int allow_unclamped_jvm) {
  *has_val = 0; *imm = 0; *val = 0;
  int ai = orig_nargs - 2;
  const CLFlatNode *an = (ai >= 0 && ai < orig_nargs && pv[ai].origin < n)
                             ? CL_IrNode(ir, pv[ai].origin) : NULL;
  if (an && (an->op == IC_I64 || an->op == IC_F64)) {
    int64_t cnt = (int64_t)an->integer;
    *imm = (int)(cnt < 0 ? 0 : cnt > 256 ? 256 : cnt);
    return;
  }
  unsigned vr = ba[ai];
#if AIWN_BLOCK_NATIVE
  if (allow_unclamped_jvm && al->jvm_image) {
    *val = vr;
  } else
#else
  (void)allow_unclamped_jvm;
#endif
  {
    unsigned lim = air_imm(al, 256, AIR_I64);
    unsigned gt = air_emit(al, AIR_ICMP, AIR_I64, vr, lim, 0, AIR_CC_SGT, 0);
    *val = air_emit(al, AIR_SELECT, AIR_I64, gt, lim, vr, 0, 0);
  }
  *has_val = 1;
}

static int air_swap_fn_body(AirFunction *dst, const AirFunction *src,
                            int copy_meta) {
  free(dst->v);
  free(dst->block);
  dst->v = src->v;
  dst->block = src->block;
  dst->nv = src->nv;
  dst->nb = src->nb;
  dst->vcap = src->vcap;
  dst->bcap = src->bcap;
  if (copy_meta) {
    dst->frame_size = src->frame_size;
    dst->target_features = src->target_features;
  }
  return 1;
}

static int air_op_is_pure_select_arm(int op) {
  switch (op) {
  case IC_I64: case IC_F64: case IC_STR: case IC_CHR:
  case IC_BASE_PTR: case IC_IREG: case IC_FREG: case IC_ADDR_OF:
  case IC_ADD: case IC_SUB: case IC_MUL: case IC_AND: case IC_OR:
  case IC_XOR: case IC_LSH: case IC_RSH: case IC_NEG: case IC_POS:
  case IC_BNOT: case IC_LNOT: case IC_TO_I64: case IC_TO_F64:
  case IC_TO_BOOL: case IC_EQ_EQ: case IC_NE: case IC_LT: case IC_GT:
  case IC_LE: case IC_GE: case IC_MIN_I64: case IC_MAX_I64:
  case IC_MIN_U64: case IC_MAX_U64: case IC_MIN_F64: case IC_MAX_F64:
  case IC_ABS: case IC_SQR: case IC_SELECT: case IC_SIGN_I64:
    return 1;
  default:
    return 0;
  }
}

static int air_lower_full(AirLower *al, CCmpCtrl *cc, const CLIrArray *ir,
                          const CLFuncInfo *info, int jvm_return_raw) {
#define FLAT_AT(i) CL_IrNode(ir, (uint32_t)(i))
#define FLAT_PREV(i) CL_IrNode(ir, CL_IrPrevExec(ir, (uint32_t)(i)))
  int n = ir->n_order;
  int saw_frame_escape = 0;
  uint64_t value_args =
#if AIWN_BLOCK_NATIVE
      al->jvm_image ? 0 :
#endif
      CL_PrepareValueArgs(cc, info);
  int struct_addr_mode = (aiwn_env_snapshot().cir_struct_addr && !AiwnCirLegacyOpt()) ? 1 : -1;
  al->is_aot = info->is_aot != 0;
  al->strings_on_heap = info->strings_on_heap != 0;
  al->f.is_aot = al->is_aot;
  al->f.frame_size = info->frame_size > 0 ? (int)info->frame_size : 0;

  /* Declared function lookup (matching declared_fun in calls.inc) */
  const char *aot_fname = al->is_aot ? (const char *)(uintptr_t)cc->backend_user_data0 : NULL;
  CHashFun *decl_fun = (CHashFun *)cc->cur_fun;
  if (!decl_fun && aot_fname && Fs && Fs->hash_table) {
    CHash *h = HashFind((char *)aot_fname, Fs->hash_table, HTT_FUN, 1);
    if (h) decl_fun = (CHashFun *)h;
  }
  const char *self_name = al->is_aot ? aot_fname : CL_CurFuncName(cc);
  int is_void_ret = decl_fun && decl_fun->return_class &&
                    decl_fun->return_class->raw_type == RT_U0;
  al->f.has_setjmp = 0;
  al->ret_f64 = jvm_return_raw == RT_F64 || fun_ret_f64(decl_fun);
#if AIWN_BLOCK_NATIVE
  /* The borrowed HolyC JIT body has prologue IR but no C cur_fun.
   * Classify returns from its declared type, not the last expression;
   * an executable top-level thunk still uses the integer result ABI. */
  if (!al->is_aot && cc->backend_user_data4) {
    int hr = air_holyc_result(cc);
    al->ret_f64 = hr == RT_F64;
    if (!decl_fun) is_void_ret = (hr == RT_U0);
  }
#endif
  al->f.ret_f64 = al->ret_f64;
  int vararg_p = info->is_vargs || fun_is_vargs(decl_fun);
  al->f.is_vararg = vararg_p;

#if !AIWN_ARCH_WASM
  if (aiwn_bc_base && !al->is_aot) {
    al->f.bc_base = (uint64_t)aiwn_bc_base;
    al->f.bc_span = (uint64_t)aiwn_bc_span;
    al->f.bc_shadow = (uint64_t)(uintptr_t)aiwn_bc_shadow;
    al->f.bc_fail_fn = (uint64_t)(uintptr_t)&AiwnBoundsFail;
  }
#endif

  /* ---- Pass 1: compact execution order + pre-scan metadata ---- */
  int nodes_stk[256];
  int *nodes = n <= 256 ? nodes_stk : (int *)malloc((size_t)n * sizeof *nodes);
  if (!nodes) { al->err = "oom nodes"; return 0; }
  int nnodes = 0;
  int has_pinned = 0, regvar_regs[AIWN_MAX_REG_VAR + 1] = {0}, label_nodes = 0;
  int has_data_nodes = 0, has_sub_call = 0, has_sc = 0, has_relcmp = 0;
  int64_t statics_size = 0, min_off = 0;
  int dbg_min = 0, dbg_max = 0;
  unsigned argc = info->param_count > 0 ? (unsigned)info->param_count : 0;
  uint32_t pro_args_stk[32];
  uint32_t *pro_args = (!info->has_cur_fun && argc > 32)
      ? (uint32_t *)malloc((size_t)argc * sizeof *pro_args)
      : pro_args_stk;
  if (!pro_args) { if (nodes != nodes_stk) free(nodes); al->err = "oom pro_args"; return 0; }
  unsigned npro_args = 0;
  for (uint32_t w = 1; w < (uint32_t)n; w++) {
    if (!ir->order[w]) continue;
    nodes[nnodes++] = (int)w;
    const CLFlatNode *nd = FLAT_AT(w);
    if (!info->has_cur_fun &&
        (nd->op == __IC_ARG || nd->op == IC_GET_VARGS_PTR)) {
      if (npro_args < argc) pro_args[npro_args] = w;
      npro_args++;
    }
    if (nd->line > 0) {
      if (!dbg_min || nd->line < dbg_min) dbg_min = nd->line;
      if (nd->line > dbg_max) dbg_max = nd->line;
    }
    if (nd->op == IC_LABEL && CL_NODE_MISC(nd)) label_nodes++;
    else if (nd->op == IC_STR || nd->op == IC_RELOC || nd->op == IC_GLOBAL ||
             nd->op == IC_BOUNDED_SWITCH || nd->op == IC_UNBOUNDED_SWITCH)
      has_data_nodes = 1;
    else if (nd->op == IC_SUB_CALL) has_sub_call = 1;
    else if (nd->op == IC_AND_AND || nd->op == IC_OR_OR) has_sc = 1;
    else if (is_relcmp(nd->op)) has_relcmp = 1;
    if (nd->op == IC_RAW_BYTES) {
      uint64_t cregs = 0, cmeta = 0;
      int valid = AirAsmContractFind((const void *)(uintptr_t)nd->integer,
                                     &cregs, &cmeta) &&
                  ((cmeta >> 24) & 1);
      if (!valid || ((cmeta >> 16) & 3) != 0)
        al->has_mem_asm = 1;
    }
    if ((nd->op == IC_IREG || nd->op == IC_FREG) &&
        nd->integer == (uint64_t)AIWN_PINNED_R15) {
#if AIWN_BLOCK_RISC
      regvar_regs[15] = 1;
#elif AIWN_BLOCK_S390X
      /* s390x ELF reserves r15 for SP; ignore legacy R15 pinning requests. */
#else
      has_pinned = 1;
#endif
    }
    if (nd->op == IC_FS || nd->op == IC_GS) has_pinned = 1;
    if (nd->op == IC_IREG || nd->op == IC_FREG) {
      int64_t id = (int64_t)nd->integer;
      if (id < AIWN_REGVAR_BASE) {
        if (AIWN_BLOCK_E2K || al_wasm_mode(al)) {
          al->err = "explicit reg/noreg variables are unavailable on this target";
          return 0;
        }
        int64_t k = AIWN_REGVAR_BASE - id;
        if (k >= 0 && k <= AIWN_MAX_REG_VAR && aiwn_regvar_valid((int)k) &&
            (!AIWN_ARCH_X86_64 || (k != 4 && k != 5)))
          regvar_regs[k] = 1;
      }
    }
    if (nd->op == __IC_STATICS_SIZE && (int64_t)nd->integer > statics_size)
      statics_size = (int64_t)nd->integer;
    if (nd->op == IC_BASE_PTR && (int64_t)nd->integer < min_off)
      min_off = (int64_t)nd->integer;
  }
  al->f.neg_span = (int)(-min_off);
  al->dbg_min = dbg_min;
  al->dbg_max = dbg_max;

  if (!AIWN_BLOCK_E2K && !al_wasm_mode(al)) {
    for (int r = 0; r <= AIWN_MAX_REG_VAR; r++) {
      if (!aiwn_regvar_valid(r)) continue;
      if (!regvar_regs[r] && !(has_pinned && (AIWN_PINNED_GPR != 0) && r == AIWN_PINNED_GPR)) continue;
      al->f.pin_regs[al->f.npins++] = r;
    }
  }
  al->has_reg_spec = (info->has_explicit_reg != 0) || (al->f.npins > 0);

  /* ---- Data pre-scan (statics, strings, relocs, globals, AOT jmptabs) ---- */
  if (statics_size > 0) {
    DataItem *d = air_data_add(al, DK_BYTES, 8, NULL);
    air_data_push(al, d, NULL, (size_t)statics_size);
    al->statics_idx = (size_t)(al->ndata - 1);
  }
  if (has_data_nodes)
  for (int k = 0; k < nnodes; k++) {
    const CLFlatNode *nd = FLAT_AT(nodes[k]);
    if (nd->op == IC_STR && !al->strings_on_heap && CL_NODE_MISC(nd) &&
        air_find_data(al, DK_BYTES, (CCodeMisc *)CL_NODE_MISC(nd)) < 0) {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      DataItem *d = air_data_add(al, DK_BYTES, 1, m);
      int64_t len = CL_MiscStrLen(m);
      if (len > 0 && CL_MiscStr(m)) air_data_push(al, d, CL_MiscStr(m), (size_t)len);
    }
    if (nd->op == IC_RELOC && CL_NODE_MISC(nd) &&
        air_find_data(al, DK_RELOC, (CCodeMisc *)CL_NODE_MISC(nd)) < 0) {
      DataItem *d = air_data_add(al, DK_RELOC, 8, (CCodeMisc *)CL_NODE_MISC(nd));
      air_data_push(al, d, NULL, 8);
    }
    if (nd->op == IC_GLOBAL && CL_NODE_MISC(nd)) {
      CHashGlblVar *g = (CHashGlblVar *)CL_NODE_MISC(nd);
      int kind = CL_GlobalKind(g);
      void *p = CL_GlobalPtr(g);
      if ((kind == 2 && (al->is_aot || !p)) ||
          (kind == 1 && !aiwn_valid_call_target(p, al->is_aot))) {
        CCodeMisc *m = CL_GlobalRelocMisc(cc, g);
        if (m && air_find_data(al, DK_RELOC, m) < 0) {
          DataItem *d = air_data_add(al, DK_RELOC, 8, m);
          air_data_push(al, d, NULL, 8);
        }
      }
    }
    // e2k's AIR_SWITCH emitter owns its branches; it does not consume the
    // old host-format jump-table side allocation from CCodeMisc.
    if (!AIWN_BLOCK_E2K && al->is_aot &&
        (nd->op == IC_BOUNDED_SWITCH || nd->op == IC_UNBOUNDED_SWITCH) &&
        CL_NODE_MISC(nd)) {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int64_t cnt = CL_MiscJmpCount(m);
      if (cnt > 0 && air_find_data(al, DK_JMPTAB, m) < 0) {
        DataItem *d = air_data_add(al, DK_JMPTAB, 8, m);
        air_data_push(al, d, NULL, (size_t)cnt * 8);
      }
    }
  }

  /* ---- Parameters metadata ---- */
  al->f.argc = argc;
  if (argc > al->f.param_cap) {
    unsigned nc = argc < 16 ? 16 : argc * 2;
    uint8_t *p = (uint8_t *)realloc(al->f.param_f64, nc);
    if (!p) { if (pro_args != pro_args_stk) free(pro_args); if (nodes != nodes_stk) free(nodes); al->err = "oom params"; return 0; }
    al->f.param_f64 = p;
    al->f.param_cap = nc;
  }
  int praw_stk[32] = {0};
  int *praw = argc > 32 ? (int *)calloc(argc, sizeof *praw) : praw_stk;
  int pkind_stk[32], *pkind = argc > 32 ? (int *)calloc(argc, sizeof *pkind) : pkind_stk;
  int64_t poff_stk[32], *poff = argc > 32 ? (int64_t *)calloc(argc, sizeof *poff) : poff_stk;
  if (info->has_cur_fun) {
    CL_FunMemberParams(cc, argc, praw, pkind, poff);
    for (unsigned i = 0; i < argc; i++)
      al->f.param_f64[i] = (uint8_t)(praw[i] == RT_F64);
  } else {
    for (unsigned i = 0; i < argc; i++) {
      uint32_t argi = i < npro_args ? pro_args[i] : CL_NODE_NONE;
      praw[i] = (argi > 1 && argi < (uint32_t)n) ? FLAT_PREV(argi)->raw : RT_I64i;
      al->f.param_f64[i] = (uint8_t)(praw[i] == RT_F64);
    }
  }

  /* ---- Control-flow pre-scan (labels, sub_call, short-circuit &&/||, relcmp chains) ---- */
  if (label_nodes > 8) {
    int cap = 16;
    while (cap < 2 * label_nodes) cap *= 2;
    if (cap > al->label_map_cap) {
      free(al->label_map);
      al->label_map = (int *)calloc((size_t)cap, sizeof *al->label_map);
      al->label_map_cap = cap;
    } else {
      memset(al->label_map, 0, (size_t)al->label_map_cap * sizeof *al->label_map);
    }
  }
  if (label_nodes > 0)
  for (int k = 0; k < nnodes; k++) {
    const CLFlatNode *nd = FLAT_AT(nodes[k]);
    if (nd->op != IC_LABEL || !CL_NODE_MISC(nd)) continue;
    CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
    int found = air_find_label(al, m);
    if (found < 0) {
      if (al->nlabels == al->labelcap) {
        int nc = al->labelcap ? al->labelcap * 2 : 16;
        void *p = realloc(al->labels, (size_t)nc * sizeof *al->labels);
        if (!p) {
          if (pro_args != pro_args_stk) free(pro_args);
          if (pkind != pkind_stk) free(pkind);
          if (poff != poff_stk) free(poff);
          if (nodes != nodes_stk) free(nodes);
          if (praw != praw_stk) free(praw);
          al->err = "oom labels";
          return 0;
        }
        al->labels = p;
        al->labelcap = nc;
      }
      found = al->nlabels++;
      al->labels[found].m = m;
      al->labels[found].block = UINT32_MAX;
      if (al->label_map) air_label_map_insert(al, m, found);
    }
    al->labels[found].last_k = k;
  }

  int *sub_ids = NULL;
  unsigned *sub_cont_blk = NULL;
  int nsub = 0;
  if (has_sub_call) {
    sub_ids = (int *)calloc((size_t)nnodes + 1, sizeof *sub_ids);
    sub_cont_blk = (unsigned *)calloc((size_t)nnodes + 1, sizeof *sub_cont_blk);
    for (int k = 0; k < nnodes; k++)
      if (FLAT_AT(nodes[k])->op == IC_SUB_CALL) sub_ids[k] = ++nsub;
  }

  int *sc_kind = NULL, *sc_op_at = NULL;
  unsigned *sc_phi = NULL, *sc_after_fix = NULL, *sc_skip_fix = NULL;
  if (has_sc) {
    sc_kind = (int *)calloc((size_t)nnodes + 1, sizeof *sc_kind);
    sc_op_at = (int *)calloc((size_t)nnodes + 1, sizeof *sc_op_at);
    int *sc_op_for_rhs = (int *)calloc((size_t)nnodes + 1, sizeof *sc_op_for_rhs);
    sc_phi = (unsigned *)calloc((size_t)nnodes + 1, sizeof *sc_phi);
    sc_after_fix = (unsigned *)calloc((size_t)nnodes + 1, sizeof *sc_after_fix);
    sc_skip_fix = (unsigned *)calloc((size_t)nnodes + 1, sizeof *sc_skip_fix);
    int *sim = (int *)malloc((size_t)(nnodes > 0 ? nnodes : 1) * sizeof *sim);
    int top = 0, sim_base[64], sim_beg[64], sim_d = 0;
    for (int k = 0; k < nnodes; k++) {
      const CLFlatNode *nd = FLAT_AT(nodes[k]);
      if (nd->op == IC_NOP && (nd->flags & ICF_SCOPE_MASK)) {
        if ((nd->flags & ICF_SCOPE_BEGIN) && sim_d < 64) {
          sim_base[sim_d] = top; sim_beg[sim_d] = k; sim_d++;
        } else if (nd->flags & (ICF_SCOPE_YIELD | ICF_SCOPE_DROP)) {
          top = sim_d > 0 ? sim_base[sim_d - 1] : 0;
        } else if (nd->flags & ICF_SCOPE_LOAD) {
          sim[top++] = k;
        }
        continue;
      }
      if (nd->op == IC_SCOPE_END) {
        int beg = k;
        if (sim_d > 0) { sim_d--; top = sim_base[sim_d]; beg = sim_beg[sim_d]; }
        sim[top++] = beg;
        continue;
      }
      if (nd->op == IC_LABEL) {
        top = sim_d > 0 ? sim_base[sim_d - 1] : 0;
        continue;
      }
      int pop, push;
      rpn_arity(nd->op, nd->length, &pop, &push);
      if ((nd->op == IC_AND_AND || nd->op == IC_OR_OR) && top >= 2) {
        int rhs = sim[top - 1];
        sc_kind[rhs] = nd->op;
        sc_op_for_rhs[rhs] = k + 1;
      }
      if (pop > 0 && pop <= top) {
        int start = sim[top - pop];
        top -= pop;
        for (int j = 0; j < push; j++) sim[top++] = start;
      } else {
        for (int j = 0; j < push; j++) sim[top++] = k;
      }
    }
    free(sim);
    for (int i = 0; i < nnodes; i++)
      if (sc_op_for_rhs[i]) sc_op_at[sc_op_for_rhs[i] - 1] = i + 1;
    free(sc_op_for_rhs);
  }

  unsigned char *chain = NULL;
  if (has_relcmp) {
    chain = (unsigned char *)calloc((size_t)n + 1, 1);
    for (int k = 0; k < nnodes; k++) {
      int r = nodes[k];
      if (!is_relcmp(FLAT_AT(r)->op) || r <= 1) continue;
      uint32_t nx = CL_IrPrevExec(ir, (uint32_t)r);
      uint32_t nxt = nx == CL_NODE_NONE ? CL_NODE_NONE : CL_IrLink(ir, FLAT_AT(nx)->fwd);
      if (nxt == CL_NODE_NONE || nxt >= (uint32_t)n || !is_relcmp(FLAT_AT(nxt)->op)) continue;
      uint32_t a1 = CL_IrLink(ir, FLAT_AT(r)->arg1);
      if (a1 != CL_NODE_NONE && a1 < (uint32_t)n) chain[a1] = 1;
    }
  }

  /* Patch list for forward jumps to CIR labels (label_idx -> block patched after loop) */
  struct { unsigned blk; int label_idx; } *lbl_patches = NULL;
  int nlbl_patches = 0, lbl_patch_cap = 0;
  /* Patch list for AIR_LADDR (value idx -> label_idx) */
  struct { unsigned val_id; int label_idx; } *laddr_patches = NULL;
  int nladdr_patches = 0;
  /* Patch list for IC_SUB_RET branches (blk -> sub_k) */
  struct { unsigned blk; int sub_k; } *sub_patches = NULL;
  int nsub_patches = 0, sub_patch_cap = 0;

#define ADD_LBL_PATCH(BLK, LI) do { \
  if (nlbl_patches == lbl_patch_cap) { \
    lbl_patch_cap = lbl_patch_cap ? lbl_patch_cap * 2 : 32; \
    lbl_patches = realloc(lbl_patches, (size_t)lbl_patch_cap * sizeof *lbl_patches); \
  } \
  lbl_patches[nlbl_patches].blk = (BLK); \
  lbl_patches[nlbl_patches].label_idx = (LI); \
  nlbl_patches++; \
} while (0)

#define ADD_LADDR_PATCH(VID, LI) do { \
  if (nladdr_patches == laddr_patch_cap) { \
    laddr_patch_cap = laddr_patch_cap ? laddr_patch_cap * 2 : 16; \
    laddr_patches = realloc(laddr_patches, (size_t)laddr_patch_cap * sizeof *laddr_patches); \
  } \
  laddr_patches[nladdr_patches].val_id = (VID); \
  laddr_patches[nladdr_patches].label_idx = (LI); \
  nladdr_patches++; \
} while (0)

  /* ---- Entry block & prologue parameter stores ---- */
#if AIWN_BLOCK_NATIVE
  AirCallArg argv_pair[2] = {0};
#endif
  al->cur_block = air_new_block(al);
  al->sealed = 0;
  if (nsub > 0) {
    al->sub_ret_var = air_new_var(al, AIR_I64);
    air_vset(al, al->sub_ret_var, air_imm(al, 0, AIR_I64));
  }

  if (info->has_cur_fun) {
    for (unsigned i = 0; i < argc; i++) {
      int kind = pkind[i], raw = praw[i];
      int64_t off = poff[i];
      int isf = praw[i] == RT_F64;
      unsigned av = air_emit(al, AIR_ARG, isf ? AIR_F64 : AIR_I64, 0, 0, 0, 0, i);
#if AIWN_BLOCK_NATIVE
      if (al->jvm_image && info->is_vargs && argc >= 2 && i >= argc-2)
        argv_pair[i-(argc-2)].val = av;
#endif
      AirVal dest;
      if (kind == 0) {
        dest = CIR_UsesValueArg(value_args, i)
                   ? av_var(air_reg_var(al, raw == RT_F64, INT64_MIN + CIR_VALUE_ARG_BIAS + i), raw, 0)
                   : av_frame(-off, raw, 0);
      } else if (kind == 1) {
        int pslot = air_pin_slot_for(al, (int)off);
        dest = pslot >= 0 ? av_pin((int)off, pslot, raw, 0)
                          : av_var(air_reg_var(al, 0, off), raw, 0);
      } else if (kind == 2) {
        dest = av_var(air_reg_var(al, 1, off), raw, 0);
      } else {
        al->err = "bad member slot kind";
        goto fail;
      }
      air_store_lvalue(al, &dest, raw, av, isf);
      if (info->is_vargs && i == argc - 1) {
        al->argv_var = air_new_var(al, AIR_I64);
        air_vset(al, al->argv_var, av);
        al->has_argv_var = 1;
      }
    }
  } else {
    if ((int64_t)npro_args != info->param_count) { al->err = "prologue arg mismatch"; goto fail; }
    for (unsigned i = 0; i < argc; i++) {
      uint32_t argi = pro_args[i];
      if (argi == CL_NODE_NONE || argi <= 1 || argi >= (uint32_t)n) {
        al->err = "prologue arg out of range";
        goto fail;
      }
      const CLFlatNode *dn = FLAT_PREV(argi);
      int raw = dn->raw;
      int isf = praw[i] == RT_F64;
      unsigned av = air_emit(al, AIR_ARG, isf ? AIR_F64 : AIR_I64, 0, 0, 0, 0, i);
#if AIWN_BLOCK_NATIVE
      if (al->jvm_image && info->is_vargs && argc >= 2 && i >= argc-2)
        argv_pair[i-(argc-2)].val = av;
#endif
      AirVal dest;
      if (dn->op == IC_BASE_PTR) {
        dest = CIR_UsesValueArg(value_args, i)
                   ? av_var(air_reg_var(al, raw == RT_F64, INT64_MIN + CIR_VALUE_ARG_BIAS + i), raw, 0)
                   : av_frame(-(int64_t)dn->integer, raw, 0);
      } else if (dn->op == IC_IREG) {
        int64_t id = (int64_t)dn->integer;
        int target = -1;
        if (id < AIWN_REGVAR_BASE && id >= AIWN_REGVAR_BASE - AIWN_MAX_REG_VAR) {
          int k = (int)(AIWN_REGVAR_BASE - id);
          if (aiwn_regvar_valid(k)) target = k;
        } else if (id == AIWN_PINNED_R15) {
          target = 15;
        }
        int pslot = air_pin_slot_for(al, target);
        dest = pslot >= 0 ? av_pin(target, pslot, raw, 0)
                          : av_var(air_reg_var(al, 0, id), raw, 0);
      } else if (dn->op == IC_FREG) {
        dest = av_var(air_reg_var(al, 1, (int64_t)dn->integer), raw, 0);
      } else {
        al->err = "unsupported prologue dest";
        goto fail;
      }
      if (FLAT_AT(argi)->op == IC_GET_VARGS_PTR ||
          (info->is_vargs && i == argc - 1)) {
        al->argv_var = air_new_var(al, AIR_I64);
        air_vset(al, al->argv_var, av);
        al->has_argv_var = 1;
      }
      air_store_lvalue(al, &dest, raw, av, isf);
    }
  }

#if AIWN_BLOCK_NATIVE
  // Check the *original* pair even for a count-only callee. Do not rely on
  // a later vector load happening to detect a stale or mismatched argument.
  if (al->jvm_image && info->is_vargs && argc >= 2)
    air_emit_call(al, 0, 1, JVM_REQUIRE_ARGV, argv_pair, 2, 0, 0, 0, 0, 0);
#endif

  /* ---- Main CIR lowering walk ---- */
  AirVal stack_stk[256];
  AirVal *stack = (nnodes + 16 <= 256) ? stack_stk : (AirVal *)malloc(((size_t)nnodes + 16) * sizeof *stack);
  if (!stack) { al->err = "oom stack"; goto fail; }
  int sp = 0, base_sp = 0, scope_sp[64], scope_d = 0;
  int scope_is_stmt[64], stmt_expr_depth = 0;
  int scope_mode[64]; /* 0=branched, 1=branchless ternary, 2=branchless elvis */
  int scope_skip[64][6];
  unsigned scope_phi[64];
#ifdef AIWN_HAVE_HOLYC_REGVA
  const int regva = holyc_regva_enabled() && holyc_regva_profile_active() &&
                    !al->is_aot && !al->jvm_image;
  HolyRegvaBinding regva_pending = {0};
  unsigned regva_words[REGVA_WORDS] = {0};
#endif
  int native_try_setup = 0;

  for (int k = 0; k < nnodes; k++) {
    if (al->err) goto fail_stack;
    int r = nodes[k];
    const CLFlatNode *nd = FLAT_AT(r);
    int ty = nd->op;
    al->line = nd->line;
    if (al->jvm_image) {
      CCodeMisc *m = ty == IC_LABEL ? (CCodeMisc *)CL_NODE_MISC(nd) : NULL;
      if (m && (m->hi == JVM_TRY_NATIVE_BEGIN || m->hi == JVM_TRY_END))
        native_try_setup = 1;
      if (m && (m->hi == JVM_TRY_BEGIN || m->hi == JVM_TRY_NATIVE_END ||
                m->hi == JVM_TRY_RETURN))
        native_try_setup = 0;
      // Preserve the end label for the table; omit native exception plumbing.
      if (native_try_setup && !(m && m->hi == JVM_TRY_END))
        continue;
    }

    /* Short-circuit merge (&& / ||) */
    if (sc_op_at && sc_op_at[k]) {
      int rhs = sc_op_at[k] - 1;
      if (sp < 1) { al->err = "sc rhs underflow"; goto fail_stack; }
      AirVal rv = stack[--sp];
      unsigned rbool = air_boolify(al, &rv);
      unsigned phi = sc_phi[rhs];
      air_vset(al, phi, rbool);
      air_spill_stack(al, stack, sp, jvm_return_raw != RT_UNDEF);
      if (sc_kind[rhs] == IC_OR_OR) {
        unsigned rhs_end_blk = al->cur_block;
        air_seal_exit(al, AIR_JMP, 0, 0);
        unsigned skip_blk = air_start_block(al);
        al->f.block[sc_skip_fix[rhs]].target = skip_blk;
        air_vset(al, phi, air_imm(al, 1, AIR_I64));
        unsigned after_blk = air_start_block(al);
        al->f.block[rhs_end_blk].target = after_blk;
      } else {
        unsigned after_blk = air_start_block(al);
        al->f.block[sc_after_fix[rhs]].target = after_blk;
      }
      stack[sp++] = av_r(air_vget(al, phi), RT_I64i, 0, (uint32_t)r);
      continue;
    }

    /* Short-circuit begin (&& / ||) */
    if (sc_kind && sc_kind[k]) {
      if (sp < 1) { al->err = "sc lhs underflow"; goto fail_stack; }
      AirVal lhs = stack[--sp];
      unsigned c = air_boolify(al, &lhs);
      unsigned phi = air_new_var(al, AIR_I64);
      sc_phi[k] = phi;
      air_spill_stack(al, stack, sp, jvm_return_raw != RT_UNDEF);
      if (sc_kind[k] == IC_AND_AND) {
        unsigned br_blk = al->cur_block;
        air_seal_exit(al, AIR_JNZ, c, 0); /* target = rhs_blk */
        /* skip block (lhs == 0 -> phi = 0; jmp after) */
        air_start_block(al);
        air_vset(al, phi, air_imm(al, 0, AIR_I64));
        sc_after_fix[k] = al->cur_block;
        air_seal_exit(al, AIR_JMP, 0, 0);
        unsigned rhs_blk = air_start_block(al);
        al->f.block[br_blk].target = rhs_blk;
      } else {
        sc_skip_fix[k] = al->cur_block;
        air_seal_exit(al, AIR_JNZ, c, 0); /* target = skip_blk (at merge) */
        air_start_block(al);
      }
    }

    if (scope_d > 0 && scope_mode[scope_d - 1] > 0) {
      int *sk = scope_skip[scope_d - 1];
      if (k == sk[0] || k == sk[1] || k == sk[2] || k == sk[3] || k == sk[4] || k == sk[5] ||
          (scope_mode[scope_d - 1] == 1 && k == sk[5] + 1))
        continue;
    }

    if (ty == IC_LABEL) {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int li = air_find_label(al, m);
      if (li >= 0 && al->labels[li].last_k == k) {
        unsigned blk = air_start_block(al);
        al->labels[li].block = blk;
      }
      sp = base_sp;
      continue;
    }

    switch (ty) {
    case IC_NOP:
      if (nd->flags & ICF_SCOPE_MASK) {
        if (nd->flags & ICF_SCOPE_BEGIN) {
          if (scope_d >= 64) { al->err = "scope depth overflow"; goto fail_stack; }
          int is_st = (nd->flags & ICF_SCOPE_STMT) != 0;
          int bmode = 0, sk0 = -1, sk1 = -1, sk2 = -1, sk3 = -1, sk4 = -1, sk5 = -1;
          /* Auto-lower pure, non-trapping ternaries & Elvis straight to branchless AIR_SELECT! */
          if (!is_st && !al->jvm_image && (!sc_kind || !sc_kind[k])) {
            int lim = k + 40 < nnodes ? k + 40 : nnodes;
            int kend = -1, nest = 0;
            for (int j = k + 1; j < lim; j++) {
              const CLFlatNode *jn = FLAT_AT(nodes[j]);
              if (jn->op == IC_NOP && (jn->flags & ICF_SCOPE_BEGIN)) { nest++; break; }
              if (jn->op == IC_SCOPE_END) { kend = j; break; }
              if (sc_kind && sc_kind[j]) { nest++; break; }
              if (sc_op_at && sc_op_at[j]) { nest++; break; }
            }
            if (nest == 0 && kend > k + 5) {
              /* Check pure ternary: ... LNOT GOTO_IF(lf) [arm_t] YIELD GOTO(le) LABEL(lf) [arm_f] YIELD LABEL(le) SCOPE_END */
              int kle = kend - 1, kyf = kend - 2;
              if (FLAT_AT(nodes[kle])->op == IC_LABEL &&
                  FLAT_AT(nodes[kyf])->op == IC_NOP && (FLAT_AT(nodes[kyf])->flags & ICF_SCOPE_YIELD)) {
                int klf = -1;
                for (int j = kyf - 1; j > k; j--) {
                  if (FLAT_AT(nodes[j])->op == IC_LABEL) { klf = j; break; }
                }
                if (klf > k + 3 && kyf - klf - 1 <= 12 &&
                    FLAT_AT(nodes[klf - 1])->op == IC_GOTO &&
                    FLAT_AT(nodes[klf - 2])->op == IC_NOP && (FLAT_AT(nodes[klf - 2])->flags & ICF_SCOPE_YIELD)) {
                  int kbr = -1;
                  for (int j = klf - 3; j > k; j--) {
                    if (FLAT_AT(nodes[j])->op == IC_GOTO_IF) { kbr = j; break; }
                  }
                  if (kbr > k + 1 && FLAT_AT(nodes[kbr - 1])->op == IC_LNOT &&
                      (klf - 2) - (kbr + 1) <= 12) {
                    int pure = 1;
                    for (int j = kbr + 1; j < klf - 2 && pure; j++)
                      if (!air_op_is_pure_select_arm(FLAT_AT(nodes[j])->op)) pure = 0;
                    for (int j = klf + 1; j < kyf && pure; j++)
                      if (!air_op_is_pure_select_arm(FLAT_AT(nodes[j])->op)) pure = 0;
                    if (pure) {
                      bmode = 1;
                      sk0 = kbr - 1; sk1 = kbr; sk2 = klf - 2;
                      sk3 = klf - 1; sk4 = klf; sk5 = kyf;
                    }
                  }
                } else if (klf < 0) {
                  /* Check pure Elvis: [arm_a] YIELD LOAD TO_BOOL GOTO_IF(le) [arm_b] YIELD LABEL(le) SCOPE_END */
                  int kbr = -1;
                  for (int j = kyf - 1; j > k; j--) {
                    if (FLAT_AT(nodes[j])->op == IC_GOTO_IF) { kbr = j; break; }
                  }
                  if (kbr >= k + 4 && kyf - kbr - 1 <= 12 &&
                      FLAT_AT(nodes[kbr - 1])->op == IC_TO_BOOL &&
                      FLAT_AT(nodes[kbr - 2])->op == IC_NOP && (FLAT_AT(nodes[kbr - 2])->flags & ICF_SCOPE_LOAD) &&
                      FLAT_AT(nodes[kbr - 3])->op == IC_NOP && (FLAT_AT(nodes[kbr - 3])->flags & ICF_SCOPE_YIELD)) {
                    int pure = 1;
                    for (int j = kbr + 1; j < kyf && pure; j++)
                      if (!air_op_is_pure_select_arm(FLAT_AT(nodes[j])->op)) pure = 0;
                    if (pure) {
                      bmode = 2;
                      sk0 = kbr - 3; sk1 = kbr - 2; sk2 = kbr - 1;
                      sk3 = kbr; sk4 = kyf; sk5 = kle;
                    }
                  }
                }
              }
            }
          }
          scope_is_stmt[scope_d] = is_st;
          if (is_st) stmt_expr_depth++;
          scope_mode[scope_d] = bmode;
          scope_skip[scope_d][0] = sk0; scope_skip[scope_d][1] = sk1;
          scope_skip[scope_d][2] = sk2; scope_skip[scope_d][3] = sk3;
          scope_skip[scope_d][4] = sk4; scope_skip[scope_d][5] = sk5;
          scope_sp[scope_d] = base_sp;
          if (bmode > 0) {
            scope_phi[scope_d] = 0;
            scope_d++;
            /* Mark trailing label (kle) skip for ternary too */
            if (bmode == 1) {
              /* kyf is sk5; kle is kyf+1, handled by checking k == sk5 + 1 below */
            }
          } else {
            air_spill_stack(al, stack, sp, jvm_return_raw != RT_UNDEF);
            unsigned phi = air_new_var(al, AIR_I64);
            air_vset(al, phi, air_imm(al, 0, AIR_I64));
            scope_phi[scope_d] = phi;
            scope_d++;
            base_sp = sp;
          }
        } else if (nd->flags & ICF_SCOPE_YIELD) {
          if (scope_d > 0) {
            if (sp > base_sp) {
              AirVal v = stack[--sp];
              unsigned bits;
              if (is_f64(nd->raw)) {
                unsigned fv = air_ensure_f64(al, &v);
                bits = air_emit(al, AIR_BITCAST_F2I, AIR_I64, fv, 0, 0, 0, 0);
              } else {
                bits = air_ensure_bits(al, &v);
              }
              air_vset(al, scope_phi[scope_d - 1], bits);
            }
            sp = base_sp;
          }
        } else if (nd->flags & ICF_SCOPE_LOAD) {
          if (scope_d > 0) {
            unsigned bits = air_vget(al, scope_phi[scope_d - 1]);
            if (is_f64(nd->raw)) {
              unsigned fv = air_emit(al, AIR_BITCAST_I2F, AIR_F64, bits, 0, 0, 0, 0);
              stack[sp++] = av_r(fv, RT_F64, 1, (uint32_t)r);
            } else {
              stack[sp++] = av_r(bits, nd->raw ? nd->raw : RT_I64i, 0, (uint32_t)r);
            }
          }
        } else if (nd->flags & ICF_SCOPE_DROP) {
          sp = base_sp;
        }
      }
      break;
    case IC_SCOPE_END:
      if (scope_d > 0) {
        int d = --scope_d;
        if (scope_is_stmt[d] && stmt_expr_depth > 0) stmt_expr_depth--;
        int bmode = scope_mode[d];
        if (bmode == 1) {
          if (sp < 3) { al->err = "branchless ternary underflow"; goto fail_stack; }
          AirVal fv = stack[--sp], tv = stack[--sp], cv = stack[--sp];
          stack[sp++] = air_select_val(al, air_boolify(al, &cv), &tv, &fv, nd->raw, (uint32_t)r);
        } else if (bmode == 2) {
          if (sp < 2) { al->err = "branchless elvis underflow"; goto fail_stack; }
          AirVal bv = stack[--sp], av = stack[--sp];
          unsigned cond = air_boolify(al, &av);
          stack[sp++] = air_select_val(al, cond, &av, &bv, nd->raw, (uint32_t)r);
        } else {
          unsigned phi = scope_phi[d];
          sp = base_sp;
          base_sp = scope_sp[d];
          unsigned bits = air_vget(al, phi);
          if (is_f64(nd->raw)) {
            unsigned fv = air_emit(al, AIR_BITCAST_I2F, AIR_F64, bits, 0, 0, 0, 0);
            stack[sp++] = av_r(fv, RT_F64, 1, (uint32_t)r);
          } else {
            stack[sp++] = av_r(bits, nd->raw ? nd->raw : RT_I64i, 0, (uint32_t)r);
          }
        }
      }
      break;
    case IC_SELECT: {
      if (sp < 3) { al->err = "select underflow"; goto fail_stack; }
      AirVal fv = stack[--sp], tv = stack[--sp], cv = stack[--sp];
      stack[sp++] = air_select_val(al, air_boolify(al, &cv), &tv, &fv, nd->raw, (uint32_t)r);
      break;
    }
    case __IC_SET_FRAME_SIZE:
    case __IC_ARG:
    case IC_SUB_PROLOG:
    case IC_LOCK:
      break;

    case __IC_SET_STATIC_DATA: {
      if (al->statics_idx == SIZE_MAX) { al->err = "no statics"; goto fail_stack; }
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int64_t off = CL_MiscInteger(m), len = CL_MiscStrLen(m);
      if (off < 0) off = 0;
      DataItem *d = &al->data[al->statics_idx];
      if (len > 0 && off + len <= (int64_t)d->len)
        memcpy(d->bytes + off, CL_MiscStr(m), (size_t)len);
      else if (len > 0) { al->err = "static data oob"; goto fail_stack; }
      break;
    }

    case IC_LOAD: {
      if (sp < 1) { al->err = "load underflow"; goto fail_stack; }
      AirVal src = stack[--sp];
      unsigned ptr = air_ensure_bits(al, &src);
      stack[sp++] = av_r(air_load_mem(al, ptr, nd->raw), nd->raw, 0, (uint32_t)r);
      break;
    }

    case IC_STORE: {
      if (sp < 2) { al->err = "store underflow"; goto fail_stack; }
      AirVal val = stack[--sp], dest = stack[--sp];
      if (is_f64(nd->raw) && is_f64(val.raw)) {
        unsigned fv = air_ensure_f64(al, &val);
        air_store_lvalue(al, &dest, nd->raw, fv, 1);
      } else {
        unsigned bits = air_ensure_bits(al, &val);
        air_store_lvalue(al, &dest, nd->raw, bits, 0);
      }
      break;
    }

    case IC_FS:
    case IC_GS: {
      if (sp < 1) { al->err = "fs/gs underflow"; goto fail_stack; }
      AirVal op = stack[--sp];
      if (!(op.origin < (uint32_t)n && FLAT_AT(op.origin)->op == IC_I64)) {
        al->err = "fs/gs non-const"; goto fail_stack;
      }
      unsigned sg = air_emit(al, AIR_SEG_LOAD, AIR_I64, 0, 0, 0, ty == IC_GS,
                             (uint64_t)FLAT_AT(op.origin)->integer);
      stack[sp++] = av_r(sg, RT_I64i, 0, (uint32_t)r);
      break;
    }

    case IC_I64:
    case IC_CHR: {
      int raw = nd->raw == RT_F64 ? RT_I64i : nd->raw;
      unsigned v = air_imm(al, (uint64_t)nd->integer, AIR_I64);
      AirVal x = av_r(v, raw, 0, (uint32_t)r);
      int64_t ip = (int64_t)nd->integer;
      if (ip >= 0x10000 && aiwn_valid_call_target((void *)(uintptr_t)ip, al->is_aot))
        x.known_addr = ip;
      stack[sp++] = x;
      break;
    }

    case IC_F64: {
      unsigned v = air_imm(al, (uint64_t)nd->integer, AIR_F64);
      stack[sp++] = av_r(v, RT_F64, 1, (uint32_t)r);
      break;
    }

    case IC_STR: {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      if (al->strings_on_heap) {
        uint64_t addr = m && CL_MiscStr(m) ? (uint64_t)(uintptr_t)CL_MiscStr(m) : 0;
        if (!al_wasm_mode(al))
          CL_MiscStealStr(m);
        stack[sp++] = av_r(air_imm(al, addr, AIR_I64), nd->raw, 0, (uint32_t)r);
      } else {
        int idx = air_find_data(al, DK_BYTES, m);
        if (idx < 0) { al->err = "str data missing"; goto fail_stack; }
        unsigned a = air_emit(al, AIR_DATA_ADDR, AIR_I64, 0, 0, 0, idx, 0);
        stack[sp++] = av_r(a, nd->raw, 0, (uint32_t)r);
      }
      break;
    }

    case IC_BASE_PTR: {
      int arg = value_args ? CIR_ValueArgIndex(nd->length) : -1;
      if (CIR_UsesValueArg(value_args, (unsigned)arg)) {
        unsigned v = air_reg_var(al, nd->raw == RT_F64, INT64_MIN + CIR_VALUE_ARG_BIAS + arg);
        stack[sp++] = av_var(v, nd->raw, (uint32_t)r);
      } else if ((nd->length & ~127) == 0x544c0000) {
        unsigned v=air_reg_var(al, nd->raw == RT_F64, INT64_MIN + (nd->length & 127));
        stack[sp++] = av_var(v,nd->raw,(uint32_t)r);
      } else stack[sp++] = av_frame(-(int64_t)nd->integer, nd->raw, (uint32_t)r);
      break;
    }

    case IC_IREG:
    case IC_FREG: {
      int64_t id = (int64_t)nd->integer;
      int target = -1;
      if (ty == IC_IREG && id < AIWN_REGVAR_BASE &&
          id >= AIWN_REGVAR_BASE - AIWN_MAX_REG_VAR &&
          aiwn_regvar_valid((int)(AIWN_REGVAR_BASE - id))) {
        target = (int)(AIWN_REGVAR_BASE - id);
      } else if (ty == IC_IREG && id == AIWN_PINNED_R15) {
        target = 15;
      }
      int pslot = air_pin_slot_for(al, target);
      if (pslot >= 0)
        stack[sp++] = av_pin(target, pslot, nd->raw, (uint32_t)r);
      else
        stack[sp++] = av_var(air_reg_var(al, ty == IC_FREG, id), nd->raw, (uint32_t)r);
      break;
    }

    case IC_STATIC: {
      unsigned a = air_imm(al, (uint64_t)nd->integer, AIR_I64);
      stack[sp++] = av_l(a, nd->raw, (uint32_t)r);
      break;
    }

    case __IC_STATIC_REF: {
      if (al->statics_idx == SIZE_MAX) { al->err = "no statics"; goto fail_stack; }
      unsigned a = air_emit(al, AIR_DATA_ADDR, AIR_I64, 0, 0, 0,
                            (int)al->statics_idx, (uint64_t)nd->integer);
      stack[sp++] = av_l(a, nd->raw, (uint32_t)r);
      break;
    }

    case IC_GLOBAL: {
      CHashGlblVar *g = (CHashGlblVar *)CL_NODE_MISC(nd);
      int kind = CL_GlobalKind(g);
      if (kind == 1) {
        void *f = CL_GlobalPtr(g);
        if (aiwn_valid_call_target(f, al->is_aot)) {
          unsigned v = air_imm(al, (uint64_t)(uintptr_t)f, AIR_I64);
          AirVal x = av_r(v, RT_FUNC, 0, (uint32_t)r);
          x.known_addr = (int64_t)(uintptr_t)f;
          stack[sp++] = x;
        } else {
          CCodeMisc *m = CL_GlobalRelocMisc(cc, g);
          int idx = air_find_data(al, DK_RELOC, m);
          if (idx < 0) { al->err = "global reloc missing"; goto fail_stack; }
          unsigned slot = air_emit(al, AIR_DATA_ADDR, AIR_I64, 0, 0, 0, idx, 0);
          stack[sp++] = av_r(air_load_mem(al, slot, RT_I64i), RT_FUNC, 0, (uint32_t)r);
        }
      } else if (kind == 2) {
        void *p = CL_GlobalPtr(g);
        if (!al->is_aot && !p) { al->err = "unresolved global"; goto fail_stack; }
        if (al->is_aot || !p) {
          CCodeMisc *m = CL_GlobalRelocMisc(cc, g);
          int idx = air_find_data(al, DK_RELOC, m);
          if (idx < 0) { al->err = "global reloc missing"; goto fail_stack; }
          unsigned slot = air_emit(al, AIR_DATA_ADDR, AIR_I64, 0, 0, 0, idx, 0);
          AirVal lv = av_l(air_load_mem(al, slot, RT_I64i), CL_GlobalRawType(g), (uint32_t)r);
          lv.tbaa_declared = (uint8_t)(CL_GlobalIsScalar(g) ? 1 : 0);
          stack[sp++] = lv;
        } else {
          unsigned a = air_imm(al, (uint64_t)(uintptr_t)p, AIR_I64);
          AirVal lv = av_l(a, CL_GlobalRawType(g), (uint32_t)r);
          lv.tbaa_declared = (uint8_t)(CL_GlobalIsScalar(g) ? 1 : 0);
          stack[sp++] = lv;
        }
      } else {
        al->err = "unknown global kind";
        goto fail_stack;
      }
      break;
    }

    case IC_RELOC: {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int wasm_mode = al_wasm_mode(al);
      /* Wasm symbol slots contain the base only, unlike native AOT. */
      int64_t addend = wasm_mode ? CL_RelocAddend(m) : 0;
      if (!al->is_aot) {
        void *p = CL_RelocJitTarget(m);
        if (p) {
          uint64_t address = (uint64_t)(uintptr_t)p;
          if (wasm_mode)
            address += (uint64_t)addend;
          stack[sp++] = av_r(air_imm(al, address, AIR_I64), nd->raw, 0, (uint32_t)r);
          break;
        }
      }
      int idx = air_find_data(al, DK_RELOC, m);
      if (idx < 0) { al->err = "reloc slot missing"; goto fail_stack; }
      unsigned slot = air_emit(al, AIR_DATA_ADDR, AIR_I64, 0, 0, 0, idx, 0);
      unsigned address = air_load_mem(al, slot, RT_I64i);
      if (wasm_mode && addend)
        address = air_emit(al, AIR_ADD, AIR_I64, address,
                           air_imm(al, (uint64_t)addend, AIR_I64), 0, 0, 0);
      stack[sp++] = av_r(address, nd->raw, 0, (uint32_t)r);
      break;
    }

    case IC_SHORT_ADDR: {
      if (!al->is_aot) { al->err = "short_addr outside AOT"; goto fail_stack; }
      CCodeMisc *sm = (CCodeMisc *)CL_NODE_MISC(nd);
      if (!sm) { al->err = "short_addr no sym"; goto fail_stack; }
      int idx = air_ensure_zero_data(al, DK_SHORT, sm, 8);
      unsigned v;
      if (al_wasm_mode(al)) {
        unsigned address = air_emit(al, AIR_DATA_ADDR, AIR_I64, 0, 0, 0, idx, 0);
        v = air_load_mem(al, address, RT_I64i);
      } else {
        v = air_emit(al, AIR_SHORT_ADDR, AIR_I64, 0, 0, 0, idx, 0);
      }
      stack[sp++] = av_r(v, nd->raw, 0, (uint32_t)r);
      break;
    }

    case IC_DEREF: {
      if (sp < 1) { al->err = "deref underflow"; goto fail_stack; }
      AirVal src = stack[--sp];
      if (nd->raw == RT_FUNC) {
        if (src.kind == AVK_LVALUE) {
          unsigned b = air_ensure_bits(al, &src);
          AirVal x = av_r(b, RT_FUNC, 0, (uint32_t)r);
          x.known_addr = src.known_addr;
          stack[sp++] = x;
        } else {
          stack[sp++] = av_l(air_ensure_bits(al, &src), RT_FUNC, (uint32_t)r);
        }
      } else {
        unsigned ptr = 0;
        int has_ptr = 0;
        if (src.origin < (uint32_t)n && FLAT_AT(src.origin)->op == IC_F64) {
          uint64_t bits = FLAT_AT(src.origin)->integer;
          double dv;
          memcpy(&dv, &bits, sizeof dv);
          if (isfinite(dv) && dv >= 65536.0 && dv < 140737488355328.0 && dv == trunc(dv)) {
            ptr = air_imm(al, (uint64_t)(int64_t)dv, AIR_I64);
            has_ptr = 1;
          }
        }
        if (!has_ptr) ptr = air_ensure_bits(al, &src);
        AirVal lv = av_l(ptr, nd->raw, (uint32_t)r);
        if (src.origin < (uint32_t)n && FLAT_AT(src.origin)->op == IC_TYPECAST)
          lv.tbaa_untyped = 1;
        stack[sp++] = lv;
      }
      break;
    }

    case IC_ADDR_OF: {
      if (sp < 1) { al->err = "addr_of underflow"; goto fail_stack; }
      AirVal src = stack[--sp];
      unsigned a;
      if (src.kind == AVK_LVALUE) {
        if (src.is_frame) saw_frame_escape = 1;
        a = air_lval_addr(al, &src);
      }
      else if (src.kind == AVK_PINNED) a = air_emit(al, AIR_PIN_ADDR, AIR_I64, 0, 0, 0, src.pin_slot, 0);
      else if (src.kind == AVK_RVALUE) a = air_ensure_bits(al, &src);
      else { al->err = "addr_of non-addressable"; goto fail_stack; }
      AirVal out = av_r(a, RT_PTR, 0, (uint32_t)r);
#if AIWN_BIG_ENDIAN
      if (src.kind == AVK_LVALUE && src.origin < (uint32_t)n) {
        const CLFlatNode *sn = FLAT_AT(src.origin);
        if (!sn->misc4 && src.raw >= RT_I16i && src.raw <= RT_U64i &&
            (src.is_frame || sn->op == IC_DEREF || sn->op == IC_GLOBAL)) {
          int w = raw_bytes(src.raw);
          if (w == 2 || w == 4 || w == 8)
            out.scalar_addr_bytes = (uint8_t)w;
        }
      }
#endif
      stack[sp++] = out;
      break;
    }

    case IC_COMMA: {
      if (sp < 2) { al->err = "comma underflow"; goto fail_stack; }
      AirVal right = stack[--sp];
      sp--;
      stack[sp++] = av_r(air_ensure_bits(al, &right), nd->raw, 0, (uint32_t)r);
      break;
    }

    case IC_EQ:
    case IC_ADD_EQ: case IC_SUB_EQ: case IC_MUL_EQ: case IC_DIV_EQ:
    case IC_LSH_EQ: case IC_RSH_EQ: case IC_AND_EQ: case IC_OR_EQ:
    case IC_XOR_EQ: case IC_MOD_EQ: {
      if (sp < 2) { al->err = "assign underflow"; goto fail_stack; }
      AirVal right = stack[--sp], lhs = stack[--sp];
      int lr = lhs.raw;
      /* Native F64 SSA path for plain and arithmetic compound F64 assignments:
       * avoids VMOVQ GPR<->XMM ping-pong and GPR-store/XMM-load forwarding
       * stalls, and keeps pure F64 frame locals uniform AIR_F64 so scalar frame
       * promotion places them in XMM registers from T0 onward. */
      if (is_f64(lr) && (ty == IC_EQ || ty == IC_ADD_EQ || ty == IC_SUB_EQ ||
                         ty == IC_MUL_EQ || ty == IC_DIV_EQ)) {
        unsigned rf = air_ensure_f64(al, &right);
        if (ty != IC_EQ) {
          unsigned oldf;
          if (lhs.kind == AVK_LVALUE) {
            unsigned addr = air_lval_addr(al, &lhs);
            if (!lhs.is_frame) air_emit_bounds(al, addr, 8);
            uint32_t tag = air_holyc_tbaa_tag(al, RT_F64, lhs.tbaa_declared, lhs.tbaa_untyped);
            oldf = air_load_f64_tag(al, addr, tag);
          } else {
            AirVal lhs_tmp = lhs;
            oldf = air_ensure_f64(al, &lhs_tmp);
          }
          AirOp fop = ty == IC_ADD_EQ ? AIR_FADD : ty == IC_SUB_EQ ? AIR_FSUB
                    : ty == IC_MUL_EQ ? AIR_FMUL : AIR_FDIV;
          rf = air_emit(al, fop, AIR_F64, oldf, rf, 0, 0, 0);
        }
        if (lhs.kind != AVK_RVALUE)
          air_store_lvalue(al, &lhs, lr, rf, 1);
        stack[sp++] = av_r(rf, lr, 1, (uint32_t)r);
        break;
      }
      unsigned rb = air_ensure_bits(al, &right);
      if (ty == IC_EQ && is_f64(lr) != is_f64(right.raw)) {
        if (is_f64(lr))
          rb = air_emit(al, AIR_BITCAST_F2I, AIR_I64, air_int_to_f64(al, rb, right.raw), 0, 0, 0, 0);
        else
          rb = air_box_float(al, air_emit(al, AIR_BITCAST_I2F, AIR_F64, rb, 0, 0, 0, 0), lr);
      }
      int done = 0;
      if (lhs.kind == AVK_LVALUE && ty != IC_EQ &&
          (nd->flags & ICF_LOCK_EXPR) && !is_f64(lr) &&
          (ty == IC_ADD_EQ || ty == IC_SUB_EQ || ty == IC_AND_EQ ||
           ty == IC_OR_EQ || ty == IC_XOR_EQ)) {
        unsigned addr = air_lval_addr(al, &lhs);
        int w = atomic_width(lr);
        int rmw = ty == IC_ADD_EQ ? 0 : ty == IC_SUB_EQ ? 1
                : ty == IC_AND_EQ ? 2 : ty == IC_OR_EQ ? 3 : 4;
        int sgn = !raw_unsigned(lr);
        unsigned prev = air_emit(al, AIR_ATOMIC_RMW, AIR_I64, addr, rb, 0,
                                 w | (rmw << 4) | (sgn << 8), 0);
        AirOp bop = ty == IC_ADD_EQ ? AIR_ADD : ty == IC_SUB_EQ ? AIR_SUB
                  : ty == IC_AND_EQ ? AIR_AND : ty == IC_OR_EQ ? AIR_OR : AIR_XOR;
        rb = air_narrow_int(al, air_emit(al, bop, AIR_I64, prev, rb, 0, 0, 0), lr);
        stack[sp++] = av_r(rb, lr, 0, (uint32_t)r);
        done = 1;
      } else if (ty != IC_EQ) {
        unsigned old = air_load_lval_or_bits(al, &lhs, lr);
        rb = air_compound(al, ty, old, lr, rb, right.raw);
        if (!is_f64(lr)) rb = air_narrow_int(al, rb, lr);
      } else if (!is_f64(lr)) {
        rb = air_narrow_int(al, rb, lr);
      }
      if (!done) {
        if (lhs.kind != AVK_RVALUE)
          air_store_lvalue(al, &lhs, lr, rb, 0);
        stack[sp++] = av_r(rb, lr, 0, (uint32_t)r);
      }
      break;
    }

    case IC_POST_INC: case IC_POST_DEC: case IC_PRE_INC: case IC_PRE_DEC: {
      if (sp < 1) { al->err = "incdec underflow"; goto fail_stack; }
      AirVal lhs = stack[--sp];
      int raw = lhs.raw;
      int64_t amt = (int64_t)nd->integer;
      int inc = ty == IC_POST_INC || ty == IC_PRE_INC;
      int post = ty == IC_POST_INC || ty == IC_POST_DEC;
      if (lhs.kind == AVK_LVALUE && (nd->flags & ICF_LOCK_EXPR) && !is_f64(raw)) {
        unsigned addr = air_lval_addr(al, &lhs);
        unsigned wide = air_imm(al, (uint64_t)amt, AIR_I64);
        int w = atomic_width(raw), sgn = !raw_unsigned(raw);
        unsigned prev = air_emit(al, AIR_ATOMIC_RMW, AIR_I64, addr, wide, 0,
                                 w | ((inc ? 0 : 1) << 4) | (sgn << 8), 0);
        unsigned rv = post ? prev
                           : air_narrow_int(al, air_emit(al, inc ? AIR_ADD : AIR_SUB, AIR_I64, prev, wide, 0, 0, 0), raw);
        stack[sp++] = av_r(rv, raw, 0, (uint32_t)r);
        break;
      }
      unsigned old = air_load_lval_or_bits(al, &lhs, raw);
      unsigned nv;
      if (is_f64(raw)) {
        unsigned f = air_emit(al, AIR_BITCAST_I2F, AIR_F64, old, 0, 0, 0, 0);
        double damt = (double)amt;
        uint64_t dbits;
        memcpy(&dbits, &damt, sizeof dbits);
        unsigned dl = air_imm(al, dbits, AIR_F64);
        unsigned res = air_emit(al, inc ? AIR_FADD : AIR_FSUB, AIR_F64, f, dl, 0, 0, 0);
        nv = air_emit(al, AIR_BITCAST_F2I, AIR_I64, res, 0, 0, 0, 0);
      } else {
        nv = air_emit(al, inc ? AIR_ADD : AIR_SUB, AIR_I64, old,
                      air_imm(al, (uint64_t)amt, AIR_I64), 0, 0, 0);
        nv = air_narrow_int(al, nv, raw);
      }
      if (lhs.kind != AVK_RVALUE) air_store_lvalue(al, &lhs, raw, nv, 0);
      stack[sp++] = av_r(post ? old : nv, raw, 0, (uint32_t)r);
      break;
    }

    case IC_ADD: case IC_SUB: case IC_MUL: case IC_DIV: case IC_MOD:
    case IC_AND: case IC_OR:  case IC_XOR: case IC_LSH: case IC_RSH:
    case IC_POW:
    case IC_MAX_I64: case IC_MIN_I64: case IC_MAX_U64: case IC_MIN_U64:
    case IC_MAX_F64: case IC_MIN_F64:
    case IC_BT: case IC_BTC: case IC_BTS: case IC_BTR:
    case IC_LBTC: case IC_LBTS: case IC_LBTR: {
      if (sp < 2) { al->err = "binop underflow"; goto fail_stack; }
      AirVal right = stack[--sp], left = stack[--sp];
      int lr = left.raw, rr = right.raw;
      int fop = (ty < IC_BT || ty > IC_LBTR) &&
                (is_f64(nd->raw) || (is_f64(lr) && is_f64(rr)));
      int ptr_off = 0;
      int64_t ptr_imm = 0;
      const CLFlatNode *ln = left.origin < (uint32_t)n ? FLAT_AT(left.origin) : NULL;
      const CLFlatNode *rn = right.origin < (uint32_t)n ? FLAT_AT(right.origin) : NULL;
      if ((ty == IC_ADD || ty == IC_SUB) && fop && ln && rn) {
        const CLFlatNode *cn = NULL;
        if (ln->op == IC_ADDR_OF && rn->op == IC_F64) cn = rn;
        else if (rn->op == IC_ADDR_OF && ln->op == IC_F64 && ty == IC_ADD) cn = ln;
        if (cn) ptr_imm = f64_byte_offset((uint64_t)cn->integer, &ptr_off);
      }
      if (ty >= IC_BT && ty <= IC_LBTR) {
        unsigned addr = air_ensure_bits(al, &left);
        unsigned bit = air_ensure_bits(al, &right);
        int op = (ty == IC_BTS || ty == IC_LBTS) ? 1
               : (ty == IC_BTR || ty == IC_LBTR) ? 2
               : (ty == IC_BTC || ty == IC_LBTC) ? 3 : 0;
        int lock = ty == IC_LBTC || ty == IC_LBTS || ty == IC_LBTR;
        unsigned res = air_emit_bitop(al, ir, (uint32_t)n, op, lock, &left, addr, bit);
        stack[sp++] = av_r(res, nd->raw, 0, (uint32_t)r);
      } else if (ty == IC_POW) {
        unsigned a = air_ensure_f64(al, &left), c = air_ensure_f64(al, &right);
        unsigned fn = air_helper_addr(al, cc, "CL_Pow", (void *)&CL_Pow, 2);
        AirCallArg ca[2] = {{a, 1}, {c, 1}};
        unsigned d = air_emit_call(al, fn, 0, 0, ca, 2, 1, 0, 0, 0, 0);
        air_mark_bootstrap_read_only(al, d, "CL_Pow");
        stack[sp++] = av_r(d, nd->raw, 1, (uint32_t)r);
      } else if (ptr_off) {
        int addr_left = ln->op == IC_ADDR_OF;
        unsigned p = air_ensure_bits(al, addr_left ? &left : &right);
        unsigned res = air_emit(al, (ty == IC_SUB && addr_left) ? AIR_SUB : AIR_ADD,
                                AIR_I64, p, air_imm(al, (uint64_t)ptr_imm, AIR_I64), 0, 0, 0);
        stack[sp++] = av_r(res, nd->raw, 0, (uint32_t)r);
      } else if ((ty == IC_ADD || ty == IC_SUB || ty == IC_MUL || ty == IC_DIV) && fop) {
        unsigned a = air_ensure_f64(al, &left), c = air_ensure_f64(al, &right);
        AirOp op = ty == IC_ADD ? AIR_FADD : ty == IC_SUB ? AIR_FSUB
                 : ty == IC_MUL ? AIR_FMUL : AIR_FDIV;
        unsigned d = air_emit(al, op, AIR_F64, a, c, 0, 0, 0);
        if (is_f64(nd->raw)) stack[sp++] = av_r(d, nd->raw, 1, (uint32_t)r);
        else stack[sp++] = av_r(air_emit(al, AIR_BITCAST_F2I, AIR_I64, d, 0, 0, 0, 0), nd->raw, 0, (uint32_t)r);
      } else if (ty == IC_MOD && fop) {
        unsigned rhs = air_ensure_f64(al, &right);
        unsigned lhs = air_ensure_f64(al, &left);
        unsigned res = air_fmod_inline(al, lhs, rhs, nd->raw);
        stack[sp++] = av_r(res, nd->raw, 0, (uint32_t)r);
      } else if (ty == IC_MAX_F64 || ty == IC_MIN_F64) {
        unsigned a = air_ensure_f64(al, &left), c = air_ensure_f64(al, &right);
        unsigned cond = air_emit(al, AIR_FCMP, AIR_I64, a, c, 0,
                                 ty == IC_MAX_F64 ? AIR_CC_SGE : AIR_CC_SLE, 0);
        unsigned res = air_emit(al, AIR_SELECT, AIR_F64, cond, a, c, 0, 0);
        stack[sp++] = av_r(res, nd->raw, 1, (uint32_t)r);
      } else if (ty == IC_MAX_I64 || ty == IC_MIN_I64 || ty == IC_MAX_U64 || ty == IC_MIN_U64) {
        unsigned lb = air_ensure_bits(al, &left), rb = air_ensure_bits(al, &right);
        AirCc cc = ty == IC_MAX_I64 ? AIR_CC_SGE : ty == IC_MIN_I64 ? AIR_CC_SLE
                 : ty == IC_MAX_U64 ? AIR_CC_UGE : AIR_CC_ULE;
        unsigned cond = air_emit(al, AIR_ICMP, AIR_I64, lb, rb, 0, cc, 0);
        unsigned res = air_emit(al, AIR_SELECT, AIR_I64, cond, lb, rb, 0, 0);
        stack[sp++] = av_r(res, nd->raw, 0, (uint32_t)r);
      } else {
        unsigned lb = air_ensure_bits(al, &left), rb = air_ensure_bits(al, &right);
        int uns = raw_unsigned(lr) || raw_unsigned(rr);
        AirOp op = ty == IC_ADD ? AIR_ADD : ty == IC_SUB ? AIR_SUB
                 : ty == IC_MUL ? AIR_MUL : ty == IC_DIV ? (uns ? AIR_UDIV : AIR_SDIV)
                 : ty == IC_MOD ? (uns ? AIR_UMOD : AIR_SMOD)
                 : ty == IC_AND ? AIR_AND : ty == IC_OR ? AIR_OR : ty == IC_XOR ? AIR_XOR
                 : ty == IC_LSH ? AIR_SHL : (raw_unsigned(lr) ? AIR_SHR : AIR_SAR);
        int hint = 0;
        if (struct_addr_mode > 0 && !(nd->flags & ICF_LOCK_EXPR)) {
          if (ty == IC_ADD && nd->length == CIR_ADDR_FIELD)
            hint = AIR_ADD_FIELD_HINT;
          if (ty == IC_MUL && nd->length == CIR_ADDR_SCALE) {
            unsigned k = al->f.v[rb].op == AIR_IMM ? rb : lb;
            if (al->f.v[k].op == AIR_IMM && (al->f.v[k].imm == 2 ||
                al->f.v[k].imm == 4 || al->f.v[k].imm == 8)) {
              unsigned scale = al->f.v[k].imm == 2 ? 1 : al->f.v[k].imm == 4 ? 2 : 3;
              lb = k == rb ? lb : rb;
              rb = air_imm(al, scale, AIR_I64);
              op = AIR_SHL;
            }
          }
        }
        unsigned res = air_emit(al, op, AIR_I64, lb, rb, 0, hint, 0);
        stack[sp++] = av_r(res, nd->raw, 0, (uint32_t)r);
      }
      break;
    }

    case IC_EQ_EQ: case IC_NE: case IC_LT: case IC_GT: case IC_LE: case IC_GE: {
      if (sp < 2) { al->err = "cmp underflow"; goto fail_stack; }
      AirVal right = stack[--sp], left = stack[--sp];
      int rr = right.raw;
      // Grouped equality consumes the Boolean, not a stale chain operand.
      int keep = (chain && chain[r]) || (nd->flags & ICF_PUSH_CMP);
      int link = keep || left.chain_hi != 0;
      if (!link && (is_f64(left.raw) || is_f64(rr))) {
        unsigned a = air_ensure_f64(al, &left), c = air_ensure_f64(al, &right);
        AirCc cc = ty == IC_EQ_EQ ? AIR_CC_EQ : ty == IC_NE ? AIR_CC_NE
                 : ty == IC_LT ? AIR_CC_SLT : ty == IC_GT ? AIR_CC_SGT
                 : ty == IC_LE ? AIR_CC_SLE : AIR_CC_SGE;
        stack[sp++] = av_r(air_emit(al, AIR_FCMP, AIR_I64, a, c, 0, cc, 0), nd->raw, 0, (uint32_t)r);
        break;
      }
      unsigned rb = air_ensure_bits(al, &right);
      unsigned lb;
      int lr;
      if (link && left.chain_hi) {
        lb = left.chain_in_var ? air_vget(al, left.chain_hi) : left.chain_hi;
        lr = left.chain_hi_raw;
      } else {
        lr = left.raw;
        lb = air_ensure_bits(al, &left);
      }
      unsigned c = air_emit_cmp(al, ty, lb, lr, rb, rr);
      if (link && left.chain_bool) {
        unsigned prev_b = left.chain_in_var ? air_vget(al, left.chain_bool) : left.chain_bool;
        c = air_emit(al, AIR_AND, AIR_I64, prev_b, c, 0, 0, 0);
      }
      AirVal x = av_r(c, nd->raw, 0, (uint32_t)r);
      if (keep) {
        x.chain_hi = rb;
        x.chain_hi_raw = rr;
        x.chain_bool = c;
      }
      stack[sp++] = x;
      break;
    }

    case IC_AND_AND: case IC_OR_OR: case IC_XOR_XOR: {
      if (sp < 2) { al->err = "logic underflow"; goto fail_stack; }
      AirVal right = stack[--sp], left = stack[--sp];
      unsigned a = air_boolify(al, &left), c = air_boolify(al, &right);
      AirOp op = ty == IC_AND_AND ? AIR_AND : ty == IC_OR_OR ? AIR_OR : AIR_XOR;
      stack[sp++] = av_r(air_emit(al, op, AIR_I64, a, c, 0, 0, 0), nd->raw, 0, (uint32_t)r);
      break;
    }

    case IC_NEG: case IC_POS: case IC_LNOT: case IC_BNOT:
    case IC_TO_BOOL: case IC_TO_I64: case IC_TO_F64: case IC_TYPECAST:
    case IC_SQRT: case IC_SQR: case IC_SQR_I64: case IC_SQR_U64:
    case IC_ABS: case IC_SIGN_I64:
    case IC_SIN: case IC_COS: case IC_TAN: case IC_ATAN: {
      if (sp < 1) { al->err = "unop underflow"; goto fail_stack; }
      AirVal src = stack[--sp];
      int sr = src.raw, tr = nd->raw;
      if (ty == IC_POS || ty == IC_TYPECAST) {
        if (src.kind == AVK_LVALUE) {
#if AIWN_BIG_ENDIAN
          /* Narrowing an integer lvalue in-place (e.g. x(U8) or x(U32) on
           * a wider integer slot) must shift the lvalue address by +(W - E)
           * to address the least-significant bytes on big-endian. Skip F64
           * bitcasts so IEEE-754 storage is reinterpreted in place. */
          if (ty == IC_TYPECAST && !is_f64(sr) && !is_f64(tr)) {
            int sw = raw_bytes(sr), tw = raw_bytes(tr);
            if (sw > tw && tw > 0) {
              int delta = sw - tw;
              if (src.is_frame) {
                src.frame_off += delta;
              } else {
                unsigned base = air_lval_addr(al, &src);
                src.val = air_emit(al, AIR_ADD, AIR_I64, base,
                                   air_imm(al, (uint64_t)delta, AIR_I64),
                                   0, 0, 0);
                src.addr_in_var = 0;
              }
            }
          }
#endif
          src.raw = tr;
          src.origin = (uint32_t)r;
          if (ty == IC_TYPECAST) {
            src.tbaa_declared = 0;
            src.tbaa_untyped = 1;
          }
          stack[sp++] = src;
        } else {
          stack[sp++] = av_r(air_ensure_bits(al, &src), tr, 0, (uint32_t)r);
        }
      } else if (ty == IC_NEG) {
        if (is_f64(sr)) {
          unsigned d = air_emit(al, AIR_FNEG, AIR_F64, air_ensure_f64(al, &src), 0, 0, 0, 0);
          stack[sp++] = av_r(d, tr, 1, (uint32_t)r);
        } else {
          stack[sp++] = av_r(air_emit(al, AIR_NEG, AIR_I64, air_ensure_bits(al, &src), 0, 0, 0, 0), tr, 0, (uint32_t)r);
        }
      } else if (ty == IC_LNOT) {
        unsigned bv = air_boolify(al, &src);
        stack[sp++] = av_r(air_emit(al, AIR_ZERO, AIR_I64, bv, 0, 0, 0, 0), tr, 0, (uint32_t)r);
      } else if (ty == IC_BNOT) {
        stack[sp++] = av_r(air_emit(al, AIR_BNOT, AIR_I64, air_ensure_bits(al, &src), 0, 0, 0, 0), tr, 0, (uint32_t)r);
      } else if (ty == IC_TO_BOOL) {
        stack[sp++] = av_r(air_boolify(al, &src), tr, 0, (uint32_t)r);
      } else if (ty == IC_TO_I64) {
        if (is_f64(sr))
          stack[sp++] = av_r(air_f64_to_int(al, air_ensure_f64(al, &src), tr), tr, 0, (uint32_t)r);
        else
          stack[sp++] = av_r(air_ensure_bits(al, &src), tr, 0, (uint32_t)r);
      } else if (ty == IC_TO_F64) {
        if (is_f64(sr))
          stack[sp++] = av_r(air_ensure_f64(al, &src), tr, 1, (uint32_t)r);
        else
          stack[sp++] = av_r(air_int_to_f64(al, air_ensure_bits(al, &src), sr), tr, 1, (uint32_t)r);
      } else if (ty == IC_SQRT) {
        unsigned f = air_ensure_f64(al, &src);
        stack[sp++] = av_r(air_emit(al, AIR_FSQRT, AIR_F64, f, 0, 0, 0, 0), tr, 1, (uint32_t)r);
      } else if (ty == IC_SQR || ty == IC_SQR_I64 || ty == IC_SQR_U64) {
        if (is_f64(sr) || is_f64(tr)) {
          unsigned f = air_ensure_f64(al, &src);
          stack[sp++] = av_r(air_emit(al, AIR_FMUL, AIR_F64, f, f, 0, 0, 0), tr, 1, (uint32_t)r);
        } else {
          unsigned v = air_ensure_bits(al, &src);
          stack[sp++] = av_r(air_emit(al, AIR_MUL, AIR_I64, v, v, 0, 0, 0), tr, 0, (uint32_t)r);
        }
      } else if (ty == IC_ABS) {
        if (is_f64(sr)) {
          unsigned f = air_ensure_f64(al, &src);
          stack[sp++] = av_r(air_emit(al, AIR_FABS, AIR_F64, f, 0, 0, 0, 0), tr, 1, (uint32_t)r);
        } else {
          unsigned v = air_ensure_bits(al, &src);
          unsigned z = air_imm(al, 0, AIR_I64);
          unsigned cond = air_emit(al, AIR_ICMP, AIR_I64, v, z, 0, AIR_CC_SLT, 0);
          unsigned nv = air_emit(al, AIR_NEG, AIR_I64, v, 0, 0, 0, 0);
          stack[sp++] = av_r(air_emit(al, AIR_SELECT, AIR_I64, cond, nv, v, 0, 0), tr, 0, (uint32_t)r);
        }
      } else if (ty == IC_SIGN_I64) {
        unsigned v = air_ensure_bits(al, &src);
        unsigned z = air_imm(al, 0, AIR_I64);
        unsigned o = air_imm(al, 1, AIR_I64);
        unsigned m = air_imm(al, (uint64_t)-1, AIR_I64);
        unsigned gt = air_emit(al, AIR_ICMP, AIR_I64, v, z, 0, AIR_CC_SGT, 0);
        unsigned lt = air_emit(al, AIR_ICMP, AIR_I64, v, z, 0, AIR_CC_SLT, 0);
        unsigned r1 = air_emit(al, AIR_SELECT, AIR_I64, gt, o, z, 0, 0);
        unsigned r2 = air_emit(al, AIR_SELECT, AIR_I64, lt, m, r1, 0, 0);
        stack[sp++] = av_r(r2, tr, 0, (uint32_t)r);
      } else {
        const char *nm = ty == IC_SIN ? "CL_Sin" : ty == IC_COS ? "CL_Cos"
                       : ty == IC_TAN ? "CL_Tan" : "CL_Atan";
        void *ad = ty == IC_SIN ? (void *)&CL_Sin : ty == IC_COS ? (void *)&CL_Cos
                 : ty == IC_TAN ? (void *)&CL_Tan : (void *)&CL_Atan;
        unsigned f = air_ensure_f64(al, &src);
        unsigned fn = air_helper_addr(al, cc, nm, ad, 1);
        AirCallArg ca[1] = {{f, 1}};
        unsigned d = air_emit_call(al, fn, 0, 0, ca, 1, 1, 0, 0, 0, 0);
        air_mark_bootstrap_read_only(al, d, nm);
        stack[sp++] = av_r(d, tr, 1, (uint32_t)r);
      }
      break;
    }

    case IC_RET: {
      if (sp < 1) { al->err = "ret underflow"; goto fail_stack; }
      AirVal v = stack[--sp];
      int ret_as_f64 = al->ret_f64 && is_f64(v.raw);
      /* In AOT mode, module-local F64 functions are not yet in Fs->hash_table
       * so decl_fun is NULL; infer F64 return from the returned IR value only
       * for actual functions (info->has_cur_fun), never top-level IET_MAIN
       * thunks like `sys_os_version=5.03;`, so AIR dual-returns in both FPR
       * (xmm0/d0/fa0/f0) and GPR. */
      if (!ret_as_f64 && al->is_aot && (info->has_cur_fun || cc->backend_user_data4) &&
          !decl_fun && !al_wasm_mode(al) &&
          jvm_return_raw == RT_UNDEF && is_f64(v.raw)) {
        ret_as_f64 = 1;
        al->ret_f64 = 1;
        al->f.ret_f64 = 1;
      }
      unsigned rv = ret_as_f64 ? air_ensure_f64(al, &v)
                               : air_ensure_bits(al, &v);
      if (jvm_return_raw == RT_F64 && !is_f64(v.raw))
        rv = air_int_to_f64(al, rv, v.raw);
      else if (RT_I8i <= jvm_return_raw && jvm_return_raw <= RT_U32i)
        rv = air_emit(al, raw_unsigned(jvm_return_raw) ? AIR_ZEXT : AIR_SEXT,
                      AIR_I64, rv, 0, 0, raw_bytes(jvm_return_raw), 0);
      air_seal_exit(al, AIR_RET, rv, 0);
      break;
    }

    case IC_CALL:
    case __IC_CALL: {
      int nargs = nd->length > 0 ? nd->length : 0;
      uint32_t fn_idx = CL_IrLink(ir, nd->callee);
      if (fn_idx == CL_NODE_NONE) fn_idx = 0;
      if (fn_idx >= (uint32_t)n) { al->err = "call callee oob"; goto fail_stack; }
      const CLFlatNode *fnode = FLAT_AT(fn_idx);
      if (sp < nargs + 1) { al->err = "call arg underflow"; goto fail_stack; }
      AirVal *pv = (AirVal *)malloc((size_t)(nargs > 0 ? nargs : 1) * sizeof *pv);
      for (int i = 0; i < nargs; i++) pv[nargs - 1 - i] = stack[--sp];
      AirVal callee = stack[--sp];

      unsigned *ba = (unsigned *)malloc((size_t)(nargs > 0 ? nargs : 1) * sizeof *ba);
      for (int i = 0; i < nargs; i++) ba[i] = air_ensure_bits(al, &pv[i]);

      CHashGlblVar *fg = (CHashGlblVar *)CL_NODE_MISC(fnode);
      const char *cname = "";
      if (fnode->op == IC_RELOC || fnode->op == IC_SHORT_ADDR)
        cname = CL_RelocName((CCodeMisc *)CL_NODE_MISC(fnode));
      else if (fnode->op == IC_GLOBAL && fg)
        cname = CL_GlobalName(fg);
      if (cname && (!strcmp(cname, "AIWNIOS_SetJmp") ||
                    !strcmp(cname, "AiwnE2kTaskSave") ||
                    !strcmp(cname, "AIWNIOS_getcontext") ||
                    !strcmp(cname, "SysTry") ||
                    !strcmp(cname, "setjmp") || !strcmp(cname, "_setjmp") ||
                    !strcmp(cname, "sigsetjmp")))
        al->f.has_setjmp = 1;
#if AIWN_BLOCK_NATIVE
      /* JIT-compiled HolyC try/catch lowers AIWNIOS_SetJmp to an immediate
       * function pointer (AIWNIOS_getcontext), so name lookup alone misses it. */
      if ((uintptr_t)callee.known_addr == (uintptr_t)AIWNIOS_getcontext)
        al->f.has_setjmp = 1;
#endif

#if AIWN_BLOCK_WASM
      if (al_wasm_mode(al)) {
      if (!strcmp(cname,"AIWNIOS_SetJmp") || !strcmp(cname,"AIWNIOS_LongJmp")) {
        if (nargs!=1) {
          free(pv); free(ba); al->err="Wasm continuation expects one pad"; goto fail_stack;
        }
        AirOp op=!strcmp(cname,"AIWNIOS_SetJmp") ? AIR_WASM_TRY : AIR_WASM_LONGJMP;
        unsigned v=air_emit(al,op,AIR_I64,ba[0],0,0,0,0);
        free(pv); free(ba);
        stack[sp++]=av_r(v,nd->raw,0,(uint32_t)r);
        break;
      }
      if (!strcmp(cname,"TaskContextSetRIP")) {
        if (nargs!=2) {
          free(pv); free(ba); al->err="Wasm task context expects state and function"; goto fail_stack;
        }
        unsigned state=ba[0], fn=ba[1];
        air_store_mem(al,state,RT_I64i,air_imm(al,AIWN_WASM_STATE_MAGIC,AIR_I64),0);
        const uint64_t offsets[]={AIWN_WASM_STATE_PC,AIWN_WASM_STATE_FUNC,AIWN_WASM_STATE_RESUME};
        unsigned values[]={air_imm(al,0,AIR_I64),fn,air_imm(al,1,AIR_I64)};
        for (unsigned j=0;j<AIR_ARRAY_COUNT(offsets);j++) {
          unsigned p=air_emit(al,AIR_ADD,AIR_I64,state,air_imm(al,offsets[j],AIR_I64),0,0,0);
          air_store_mem(al,p,RT_I64i,values[j],0);
        }
        free(pv); free(ba);
        stack[sp++]=av_r(values[0],nd->raw,0,(uint32_t)r);
        break;
      }
      if (al->is_aot && !strcmp(cname,"AiwnWasmYield")) {
        if (nargs!=2) {
          free(pv); free(ba); al->err="Wasm Yield expects current and next task"; goto fail_stack;
        }
        unsigned v=air_emit(al,AIR_WASM_AOT_YIELD,AIR_I64,ba[0],ba[1],0,0,0);
        free(pv); free(ba);
        stack[sp++]=av_r(v,nd->raw,0,(uint32_t)r);
        break;
      }
      }
#endif
#ifdef AIWN_HAVE_HOLYC_REGVA
      if (regva_pending.private_entry) {
        const HolyRegvaBinding b = regva_pending;
        regva_pending.private_entry = 0;
        AirCallArg args[REGVA_FIXED + 1 + REGVA_WORDS] = {0};
        for (unsigned i = 0; i < b.fixed; ++i) {
          args[i].is_f64 = (uint8_t)((b.float_mask >> i) & 1);
          args[i].val = args[i].is_f64 ? air_ensure_f64(al, &pv[i])
                                       : air_ensure_bits(al, &pv[i]);
        }
        args[b.fixed].val = air_ensure_bits(al, &pv[b.fixed]); /* full argc */
        for (unsigned i = 0; i < b.words; ++i)
          args[b.fixed + 1 + i].val = regva_words[i];
        unsigned addr = 0;
        int short_idx = 0, is_short = 0;
        if (al->use_known_entries && air_direct_jit_target_ok(b.private_entry)) {
          CCodeMisc *key = (CCodeMisc *)b.private_entry;
          short_idx = air_find_data(al, DK_JIT_ENTRY, key);
          if (short_idx < 0) {
            if (!air_data_add(al, DK_JIT_ENTRY, 1, key)) {
              free(pv);
              free(ba);
              goto fail_stack;
            }
            short_idx = al->ndata - 1;
          }
          is_short = 2;
        } else {
          addr = air_imm(al, b.private_entry, AIR_U64);
        }
        unsigned ret = air_emit_call(al, addr, is_short, short_idx, args,
                                     b.fixed + 1 + b.words, b.ret_f64, 0, 0, 0, 0);
        if (aiwn_env_snapshot().block_trace)
          fprintf(stderr, "holyc-regva call private=%p words=%u argc=%d\n",
                  (void *)b.private_entry, b.words, pv[nargs - 1].vargs_n);
        free(pv);
        free(ba);
        stack[sp++] = av_r(ret, nd->raw, b.ret_f64, (uint32_t)r);
        break;
      }
#endif
      int orig_nargs = nargs;
      CLFunNamedInfo named = {0};
      int named_loaded = 0;
      if (al->is_aot && cname && *cname) {
        CL_FunNamedLookup(cname, &named);
        named_loaded = 1;
        if (named.arity > nargs && !named.is_vargs) {
          int ar = named.arity;
          ba = (unsigned *)realloc(ba, (size_t)ar * sizeof *ba);
          int64_t defs_stk[16];
          int missing = ar - nargs;
          int64_t *defs = missing > 16
              ? (int64_t *)calloc((size_t)missing, sizeof *defs)
              : defs_stk;
          CL_FunArgDefaults(named.fun, nargs, ar, defs);
          for (int i = nargs; i < ar; i++)
            ba[i] = air_imm(al, (uint64_t)defs[i - nargs], AIR_I64);
          if (defs != defs_stk) free(defs);
          nargs = ar;
        }
      }

      int is_cimport = fnode->op == IC_GLOBAL && fg && CL_GlobalKind(fg) == 1 &&
                       (CL_GlobalFunFlags(fg) & CLSF_CIMPORT);
      uint32_t orig_arr[3] = {
          orig_nargs > 0 ? pv[0].origin : CL_NODE_NONE,
          orig_nargs > 1 ? pv[1].origin : CL_NODE_NONE,
          orig_nargs > 2 ? pv[2].origin : CL_NODE_NONE,
      };
      CLBuiltinInfo bi;
      int is_builtin = CL_ClassifyBuiltinCall(ir, (uint32_t)r, cname, is_cimport,
                                              al->is_aot, nargs, orig_arr, &bi);
      unsigned ret = 0;
      int ret_is_f64 = 0;
      int handled = 0;

      if (nargs == 2 && cname && cname[0] == 'S' && cname[1] == 'w' &&
          cname[2] == 'a' && cname[3] == 'p') {
        static const struct { const char *n; int raw; } sw[] = {
            {"SwapU8", RT_U8i}, {"SwapI8", RT_U8i},
            {"SwapU16", RT_U16i}, {"SwapI16", RT_U16i},
            {"SwapU32", RT_U32i}, {"SwapI32", RT_U32i},
            {"SwapI64", RT_I64i}, {"SwapU64", RT_I64i},
        };
        int swap_raw = 0;
        for (size_t i = 0; i < sizeof sw / sizeof sw[0]; i++)
          if (!strcmp(cname, sw[i].n)) { swap_raw = sw[i].raw; break; }
        if (swap_raw) {
          unsigned va = air_load_mem(al, ba[0], swap_raw);
          unsigned vb = air_load_mem(al, ba[1], swap_raw);
          air_store_mem(al, ba[0], swap_raw, vb, 0);
          air_store_mem(al, ba[1], swap_raw, va, 0);
          ret = air_imm(al, 0, AIR_I64);
          handled = 1;
        }
      }

      if (!handled && nargs == 3 && cname && !strcmp(cname, "MemSetU32") &&
          (is_cimport || (al->is_aot && (fnode->op == IC_RELOC ||
                                        fnode->op == IC_SHORT_ADDR)))) {
        /* Inline small constant-count MemSetU32 calls (<=32 dwords) into
         * AIR_MEMSET_SMALL / paired U64/U32 stores to bypass FFI trampolines. */
        uint32_t c_orig = orig_arr[2], v_orig = orig_arr[1];
        const CLFlatNode *cn =
            (c_orig != CL_NODE_NONE && c_orig < (uint32_t)n) ? FLAT_AT(c_orig)
                                                             : NULL;
        if (cn && cn->op == IC_I64 && cn->integer >= 0 && cn->integer <= 32) {
          int64_t cnt = cn->integer;
          const CLFlatNode *vn =
              (v_orig != CL_NODE_NONE && v_orig < (uint32_t)n) ? FLAT_AT(v_orig)
                                                               : NULL;
          int has_cv = vn && (vn->op == IC_I64 || vn->op == IC_CHR);
          uint32_t v32 = has_cv ? (uint32_t)vn->integer : 0;
          uint8_t b0 = (uint8_t)(v32 & 0xffu);
          if (cnt == 0) {
            ret = ba[0];
            handled = 1;
          } else if (has_cv && v32 == (uint32_t)b0 * 0x01010101U) {
            air_emit(al, AIR_MEMSET_SMALL, AIR_I64, ba[0], 0, 0, (int)b0,
                     (uint64_t)cnt * 4u);
            ret = ba[0];
            handled = 1;
          } else if (has_cv && cnt <= 8) {
            uint64_t v64 = ((uint64_t)v32 << 32) | (uint64_t)v32;
            unsigned v64v = air_imm(al, v64, AIR_I64);
            int64_t pairs = cnt >> 1;
            for (int64_t k = 0; k < pairs; k++) {
              unsigned ptr = k ? air_emit(al, AIR_ADD, AIR_I64, ba[0],
                                          air_imm(al, (uint64_t)(k * 8), AIR_I64),
                                          0, 0, 0)
                               : ba[0];
              air_store_mem(al, ptr, RT_U64i, v64v, 0);
            }
            if (cnt & 1) {
              unsigned ptr = pairs ? air_emit(al, AIR_ADD, AIR_I64, ba[0],
                                              air_imm(al, (uint64_t)(pairs * 8), AIR_I64),
                                              0, 0, 0)
                                   : ba[0];
              air_store_mem(al, ptr, RT_U32i, air_imm(al, v32, AIR_I64), 0);
            }
            ret = ba[0];
            handled = 1;
          } else if (cnt <= 4) {
            for (int64_t k = 0; k < cnt; k++) {
              unsigned ptr = k ? air_emit(al, AIR_ADD, AIR_I64, ba[0],
                                          air_imm(al, (uint64_t)(k * 4), AIR_I64),
                                          0, 0, 0)
                               : ba[0];
              air_store_mem(al, ptr, RT_U32i, ba[1], 0);
            }
            ret = ba[0];
            handled = 1;
          }
        }
      }
#if AIWN_BIG_ENDIAN
      if (!handled && nargs == 2 && cname) {
        int bitop_op = -1, bitop_lock = 0;
        if (!strcmp(cname, "Bt")) { bitop_op = 0; }
        else if (!strcmp(cname, "Bts")) { bitop_op = 1; }
        else if (!strcmp(cname, "Btr")) { bitop_op = 2; }
        else if (!strcmp(cname, "Btc")) { bitop_op = 3; }
        else if (!strcmp(cname, "LBt")) { bitop_op = 0; bitop_lock = 1; }
        else if (!strcmp(cname, "LBts")) { bitop_op = 1; bitop_lock = 1; }
        else if (!strcmp(cname, "LBtr")) { bitop_op = 2; bitop_lock = 1; }
        else if (!strcmp(cname, "LBtc")) { bitop_op = 3; bitop_lock = 1; }
        if (bitop_op >= 0) {
          ret = air_emit_bitop(al, ir, (uint32_t)n, bitop_op, bitop_lock,
                               &pv[0], ba[0], ba[1]);
          handled = 1;
        }
      }
      if (!handled && nargs == 3 && cname && !strcmp(cname, "LBEqu")) {
        unsigned v_addr = air_new_var(al, AIR_I64);
        unsigned v_bit = air_new_var(al, AIR_I64);
        air_vset(al, v_addr, ba[0]);
        air_vset(al, v_bit, ba[1]);
        unsigned cond = air_emit(al, AIR_ICMP, AIR_I64, ba[2],
                                 air_imm(al, 0, AIR_I64), 0, AIR_CC_NE, 0);
        unsigned ret_var = air_new_var(al, AIR_I64);
        air_spill_stack(al, stack, sp, 0);
        unsigned br_blk = al->cur_block;
        air_seal_exit(al, AIR_JNZ, cond, 0);

        air_start_block(al);
        unsigned r0 = air_emit_bitop(al, ir, (uint32_t)n, 2, 1, &pv[0],
                                     air_vget(al, v_addr), air_vget(al, v_bit));
        air_vset(al, ret_var, r0);
        unsigned end0 = al->cur_block;
        air_seal_exit(al, AIR_JMP, 0, 0);

        unsigned blk1 = air_start_block(al);
        al->f.block[br_blk].target = blk1;
        unsigned r1 = air_emit_bitop(al, ir, (uint32_t)n, 1, 1, &pv[0],
                                     air_vget(al, v_addr), air_vget(al, v_bit));
        air_vset(al, ret_var, r1);

        unsigned join = air_start_block(al);
        al->f.block[end0].target = join;
        ret = air_vget(al, ret_var);
        handled = 1;
      }
#endif

      if (!handled && is_builtin &&
          (bi.kind == CL_BI_MEMCPY || bi.kind == CL_BI_MEMSET || bi.kind == CL_BI_MEMCMP)) {
        int cmp = bi.kind == CL_BI_MEMCMP;
        int isset = bi.kind == CL_BI_MEMSET;
        int64_t sz = bi.const_size, ch = bi.const_byte;
        if (sz >= 0 && sz <= 128 && (!isset || sz == 0 || ch >= 0) &&
            (!cmp || sz == 0 || bi.cmp_bool_only)) {
          if (sz == 0) {
            ret = cmp ? air_imm(al, 0, AIR_I64) : ba[0];
          } else if (cmp) {
            ret = air_emit(al, AIR_MEMCMP_SMALL, AIR_I64, ba[0], ba[1], 0, 0, (uint64_t)sz);
          } else if (isset) {
            air_emit(al, AIR_MEMSET_SMALL, AIR_I64, ba[0], 0, 0, (int)(ch & 0xff), (uint64_t)sz);
            ret = ba[0];
          } else {
            air_emit(al, AIR_MEMCPY_SMALL, AIR_I64, ba[0], ba[1], 0, 0, (uint64_t)sz);
            ret = ba[0];
          }
          handled = 1;
        } else if (!al->is_aot && !al_wasm_mode(al)) {
          /* AOT and WASM calls with dynamic/large sizes fall through with
           * handled=0 so they emit a normal symbol/FFI call rather than baking
           * a bootstrap C pointer immediate or aborting compilation. */
          void *libf = isset ? (void *)&memset : cmp ? (void *)&memcmp : (void *)&memmove;
#if AIWN_BLOCK_E2K
          const char *helper = isset ? "__air_e2k_memset"
                               : cmp ? "__air_e2k_memcmp" : "__air_e2k_memmove";
          unsigned faddr = air_helper_addr(al, cc, helper, libf, 3);
#else
          unsigned faddr = air_imm(al, (uint64_t)(uintptr_t)libf, AIR_I64);
#endif
          AirCallArg ca[3] = {{ba[0], 0}, {ba[1], 0}, {ba[2], 0}};
          unsigned rr = air_emit_call(al, faddr, 0, 0, ca, 3, 0, 0, 0, 0, 0);
          ret = cmp ? air_emit(al, AIR_SEXT, AIR_I64, rr, 0, 0, 4, 0) : ba[0];
          handled = 1;
        }
      }
      if (!handled && is_cimport) {
        void *orig = CL_GlobalOrigPtr(fg);
        if (!orig) { free(pv); free(ba); al->err = "cimport null ptr"; goto fail_stack; }
        if (al_wasm_mode(al)) {
          AirCallArg *ca = (AirCallArg *)calloc((size_t)(nargs ? nargs : 1), sizeof *ca);
          if (!ca) { free(pv); free(ba); al->err = "oom Wasm import arguments"; goto fail_stack; }
          for (int i=0;i<nargs;i++) ca[i].val=ba[i];
          if (al->is_aot && !*cname) {
            free(ca); free(pv); free(ba); al->err="AOT C import has no symbol"; goto fail_stack;
          }
          unsigned addr=air_helper_addr(al,cc,cname,orig,(unsigned)nargs);
          ret=air_emit_call(al,addr,0,0,ca,(unsigned)nargs,0,0,0,0,0);
          free(ca);
        }
#if AIWN_BLOCK_E2K
        else {
          const int naked = (CL_GlobalFunFlags(fg) & CLSF_CIMPORT_NAKED) != 0;
          const unsigned argc_c = (unsigned)nargs;
          AirCallArg *ca = calloc(argc_c ? argc_c : 1, sizeof *ca);
          if (!ca) { free(pv); free(ba); al->err = "oom e2k import arguments"; goto fail_stack; }
          for (unsigned i = 0; i < argc_c; ++i) {
            ca[i].is_f64 = naked && CL_GlobalFunArgIsF64(fg, i);
            ca[i].val = ca[i].is_f64 ? air_emit(al, AIR_BITCAST_I2F, AIR_F64, ba[i], 0, 0, 0, 0) : ba[i];
          }
          unsigned faddr;
          if (al->is_aot) {
            if (!*cname) {
              free(ca); free(pv); free(ba); al->err = "e2k C import has no AOT symbol";
              goto fail_stack;
            }
            faddr = air_helper_addr(al, cc, cname, orig, argc_c);
          } else {
            /* The bound entry already crosses from the guest convention
             * into the real LCC ABI. Never CT straight into the C address. */
            void *guest = CL_GlobalPtr(fg);
            if (!guest || guest == orig)
              guest = naked ? AiwnE2kNativeThunk(al->e2k_heap, orig, argc_c)
                            : AiwnE2kStackThunk(al->e2k_heap, orig, argc_c);
            if (!guest) {
              free(ca); free(pv); free(ba); al->err = "e2k C import has no valid guest thunk";
              goto fail_stack;
            }
            faddr = air_imm(al, (uint64_t)(uintptr_t)guest, AIR_I64);
          }
          ret_is_f64 = naked && CL_GlobalFunRetRaw(fg) == RT_F64;
          ret = air_emit_call(al, faddr, 0, 0, ca, argc_c, ret_is_f64, 0, 0, 0, 0);
          free(ca);
        }
#else
        else if (CL_GlobalFunFlags(fg) & CLSF_CIMPORT_NAKED) {
          int argc_c = CL_GlobalFunArity(fg);
          AirCallArg *ca = (AirCallArg *)calloc((size_t)(argc_c > 0 ? argc_c : 1), sizeof *ca);
          for (int i = 0; i < argc_c; i++) {
            int isf = CL_GlobalFunArgIsF64(fg, i);
            unsigned v = i < nargs ? ba[i] : air_imm(al, 0, AIR_I64);
            if (isf) v = air_emit(al, AIR_BITCAST_I2F, AIR_F64, v, 0, 0, 0, 0);
            ca[i].val = v;
            ca[i].is_f64 = (uint8_t)isf;
          }
          int rf = CL_GlobalFunRetRaw(fg) == RT_F64;
          unsigned faddr = air_imm(al, (uint64_t)(uintptr_t)orig, AIR_I64);
          ret = air_emit_call(al, faddr, 0, 0, ca, (unsigned)argc_c, rf, 0, 0, 0, 0);
          ret_is_f64 = rf;
          free(ca);
        } else {
          unsigned slot = air_alloc_extra_frame(al, nargs * 8);
          for (int i = 0; i < nargs; i++) {
            unsigned a = i ? air_emit(al, AIR_ADD, AIR_I64, slot, air_imm(al, (uint64_t)(i * 8), AIR_I64), 0, 0, 0)
                           : slot;
            air_store_mem(al, a, RT_I64i, ba[i], 0);
          }
          unsigned faddr = air_imm(al, (uint64_t)(uintptr_t)orig, AIR_I64);
          AirCallArg ca[1] = {{slot, 0}};
          ret = air_emit_call(al, faddr, 0, 0, ca, 1, 0, 0, 0, 0, 0);
        }
#endif
        handled = 1;
      }

      if (!handled) {
        CHashFun *hf = (CHashFun *)fnode->misc3;
        uint64_t call_addr = fnode->op == IC_I64 ? (uint64_t)fnode->integer
                             : callee.known_addr ? (uint64_t)callee.known_addr : 0;
        /* Non-naked FFI thunks created by CL_MakeFFIThunk() read ALL incoming
         * arguments from GPRs, never FPRs (XMM/d/fa/f).  Check thunk identity
         * before both `hf` and `IC_I64`/`IC_RELOC` so every F64 C-import
         * (Sin, ASin, ACos, ATan, Exp, Ln, Log2, Log10, Round, Floor, Ceil,
         * ...) receives its raw IEEE-754 bits in GPRs on every ABI. */
        int is_ffi_thunk = 0;
        if (jvm_return_raw == RT_UNDEF) {
          if ((call_addr != 0 && CL_IsFFIThunk(call_addr)) ||
              (hf && (CL_FunNodeFlags(hf) & CLSF_CIMPORT) &&
                     !(CL_FunNodeFlags(hf) & CLSF_CIMPORT_NAKED))) {
            is_ffi_thunk = 1;
          } else if ((fnode->op == IC_RELOC || fnode->op == IC_SHORT_ADDR) &&
                     cname && *cname) {
            if (!named_loaded) {
              CL_FunNamedLookup(cname, &named);
              named_loaded = 1;
            }
            if (named.cimport_kind == 1 ||
                CL_IsFFIThunk((uint64_t)(uintptr_t)named.sym_val))
              is_ffi_thunk = 1;
          }
        }
        const FnSig *sig = (hf || is_ffi_thunk) ? NULL : fnsig_find(call_addr);
        int argc_c = hf ? CL_FunNodeArity(hf) : sig ? (int)sig->nargs : -1;
        if (argc_c > 0 && argc_c != nargs) {
          if (argc_c > nargs) {
            ba = (unsigned *)realloc(ba, (size_t)argc_c * sizeof *ba);
            for (int i = nargs; i < argc_c; i++) ba[i] = air_imm(al, 0, AIR_I64);
          }
          nargs = argc_c;
        }
        int cap = nargs > 0 ? nargs : 1;
        int *isf = (int *)calloc((size_t)cap, sizeof *isf);
        int declared = hf ? fun_arg_raws(hf, isf, cap) : 0;
        int is_unknown_indirect =
            !is_ffi_thunk && !sig &&
            (!hf || (CL_FunNodeFlags(hf) & CLSF_FUNPTR)) &&
            fnode->op != IC_SHORT_ADDR &&
            !(fnode->op == IC_RELOC && (!al_wasm_mode(al) && cname && *cname)) &&
            !(fnode->op == IC_I64 && call_addr != 0) &&
            jvm_return_raw == RT_UNDEF && !al_wasm_mode(al);
        int has_dyn_f64 = 0;
        if (is_unknown_indirect) {
          for (int i = 0; i < nargs; i++) {
            int f = (hf && i < declared) ? (isf[i] == RT_F64)
                                         : (i < orig_nargs && is_f64(pv[i].raw));
            isf[i] = f;
            if (f)
              has_dyn_f64 = 1;
          }
        }
        int want_f64_ret =
            !al_wasm_mode(al) && jvm_return_raw == RT_UNDEF && is_f64(nd->raw);
        if (is_unknown_indirect && has_dyn_f64) {
          /* Unknown indirect callee with F64 args may point to either a
           * HolyC/naked function (FPR args) or a CL_MakeFFIThunk wrapper (GPR
           * args).  Dispatch on CL_IsFFIThunk(callee) so both work. */
          int has_vargs_node = orig_nargs >= 2 &&
                               pv[orig_nargs - 1].origin < (uint32_t)n &&
                               FLAT_AT(pv[orig_nargs - 1].origin)->op == __IC_VARGS;
          int is_vargs = fun_is_vargs(hf) || has_vargs_node;
          int has_vargc_val = 0, vargc_imm = 0;
          unsigned vargc_val = 0;
          if (is_vargs && orig_nargs >= 2)
            air_extract_vargc(al, ir, (uint32_t)n, pv, ba, orig_nargs,
                              &has_vargc_val, &vargc_imm, &vargc_val, 0);
          unsigned callee_val = callee.known_addr
              ? air_imm(al, (uint64_t)callee.known_addr, AIR_I64)
              : air_ensure_bits(al, &callee);
          unsigned callee_var = air_new_var(al, AIR_I64);
          air_vset(al, callee_var, callee_val);
          unsigned *ba_vars = (unsigned *)calloc((size_t)cap, sizeof *ba_vars);
          unsigned *f64_vars = (unsigned *)calloc((size_t)cap, sizeof *f64_vars);
          for (int i = 0; i < nargs; i++) {
            ba_vars[i] = air_new_var(al, AIR_I64);
            air_vset(al, ba_vars[i], ba[i]);
            if (isf[i]) {
              unsigned fv = (i < orig_nargs)
                  ? air_ensure_f64(al, &pv[i])
                  : air_emit(al, AIR_BITCAST_I2F, AIR_F64, ba[i], 0, 0, 0, 0);
              f64_vars[i] = air_new_var(al, AIR_F64);
              air_vset(al, f64_vars[i], fv);
            }
          }
          unsigned vargc_var = 0;
          if (has_vargc_val) {
            vargc_var = air_new_var(al, AIR_I64);
            air_vset(al, vargc_var, vargc_val);
          }
          unsigned chk_fn = air_helper_addr(al, cc, "CL_IsFFIThunk",
                                            (void *)&CL_IsFFIThunk, 1);
          AirCallArg chk_arg[1] = {{callee_val, 0}};
          unsigned is_thunk = air_emit_call(al, chk_fn, 0, 0, chk_arg, 1, 0,
                                            0, 0, 0, 0);
          unsigned ret_var = air_new_var(al, want_f64_ret ? AIR_F64 : AIR_I64);
          air_spill_stack(al, stack, sp, 0);
          unsigned br_blk = al->cur_block;
          air_seal_exit(al, AIR_JNZ, is_thunk, 0);

          /* Target is not an FFI thunk: pass F64 arguments in FPRs. */
          air_start_block(al);
          AirCallArg *ca_fpr = (AirCallArg *)calloc((size_t)cap, sizeof *ca_fpr);
          for (int i = 0; i < nargs; i++) {
            ca_fpr[i].is_f64 = (uint8_t)(isf[i] != 0);
            ca_fpr[i].val = air_vget(al, isf[i] ? f64_vars[i] : ba_vars[i]);
          }
          unsigned fpr_vargc = has_vargc_val ? air_vget(al, vargc_var) : 0;
          unsigned ret_fpr = air_emit_call(al, air_vget(al, callee_var), 0, 0,
                                           ca_fpr, (unsigned)nargs, want_f64_ret,
                                           is_vargs, has_vargc_val, vargc_imm,
                                           fpr_vargc);
          free(ca_fpr);
          air_vset(al, ret_var, ret_fpr);
          unsigned fpr_end_blk = al->cur_block;
          air_seal_exit(al, AIR_JMP, 0, 0);

          /* Target is a CL_MakeFFIThunk wrapper: pass all arguments in GPRs. */
          unsigned thunk_blk = air_start_block(al);
          al->f.block[br_blk].target = thunk_blk;
          AirCallArg *ca_gpr = (AirCallArg *)calloc((size_t)cap, sizeof *ca_gpr);
          for (int i = 0; i < nargs; i++) {
            ca_gpr[i].is_f64 = 0;
            ca_gpr[i].val = air_vget(al, ba_vars[i]);
          }
          unsigned gpr_vargc = has_vargc_val ? air_vget(al, vargc_var) : 0;
          unsigned ret_gpr = air_emit_call(al, air_vget(al, callee_var), 0, 0,
                                           ca_gpr, (unsigned)nargs, want_f64_ret,
                                           is_vargs, has_vargc_val, vargc_imm,
                                           gpr_vargc);
          free(ca_gpr);
          air_vset(al, ret_var, ret_gpr);

          unsigned join_blk = air_start_block(al);
          al->f.block[fpr_end_blk].target = join_blk;
          ret = air_vget(al, ret_var);
          if (want_f64_ret) ret_is_f64 = 1;
          free(ba_vars);
          free(f64_vars);
          free(isf);
        } else {
        for (int i = 0; i < nargs; i++) {
          if (is_ffi_thunk)
            isf[i] = 0;
          else if (hf && i < declared)
            isf[i] = isf[i] == RT_F64;
          else if (sig)
            isf[i] = i < 64 && ((sig->f64mask >> i) & 1);
          else if (fnode->op == IC_SHORT_ADDR ||
                   ((jvm_return_raw != RT_UNDEF ||
                     (!al_wasm_mode(al) && cname && *cname)) &&
                    fnode->op == IC_RELOC) ||
                   (fnode->op == IC_I64 && call_addr != 0 &&
                    !CL_MemBuiltinName(call_addr)))
            isf[i] = i < orig_nargs && is_f64(pv[i].raw);
          else
            isf[i] = 0;
        }
        AirCallArg *ca = (AirCallArg *)calloc((size_t)cap, sizeof *ca);
        for (int i = 0; i < nargs; i++) {
          ca[i].is_f64 = (uint8_t)(isf[i] != 0);
          if (isf[i]) {
            if (i < orig_nargs) ca[i].val = air_ensure_f64(al, &pv[i]);
            else ca[i].val = air_emit(al, AIR_BITCAST_I2F, AIR_F64, ba[i], 0, 0, 0, 0);
          } else {
            ca[i].val = ba[i];
          }
        }
        int has_vargs_node = orig_nargs >= 2 &&
                             pv[orig_nargs - 1].origin < (uint32_t)n &&
                             FLAT_AT(pv[orig_nargs - 1].origin)->op == __IC_VARGS;
        int is_vargs = fun_is_vargs(hf) || (sig && sig->vararg) || has_vargs_node;
        int has_vargc_val = 0, vargc_imm = 0;
        unsigned vargc_val = 0;
        if (is_vargs && orig_nargs >= 2)
          air_extract_vargc(al, ir, (uint32_t)n, pv, ba, orig_nargs,
                            &has_vargc_val, &vargc_imm, &vargc_val, 1);
        int is_short = !al_wasm_mode(al) && al->is_aot && fnode->op == IC_SHORT_ADDR;
        int short_idx = 0;
        unsigned callee_val = 0;
        uint64_t known_target = callee.known_addr;
#if AIWN_BLOCK_NATIVE
        /* Tier-2 direct dispatch lives in the native tier bridge only; keep
         * non-native links free of its symbols. */
        if (known_target && !al->is_aot) {
          void *t2 = aiwn_tier_resolve_t2((const void *)(uintptr_t)known_target);
          if (t2) known_target = (uint64_t)(uintptr_t)t2;
        }
#endif
        if (is_short) {
          CCodeMisc *sm = (CCodeMisc *)CL_NODE_MISC(fnode);
          short_idx = air_ensure_zero_data(al, DK_SHORT, sm, 8);
#if (AIWN_ARCH_X86_64 || AIWN_ARCH_AARCH64) && !AIWN_BLOCK_WASM && !AIWN_BLOCK_E2K && !AIWN_WIN64
        } else if (al->use_known_entries && !al->is_aot && callee.origin == fn_idx &&
                   known_target &&
                   air_direct_jit_target_ok(known_target) &&
                   CL_IsKnownCallEntry(fnode,(uintptr_t)callee.known_addr)) {
          // Direct PC-relative JIT call (E8 rel32 on x86-64, BL imm26 on AArch64);
          // AArch64 veneers cover high mmap heaps, RV64 stays gated off for 64-bit reach.
          CCodeMisc *key=(CCodeMisc *)(uintptr_t)known_target;
          short_idx=air_find_data(al,DK_JIT_ENTRY,key);
          if(short_idx < 0) {
            if(!air_data_add(al,DK_JIT_ENTRY,1,key)) {
              free(ca); free(isf); free(ba); free(pv); goto fail_stack;
            }
            short_idx=al->ndata-1;
          }
          is_short=2;
#endif
        } else if (known_target) {
          callee_val = air_imm(al, known_target, AIR_I64);
        } else {
          callee_val = air_ensure_bits(al, &callee);
        }
        ret = air_emit_call(al, callee_val, is_short, short_idx, ca,
                            (unsigned)nargs, want_f64_ret, is_vargs,
                            has_vargc_val, vargc_imm, vargc_val);
        if (want_f64_ret) ret_is_f64 = 1;
        if (!al->err && !is_vargs && !al->f.is_vararg && (unsigned)nargs == al->f.argc) {
          int is_self_call = 0;
          if (al->is_aot) {
            /* In AOT, direct self-calls use local IC_SHORT_ADDR; external
             * IC_RELOC imports may share a name with an AOT wrapper. */
            if (fnode->op == IC_SHORT_ADDR && self_name && *self_name &&
                cname && *cname && !strcmp(cname, self_name)) {
              is_self_call = 1;
            }
          } else {
            /* In JIT, match the active function declaration directly so a
             * wrapper calling a shadowed/imported symbol is never self-TCO'd. */
            if (hf && decl_fun) {
              is_self_call = (hf == decl_fun);
            } else if (!is_short && cc->backend_user_data4 &&
                       callee_val < al->f.nv && al->f.v[callee_val].op == AIR_LOAD &&
                       al->f.v[callee_val].a < al->f.nv) {
              const AirValue *av = &al->f.v[al->f.v[callee_val].a];
              uint64_t slot_addr = 0;
              int have_slot = 0;
              if (av->op == AIR_IMM) {
                slot_addr = av->imm; have_slot = 1;
              } else if (av->op == AIR_ADD && av->a < al->f.nv && av->b < al->f.nv &&
                         al->f.v[av->a].op == AIR_IMM && al->f.v[av->b].op == AIR_IMM) {
                slot_addr = al->f.v[av->a].imm + al->f.v[av->b].imm; have_slot = 1;
              }
              const HcCHashFun *hfun =
                  (const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
              if (have_slot && slot_addr == (uint64_t)(uintptr_t)&hfun->exe_addr)
                is_self_call = 1;
            } else if (fnode->op == IC_RELOC && self_name && *self_name &&
                       cname && *cname && !strcmp(cname, self_name)) {
              is_self_call = 1;
            }
          }
          if (is_self_call)
            al->f.calls[al->f.v[ret].aux].is_self_tail = 1;
        }
        /* Keep the native integer-return ABI intact. Materialize the CIR's
         * declared F64 as a bitcast so that the JVM module binder can adapt
         * this exact call/result pair after verifying its linked target. */
        if (jvm_return_raw != RT_UNDEF && is_f64(nd->raw) &&
            (fnode->op == IC_SHORT_ADDR || fnode->op == IC_RELOC)) {
          ret = air_emit(al, AIR_BITCAST_I2F, AIR_F64, ret, 0, 0, 0, 0);
          ret_is_f64 = 1;
        }
#if AIWN_BLOCK_NATIVE
        if (al->jvm_image && has_vargs_node && nargs == orig_nargs)
          air_emit_call(al, 0, 1, JVM_END_ARGV, &ca[nargs-1], 1, 0, 0, 0, 0, 0);
#endif
        /* Only imported relocations are eligible, never an internal direct
         * branch or an indirect call. Bootstrap imports are resolved by the
         * same fixed host ABI when this image is loaded. */
        if (!al->err && al->is_aot && fnode->op == IC_RELOC && !is_vargs &&
            al->bootstrap_licm == 3) {
          const AirValue *target = &al->f.v[callee_val];
          if (target->op == AIR_LOAD) {
            const AirValue *slot = &al->f.v[target->a];
            if (slot->op == AIR_DATA_ADDR && (int)slot->aux >= 0 && (int)slot->aux < al->ndata &&
                al->data[slot->aux].kind == DK_RELOC &&
                al->data[slot->aux].misc == (CCodeMisc *)CL_NODE_MISC(fnode) &&
                AiwnBootstrapReadOnlyImport(cname)) {
              al->f.calls[al->f.v[ret].aux].frame_read_only = 1;
              al->f.calls[al->f.v[ret].aux].mem_read_only = 1;
            }
          }
        }
        free(isf);
        free(ca);
        }
      }
      free(pv);
      free(ba);
      stack[sp++] = av_r(ret, nd->raw, ret_is_f64, (uint32_t)r);
      break;
    }

    case __IC_VARGS: {
      int cnt = nd->length > 0 ? nd->length : 0;
      if (sp < cnt) { al->err = "vargs underflow"; goto fail_stack; }
      unsigned *vals = (unsigned *)malloc((size_t)(cnt > 0 ? cnt : 1) * sizeof *vals);
      for (int i = 0; i < cnt; i++) {
        AirVal v = stack[--sp];
        vals[cnt - 1 - i] = air_ensure_bits(al, &v);
      }
#ifdef AIWN_HAVE_HOLYC_REGVA
      if (regva && cnt <= REGVA_WORDS && k + 1 < nnodes &&
          (!sc_op_at || !sc_op_at[k + 1]) && (!sc_kind || !sc_kind[k + 1])) {
        const CLFlatNode *call = FLAT_AT(nodes[k + 1]);
        if ((call->op == IC_CALL || call->op == __IC_CALL) &&
            call->length >= 2 && sp >= call->length) {
          uint32_t fidx = CL_IrLink(ir, call->callee);
          const AirVal *fn = &stack[sp - call->length];
          if (fidx != CL_NODE_NONE && fidx < (uint32_t)n && fn->origin == fidx &&
              FLAT_AT(fidx)->op == IC_I64 && fn->known_addr &&
              CL_IsKnownCallEntry(FLAT_AT(fidx), (uintptr_t)fn->known_addr)) {
            const HolyRegvaBinding *b = holyc_regva_lookup((uintptr_t)fn->known_addr);
            const AirVal *argc_v = &stack[sp - 1];
            if (b && b->fixed + 2 == (unsigned)call->length &&
                b->words <= (unsigned)cnt && b->ret_f64 == (unsigned)is_f64(call->raw) &&
                (call->raw == RT_I64i || call->raw == RT_U64i ||
                 call->raw == RT_U0 || call->raw == RT_F64) &&
                argc_v->origin < (uint32_t)n && FLAT_AT(argc_v->origin)->op == IC_I64 &&
                (uint64_t)cnt == (uint64_t)FLAT_AT(argc_v->origin)->integer) {
              regva_pending = *b;
              memcpy(regva_words, vals, (size_t)b->words * sizeof vals[0]);
              free(vals);
              AirVal v = av_r(0, RT_I64i, 0, (uint32_t)r);
              v.vargs_n = cnt;
              stack[sp++] = v;
              break;
            }
          }
        }
      }
#endif
      unsigned slot;
#if AIWN_BLOCK_NATIVE
      /* Only the checked JVM image needs a guest-call vector. The native
       * path keeps its original outgoing stack layout. No private AIR
       * frame address crosses an invocation boundary. */
      if (al->jvm_image) {
        AirCallArg count = {.val=air_imm(al, (uint64_t)cnt, AIR_I64)};
        slot = air_emit_call(al, 0, 1, JVM_BEGIN_ARGV, &count, 1, 0, 0, 0, 0, 0);
      } else
#endif
        slot = air_alloc_extra_frame(al, cnt * 8);
      for (int i = 0; i < cnt; i++) {
        unsigned a = i ? air_emit(al, AIR_ADD, AIR_I64, slot, air_imm(al, (uint64_t)(i * 8), AIR_I64), 0, 0, 0)
                       : slot;
        air_store_mem(al, a, RT_I64i, vals[i], 0);
      }
      free(vals);
      AirVal av = av_r(slot, RT_I64i, 0, (uint32_t)r);
      av.vargs_n = cnt;
      stack[sp++] = av;
      break;
    }

    case IC_GET_VARGS_PTR: {
      if (sp < 1) { al->err = "getvargs underflow"; goto fail_stack; }
      AirVal dest = stack[--sp];
      unsigned v = al->has_argv_var ? air_vget(al, al->argv_var) : air_imm(al, 0, AIR_I64);
      air_store_lvalue(al, &dest, RT_I64i, v, 0);
      break;
    }

    case IC_GOTO: {
      if (al->sealed) break;
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int li = air_find_label(al, m);
      if (li >= 0) {
        ADD_LBL_PATCH(al->cur_block, li);
        air_seal_exit(al, AIR_JMP, 0, 0);
      }
      break;
    }

    case IC_GOTO_IF: {
      if (sp < 1) { al->err = "goto_if underflow"; goto fail_stack; }
      AirVal c = stack[--sp];
      unsigned cv = air_ensure_bits(al, &c);
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int li = air_find_label(al, m);
      if (li < 0) { al->err = "goto_if target missing"; goto fail_stack; }
      air_spill_stack(al, stack, sp, jvm_return_raw != RT_UNDEF);
      ADD_LBL_PATCH(al->cur_block, li);
      air_seal_exit(al, AIR_JNZ, cv, 0);
      air_start_block(al);
      break;
    }

    case IC_BOUNDED_SWITCH:
    case IC_UNBOUNDED_SWITCH: {
      if (sp < 1) { al->err = "switch underflow"; goto fail_stack; }
      AirVal val = stack[--sp];
      unsigned selector = air_ensure_bits(al, &val);
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int64_t ranges = CL_MiscRangeCount(m);
      int64_t cnt = ranges >= 0 ? ranges : CL_MiscJmpCount(m);
      CCodeMisc *dm = CL_MiscDft(m);
      int di = dm ? air_find_label(al, dm) : -1;
      AirFunction *f = &al->f;
      if (cnt < 0 || (uint64_t)cnt > AIR_MAX_VALUES ||
          !air_switch_reserve(f, f->nswitches + 1, f->nswitch_cases)) {
        al->err = "switch exceeds AIR limits"; goto fail_stack;
      }
      unsigned start = f->nswitch_cases, id = f->nswitches++;
      for (int64_t j = 0; j < cnt; j++) {
        int64_t lo, hi;
        CCodeMisc *cm;
        if (ranges >= 0)
          cm = CL_MiscRangeAt(m, j, &lo, &hi);
        else {
          lo = hi = (int64_t)((uint64_t)CL_MiscLo(m) + (uint64_t)j);
          cm = CL_MiscJmpAt(m, j);
        }
        if (!cm || cm == dm) continue;
        int li = air_find_label(al, cm);
        if (li < 0 || !air_switch_reserve(f, f->nswitches, f->nswitch_cases + 1)) {
          al->err = "unresolved switch case or AIR limit"; goto fail_stack;
        }
        f->switch_cases[f->nswitch_cases++] =
            (AirSwitchCase){(uint64_t)lo, (unsigned)li, (uint64_t)hi - (uint64_t)lo};
      }
      f->switches[id] = (AirSwitch){start, f->nswitch_cases - start,
                                   di >= 0 ? (unsigned)di : UINT32_MAX};
      air_seal_exit(al, AIR_SWITCH, selector, id);
      if (di < 0) {
        /* No default in HolyC: an unproven out-of-range value traps.
         * A proven in-range selector can omit the native bounds check. */
        air_start_block(al);
        air_seal_exit(al, AIR_TRAP, 0, 0);
      }
      break;
    }

    case IC_SUB_CALL: {
      if (al->sealed) air_start_block(al);
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int li = air_find_label(al, m);
      if (li < 0) { al->err = "sub_call target missing"; goto fail_stack; }
      air_vset(al, al->sub_ret_var, air_imm(al, (uint64_t)sub_ids[k], AIR_I64));
      ADD_LBL_PATCH(al->cur_block, li);
      air_seal_exit(al, AIR_JMP, 0, 0);
      sub_cont_blk[k] = air_start_block(al);
      break;
    }

    case IC_SUB_RET: {
      for (int j = 0; j < nnodes; j++) {
        if (!sub_ids[j]) continue;
        unsigned sv = air_vget(al, al->sub_ret_var);
        unsigned eq = air_emit(al, AIR_ICMP, AIR_I64, sv,
                               air_imm(al, (uint64_t)sub_ids[j], AIR_I64), 0, AIR_CC_EQ, 0);
        if (nsub_patches == sub_patch_cap) {
          sub_patch_cap = sub_patch_cap ? sub_patch_cap * 2 : 16;
          sub_patches = realloc(sub_patches, (size_t)sub_patch_cap * sizeof *sub_patches);
        }
        sub_patches[nsub_patches].blk = al->cur_block;
        sub_patches[nsub_patches].sub_k = j;
        nsub_patches++;
        air_seal_exit(al, AIR_JNZ, eq, 0);
        air_start_block(al);
      }
      air_seal_exit(al, AIR_TRAP, 0, 0);
      break;
    }

    case IC_RAW_BYTES: {
      if (AIWN_BLOCK_E2K) {
        al->err = "native assembly has no AIR e2k lowering";
        goto fail_stack;
      }
      if (al_wasm_mode(al)) {
        al->err = "native assembly has no AIR Wasm lowering";
        goto fail_stack;
      }
      if (nd->integer == 0 || nd->length <= 0) { al->err = "raw asm empty"; goto fail_stack; }
      const unsigned char *body = (const unsigned char *)(uintptr_t)nd->integer;
      size_t len = (size_t)nd->length;
      AsmReloc *relocs = NULL;
      int nreloc = collect_asm_relocs(nd, &relocs);
      int inline_ok = !al->is_aot;
      for (int i = 0; i < nreloc; i++)
        if (relocs[i].kind >= AIWN_ASM_RELOC_EXPORT) inline_ok = 0;
      /* Look up the packed contract the HolyC assembler registered for this
         blob. Absence (or the invalid bit) keeps the legacy conservative view. */
      uint64_t contract_regs = 0, contract_meta = 0;
      int asm_contract = AirAsmContractFind((const void *)(uintptr_t)nd->integer,
                                            &contract_regs, &contract_meta) &&
                         ((contract_meta >> 24) & 1);
      uint16_t asm_in = (uint16_t)contract_regs;
      uint16_t asm_out = (uint16_t)(contract_regs >> 16);
      uint16_t asm_clobber = (uint16_t)(contract_regs >> 32);
      uint8_t asm_flags_in = (uint8_t)contract_meta;
      uint8_t asm_flags_written = (uint8_t)(contract_meta >> 8);
      uint8_t asm_memory = (uint8_t)((contract_meta >> 16) & 3);
      if (stmt_expr_depth > 0 && (!asm_contract || asm_memory != 0)) {
        free(relocs);
        al->err = "impure inline assembly in statement expression";
        goto fail_stack;
      }
      uint16_t asm_fpr_clobber = (contract_meta & (UINT64_C(1) << 25))
          ? (uint16_t)(contract_meta >> 32) : 0xffff;
      uint16_t asm_gpr_pinned = (uint16_t)(contract_regs >> 48);
      uint16_t asm_fpr_pinned = (uint16_t)(contract_meta >> 48);
      if (inline_ok) {
        AirFunction *f = &al->f;
        if (f->nasms == f->asmcap) {
          unsigned nc = f->asmcap ? f->asmcap * 2 : 8;
          AirRawAsm *p = (AirRawAsm *)realloc(f->asms, nc * sizeof *p);
          if (!p) { free(relocs); al->err = "oom asms"; goto fail_stack; }
          f->asms = p;
          f->asmcap = nc;
        }
        unsigned aid = f->nasms++;
        f->asms[aid] = (AirRawAsm){
          .bytes = body, .len = (unsigned)len,
          .reloc_start = (unsigned)al->ninline_relocs, .nrelocs = (unsigned)nreloc,
          .contract = (uint8_t)asm_contract, .memory = asm_memory,
          .flags_read = asm_flags_in, .flags_written = asm_flags_written,
          .gpr_inputs = asm_in, .gpr_outputs = asm_out, .gpr_clobbers = asm_clobber,
          .fpr_clobbers = asm_fpr_clobber,
          .gpr_pinned = asm_gpr_pinned, .fpr_pinned = asm_fpr_pinned,
        };
        if (asm_contract && aiwn_env_snapshot().block_trace)
          fprintf(stderr, "air-holyc-asm contract gpr_in=%04x gpr_out=%04x "
                  "gpr_clobber=%04x fpr_clobber=%04x gpr_pinned=%04x fpr_pinned=%04x "
                  "flags_in=%02x flags_written=%02x memory=%u\n",
                  asm_in, asm_out, asm_clobber, asm_fpr_clobber, asm_gpr_pinned,
                  asm_fpr_pinned, asm_flags_in, asm_flags_written, asm_memory);
        if (nreloc > 0) {
          if (al->ninline_relocs + nreloc > al->inline_reloc_cap) {
            int nc = al->inline_reloc_cap ? al->inline_reloc_cap * 2 : 16;
            while (nc < al->ninline_relocs + nreloc) nc *= 2;
            al->inline_relocs = (AsmReloc *)realloc(al->inline_relocs, (size_t)nc * sizeof *al->inline_relocs);
            al->inline_reloc_cap = nc;
          }
          memcpy(&al->inline_relocs[al->ninline_relocs], relocs, (size_t)nreloc * sizeof *relocs);
          al->ninline_relocs += nreloc;
        }
        air_emit(al, AIR_RAW_ASM, AIR_I64, 0, 0, 0, (int)aid, 0);
      } else {
#if AIWN_ARCH_RISCV64
        /* Install the caller's HolyC frame base from a0, matching the AOT
           wrapper contract in lower.inc. */
        static const unsigned char prologue[] = {
          0x41, 0x11, 0x22, 0xe0, 0x06, 0xe4, 0x2a, 0x84
        };
        static const unsigned char epilogue[] = {
          0x02, 0x64, 0xa2, 0x60, 0x41, 0x01, 0x82, 0x80
        };
        static const unsigned char ret[] = {0x67, 0x80, 0x00, 0x00};
        size_t body_len = len >= sizeof ret && !memcmp(body + len - sizeof ret, ret, sizeof ret)
                              ? len - sizeof ret : len;
#elif AIWN_ARCH_AARCH64
        /* Save x29/x30 and put the frame base from d0 in x29. */
        static const unsigned char prologue[] = {
          0xfd, 0x7b, 0xbf, 0xa9, 0x1d, 0x00, 0x66, 0x9e
        };
        static const unsigned char epilogue[] = {
          0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 0x03, 0x5f, 0xd6
        };
        size_t body_len = len >= 4 && !memcmp(body + len - 4, epilogue + 4, 4) ? len - 4 : len;
#elif AIWN_ARCH_S390X
        /* Save r6..r15, establish 160B s390x frame, and install frame base from r2 in r11. */
        static const unsigned char prologue[] = {
          0xeb, 0x6f, 0xf0, 0x30, 0x00, 0x24,
          0xb9, 0x04, 0x00, 0x0f,
          0xa7, 0xfb, 0xff, 0x60,
          0xe3, 0x00, 0xf0, 0x00, 0x00, 0x24,
          0xb9, 0x04, 0x00, 0xb2
        };
        static const unsigned char epilogue[] = {
          0xeb, 0x6f, 0xf0, 0xd0, 0x00, 0x04,
          0x07, 0xfe
        };
        size_t body_len = len >= 2 && !memcmp(body + len - 2, epilogue + 6, 2) ? len - 2 : len;
#else
        static const unsigned char prologue[6] = {0x55, 0x66, 0x48, 0x0f, 0x7e, 0xc5};
        size_t body_len = body[len - 1] == 0xc3 ? len - 1 : len;
        static const unsigned char epilogue[2] = {0x5d, 0xc3};
#endif
        int idx = al->ndata;
        DataItem *d = air_data_add(al, DK_BYTES, 16, NULL);
        air_data_push(al, d, prologue, sizeof prologue);
        air_data_push(al, d, body, body_len);
        air_data_push(al, d, epilogue, sizeof epilogue);
        for (int i = 0; i < nreloc; i++) {
          AsmReloc rr = relocs[i];
          rr.off += (uint32_t)sizeof prologue;
          if (al->nasm_relocs == al->asm_reloc_cap) {
            int nc = al->asm_reloc_cap ? al->asm_reloc_cap * 2 : 8;
            al->asm_relocs = realloc(al->asm_relocs, (size_t)nc * sizeof *al->asm_relocs);
            al->asm_reloc_cap = nc;
          }
          al->asm_relocs[al->nasm_relocs].data_idx = idx;
          al->asm_relocs[al->nasm_relocs].r = rr;
          al->nasm_relocs++;
        }
        unsigned addr = air_emit(al, AIR_DATA_ADDR, AIR_I64, 0, 0, 0, idx, 0);
        unsigned fb = air_emit(al, AIR_FRAME_ADDR, AIR_I64, 0, 0, 0, 0, 0);
        AirCallArg ca[1] = {{fb, 0}};
        if (!AIWN_ARCH_RISCV64 && !AIWN_ARCH_S390X) {
          ca[0].val = air_emit(al, AIR_BITCAST_I2F, AIR_F64, fb, 0, 0, 0, 0);
          ca[0].is_f64 = 1;
        }
        air_emit_call(al, addr, 0, 0, ca, 1, 0, 0, 0, 0, 0);
      }
      free(relocs);
      break;
    }

    default:
      al->err = "unsupported IC op";
      goto fail_stack;
    }
  }

  /* Implicit fallthrough return 0 */
  if (!al->sealed) {
    unsigned z = air_imm(al, 0, al->ret_f64 ? AIR_F64 : AIR_I64);
    air_seal_exit(al, AIR_RET, z, 0);
  }
  al->f.block[al->cur_block].end = al->f.nv;

  /* Resolve forward label & sub_ret patches */
  for (int i = 0; i < nlbl_patches; i++) {
    unsigned blk = al->labels[lbl_patches[i].label_idx].block;
    if (blk == UINT32_MAX || blk >= al->f.nb) { al->err = "unresolved label"; goto fail_stack; }
    al->f.block[lbl_patches[i].blk].target = blk;
  }
  for (unsigned i = 0; i < al->f.nswitch_cases; i++) {
    AirSwitchCase *c = &al->f.switch_cases[i];
    unsigned dest = al->labels[c->block].block;
    if (dest >= al->f.nb) { al->err = "unresolved switch case"; goto fail_stack; }
    c->block = dest;
  }
  if (al->f.nswitches) for (unsigned k = 0; k < al->f.nb; k++) {
    const AirBlock *b = &al->f.block[k];
    if (b->exit != AIR_SWITCH) continue;
    AirSwitch *sw = &al->f.switches[b->target];
    unsigned dest = sw->default_block == UINT32_MAX ? k + 1 : al->labels[sw->default_block].block;
    if (dest >= al->f.nb) { al->err = "unresolved switch default"; goto fail_stack; }
    sw->default_block = dest;
  }
  for (int i = 0; i < nladdr_patches; i++) {
    unsigned blk = al->labels[laddr_patches[i].label_idx].block;
    if (blk == UINT32_MAX || blk >= al->f.nb) { al->err = "unresolved laddr"; goto fail_stack; }
    al->f.v[laddr_patches[i].val_id].aux = (int)blk;
  }
  for (int i = 0; i < nsub_patches; i++) {
    unsigned blk = sub_cont_blk[sub_patches[i].sub_k];
    if (blk >= al->f.nb) { al->err = "unresolved sub_ret"; goto fail_stack; }
    al->f.block[sub_patches[i].blk].target = blk;
  }

  /* Preserve main HolyC frontend (Src/) non-escaping frame classification directly
   * onto AirFunction.cir_frame_private so AIR AA/DSE/RLE skip escape rediscovery.
   * Reject any function that allocated extra_frame (varargs/indirect arg arrays)
   * or materialized an escaping frame address during lowering. */
  if (!info->has_frame_addr_taken && !saw_frame_escape && !al->f.extra_frame &&
      !al->f.has_setjmp && !al->f.nasms && !al->f.npins && !al->f.is_vararg &&
      !al->has_reg_spec)
    al->f.cir_frame_private = 1;

  /* If every argument and local promoted to CIR value args/slots and no IR
   * instruction references the HolyC frame, clear stale frame_size/neg_span so
   * zero-local leaves (e.g. struct-field comparators) stay frameless. */
  if (!al->f.nasms && !al->f.extra_frame &&
      (al->f.frame_size || al->f.neg_span)) {
    int frame_used = 0;
    for (unsigned i = 0; i < al->f.nv && !frame_used; i++) {
      AirOp op = al->f.v[i].op;
      if (op == AIR_FRAME_ADDR || op == AIR_STACK_ALLOC ||
          op == AIR_STACK_SAVE || op == AIR_STACK_RESTORE ||
          op == AIR_SYSV_VA_START || op == AIR_WASM_TRY ||
          op == AIR_WASM_LONGJMP)
        frame_used = 1;
      else if (op == AIR_CALL && al->f.calls &&
               al->f.v[i].aux >= 0 && (unsigned)al->f.v[i].aux < al->f.ncalls &&
               al->f.calls[al->f.v[i].aux].sysv_ret_abi)
        frame_used = 1;
    }
    if (!frame_used) {
      al->f.frame_size = 0;
      al->f.neg_span = 0;
    }
  }

  /* Universal IR-level self-tail-recursion -> loop TCO. Runs unconditionally
   * across all tiers and backends (native, WASM, JVM) so deep tail recursion
   * is guaranteed O(1) stack space on the very first invocation. */
  if (!al->f.has_setjmp && al->f.ncalls)
    (void)air_optimize_tail_recursion_ex(&al->f, 0, is_void_ret);

  if (stack != stack_stk) free(stack);
  free(lbl_patches);
  free(laddr_patches);
  free(sub_patches);
  free(sub_ids);
  free(sub_cont_blk);
  free(sc_kind);
  free(sc_op_at);
  free(sc_phi);
  free(sc_after_fix);
  free(sc_skip_fix);
  free(chain);
  if (pro_args != pro_args_stk) free(pro_args);
  if (pkind != pkind_stk) free(pkind);
  if (poff != poff_stk) free(poff);
  if (praw != praw_stk) free(praw);
  if (nodes != nodes_stk) free(nodes);
  if (!al->f.skip_verify && !air_valid(&al->f)) { al->err = "air_valid failed"; return 0; }
  unsigned narrowed=air_narrow_store_values(&al->f);
  if (narrowed && aiwn_env_snapshot().block_trace) {
    const char *fn=info->is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
    fprintf(stderr,"block-width fun='%s' narrowed=%u\n",
            fn && *fn ? fn : "<anon>",narrowed);
  }
  return 1;

fail_stack:
  if (stack != stack_stk) free(stack);
fail:
  free(lbl_patches);
  free(laddr_patches);
  free(sub_patches);
  free(sub_ids);
  free(sub_cont_blk);
  free(sc_kind);
  free(sc_op_at);
  free(sc_phi);
  free(sc_after_fix);
  free(sc_skip_fix);
  free(chain);
  if (pro_args != pro_args_stk) free(pro_args);
  if (pkind != pkind_stk) free(pkind);
  if (poff != poff_stk) free(poff);
  if (praw != praw_stk) free(praw);
  if (nodes != nodes_stk) free(nodes);
  return 0;
#undef FLAT_AT
#undef FLAT_PREV
}

#if AIWN_BLOCK_WASM
static int air_wasm_frame(AirLower *al,const char **reason) {
  /* CIR's logical frame base can have positive incoming-argument homes.
   * Match the MIR allocation's extent, then express every home relative to
   * the task's current top. The AIR emitter verifies direct accesses do not
   * escape or exceed that reserved size. */
  int framed=0;
  /* The emitter also needs a frame for the Wasm exception cookie even
   * when optimizable locals never produce a CIR frame address. */
  for (unsigned i=0;i<al->f.nv;i++)
    framed |= al->f.v[i].op==AIR_FRAME_ADDR || al->f.v[i].op==AIR_WASM_TRY;
  if (framed) {
    if (al->f.frame_size<0 || al->f.neg_span<0 || al->f.extra_frame<0 ||
        (uint64_t)al->f.frame_size+(uint64_t)al->f.neg_span+
        (uint64_t)al->f.extra_frame+47>1024*1024) {
      *reason="unsupported HolyC frame size";
      return 0;
    }
    int extent=(al->f.frame_size+al->f.neg_span+31)&~15;
    int64_t shift=extent-al->f.frame_size+al->f.extra_frame;
    for (unsigned i=0;i<al->f.nv;i++) {
      AirValue *v=&al->f.v[i];
      if (v->op!=AIR_FRAME_ADDR) continue;
      if (v->aux==1) {
        v->imm-=(uint64_t)al->f.extra_frame;
        v->aux=0;
      } else {
        v->imm-=(uint64_t)shift;
      }
    }
    al->f.frame_size=extent+al->f.extra_frame;
    al->f.neg_span=0;
    al->f.extra_frame=0;
  }
  return 1;
}

static int air_wasm_reloc_slot(const DataItem *d) {
  return d->kind==DK_RELOC && d->misc && d->len==sizeof(uint64_t);
}

static int air_wasm_data_ref(const AirLower *al,const AirMachineCode *code,const AirReloc *r,int aot) {
  if (r->kind!=AIR_RELOC_WASM_I64 || r->count!=10 || r->id>=(unsigned)al->ndata ||
      r->site>code->size || code->size-r->site<10 || r->addend<0)
    return 0;
  const DataItem *d=&al->data[r->id];
  return (d->kind==DK_BYTES || air_wasm_reloc_slot(d) ||
          (aot && d->kind==DK_SHORT && d->misc && d->len==sizeof(uint64_t))) &&
         (uint64_t)r->addend<=d->len;
}

static void air_wasm_patch_data(AirMachineCode *code,const AirReloc *r,uint64_t address) {
  address+=(uint64_t)r->addend;
  for (unsigned j=0;j<9;j++,address>>=7)
    code->bytes[r->site+j]=(address&127)|128;
  code->bytes[r->site+9]=address?127:0;
}

static char *air_try_wasm_aot(CCmpCtrl *cc,const CLIrArray *ir,CLFuncInfo *info,
                              int64_t *size,char **dbg,const char **reason) {
  const char *name=CL_AotFunName(cc);
  int named=name && *name;
  char anonymous[40];
  if (!named) {
    snprintf(anonymous,sizeof anonymous,"__air_stmt_%u",(unsigned)AiwnWasmAotBundleCount());
    name=anonymous;
  }
  AirLower *al=air_get_ctx();
  if (!al) { *reason="out of memory"; return NULL; }
  air_reset_ctx(al);
  if (!air_lower_full(al,cc,ir,info,RT_UNDEF)) {
    *reason=al->err?al->err:"CIR lowering";
    return NULL;
  }
  if (al->f.npins || al->f.nasms) {
    *reason="requires pins or assembly";
    return NULL;
  }
  if (!air_wasm_frame(al,reason)) return NULL;
  if (!air_lower_integers_owned(AIR_TARGET_WASM64_AUX,&al->f)) {
    *reason="AIR integer lowering failed";
    return NULL;
  }
  /* V8 Turboshaft does not autovectorize scalar Wasm loops. Enable SIMD128 +
   * relaxed_simd + VPlan + frame SLP, and let AIR's Wasm compiler run VPlan
   * BEFORE air_optimize_target + air_global_ssa_policy so AIR_VGET/AIR_VSET
   * induction slots stay intact for counted-loop recognition. */
  al->f.target_features |= AIR_FEATURE_SIMD128 | AIR_FEATURE_RELAXED_SIMD;
  al->f.use_cfg_analysis=1;
  al->f.loop_vectorize=1;
  air_slp_pack_frame(AIR_TARGET_WASM64, &al->f,
                     AIR_SLP_PLAIN_FRAME | AIR_SLP_LANE_ARITH | AIR_SLP_FMA_NONTRAPPING);
  for (unsigned i=0;i<al->f.nv;i++) if (al->f.v[i].op==AIR_CALL) {
    const AirValue *callee=&al->f.v[al->f.v[i].a];
    if (callee->op==AIR_IMM && callee->imm &&
        (callee->imm<CL_AotBundleBase() ||
         callee->imm>=CL_AotBundleBase()+(unsigned)AiwnWasmAotBundleCount())) {
      *reason="non-relocatable AOT call target";
      return NULL;
    }
  }
  AirCompileError diagnostic={0};
  AirMachineCode body={0};
  AirRelocs refs={0};
  /* Match AiwnWasmAssembleBundle: 5 imports + 6 call trampolines (indices 5..10),
   * followed by guest functions starting at index 11. */
  AirWasmRuntimeProfile wasm_prof = {
    .bundle_import_base = 11,
    .bundle_call_trampoline_base = 5,
  };
  if (!air_compile_wasm_bundle_body_ex(&al->f,&body,al->ndata?&refs:NULL,&diagnostic,
                                       &wasm_prof,CL_AotBundleBase())) {
    *reason=diagnostic.message?diagnostic.message:"Wasm bundle emission failed";
    return NULL;
  }
  *reason="unsupported AOT data layout";
  /* Allocate only referenced data, and publish its symbol slots only after
   * the code has a real table index. A fallback leaves no live AIR imports. */
  for (int i=0;i<al->ndata;i++) al->data[i].off=SIZE_MAX;
  size_t bytes=0;
  for (size_t j=0;j<refs.count;j++) {
    const AirReloc *r=&refs.items[j];
    if (!air_wasm_data_ref(al,&body,r,1)) goto fail;
    DataItem *d=&al->data[r->id];
    if (d->off!=SIZE_MAX) continue;
    bytes=align_up(bytes,d->align);
    if (!d->len || bytes>1024*1024 || d->len>1024*1024-bytes) goto fail;
    d->off=bytes;
    bytes+=d->len;
  }
  unsigned char *data=bytes?AiwnWasmDataAlloc(bytes):NULL;
  if (bytes && !data) goto fail;
  for (size_t j=0;j<refs.count;j++) {
    const AirReloc *r=&refs.items[j];
    const DataItem *d=&al->data[r->id];
    air_wasm_patch_data(&body,r,(uint64_t)(uintptr_t)(data+d->off));
  }
  uint64_t index=AiwnWasmAotBundleAppend(name,body.bytes,body.size);
  if (!index) { *reason="bundle linker rejected AIR body"; goto fail; }
  free(refs.items);
  for (int i=0;i<al->ndata;i++) {
    const DataItem *d=&al->data[i];
    if (d->off==SIZE_MAX) continue;
    if (d->kind==DK_BYTES) memcpy(data+d->off,d->bytes,d->len);
    else {
      if (d->kind==DK_SHORT) CL_FinalizeShortReloc(d->misc,data+d->off);
      else CL_FinalizeRelocEx(d->misc,data+d->off,0);
      CL_AotSlotAdd(CL_RelocName(d->misc),data+d->off);
    }
  }
  if (named) CL_AotFuncAdd(name,index);
  static int wasm_aot_trace = -1;
  if (aiwn_env_once_set(&wasm_aot_trace, "AIWN_AIR_WASM_AOT_TRACE"))
    fprintf(stderr,"air-wasm-aot owned %s index=%llu bytes=%zu\n",
            name,(unsigned long long)index,body.size);
  if (size) *size=0;
  if (dbg) dbg[0]=(char *)(uintptr_t)index;
  uint64_t f64mask=0;
  for (unsigned i=0;i<al->f.argc;i++)
    if (al->f.param_f64[i]) f64mask|=UINT64_C(1)<<i;
  fnsig_add(index,(int)al->f.argc,f64mask,al->f.is_vararg);
  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0=0;
  return (char *)(uintptr_t)index;
fail:
  free(refs.items);
  free(body.bytes);
  return NULL;
}

#if AIWN_ARCH_WASM
static int air_wasm_static_slot(const DataItem *d) {
  return air_wasm_reloc_slot(d) && (d->misc->flags&0x80);
}

/* Most generated entries are above the bundle base. The code registry
 * also recognizes early generated functions at low Emscripten indices. */
static _Thread_local AirWasmJitOptions air_wasm_options;
static AirWasmCallee air_wasm_callee(uint64_t index) {
  if (index && index>=air_wasm_options.guest_base) return AIR_WASM_GUEST;
  for (unsigned j=0;j<AIR_ARRAY_COUNT(air_wasm_options.suspend);j++)
    if (index && index==air_wasm_options.suspend[j]) return AIR_WASM_SUSPEND;
  if (index && AiwnWasmIsCodePtr((void *)(uintptr_t)index)) return AIR_WASM_GUEST;
  return AIR_WASM_HOST;
}

static char *air_try_wasm(CCmpCtrl *cc, const CLIrArray *ir, CLFuncInfo *info,
                          int64_t *size, char **dbg, const char **reason) {
  AirLower *al = air_get_ctx();
  if (!al) { *reason = "out of memory"; return NULL; }
  air_reset_ctx(al);
  if (!air_lower_full(al, cc, ir, info, RT_UNDEF)) {
    *reason = al->err ? al->err : "CIR lowering";
    return NULL;
  }
  if (al->f.npins || al->f.nasms) {
    *reason = "requires pins or assembly";
    return NULL;
  }
  if (!air_wasm_frame(al,reason)) return NULL;
  size_t data_size=0;
  for (int i=0;i<al->ndata;i++) {
    DataItem *d=&al->data[i];
    /* CIR's pre-scan may reserve a reloc slot that lowering resolved
     * directly. Reject only symbolic slots emitted as live references. */
    if (d->kind!=DK_BYTES && !air_wasm_reloc_slot(d)) continue;
    data_size=align_up(data_size,d->align);
    if (!d->len || data_size>1024*1024 || d->len>1024*1024-data_size) {
      *reason="unsupported JIT data size";
      return NULL;
    }
    d->off=data_size;
    data_size+=d->len;
  }
  AirMachineCode code={0};
  AirRelocs relocs={0};
  AirCompileError error={0};
  if (!air_lower_integers_owned(AIR_TARGET_WASM64_AUX,&al->f)) {
    *reason="AIR integer lowering failed";
    return NULL;
  }
  /* Enable SIMD128 + relaxed_simd + pre-SSA VPlan & frame SLP on WASM JIT too,
   * matching Native Tier 1/2 so hot JIT-compiled game loops vectorize under V8. */
  al->f.target_features |= AIR_FEATURE_SIMD128 | AIR_FEATURE_RELAXED_SIMD;
  al->f.use_cfg_analysis=1;
  al->f.loop_vectorize=1;
  air_slp_pack_frame(AIR_TARGET_WASM64, &al->f,
                     AIR_SLP_PLAIN_FRAME | AIR_SLP_LANE_ARITH | AIR_SLP_FMA_NONTRAPPING);
  if (!air_wasm_options.yield) {
    air_wasm_options=(AirWasmJitOptions){
      .flag=AiwnWasmPollFlagAddr(), .guest_base=UINT64_C(1048576), .classify=air_wasm_callee,
      .check=(uintptr_t)CL_SymValByName("AiwnWasmBreakCheck"),
      .yield=(uintptr_t)CL_SymValByName("Yield"),
    };
    air_wasm_options.suspend[0]=air_wasm_options.check;
    air_wasm_options.suspend[1]=(uintptr_t)CL_SymValByName("AiwnWasmYield");
    air_wasm_options.suspend[2]=(uintptr_t)CL_SymValByName("AiwnWasmProfStart");
    air_wasm_options.suspend[3]=(uintptr_t)CL_SymValByName("AiwnWasmProfStop");
  }
  int emitted=air_compile_wasm_jit_runtime(&al->f,&code,al->ndata?&relocs:NULL,&error,
                                           &air_wasm_options);
  if (!emitted) {
    *reason=error.message ? error.message : "Wasm emission failed";
    return NULL;
  }
  /* Same code-lifetime, shared linear storage as the MIR Wasm JIT.
   * Do not publish the module until all absolute references are resolved. */
  unsigned char *data=data_size?calloc(1,data_size):NULL;
  if (data_size && !data) {
    *reason="cannot allocate Wasm JIT data";
    goto fail_link;
  }
  for (int i=0;i<al->ndata;i++) {
    const DataItem *d=&al->data[i];
    if (d->kind==DK_BYTES) memcpy(data+d->off,d->bytes,d->len);
  }
  for (size_t i=0;i<relocs.count;i++) {
    const AirReloc *r=&relocs.items[i];
    if (!air_wasm_data_ref(al,&code,r,0)) {
      *reason="invalid Wasm JIT data reference";
      goto fail_link;
    }
    const DataItem *d=&al->data[r->id];
    unsigned char *slot=data+d->off;
    if (air_wasm_reloc_slot(d) && d->misc->addr && d->misc->addr!=INVALID_PTR)
      slot=d->misc->addr;
    air_wasm_patch_data(&code,r,(uint64_t)(uintptr_t)slot);
  }
  int index=AiwnWasmAirLateLink(code.bytes,code.size);
  if (index<=0) {
    *reason="Wasm linker rejected the module";
    goto fail_link;
  }
  for (size_t i=0;i<relocs.count;i++) {
    DataItem *d=&al->data[relocs.items[i].id];
    if (air_wasm_reloc_slot(d) && (!d->misc->addr || d->misc->addr==INVALID_PTR)) {
      if (!air_wasm_static_slot(d)) {
        const char *name=CL_RelocName(d->misc);
        uintptr_t initial=(uintptr_t)(name && *name ? CL_SymValByName(name) : NULL);
        /* Unresolved callable imports use the trampoline's null-callee path. */
        memcpy(data+d->off,&initial,sizeof initial);
      }
      CL_FinalizeRelocEx(d->misc,data+d->off,0);
    }
  }
  free(relocs.items);
  /* On fallback, MIR still owns the original lexer strings. */
  if (al->strings_on_heap)
    for (uint32_t i=1;i<(uint32_t)ir->n_order;i++)
      if (ir->order[i]) {
        const CLFlatNode *nd=CL_IrNode(ir,i);
        if (nd->op==IC_STR && CL_NODE_MISC(nd)) CL_MiscStealStr(CL_NODE_MISC(nd));
      }
  static _Thread_local uint8_t *last_air_module;
  free(last_air_module);
  last_air_module=code.bytes;
  aiwn_wasm_last_module=last_air_module;
  aiwn_wasm_last_module_len=code.size;
  if (size) *size=(int64_t)code.size;
  if (dbg) dbg[0]=(char *)(uintptr_t)index;
  uint64_t f64mask=0;
  for (unsigned i=0;i<al->f.argc;i++)
    if (al->f.param_f64[i]) f64mask|=UINT64_C(1)<<i;
  fnsig_add((uint64_t)(unsigned)index, (int)al->f.argc, f64mask, al->f.is_vararg);
  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0=0;
  return (char *)(uintptr_t)index;

fail_link:
  free(data);
  free(relocs.items);
  free(code.bytes);
  return NULL;
}
#endif /* AIWN_ARCH_WASM */
#endif /* AIWN_BLOCK_WASM */

#if AIWN_BLOCK_NATIVE
static void air_location(char **dbg, int64_t slots, int64_t min, int line,
                         char *entry, unsigned off, unsigned len) {
  int64_t i = (int64_t)line - min;
  if (line && i >= 0 && i < slots && !dbg[i] && off < len) dbg[i] = entry + off;
}

static void air_asm_resolve_reloc(int is_aot, const AsmReloc *r,
                                  unsigned char *site, int64_t blob_base) {
  if (r->kind == AIWN_ASM_RELOC_EXPORT) {
    if (!is_aot)
      CL_AsmAddExport(r->name, (uint64_t)(blob_base + r->addend),
                      (r->flags & AIWN_ASM_RELOC_F_EXPORT) != 0);
    return;
  }
  int w = r->width;
  if (w <= 0 || w > 8) return;
  int has_name = r->name[0] != 0;
  if (is_aot && has_name &&
      (r->kind == AIWN_ASM_RELOC_ABS || r->kind == AIWN_ASM_RELOC_REL)) {
    memset(site, 0, (size_t)w);
    aiwn_flush_code(site, (size_t)w);
    int64_t iet = r->kind == AIWN_ASM_RELOC_REL ? AIWN_IET_REL_I32
                  : w == 4 ? AIWN_IET_ASM_IMM32 : AIWN_IET_ASM_IMM64;
    CL_AotAsmRelocAdd(aiwn_publish_code_ptr(site), r->name, r->addend, iet, w);
    return;
  }
  int64_t s = r->addend;
  if (r->kind == AIWN_ASM_RELOC_LOCAL) {
    s += blob_base;
    if (r->flags & AIWN_ASM_RELOC_F_REL) s -= (int64_t)(uintptr_t)site + w;
  } else if (r->kind == AIWN_ASM_RELOC_REL) {
    s -= (int64_t)(uintptr_t)site + w;
  } else if (r->kind == AIWN_ASM_RELOC_FRAME) {
    s = -s;
  }
  asm_write_patch(site, w, s);
  aiwn_flush_code(site, (size_t)w);
}

static int air_aot_inline_at(AirLower *al, CCmpCtrl *cc, unsigned k,
                             unsigned i, int trace) {
  const AirValue *v = &al->f.v[i];
  if (v->op != AIR_CALL) return 0;
  const AirCall *call = &al->f.calls[v->aux];
  if (!call->is_short || (int)call->short_data_idx < 0 || (int)call->short_data_idx >= al->ndata) return 0;
  const DataItem *d = &al->data[call->short_data_idx];
  if (d->kind != DK_SHORT || !d->misc || CL_MiscLo(d->misc)) return 0;
  const char *name = CL_RelocName(d->misc);
  return AiwnAotInlineApply(cc, &al->f, k, i, name, trace);
}

static unsigned air_aot_inline_tiny_calls(AirLower *al, CCmpCtrl *cc, int mode) {
  int trace = aiwn_env_snapshot().block_trace;
  if (mode == 1) {
    for (unsigned k = 0; k < al->f.nb; k++)
      for (unsigned i = al->f.block[k].start; i < al->f.block[k].end; i++)
        if (air_aot_inline_at(al, cc, k, i, trace)) return 1;
    return 0;
  }
  /* A small, pure leaf contains no calls. Walk original sites backwards so
   * insertion cannot renumber the unvisited sites or trigger recursion. */
#ifdef __e2k__
  enum { MAX_SITES = 32, MAX_GROWTH = 192 };
#else
  enum { MAX_SITES = 16, MAX_GROWTH = 48 };
#endif
  const unsigned initial = al->f.nv;
  unsigned inlined = 0;
  for (unsigned k = al->f.nb; k--;) {
    unsigned start = al->f.block[k].start;
    for (unsigned i = al->f.block[k].end; i-- > start;) {
      if (inlined == MAX_SITES || al->f.nv > AIR_INLINE_CALLER_VALUES ||
          al->f.nv - initial > MAX_GROWTH - AIR_INLINE_VALUES)
        return inlined;
      inlined += air_aot_inline_at(al, cc, k, i, trace);
    }
  }
  return inlined;
}

static unsigned air_jit_inline_leaves(AirFunction *f, unsigned count) {
  /* No indirect targets, raw-asm bindings, bounds-check callbacks or
   * long caller walks. Reverse order keeps unvisited AIR IDs stable. */
  if (!count || !f->ncalls || f->nv > AIWN_JIT_INLINE_CALLER_VALUES ||
      f->nasms || f->npins || f->bc_fail_fn) return 0;
  unsigned inlined = 0;
  for (unsigned k = f->nb; k--;) {
    unsigned start = f->block[k].start;
    for (unsigned i = f->block[k].end; i-- > start;) {
      const AirValue *v = &f->v[i];
      if (v->op != AIR_CALL || f->calls[v->aux].is_short ||
          f->v[v->a].op != AIR_IMM) continue;
#ifdef __e2k__
      if (AiwnJitInlineApply(f, k, i, (uintptr_t)f->v[v->a].imm, count) &&
          ++inlined == 16) return inlined;
#else
      if (AiwnJitInlineApply(f, k, i, (uintptr_t)f->v[v->a].imm, count) &&
          ++inlined == 4) return inlined;
#endif
    }
  }
  return inlined;
}

#if AIWN_BLOCK_NATIVE && defined(AIWN_JVM_HCRT_PROBE)
/* Development probe only, built with -DAIWN_JVM_HCRT_PROBE=ON. HCRT still
 * builds normally. The driver matches these live AIR bodies to the native
 * image's first IET_MAIN records by code offset + relocation name + addend. */
/* IET_MAIN returns are ignored by the native loader. Preserve the actual
 * TaskInit call (and its return type) but expose this thunk as Java void.
 * Nothing here defines or emulates the imported TaskInit body. */
static int hcrt_jvm_write_class(const char *path, unsigned long long rip,
                                const AirMachineCode *code) {
  char file[4096];
  if (snprintf(file, sizeof file, "%s/HcrtInit%llx.class", path, rip) >= (int)sizeof file)
    return 0;
  FILE *out = fopen(file, "wbx");
  if (!out) {
    fprintf(stderr, "hcrt-jvm: duplicate or unwritable class at %llx\n", rip);
    return 0;
  }
  int ok = fwrite(code->bytes, 1, code->size, out) == code->size;
  if (fclose(out) || !ok) { remove(file); return 0; }
  return 1;
}

static void hcrt_jvm_emit_task_record(const char *path, unsigned long long rip,
                                      const AirLower *al) {
  const AirFunction *f = &al->f;
  const AirValue *v = f->v;
  const AirCall *call = &f->calls[0];
  if (!call->is_short || call->is_vararg || call->ret_f64 ||
      call->has_vargc_val || call->vargc_imm ||
      call->nargs != 2 || call->arg_start != 0 || f->ncall_args != 2 ||
      f->call_args[0].val != 4 || f->call_args[1].val != 3 ||
      f->call_args[0].is_f64 || f->call_args[1].is_f64 ||
      v[0].imm || call->short_data_idx != v[0].aux || v[1].op != AIR_DATA_ADDR ||
      v[1].imm || (unsigned)v[1].aux >= (unsigned)al->ndata ||
      v[2].op != AIR_LOAD || v[2].a != 1 || v[2].aux != 24 ||
      v[3].op != AIR_IMM || v[3].imm ||
      v[4].op != AIR_LOAD || v[4].a != 2 || v[4].aux != 8 ||
      v[5].op != AIR_CALL || v[5].aux != 0 || v[5].a != 0 ||
      f->block[0].result == 0) return;
  const DataItem *d = al->data + v[1].aux;
  if (d->kind != DK_RELOC || !d->misc || strcmp(CL_RelocName(d->misc), "adam_task") ||
      CL_RelocAddend(d->misc)) return;

  AirValue values[6];
  memcpy(values, v, sizeof values);
  // A short call carries its target in AirCall and then the AIR binding;
  // the companion address value is dead and must not become a host address.
  values[0] = (AirValue){.op=AIR_NOP, .type=AIR_I64, .line=v[0].line};
  // Embedding supplies the existing live relocation cell, not a copied
  // task pointer. Keep both original loads, the zero and the original call.
  values[1] = (AirValue){.op=AIR_ARG, .type=AIR_I64, .line=v[1].line};
  uint8_t param = 0;
  AirFunction linked = *f;
  linked.v = values; linked.vcap = linked.nv;
  linked.argc = linked.param_cap = 1; linked.param_f64 = &param;
  const AirJvmImport import = {"aiwnios/runtime/HcrtTaskRuntime", "taskInit", "(JJ)J"};
  const AirJvmBinding binding = {5, 1};
  const AirJvmMethod method = {.name="run", .function=&linked,
                               .calls=&binding, .ncalls=1, .returns_void=1};
  char cls[64];
  snprintf(cls, sizeof cls, "HcrtInit%llx", rip);
  AirMachineCode code = {0};
  AirCompileError err = {0};
  if (!air_compile_jvm_module_linked(cls, &method, 1, NULL, 0, NULL, 0,
                                    &import, 1, 1, &code, &err)) {
    fprintf(stderr, "hcrt-jvm: task-record failed %llx: %s\n", rip,
            err.message ? err.message : "cannot emit");
    return;
  }
  if (hcrt_jvm_write_class(path, rip, &code))
    fprintf(stderr, "hcrt-jvm: task-record %llx adam_task 0 TaskInit (JJ)J\n", rip);
  free(code.bytes);
}


/* Link the actual nullary short startup thunk, not a synthetic Java call. */
static void hcrt_jvm_emit_boot_call(const char *path, unsigned long long rip,
                                    const AirFunction *f, const char *name, const char *method) {
  AirValue vals[2] = {{.op=AIR_NOP, .type=AIR_I64}, f->v[1]};
  AirFunction linked = *f;
  linked.v = vals; linked.vcap = linked.nv;
  const AirJvmImport imp = {"aiwnios/runtime/HcrtCompilerStartup", method, "()J"};
  const AirJvmBinding binding = {1,1};
  const AirJvmMethod thunk = {.name="run", .function=&linked, .calls=&binding, .ncalls=1, .returns_void=1};
  char cls[64];
  snprintf(cls, sizeof cls, "HcrtInit%llx", rip);
  AirMachineCode code = {0};
  AirCompileError err = {0};
  if (!air_compile_jvm_module_linked(cls, &thunk, 1, NULL, 0, NULL, 0, &imp, 1, 1, &code, &err)) return;
  if (hcrt_jvm_write_class(path, rip, &code))
    fprintf(stderr, "hcrt-jvm: boot-call %llx %s\n", rip, name);
  free(code.bytes);
}

#include "../aiwn_sort.h"

#define HCRT_RIP_LESS(a, b) ((a) < (b))
AIWN_DEFINE_SORT(hcrt_rip_sort, uint64_t, HCRT_RIP_LESS)

static int hcrt_rip_compare(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

static void hcrt_jvm_probe(CCmpCtrl *cc, const CLFuncInfo *info,
                           const AirLower *al) {
  static _Thread_local int checked;
  static _Thread_local const char *path;
  static _Thread_local uint64_t offsets[32768];
  static _Thread_local unsigned count;
  if (!info->is_aot || cc->backend_user_data4) return;
  if (!checked) {
    checked = 1;
    path = getenv("AIWN_HCRT_JVM_PROBE_DIR");
    if (path && *path) {
      char file[4096];
      if (snprintf(file, sizeof file, "%s/request.txt", path) >= (int)sizeof file) return;
      FILE *in = fopen(file, "r");
      if (!in) return;
      unsigned long long rip;
      while (count < sizeof offsets / sizeof offsets[0] && fscanf(in, "%llx", &rip) == 1)
        offsets[count++] = rip;
      fclose(in);
      hcrt_rip_sort(offsets, count);
    }
  }
  if (!count) return;
  unsigned long long rip = (uint64_t)cc->backend_user_data3;
  uint64_t key = rip;
  if (!bsearch(&key, offsets, count, sizeof *offsets, hcrt_rip_compare)) return;

  // Closed patterns for the isolated startup test. No arbitrary calls,
  // native Aiwnios process addresses or changing ordinary compilation.
  const AirFunction *f = &al->f;
  if (f->argc || f->nb != 1 || f->nvars || f->nasms || f->npins ||
      f->block[0].exit != AIR_RET || f->block[0].start ||
      f->block[0].end != f->nv || f->is_vararg) return;
  const AirValue *v = f->v;
  unsigned indexes[2] = {0, 0}, argc = 1;
  unsigned literal_width = 0;
  unsigned long long literal_bits = 0;
  const DataItem *blob = NULL;
  const char *want0 = NULL, *want1 = NULL;
  if (f->nv == 2 && f->ncalls == 1 && f->calls[0].is_short && !f->calls[0].nargs &&
      v[0].op == AIR_SHORT_ADDR && v[1].op == AIR_CALL && !v[1].aux &&
      (unsigned)v[0].aux < (unsigned)al->ndata) {
    const DataItem *d = al->data + v[0].aux;
    if (d->kind == DK_SHORT && d->misc) {
      const char *name = CL_RelocName(d->misc);
      if (!name) return;
      static int compiler_records = -1;
      const char *method = !strcmp(name, "CmpLoadDefines") ? "loadDefines" :
                           !strcmp(name, "CmpFillTables") ? "fillTables" :
                           !strcmp(name, "CMiscInit") ? "initMisc" : NULL;
      if (method && aiwn_env_once_set(&compiler_records, "AIWN_HCRT_COMPILER_RECORDS") && !v[0].imm && !v[1].a &&
          !f->calls[0].is_vararg && !f->calls[0].has_vargc_val && !f->calls[0].vargc_imm &&
          !f->calls[0].ret_f64 && !f->ncall_args && f->calls[0].short_data_idx==v[0].aux)
        hcrt_jvm_emit_boot_call(path, rip, f, name, method);
      else fprintf(stderr, "hcrt-jvm: unresolved-startup-call %llx %s\n", rip, name);
    }
    return;
  }
  enum { MAX_VALUES = 64 };
  if (f->nv == 4 && f->ncalls == 1 && f->calls[0].nargs == 1 &&
      !f->calls[0].is_short && !f->calls[0].is_vararg && !f->calls[0].has_vargc_val &&
      !f->calls[0].vargc_imm && !f->calls[0].ret_f64 && !f->calls[0].arg_start &&
      f->ncall_args == 1 && !f->call_args[0].is_f64 &&
      v[0].op == AIR_DATA_ADDR && !v[0].imm && (unsigned)v[0].aux < (unsigned)al->ndata &&
      v[1].op == AIR_LOAD && v[1].a == 0 && v[1].aux == 24 &&
      v[2].op == AIR_SHORT_ADDR && !v[2].imm && (unsigned)v[2].aux < (unsigned)al->ndata &&
      v[3].op == AIR_CALL && v[3].a == 1 && !v[3].aux && f->call_args[0].val == 2) {
    const DataItem *d = al->data + v[0].aux, *target = al->data + v[2].aux;
    if (d->kind != DK_RELOC || !d->misc || target->kind != DK_SHORT || !target->misc ||
        CL_RelocAddend(d->misc) || CL_MiscLo(target->misc)) return;
    const char *service = CL_RelocName(d->misc), *guest = CL_RelocName(target->misc);
    if (!service || !guest) return;
    static int kb_record = -1, ms_record = -1;
    if ((!strcmp(service, "SetKBCallback") && !strcmp(guest, "KBCb") &&
         aiwn_env_once_set(&kb_record, "AIWN_HCRT_KEYBOARD_RECORD")) ||
        (!strcmp(service, "SetMSCallback") && !strcmp(guest, "HMSSet4") &&
         aiwn_env_once_set(&ms_record, "AIWN_HCRT_MOUSE_RECORD"))) {
      // Preserve the relocation load and original indirect call. Only the
      // external service and symbolic guest address become managed handles.
      indexes[1] = 2;
      argc = 2;
      want0 = service; want1 = guest;
    } else {
      fprintf(stderr, "hcrt-jvm: unresolved-callback %llx %s %s\n", rip, service, guest);
      return;
    }
  } else if (f->nv == 9 && f->ncalls) {
    // SetGs(&cpu_structs[0]): raw AIR has a long-carrier indirect call.
    if (f->ncalls != 1 || f->ncall_args != 1 || f->call_args[0].val != 7 ||
        f->call_args[0].is_f64 || f->calls[0].is_short || f->calls[0].is_vararg ||
        f->calls[0].nargs != 1 || f->calls[0].arg_start != 0 ||
        v[3].op != AIR_LOAD || v[3].a != 2 || v[3].aux != 24 ||
        v[4].op != AIR_IMM || v[4].imm || v[5].op != AIR_IMM || v[5].imm != 272 ||
        v[6].op != AIR_MUL || v[6].a != 4 || v[6].b != 5 ||
        v[7].op != AIR_ADD || v[7].a != 3 || v[7].b != 6 ||
        v[8].op != AIR_CALL || v[8].a != 1 || v[8].aux != 0) return;
    indexes[1] = 2;
    argc = 2;
    want0 = "SetGs"; want1 = "cpu_structs";
  } else if (f->nv == 8 && f->ncalls) {
    // aiwnios_boot_task=__CAlloc(sizeof CTask), with the default heap (0).
    // Only the two relocation cells may change. In particular do not replace
    // the real size, the AIR_CALL, or the store of its result.
    if (f->ncalls != 1 || f->ncall_args != 2 || f->calls[0].is_short ||
        f->calls[0].is_vararg || f->calls[0].ret_f64 || f->calls[0].nargs != 2 ||
        f->calls[0].arg_start != 0 || f->call_args[0].val != 4 ||
        f->call_args[1].val != 5 || f->call_args[0].is_f64 || f->call_args[1].is_f64 ||
        v[3].op != AIR_LOAD || v[3].a != 2 || v[3].aux != 24 ||
        v[4].op != AIR_IMM || v[4].imm != 3126 || v[5].op != AIR_IMM || v[5].imm ||
        v[6].op != AIR_CALL || v[6].a != 3 || v[6].aux != 0 ||
        v[7].op != AIR_STORE || v[7].a != 1 || v[7].b != 6 || v[7].aux != 8) return;
    indexes[1] = 2;
    argc = 2;
    want0 = "aiwnios_boot_task"; want1 = "__CAlloc";
  } else if (f->nv == 6 && !f->ncalls && v[0].op == AIR_DATA_ADDR &&
             v[2].op == AIR_DATA_ADDR && v[3].op == AIR_LOAD && v[3].a == 2 &&
             v[4].op == AIR_LOAD && v[4].a == 3 && v[5].op == AIR_STORE &&
             v[5].a == 1 && v[5].b == 4) {
    if (v[3].aux != 24 || v[4].aux != 8 || v[5].aux != 8) return;
    indexes[1] = 2;
    argc = 2;
    want0 = "adam_task"; want1 = "aiwnios_boot_task";
  } else if (f->nv == 6 && f->ncalls == 1) {
    if (f->calls[0].is_short && v[0].op == AIR_SHORT_ADDR &&
        v[0].aux >= 0 && v[0].aux < al->ndata && al->data[v[0].aux].kind == DK_SHORT &&
        al->data[v[0].aux].misc && CL_RelocName(al->data[v[0].aux].misc) &&
        !strcmp(CL_RelocName(al->data[v[0].aux].misc), "TaskInit")) {
      fprintf(stderr, "hcrt-jvm: task-init %llx\n", rip);
      if (aiwn_env_flag("AIWN_HCRT_TASK_RECORD", 1))
        hcrt_jvm_emit_task_record(path, rip, al);
      return;
    }
    if (f->ncall_args != 1 || f->call_args[0].val != 4 ||
        f->call_args[0].is_f64 || f->calls[0].is_short || f->calls[0].is_vararg ||
        f->calls[0].nargs != 1 || f->calls[0].arg_start != 0 ||
        v[3].op != AIR_LOAD || v[3].a != 2 || v[3].aux != 24 ||
        v[4].op != AIR_LOAD || v[4].a != 3 || v[4].aux != 8 ||
        v[5].op != AIR_CALL || v[5].a != 1 || v[5].aux != 0) return;
    indexes[1] = 2;
    argc = 2;
    want0 = "SetFs"; want1 = "adam_task";
  } else {
    // One store containing a closed expression, possibly a pointer to a literal.
    if (f->nv < 4 || f->nv > MAX_VALUES || f->ncalls) return;
    unsigned store_idx = f->nv - 1;
    if (f->nv >= 5 && v[f->nv - 1].op == AIR_BITCAST_F2I &&
        v[f->nv - 2].op == AIR_STORE && v[f->nv - 1].a == v[f->nv - 2].b)
      store_idx = f->nv - 2;
    const AirValue *store = v + store_idx;
    if (store->op != AIR_STORE || store->a != 1 || store->b != store_idx - 1) return;
    if (store_idx == 3 && f->nv == 4 && store->aux == 8 && v[2].op == AIR_DATA_ADDR && !v[2].imm &&
        v[2].aux >= 0 && v[2].aux < al->ndata && al->data[v[2].aux].kind == DK_BYTES) {
      blob = al->data + v[2].aux;
      if (!blob->bytes || !blob->len || blob->len > 4096 ||
          blob->align != 1 || blob->bytes[blob->len-1]) return;
      indexes[1] = 2;
      argc = 2;
    } else {
      unsigned raw_aux = (unsigned)store->aux;
      literal_width = raw_aux & 15u;
      if ((raw_aux & ~47u) ||
          (literal_width != 1 && literal_width != 2 && literal_width != 4 && literal_width != 8))
        return;
      // This computes diagnostic bits ONLY. The emitted body retains every
      // operator, and the JVM store is checked against an independent source oracle.
      uint64_t bits[MAX_VALUES];
      for (unsigned i = 2; i < store_idx; ++i) {
        const AirValue *t = v+i;
        if (t->op == AIR_IMM) bits[i] = (uint64_t)t->imm;
        else {
          if (t->a < 2 || t->a >= i) return;
          if (t->op == AIR_NEG && t->type == AIR_I64) bits[i] = 0-bits[t->a];
          else if (t->op == AIR_BITCAST_F2I && t->type == AIR_I64) bits[i] = bits[t->a];
          else if (t->op == AIR_BITCAST_I2F && t->type == AIR_F64) bits[i] = bits[t->a];
          else if ((t->op == AIR_ZEXT || t->op == AIR_SEXT) && t->type == AIR_I64 && !t->b) {
            uint64_t x = bits[t->a];
            if (t->aux == 1)
              bits[i] = t->op == AIR_ZEXT ? (uint64_t)(uint8_t)x : (uint64_t)(int64_t)(int8_t)x;
            else if (t->aux == 2)
              bits[i] = t->op == AIR_ZEXT ? (uint64_t)(uint16_t)x : (uint64_t)(int64_t)(int16_t)x;
            else if (t->aux == 4)
              bits[i] = t->op == AIR_ZEXT ? (uint64_t)(uint32_t)x : (uint64_t)(int64_t)(int32_t)x;
            else return;
          } else {
            if (t->b < 2 || t->b >= i || t->type != AIR_I64) return;
            if (t->op == AIR_ADD) bits[i] = bits[t->a]+bits[t->b];
            else if (t->op == AIR_OR) bits[i] = bits[t->a]|bits[t->b];
            else if (t->op == AIR_SHL && bits[t->b] < 64) bits[i] = bits[t->a] << bits[t->b];
            else return;
          }
        }
      }
      literal_bits = bits[store_idx - 1];
      if (literal_width < 8) literal_bits &= (1ULL << (literal_width*8)) - 1;
    }
  }
  if (v[1].op != AIR_LOAD || v[1].a || (v[1].aux != 8 && v[1].aux != 24)) return;
  const char *names[2];
  long long adds[2];
  AirValue vals[MAX_VALUES];
  memcpy(vals, v, f->nv * sizeof *v);
  for (unsigned i = 0; i < argc; ++i) {
    unsigned id = indexes[i];
    int callback = want1 && (!strcmp(want1, "KBCb") || !strcmp(want1, "HMSSet4")) && i == 1;
    AirOp addr = callback ? AIR_SHORT_ADDR : AIR_DATA_ADDR;
    if (v[id].op != addr || v[id].imm || v[id].aux < 0 ||
        v[id].aux >= al->ndata) return;
    const DataItem *d = al->data + v[id].aux;
    if (blob && i == 1) {
      if (blob != d) return;
      names[i] = NULL;
      adds[i] = 0;
    } else {
      if (d->kind != (callback ? DK_SHORT : DK_RELOC) || !d->misc) return;
      names[i] = CL_RelocName(d->misc);
      if (!names[i] || !*names[i]) return;
      adds[i] = (long long)(callback ? CL_MiscLo(d->misc) : CL_RelocAddend(d->misc));
    }
    // Only the relocation cell changes to a Java-owned argument. The
    // original load, address expressions, calls and stores remain intact.
    vals[id] = (AirValue){.op=AIR_ARG, .type=AIR_I64, .imm=i, .line=v[id].line};
  }
  // The driver validates every symbol, addend and exact blob bytes against
  // both the native patch stream and the original source declarations.
  if (blob && adds[0] < 0) return;
  if (argc == 2 && !blob) {
    if (!want0 || !want1 || strcmp(names[0], want0) || strcmp(names[1], want1) || adds[0] || adds[1]) return;
  }
  uint8_t param[2] = {0};
  AirFunction linked = *f;
  linked.v = vals; linked.vcap = linked.nv;
  linked.argc = linked.param_cap = argc; linked.param_f64 = param;
  char cls[64];
  snprintf(cls, sizeof cls, "HcrtInit%llx", rip);
  AirMachineCode code = {0};
  AirCompileError err = {0};
  if (!air_compile_jvm_unsafe(&linked, cls, "run", &code, &err)) {
    fprintf(stderr, "hcrt-jvm: %s: %s\n", cls, err.message ? err.message : "cannot emit");
    return;
  }
  if (hcrt_jvm_write_class(path, rip, &code)) {
    fprintf(stderr, "hcrt-jvm: emitted %llx %s %lld", rip, names[0], adds[0]);
    if (argc == 2 && !blob) fprintf(stderr, " %s %lld", names[1], adds[1]);
    fputc('\n', stderr);
    if (literal_width)
      fprintf(stderr, "hcrt-jvm: literal %llx %u %016llx\n", rip, literal_width, literal_bits);
    if (blob) {
      fprintf(stderr, "hcrt-jvm: static-data %llx ", rip);
      for (size_t i = 0; i < blob->len; ++i) fprintf(stderr, "%02x", blob->bytes[i]);
      fputc('\n', stderr);
    }
  }
  free(code.bytes);
}

/* Developer-only census of actual AIR bodies emitted by the self-hosted HCRT
 * AOT compiler. Report symbolic edges; never serialize host pointers. */
static const DataItem *hcrt_call_data(const AirLower *al, const AirValue *call) {
  const AirFunction *f = &al->f;
  const AirCall *sig = &f->calls[call->aux];
  unsigned idx;
  if (sig->is_short) {
    idx = (unsigned)sig->short_data_idx;
  } else {
    const AirValue *v = &f->v[call->a];
    // Native AOT calls through an eight-byte relocation slot.
    if (v->op == AIR_LOAD && (v->aux & ~16) == 8) v = &f->v[v->a];
    if ((v->op != AIR_SHORT_ADDR && v->op != AIR_DATA_ADDR) || v->imm) return NULL;
    idx = (unsigned)v->aux;
  }
  return idx < (unsigned)al->ndata ? &al->data[idx] : NULL;
}

static void hcrt_task_census(CCmpCtrl *cc, const CLIrArray *ir,
                             const CLFuncInfo *info, const AirLower *al) {
  static _Thread_local int enabled = -1;
  if (enabled < 0) enabled = aiwn_env_flag("AIWN_HCRT_TASK_CENSUS", 1);
  if (!enabled || !info->is_aot || !cc->backend_user_data4) return;
  const HcCHashFun *fun = (const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
  const char *name = (const char *)fun->base.base.base.str;
  if (!name || !*name) return;
  unsigned long long rip = (uint64_t)cc->backend_user_data3;
  const AirFunction *f = &al->f;
  unsigned cir = 0;
  for (int i = 1; i < ir->n_order; ++i) if (ir->order[i]) ++cir;
  unsigned char *call_slots = al->ndata ? calloc((size_t)al->ndata, 1) : NULL;
  if (al->ndata && !call_slots) abort();
  fprintf(stderr, "hcrt-deps: fn %llx %s %u %u %u %u %d %d %u %d\n", rip, name,
          cir, f->nv, f->nb, f->argc, f->frame_size, f->npins, f->nasms, f->is_vararg);
  for (unsigned i = 0; i < f->nv; ++i) {
    const AirValue *v = &f->v[i];
    if (v->op != AIR_CALL) continue;
    const AirCall *sig = &f->calls[v->aux];
    const DataItem *d = hcrt_call_data(al, v);
    const char *symbol = d && d->misc ? CL_RelocName(d->misc) : "";
    if (d) call_slots[d-al->data] = 1;
    fprintf(stderr, "hcrt-deps: call %u %u %s %s\n", i, sig->nargs,
            *symbol ? (d->kind == DK_SHORT ? "short" : "relocation") : "indirect",
            *symbol ? symbol : "-");
  }
  for (int i = 0; i < al->ndata; ++i) {
    const DataItem *d = &al->data[i];
    if (call_slots[i]) continue;
    if (d->kind == DK_BYTES)
      fprintf(stderr, "hcrt-deps: blob %zu %zu\n", d->len, d->align);
    else if (d->misc && (d->kind == DK_RELOC || d->kind == DK_SHORT) &&
             CL_RelocName(d->misc) && *CL_RelocName(d->misc))
      fprintf(stderr, "hcrt-deps: address %s\n", CL_RelocName(d->misc));
  }
  free(call_slots);
  if (!strcmp(name, "TaskInit")) {
    AirMachineCode code = {0};
    AirCompileError diagnostic = {0};
    int ok = air_compile_jvm_unsafe(f, "HcrtTaskDryRun", name, &code, &diagnostic);
    fprintf(stderr, "hcrt-deps: emit %s\n", ok ? "ok" :
            diagnostic.message ? diagnostic.message : "unknown failure");
    free(code.bytes);
  }
  fprintf(stderr, "hcrt-deps: end\n");
}

#endif
#if AIWN_BLOCK_NATIVE
static void air_dump_failure(const AirLower *al, CCmpCtrl *cc,
                             const CLFuncInfo *info, const char *stage,
                             const char *reason) {
  static _Thread_local int cached = -1;
  if (cached < 0) cached = aiwn_env_flag("AIWN_AIR_DUMP_FAIL", 1);
  if (!cached) return;
  const char *fn = info && info->is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
  unsigned lmin = al->dbg_min > 0 ? (unsigned)al->dbg_min : UINT32_MAX;
  unsigned lmax = al->dbg_max > 0 ? (unsigned)al->dbg_max : 0;
#ifdef _WIN32
  _lock_file(stderr);
#else
  flockfile(stderr);
#endif
  fprintf(stderr, "AIR %s failed in '%s' lines=%u..%u blocks=%u values=%u: %s\n",
          stage, (fn && *fn) ? fn : "<anon>", lmin, lmax,
          al->f.nb, al->f.nv, reason ? reason : "unknown");
  const AirFunction *f = &al->f;
  for (unsigned k = 0; k < f->nb; k++) {
    const AirBlock *b = &f->block[k];
    fprintf(stderr, "  block %u [%u..%u) line=%d:\n", k, b->start, b->end, b->line);
    for (unsigned i = b->start; i < b->end && i < f->nv; i++) {
      const AirValue *v = &f->v[i];
      fprintf(stderr, "    %%%u = %s ty=%u a=%u b=%u c=%u aux=%d imm=%llu line=%d\n",
              i, air_opcode_name(v->op), (unsigned)v->type, v->a, v->b, v->c,
              v->aux, (unsigned long long)v->imm, v->line);
    }
    fprintf(stderr, "    %s res=%u target=%u\n",
            air_exit_name(b->exit), b->result, b->target);
  }
#ifdef _WIN32
  _unlock_file(stderr);
#else
  funlockfile(stderr);
#endif
}
#endif

#if AIWN_ARCH_X86_64 || AIWN_ARCH_AARCH64
static int air_jit_entry_in_range(const void *exec, size_t site, uint64_t target) {
#if AIWN_ARCH_AARCH64
  int64_t disp = (int64_t)target - (int64_t)(uintptr_t)((const uint8_t *)exec + site);
  return !(disp & 3) && disp >= -(1 << 27) && disp < (1 << 27);
#else
  int64_t disp = (int64_t)target - (int64_t)(uintptr_t)((const uint8_t *)exec + site + 4);
  return disp >= INT32_MIN && disp <= INT32_MAX;
#endif
}

/* Patch one direct-JIT-call relocation, emitting a 16-byte long-branch
 * veneer at *vcur (< data_off) if the target exceeds PC-relative range. */
static int air_patch_jit_entry_reloc(uint8_t *base_rw, const void *exec,
                                     size_t site, uint64_t target,
                                     size_t *veneer_slot, size_t *vcur,
                                     size_t data_off) {
#if AIWN_ARCH_AARCH64
  int64_t disp = (int64_t)target - (int64_t)(uintptr_t)((const uint8_t *)exec + site);
  if ((disp & 3) || disp < -(1 << 27) || disp >= (1 << 27)) {
    if (!*veneer_slot) {
      if (*vcur + 16 > data_off) return 0;
      /* 16-byte veneer: ldr x17, #8; br x17; .quad target */
      static const uint32_t v_insns[2] = {0x58000051u, 0xd61f0220u};
      memcpy(base_rw + *vcur, v_insns, 8);
      memcpy(base_rw + *vcur + 8, &target, 8);
      *veneer_slot = *vcur;
      *vcur += 16;
    }
    disp = (int64_t)*veneer_slot - (int64_t)site;
  }
  uint32_t orig = 0;
  memcpy(&orig, base_rw + site, sizeof orig);
  /* Tail-jump relocations emit B; ordinary calls emit BL. Preserve the
   * opcode so a tail branch never becomes a call (which would clobber X30
   * and return into the torn-down epilogue). */
  uint32_t op = orig & UINT32_C(0xfc000000);
  if (op != UINT32_C(0x14000000) && op != UINT32_C(0x94000000))
    op = UINT32_C(0x94000000);
  uint32_t br = op | ((uint32_t)(disp >> 2) & UINT32_C(0x03ffffff));
  memcpy(base_rw + site, &br, sizeof br);
  return 1;
#else
  int64_t disp = (int64_t)target - (int64_t)(uintptr_t)((const uint8_t *)exec + site + 4);
  if (disp < INT32_MIN || disp > INT32_MAX) {
    if (!*veneer_slot) {
      if (*vcur + 16 > data_off) return 0;
      /* jmp [rip+0]; dq entry. Preserves all argument and return registers. */
      static const uint8_t jmp_rip0[6] = {0xff, 0x25, 0, 0, 0, 0};
      memcpy(base_rw + *vcur, jmp_rip0, sizeof jmp_rip0);
      memcpy(base_rw + *vcur + 6, &target, 8);
      *veneer_slot = *vcur;
      *vcur += 16;
    }
    disp = (int64_t)*veneer_slot - (int64_t)site - 4;
  }
  int32_t d32 = (int32_t)disp;
  memcpy(base_rw + site, &d32, sizeof d32);
  return 1;
#endif
}
#endif

#include "tier.inc"

#if AIWN_BLOCK_NATIVE
static int aiwn_pgo_reserve_slot(void *ctx, uint32_t base_idx, uint32_t nblocks,
                                 int *data_idx_out) {
  (void)nblocks;
  AirLower *al = (AirLower *)ctx;
  DataItem *d = air_data_add(al, DK_PGO_PTR, 8, NULL);
  if (!d || !air_data_push(al, d, NULL, 8)) return 0;
  d->pgo_byte_off = (uint64_t)base_idx * sizeof(uint64_t);
  *data_idx_out = al->ndata - 1;
  return 1;
}

static void aiwn_pgo_instrument_fn(AirLower *al, const char *fn_name) {
  if (!AiwnPgoInstrumentEnabled() || !al->is_aot || !fn_name || !*fn_name)
    return;
  int ndata_before = al->ndata;
  const char *err_before = al->err;
  if (!air_pgo_instrument_fn(&al->f, AiwnPgoBlockMap(), fn_name,
                             al->pgo_cfg_hash, al->pgo_has_hash,
                             &al->alloc, &al->opt_scratch,
                             aiwn_pgo_reserve_slot, NULL, al)) {
    // AIR rolls back its counter map and IR, not our relocation payload.
    // Keep existing data/error state when optional instrumentation is skipped.
    while (al->ndata > ndata_before)
      free(al->data[--al->ndata].bytes);
    al->err = err_before;
  }
}
#endif

static int air_verify_reopt(AirLower *al, CCmpCtrl *cc, const CLFuncInfo *info,
                            const char *stage, const char *msg,
                            const char **reason_out) {
  if ((!al->f.skip_verify && !air_valid(&al->f)) ||
      !air_optimize_target_scratch(&al->f, &al->alloc, 1, &al->opt_scratch)) {
    air_dump_failure(al, cc, info, stage, msg);
    if (reason_out) *reason_out = msg;
    return 0;
  }
  return 1;
}

static char *air_try_compile(CCmpCtrl *cc, const CLIrArray *ir, CLFuncInfo *info,
                             int64_t *size, char **dbg, CHeapCtrl *heap,
                             const char **reason_out) {
  int jvm_return_raw = RT_UNDEF;
#if AIWN_BLOCK_NATIVE
  const AirJvmRequest *jvm = air_jvm_request(cc, info);
  if (jvm) jvm_return_raw = air_holyc_result(cc);
#endif
  /* Empty function fast path (single IC_NOP). JIT-only and only for
   * zero-parameter, non-vararg, non-JVM functions: AOT bodies need symbol,
   * signature and inline registration, JVM requests need an export, and a
   * function with parameters must pop them (callee cleanup) and publish its
   * f64 mask, all of which the full lowering path does. */
  if (!info->is_aot && !info->is_vargs && info->param_count == 0
#if AIWN_BLOCK_NATIVE
      && !jvm
#endif
  ) {
    int nn = 0, only_nop = 1;
    for (int i = 1; i < ir->n_order; i++) {
      if (!ir->order[i]) continue;
      nn++;
      if (CL_IrNode(ir, (uint32_t)i)->op != IC_NOP) { only_nop = 0; break; }
    }
    if (nn == 1 && only_nop) {
#if AIWN_ARCH_RISCV64
      static const unsigned char nop_bytes[] = {0x13,0x05,0x00,0x00, 0x67,0x80,0x00,0x00};
#elif AIWN_ARCH_AARCH64
      static const unsigned char nop_bytes[] = {0x00,0x00,0x80,0x52, 0xc0,0x03,0x5f,0xd6};
#elif AIWN_ARCH_S390X
      static const unsigned char nop_bytes[] = {0xa7,0x29,0x00,0x00, 0x07,0xfe};
#else
      static const unsigned char nop_bytes[3] = {0x31, 0xc0, 0xc3};
#endif
      void *exec = CL_CodeAlloc(heap, (int64_t)sizeof nop_bytes);
      if (!exec) { if (reason_out) *reason_out = "code alloc failed"; return NULL; }
      unsigned char *p = (unsigned char *)CL_CodeWritePtr(exec);
      memcpy(p, nop_bytes, sizeof nop_bytes);
#if AIWN_BLOCK_RISC || AIWN_BLOCK_S390X
      aiwn_flush_code(p, sizeof nop_bytes);
#endif
      char *entry = (char *)aiwn_publish_code_ptr(p);
      aiwn_tier_track_direct(heap, entry, 0);
      fnsig_add((uint64_t)(uintptr_t)entry, 0, 0, 0);
      if (size) *size = (int64_t)sizeof nop_bytes;
      if (dbg) dbg[0] = entry;
      free((void *)(uintptr_t)cc->backend_user_data0);
      cc->backend_user_data0 = 0;
      return entry;
    }
  }

  AirLower *al = air_get_ctx();
  if (!al) { if (reason_out) *reason_out = "oom ctx"; return NULL; }
  air_reset_ctx(al);

#if AIWN_ARCH_X86_64
  /* Detect host x86-64 ISA features once via AIR's XGETBV-checked CPUID probe
   * (or honor an explicit AIWN_MARCH override), respecting AIWN_NO_AVX. */
  static int air_isa_inited = 0;
  static AirIsaFeatures air_isa = {0};
  if (!air_isa_inited) {
    air_isa_inited = 1;
    AiwnEnv isa_env = aiwn_env_snapshot();
    const char *march = (isa_env.march && *isa_env.march) ? isa_env.march : "native";
    if (!air_isa_features(march, air_cpu_features(), &air_isa))
      air_isa_features("native", air_cpu_features(), &air_isa);
    if (aiwn_env_no_avx()) {
      air_isa.use_avx = 0;
      air_isa.target_features &= (uint16_t)~(AIR_FEATURE_AVX2 | AIR_FEATURE_FMA3 |
                                             AIR_FEATURE_X64_FMA3_AOT | AIR_FEATURE_AVX512F);
    }
  }
  al->f.use_avx = air_isa.use_avx;
  al->f.target_features |= air_isa.target_features;
  if (air_isa.target_features)
    al->f.march_explicit = 1;
#endif

  const int bootstrap = AiwnIsBootstrapBuild();
  // Preserve the existing validated AIR leaf inliner when its registry is active.
  al->use_known_entries = CL_KnownCallsEnabled() && !AiwnJitInlineCount();
  al->bootstrap_licm = bootstrap ? aiwn_env_snapshot().block_licm : 0;
#if AIWN_BLOCK_NATIVE
  AirJvmImageNode *image = air_jvm_image_begin(cc, info);
  if (image) {
    /* The native ABI returns floating-point bits as integers. Lower the
     * very same typed CIR for the JVM ABI before using native scratch. */
    al->jvm_image = 1;
    if (!air_lower_full(al, cc, ir, info, air_holyc_result(cc)))
      image->why = "cannot lower CIR for JVM";
    else {
      AirJvmExceptionRegion *regions = NULL;
      size_t nr = 0;
      for (int i = al->nlabels; i-- > 0;) {
        if (al->labels[i].m->hi != JVM_TRY_BEGIN) continue;
        CCodeMisc *catcher = (CCodeMisc *)(intptr_t)al->labels[i].m->lo;
        int target = air_find_label(al, catcher), end = -1;
        for (int j = i + 1; j < al->nlabels; j++)
          if (al->labels[j].m->hi == JVM_TRY_END && al->labels[j].m->lo == (intptr_t)catcher) {
            end = j;
            break;
          }
        if (target < 0 || end < 0) { image->why = "incomplete JVM try region"; break; }
        unsigned from = al->labels[i].block;
        unsigned to = al->labels[end].block;
        for (int j = i + 1; j <= end; ++j) {
          if (j != end && al->labels[j].m->hi != JVM_TRY_RETURN) continue;
          unsigned stop = al->labels[j].block;
          if (from < stop && stop <= to) {
            void *grown = realloc(regions, (nr + 1) * sizeof *regions);
            if (!grown) { image->why = "cannot allocate JVM try regions"; break; }
            regions = grown;
            regions[nr++] = (AirJvmExceptionRegion){from, stop,
                al->labels[target].block, "aiwnios/runtime/GuestExceptions$Thrown"};
          }
          if (j == end) break;
          // The source parser has already unwound before the return expression.
          // Its short-circuit branches all converge on the first AIR return.
          while (stop < al->f.nb && al->f.block[stop].exit != AIR_RET) ++stop;
          from = stop + 1;
        }
        if (image->why) break;
      }
      if (!image->why)
        air_jvm_image_capture(image, info, &al->f, al->data, (unsigned)al->ndata, regions, nr);
      free(regions);
    }
    air_reset_ctx(al);
  }
#endif
  if (!air_lower_full(al, cc, ir, info, jvm_return_raw)) {
    const char *why = al->err ? al->err : "lower failed";
    air_dump_failure(al, cc, info, "lower", why);
    if (reason_out) *reason_out = why;
    return NULL;
  }
#if AIWN_BLOCK_NATIVE
#ifdef AIWN_JVM_HCRT_PROBE
  hcrt_jvm_probe(cc, info, al);
  hcrt_task_census(cc, ir, info, al);
#endif
  if (jvm) air_jvm_export(jvm, cc, info, &al->f, al->data, (unsigned)al->ndata);
#endif
#if AIWN_BLOCK_RISC
  const AirTarget target = AIWN_ARCH_RISCV64 ? AIR_TARGET_RV64 : AIR_TARGET_AARCH64;
#elif AIWN_BLOCK_S390X
  const AirTarget target = AIR_TARGET_S390X;
#else
  const AirTarget target = AIWN_WIN64 ? AIR_TARGET_X64_WIN64 : AIR_TARGET_X64_SYSV;
#endif
  if (!air_lower_integers_owned(target, &al->f)) {
    air_dump_failure(al, cc, info, "integer-lower", "AIR integer lowering failed");
    if (reason_out) *reason_out = "AIR integer lowering failed";
    return NULL;
  }
  /* CL_GetOptLevel(0) = AOT, CL_GetOptLevel(1) = JIT:
   * 0 = fast interactive (Tier 0: skip SSA/LICM/inlining/frame-reload/sched),
   * 1 = tiered runtime JIT (Tier 0 baseline -> hot Tier 1 optimizing+scheduled),
   * 2 = eager Tier 1 (full inlining/LICM/SSA/bidirectional scheduling).
   * HCRT2.BIN AOT always compiles at Tier 2. */
  int opt_level = CL_GetOptLevel(al->is_aot ? 0 : 1);
  if (opt_level < 0)
    opt_level = al->is_aot ? 2 : 1;
  AiwnEnv tier_env = aiwn_env_snapshot();
  int eff_opt = opt_level;
  if (!al->is_aot && !bootstrap && opt_level == 1 && tier_env.tier_enable) {
    const char *jit_fn = CL_CurFuncName(cc);
    int is_reusable_fn = (jit_fn && *jit_fn) || (dbg != NULL) || (al->f.argc > 0);
    int tier_has_loop = air_has_backedge(&al->f);
    if (!is_reusable_fn) {
      /* One-shot anonymous statements: compile straight-line code at Tier 0
       * for minimal JIT latency, while loopy statements promote eagerly. */
      eff_opt = tier_has_loop ? 2 : 0;
    } else if (air_tier_eligible(target, al, bootstrap, dbg, jit_fn)) {
      /* Wire zero-alloc O(N) x64 emitter/AA optimizations into Tier 0 so cold
       * and single-shot JIT bodies benefit from remat, mem-ALU folding, shared
       * epilogues, var-home reuse, and AA-backed local RLE/DSE without adding
       * any extra IR pass. */
      al->f.x64_opt_flags |= AIR_X64_OPT_REMAT | AIR_X64_OPT_VAR_HOME_REUSE |
                             AIR_X64_OPT_CMOV_COST | AIR_X64_OPT_SHARED_EPILOGUE |
                             AIR_X64_OPT_CALL_AFFINITY | AIR_X64_OPT_STRICT_ALIAS;
      if (tier_env.air_vector_aa)
        al->f.x64_opt_flags |= AIR_X64_OPT_VECTOR_AA;
      /* AIR runs air_mark_sibling_tail_calls in T1/T2 but not T0; mark once
       * before snapshotting so mutual/indirect tail recursion stays O(1) stack
       * even during Tier-0 warmup. */
      if (al->f.ncalls) (void)air_mark_sibling_tail_calls(&al->f);
      const char *tname = (jit_fn && *jit_fn) ? jit_fn : NULL;
#if AIWN_BLOCK_NATIVE
      if (!tname && cc->backend_user_data4) {
        const HcCHashFun *hfun =
            (const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
        if (hfun->base.base.base.str && *hfun->base.base.base.str)
          tname = (const char *)hfun->base.base.base.str;
      }
#endif
      if (!tname) tname = "<jit_fn>";
      size_t tier_total = 0;
      char *entry = (char *)aiwn_tier_compile_entry(target, al, heap, tname,
                                                    tier_has_loop, &tier_total);
      if (entry) {
        if (dbg && CL_DbgInfoSlots(dbg) > 0 && !dbg[0]) dbg[0] = entry;
        uint64_t f64mask = 0;
        for (unsigned i = 0; i < al->f.argc && i < 64; i++)
          if (al->f.param_f64[i]) f64mask |= 1ULL << i;
        fnsig_add((uint64_t)(uintptr_t)entry, (int)al->f.argc, f64mask, al->f.is_vararg);
        if (size) *size = (int64_t)tier_total;
        free((void *)(uintptr_t)cc->backend_user_data0);
        cc->backend_user_data0 = 0;
        return entry;
      }
    } else if (!tier_has_loop && al->f.ncalls == 0 &&
               al->f.nb <= 8 && al->f.nv <= 64 &&
               al->f.argc <= 4 && !al->f.ret_f64) {
      /* Small loop-free, call-free integer leaves skipped tiering to avoid
       * permanent stub/trampoline overhead: compile them directly at Tier-2
       * quality so scalar frame promotion and frameless leaf homes apply. */
      eff_opt = 2;
    }
  }
  if (eff_opt == 0)
    AIWN_STAT_ADD(AIWN_STAT_TIER0_COMPILES, 1);
  else
    AIWN_STAT_ADD(AIWN_STAT_TIER1_COMPILES, 1);
  if (eff_opt >= 1 && !bootstrap && !al->is_aot && al->f.ncalls) {
    unsigned inlined = air_jit_inline_leaves(&al->f, AiwnJitInlineCount());
    if (inlined && aiwn_env_snapshot().block_trace)
      fprintf(stderr, "block-jit-inline fun='%s' count=%u\n",
              CL_CurFuncName(cc), inlined);
  }
#ifdef AIWN_HAVE_HOLYC_REGVA
  HolyRegvaPeer regva_peer = {0};
  if (!bootstrap && holyc_regva_enabled())
    holyc_regva_emit(&regva_peer, al, cc, eff_opt >= 1);
#endif
  al->f.use_cfg_analysis = (uint8_t)(eff_opt >= 2 || (eff_opt >= 1 && bootstrap));
  /* .ll-route experiment: capture straight after lowering, before any AIR
   * optimization that LLVM will redo. The native path below is unchanged. */
  int hcrt_early_captured = 0;
  if (al->is_aot && bootstrap && hcrt_llvm_route_requested() &&
      hcrt_llvm_early_capture()) {
    hcrt_llvm_capture_aot(al, cc);
    hcrt_early_captured = 1;
  }
  if (eff_opt >= 2 && !al->f.nasms && !al->f.npins && !al->has_reg_spec) {
    al->f.enable_unroll = 1;
    al->f.loop_vectorize = (uint8_t)(tier_env.vectorize_loops >= 0 ? 1 : 0);
    if (tier_env.vectorize_unroll > 0)
      al->f.loop_vectorize_unroll = (uint8_t)tier_env.vectorize_unroll;
    if (tier_env.vectorize_max_values > 0)
      al->f.loop_vectorize_max_values = (uint16_t)tier_env.vectorize_max_values;
    al->f.x64_opt_flags |= AIR_X64_OPT_REMAT | AIR_X64_OPT_CFG_THREAD |
                           AIR_X64_OPT_CMOV_COST | AIR_X64_OPT_SHARED_EPILOGUE |
                           AIR_X64_OPT_VECTOR_SSA | AIR_X64_OPT_CALL_AFFINITY |
                           AIR_X64_OPT_VAR_HOME_REUSE | AIR_X64_OPT_ICACHE_LAYOUT |
                           AIR_X64_OPT_STRICT_ALIAS;
    if (tier_env.air_vector_aa)
      al->f.x64_opt_flags |= AIR_X64_OPT_VECTOR_AA;
    if (tier_env.air_global_regalloc)
      al->f.x64_opt_flags |= AIR_X64_OPT_GLOBAL_REGALLOC;
#if AIWN_ARCH_X86_64 && !AIWN_WIN64
    {
      /* Proven zero-overhead x86-64 SysV AOT features from AIR@8bd14422
       * (overridable via AIWN_AIR_FEATURES=0|<csv> & AIWN_AIR_FEATURES_TIER). */
      static const uint64_t k_default_aot_features =
          (UINT64_C(1) << AIR_OPT_FEATURE_VECTOR_SSA) |
          (UINT64_C(1) << AIR_OPT_FEATURE_KEEP_X) |
          (UINT64_C(1) << AIR_OPT_FEATURE_STRIPE_TILE) |
          (UINT64_C(1) << AIR_OPT_FEATURE_NARROW_STORE_LOAD) |
          (UINT64_C(1) << AIR_OPT_FEATURE_REGIONAL_SPLIT) |
          (UINT64_C(1) << AIR_OPT_FEATURE_X64_SCALAR_FP_MEM);
      uint64_t fmask = tier_env.air_features_set
                           ? tier_env.air_features_mask
                           : (al->f.is_aot ? k_default_aot_features : 0);
      if (fmask && eff_opt >= tier_env.air_features_tier) {
        al->f.x64_opt_flags |= AIR_OPT_FEATURES;
        if (al->f.is_aot)
          al->f.x64_opt_flags |= AIR_X64_OPT_AGGRESSIVE_AOT;
        if (al->f.x64_opt_flags & AIR_X64_OPT_VECTOR_SSA)
          air_features_set(&al->f.features, AIR_OPT_FEATURE_VECTOR_SSA, 1);
        for (unsigned id = 0; id < AIR_OPT_FEATURE_COUNT && id < 64u; id++) {
          if (fmask & (UINT64_C(1) << id))
            air_features_set(&al->f.features, (AirOptFeatureId)id, 1);
        }
        if ((fmask & (UINT64_C(1) << AIR_OPT_FEATURE_X64_BUCKET_LAYOUT)) &&
            !al->f.x64_icache_entry_align)
          al->f.x64_icache_entry_align = 16;
      }
    }
#endif
    /* .ll-route experiment: skip AIR-only loop/frame transforms that LLVM
     * redoes when capturing IR for the LLVM backend. */
    if (!hcrt_llvm_lean()) {
      /* Promote disjoint local frame slots to AIR_VGET/AIR_VSET before VPlan
       * and unroll so HolyC loop IVs and array pointers are visible. */
      (void)air_promote_scalar_frame_slots(&al->f);
      /* Run counted-loop VPlan vectorization and bounded known-trip unroll
       * on canonical pre-SSA loop IR before local simplify reshapes IVs. */
      if (al->f.loop_vectorize &&
          !(al->is_aot && bootstrap && hcrt_llvm_route_requested())) {
        AirFunction widened = {0};
        int nvec = air_vectorize_counted_loop(&al->f, &widened, target);
        if (nvec > 0) {
          air_swap_fn_body(&al->f, &widened, 1);
          AIWN_STAT_ADD(AIWN_STAT_VECTORIZED_LOOPS, nvec);
        }
      }
      {
        AirUnrollCaps ucaps = air_unroll_caps_default();
        AirUnrollStats ustats = {0};
        AirFunction unrolled = {0};
        if (air_unroll_loop(&al->f, &unrolled, &ucaps, &ustats)) {
          air_swap_fn_body(&al->f, &unrolled, 0);
          AIWN_STAT_ADD(AIWN_STAT_UNROLLED_LOOPS, ustats.loops);
        }
      }
      (void)air_renumber_blocks_postorder(&al->f);
      (void)air_sccp(&al->f);
      unsigned slp_w = air_slp_pack_frame(target, &al->f,
                                          AIR_SLP_PLAIN_FRAME | AIR_SLP_LANE_ARITH |
                                              AIR_SLP_FMA_NONTRAPPING);
      if (slp_w)
        AIWN_STAT_ADD(AIWN_STAT_SLP_WIDENINGS, slp_w);
      if (al->f.loop_vectorize &&
          !(al->is_aot && bootstrap && hcrt_llvm_route_requested())) {
        AirFunction packed = {0};
        int np = air_slp_f32_pack(&al->f, &packed, target);
        if (np > 0) {
          air_swap_fn_body(&al->f, &packed, 1);
          AIWN_STAT_ADD(AIWN_STAT_SLP_WIDENINGS, np);
        }
      }
    }
  }
  if (!air_optimize_target_scratch(&al->f,&al->alloc,eff_opt>=1,&al->opt_scratch)) {
    air_dump_failure(al, cc, info, "optimize", "optimize failed");
    if (reason_out) *reason_out = "optimize failed";
    return NULL;
  }
  if (al->is_aot && bootstrap && !hcrt_early_captured)
    hcrt_llvm_capture_aot(al, cc);
  if (al->is_aot && bootstrap &&
      (AiwnPgoUseEnabled() || AiwnPgoInstrumentEnabled())) {
    const char *pgo_fn = CL_AotFunName(cc);
    al->pgo_cfg_hash = air_pgo_fn_fingerprint(&al->f, pgo_fn, 0);
    al->pgo_has_hash = 1;
    if (AiwnPgoUseEnabled() && AiwnPgoAttach(&al->f, pgo_fn, &al->pgo_hints)) {
#if AIWN_ARCH_X86_64
      if (al->f.block_counts && al->f.nswitches > 0 &&
          !al->f.x64_cfi && !al->f.x64_debug) {
        al->f.x64_icache_entry_align = 16;
        al->f.x64_opt_flags |= AIR_X64_OPT_ICACHE_LAYOUT |
                               AIR_X64_OPT_ICACHE_ELF_ENTRY |
                               AIR_X64_OPT_ICACHE_SWITCH;
      }
#endif
    }
  }
  int inline_mode = (eff_opt >= 1 && bootstrap && al->is_aot) ? AiwnAotInlineEnabled() : 0;
  if (eff_opt == 1 && inline_mode > 1)
    inline_mode = 1;
  if (inline_mode && !al->f.nasms && !al->f.npins && !al->f.bc_fail_fn &&
      al->f.nv <= AIR_INLINE_CALLER_VALUES && al->f.ncalls) {
    unsigned inlined = air_aot_inline_tiny_calls(al, cc, inline_mode);
    if (inlined && !air_verify_reopt(al, cc, info, "aot-inline", "AOT inline optimize failed", reason_out))
      return NULL;
  }
  /* Scoped mem2reg (pruned function-wide slot SSA) starts at Tier 1, not the
   * Tier-0 baseline: Tier 0 keeps its fast direct-emit warmup pipeline.
   * air_global_ssa is bounded and declines unsupported IR, while inline
   * assembly and explicit reg/noreg variables are excluded by policy here:
   * asm can name frame slots directly and pinned variables own fixed physical
   * homes that SSA renaming must not touch. AIWN_BLOCK_SSA=0 stays a debug
   * kill switch below Tier 2; Tier 2 keeps its unconditional behavior. */
  int run_ssa = !al->f.nasms && !al->f.npins &&
                (eff_opt >= 2 ||
                 (eff_opt >= 1 && aiwn_env_snapshot().block_ssa));
  if (run_ssa) {
    AirSsaStats ssa = air_global_ssa(&al->f, &al->alloc);
    if ((ssa.folds || ssa.dead) &&
        !air_verify_reopt(al, cc, info, "ssa", "global SSA optimize failed", reason_out))
      return NULL;
    if (ssa.slots && aiwn_env_snapshot().block_trace) {
      const char *fn = info->is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
      fprintf(stderr, "block-ssa fun='%s' slots=%u phis=%u folds=%u dead=%u\n",
              fn && *fn ? fn : "<anon>", ssa.slots, ssa.phis, ssa.folds, ssa.dead);
    }
  }
  unsigned licm_level = 0;
  if (eff_opt == 1)
    licm_level = al->bootstrap_licm;
  else if (eff_opt >= 2)
    licm_level = al->bootstrap_licm ? al->bootstrap_licm : (al->is_aot && bootstrap ? 3u : 2u);
  if (licm_level == 3 && !al->is_aot)
    licm_level = 2;
  if (licm_level) {
    unsigned hoisted = 0, across_calls = 0, cap = licm_level >= 2 ? 4 : 1;
    int changed;
    while (hoisted < cap && (changed = air_licm(&al->f, &al->alloc, licm_level))) {
      hoisted++;
      across_calls += changed == 2;
      if (!air_verify_reopt(al, cc, info, "licm", "LICM optimize failed", reason_out))
        return NULL;
    }
    if (hoisted && aiwn_env_snapshot().block_trace) {
      const char *fn = info->is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
      fprintf(stderr, "block-licm fun='%s' hoists=%u frame_across_calls=%u\n",
              fn && *fn ? fn : "<anon>", hoisted, across_calls);
    }
  }
  /* Late x86-64 whole-function passes that x64.inc runs for aircc:
   * vector memory-home SSA and bounded jump threading. Guard CFG threading
   * off during PGO instrumentation so block indices stay aligned with hashes. */
#if AIWN_ARCH_X86_64
  if (!al->f.nasms && !al->f.npins && eff_opt >= 2) {
    if (al->f.x64_opt_flags & AIR_X64_OPT_VECTOR_SSA) {
      AirVSsaStats vs = air_vector_ssa_policy(&al->f, &al->alloc);
      unsigned vtot = vs.forwards + vs.copies_dead + vs.reg_phis;
      if (vtot) {
        AIWN_STAT_ADD(AIWN_STAT_VSSA_REWRITES, vtot);
        if (!air_verify_reopt(al, cc, info, "vssa", "vector SSA optimize failed", reason_out))
          return NULL;
      }
    }
    if ((al->f.x64_opt_flags & AIR_X64_OPT_CFG_THREAD) &&
        !(al->is_aot && bootstrap && AiwnPgoInstrumentEnabled())) {
      unsigned pruned = 0;
      unsigned threaded = air_cfg_thread_jumps(&al->f, 64, &pruned);
      if (threaded) {
        AIWN_STAT_ADD(AIWN_STAT_CFG_THREADS, threaded);
        if (al->f.block_counts && al->f.nb != al->pgo_hints.nb) {
          al->f.block_counts = NULL;
          al->f.branch_prob = NULL;
        }
        if (!air_verify_reopt(al, cc, info, "cfg-thread", "CFG threading optimize failed", reason_out))
          return NULL;
      }
    }
  }
#endif
  /* A single late revisit can lower divisors exposed by the local
   * optimizer, recently inlined arguments, SSA or LICM. No JIT retry. */
  if (inline_mode == 2 && al->f.nv <= AIR_INLINE_CALLER_VALUES) {
    int rewritten;
    if (!air_lower_integers_owned_report(target, &al->f, &rewritten) ||
        (rewritten && !air_optimize_target_scratch(&al->f,&al->alloc,1,&al->opt_scratch))) {
      air_dump_failure(al, cc, info, "late-opt", "late AOT integer optimization failed");
      if (reason_out) *reason_out = "late AOT integer optimization failed";
      return NULL;
    }
  }
  /* AIR pre-RA instruction scheduling:
   *   - E2K disables pre-RA scheduling entirely (lperf on Elbrus-8SV confirmed
   *     zero benefit over its native post-RA VLIW hyperblock scheduler).
   *   - x86-64 / AArch64 / RV64 use FAST (pressure-gated on OoO; latency on RV64).
   *   - Tier-0 stays OFF. */
  {
#if AIWN_ARCH_E2K
    const AirSchedMode arch_default_sm = AIR_SCHED_MODE_OFF;
    const AirSchedMode arch_t1_sm = AIR_SCHED_MODE_OFF;
#elif AIWN_ARCH_X86_64 || AIWN_ARCH_AARCH64 || AIWN_ARCH_RISCV64
    const AirSchedMode arch_default_sm = AIR_SCHED_MODE_FAST;
    const AirSchedMode arch_t1_sm = AIR_SCHED_MODE_FAST;
#else
    const AirSchedMode arch_default_sm = AIR_SCHED_MODE_EGRAPH;
    const AirSchedMode arch_t1_sm = AIR_SCHED_MODE_FAST;
#endif
    AirSchedMode sm = tier_env.sched_mode >= 0
                        ? (AirSchedMode)tier_env.sched_mode
                        : (al->is_aot || eff_opt >= 2 ? arch_default_sm
                           : (eff_opt == 1 ? arch_t1_sm : AIR_SCHED_MODE_OFF));
    if (sm != AIR_SCHED_MODE_OFF) {
      AirSchedStats sched_st = {0};
      if (!air_schedule(&al->f, &al->alloc, target, sm, &sched_st)) {
        air_dump_failure(al, cc, info, "schedule", "instruction scheduling failed");
        if (reason_out) *reason_out = "instruction scheduling failed";
        return NULL;
      }
      if (sched_st.blocks_reordered)
        AIWN_STAT_ADD(AIWN_STAT_SCHED_REORDERED, sched_st.blocks_reordered);
      if (sched_st.egraph_rewrites)
        AIWN_STAT_ADD(AIWN_STAT_EGRAPH_REWRITES, sched_st.egraph_rewrites);
      if (sched_st.apter64_regions)
        AIWN_STAT_ADD(AIWN_STAT_APTER64_REGIONS, sched_st.apter64_regions);
      if (sched_st.csr_regions)
        AIWN_STAT_ADD(AIWN_STAT_CSR_REGIONS, sched_st.csr_regions);
    }
  }
  if (al->is_aot && bootstrap && AiwnPgoInstrumentEnabled())
    aiwn_pgo_instrument_fn(al, CL_AotFunName(cc));
  /* Mark eligible non-self tail calls for native tail-jump emission (jmp/br/jalr)
   * after scheduling and PGO instrumentation so nothing reorders past the call. */
  if (al->f.ncalls)
    (void)air_mark_sibling_tail_calls(&al->f);
#if AIWN_BLOCK_RISC
  al->code.rv = AIWN_ARCH_RISCV64;
  const char *target_reason = "target code generation failed";
  if (!risc_generate(&al->f, &al->alloc, &al->off, &al->code, &target_reason)) {
    air_dump_failure(al, cc, info, "codegen", target_reason);
    if (reason_out) *reason_out = target_reason;
    return NULL;
  }
#elif AIWN_BLOCK_S390X
  const char *target_reason = "s390x code generation failed";
  if (!s390x_generate(&al->f, &al->alloc, &al->off, &al->code, &target_reason)) {
    air_dump_failure(al, cc, info, "codegen", target_reason);
    if (reason_out) *reason_out = target_reason;
    return NULL;
  }
#else
  X64Layout layout;
  if (!x64_allocate_with_args(&al->f,&al->alloc,&layout,&al->x64_args)) {
    air_dump_failure(al, cc, info, "allocate", "allocate failed");
    if (reason_out) *reason_out = "allocate failed";
    return NULL;
  }
  int gen_ok = x64_generate(&al->f, &al->alloc, &layout, &al->off, &al->code);
  if (!gen_ok) {
    air_dump_failure(al, cc, info, "codegen", "codegen failed");
    if (reason_out) *reason_out = "codegen failed";
    return NULL;
  }

#endif
  al->f.block_counts = NULL;
  al->f.branch_prob = NULL;
  air_pgo_hints_free(&al->pgo_hints);
  al->pgo_cfg_hash = 0;
  al->pgo_has_hash = 0;
  al->has_reg_spec = 0;
  al->has_mem_asm = 0;

  /* ---- Lay out data blob & allocate 16-byte-aligned code+data buffer ---- */
  size_t cur = 0;
  for (int i = 0; i < al->ndata; i++) {
    size_t dalign = al->data[i].align;
#if AIWN_BLOCK_S390X
    /* LARL encodes halfword-aligned PC-relative offsets, so every blob item must be at least 2-byte aligned. */
    if (dalign < 2) dalign = 2;
#endif
    cur = align_up(cur, dalign);
    al->data[i].off = cur;
    cur += al->data[i].len;
  }
  size_t data_total = align_up(cur, 16);
#ifdef AIWN_HAVE_HOLYC_REGVA
  size_t regva_bytes = align_up(regva_peer.size, 16);
  data_total += regva_bytes;
#endif
  size_t data_off = align_up(al->code.len, 16);
  size_t total = data_off + data_total;
#if AIWN_BLOCK_S390X
  for (unsigned i = 0; i < al->off.nblob_refs; i++) {
    const AirS390xBlobRef *br = &al->off.blob_refs[i];
    const DataItem *d = &al->data[br->data_idx];
    int64_t target = (int64_t)data_off + (int64_t)d->off + br->extra;
    if (!s390x_patch_relative(al->code.bytes + br->site, target - (int64_t)br->site)) {
      if (reason_out) *reason_out = "s390x data displacement overflow";
      return NULL;
    }
  }
#endif
#if AIWN_ARCH_X86_64 || AIWN_ARCH_AARCH64
  const size_t plain_total = total;
  const size_t veneer_base = data_off;
  size_t max_veneer = 0;
  for (int i = 0; i < al->ndata; ++i)
    if (al->data[i].kind == DK_JIT_ENTRY) {
      al->data[i].off = 0;
      max_veneer += 16;
    }
  /* Most native heaps are close together. Only reserve tail veneers if a
   * PC-relative call actually misses in this allocation. If relocated on retry,
   * room for every distinct entry still guarantees a valid destination. */
retry_placement:;
#endif
  void *raw_exec = CL_CodeAlloc(heap, (int64_t)(total + 24));
  if (!raw_exec) { if (reason_out) *reason_out = "code alloc failed"; return NULL; }
  unsigned char *raw_rw = (unsigned char *)CL_CodeWritePtr(raw_exec);
  size_t pad = (16 - ((uintptr_t)raw_rw & 15)) & 15;
  if (pad && pad < sizeof(int64_t)) pad += 16;
  unsigned char *base = raw_rw + pad;
  char *entry = (char *)aiwn_publish_code_ptr(base);
#if AIWN_ARCH_X86_64 || AIWN_ARCH_AARCH64
  if (max_veneer && total == plain_total) {
    for (unsigned i = 0; i < al->off.nblob_refs; ++i) {
      const DataItem *d = &al->data[al->off.blob_refs[i].data_idx];
      if (d->kind != DK_JIT_ENTRY) continue;
      if (!air_jit_entry_in_range(entry, al->off.blob_refs[i].site,
                                  (uintptr_t)d->misc)) {
        A_FREE(raw_exec);
        // Veneers precede data (which can be large). AIR limits code to
        // 4 MiB and values/calls to 1M, so every veneer is reachable.
        data_off = align_up(data_off + max_veneer, 16);
        total = data_off + data_total;
        goto retry_placement;
      }
    }
  }
#endif
#if AIWN_BLOCK_RISC
  /* Patch data references only after veneer placement: a retry shifts
   * data_off by the reserved veneer bytes, and displacing them earlier would
   * leave every string/static reference pointing into the veneer area. */
  for (unsigned i = 0; i < al->off.nblob_refs; i++) {
    const AirRiscBlobRef *br = &al->off.blob_refs[i];
    const DataItem *d = &al->data[br->data_idx];
    if (d->kind == DK_JIT_ENTRY) continue;
    int64_t target = (int64_t)data_off + (int64_t)d->off + br->extra;
    if (!risc_patch_relative(al->code.bytes + br->site, al->code.rv, target - br->site)) {
      air_dump_failure(al, cc, info, "reloc", "target data displacement overflow");
      if (reason_out) *reason_out = "target data displacement overflow";
      return NULL;
    }
  }
#endif
  if (pad) ((int64_t *)base)[-1] = -(int64_t)pad;

  if (total > 0) memset(base, 0, total);
  memcpy(base, al->code.bytes, al->code.len);

  unsigned char *data_blob = base + data_off;
  for (int i = 0; i < al->ndata; i++) {
    DataItem *d = &al->data[i];
    if (d->bytes && d->len) memcpy(data_blob + d->off, d->bytes, d->len);
  }

  /* ---- Finalize inline & blob-wrapped asm relocations ---- */
  int64_t blob_exec_base = (int64_t)(uintptr_t)entry + (int64_t)data_off;
  for (unsigned i = 0; i < al->f.nasms; i++) {
    const AirRawAsm *ra = &al->f.asms[i];
    for (unsigned j = 0; j < ra->nrelocs; j++) {
      const AsmReloc *rr = &al->inline_relocs[ra->reloc_start + j];
      if (rr->off + rr->width <= ra->len)
        air_asm_resolve_reloc(al->is_aot, rr, base + ra->emit_off + rr->off, blob_exec_base);
    }
  }
  for (int i = 0; i < al->nasm_relocs; i++) {
    const AsmReloc *rr = &al->asm_relocs[i].r;
    const DataItem *d = &al->data[al->asm_relocs[i].data_idx];
    if (rr->off + rr->width <= d->len)
      air_asm_resolve_reloc(al->is_aot, rr, data_blob + d->off + rr->off, blob_exec_base);
  }

#if AIWN_ARCH_AARCH64
  size_t vcur = veneer_base;
  for (unsigned i = 0; i < al->off.nblob_refs; i++) {
    const AirRiscBlobRef *br = &al->off.blob_refs[i];
    DataItem *d = &al->data[br->data_idx];
    if (d->kind != DK_JIT_ENTRY) continue;
    (void)air_patch_jit_entry_reloc(base, entry, br->site, (uintptr_t)d->misc,
                                    &d->off, &vcur, data_off);
  }
#elif !AIWN_BLOCK_RISC && !AIWN_BLOCK_S390X
  /* ---- Finalize RIP-relative data blob refs & AOT short refs ---- */
  size_t vcur = veneer_base;
  for (unsigned i = 0; i < al->off.nblob_refs; i++) {
    const X64BlobRef *br = &al->off.blob_refs[i];
    DataItem *d = &al->data[br->data_idx];
    size_t site = br->site;
    if (br->is_short && d->kind == DK_JIT_ENTRY) {
      (void)air_patch_jit_entry_reloc(base, entry, site, (uintptr_t)d->misc,
                                      &d->off, &vcur, data_off);
    } else if (br->is_short) {
      if (d->misc) CL_AddShortRef(d->misc, (void *)(uintptr_t)(base + site));
    } else {
      int64_t target = (int64_t)data_off + (int64_t)d->off + br->extra;
      int64_t disp = target - ((int64_t)site + 4);
      int32_t d32 = (int32_t)disp;
      memcpy(base + site, &d32, 4);
    }
  }
#endif

  /* ---- Finalize DK_RELOC & DK_JMPTAB slots ---- */
  for (int i = 0; i < al->ndata; i++) {
    DataItem *d = &al->data[i];
#if AIWN_BLOCK_RISC || AIWN_BLOCK_S390X
    if (d->kind == DK_SHORT && d->misc) {
      /* A short symbol can name an array element or member. The loader
         writes symbol + addend to the literal used by loads and calls. */
      CL_AotAsmRelocAdd(aiwn_publish_code_ptr(data_blob + d->off),
                       CL_RelocName(d->misc), CL_MiscLo(d->misc),
                       11 /* IET_IMM_I64 */, 8);
    }
#endif
    if (d->kind == DK_PGO_PTR) {
      CL_AotAsmRelocAdd(aiwn_publish_code_ptr(data_blob + d->off),
                        "__aiwn_pgo_counters", (int64_t)d->pgo_byte_off,
                        11 /* IET_IMM_I64 */, 8);
    }
    if (d->kind == DK_AOT_SYM && d->sym_name) {
      CL_AotAsmRelocAdd(aiwn_publish_code_ptr(data_blob + d->off),
                        d->sym_name, 0, 11 /* IET_IMM_I64 */, 8);
    }
    if (d->kind == DK_RELOC && d->misc) {
      if (!al->is_aot) {
        uint64_t dn = (uint64_t)(uintptr_t)CL_DoNothingAddr();
        memcpy(data_blob + d->off, &dn, 8);
      }
      CL_FinalizeRelocEx(d->misc, (void *)(uintptr_t)(data_blob + d->off), al->is_aot);
    } else if (d->kind == DK_JMPTAB && d->misc) {
      CL_FinalizeJmpTab(d->misc, (void *)(uintptr_t)(data_blob + d->off));
    }
  }

#ifdef AIWN_HAVE_HOLYC_REGVA
  if (regva_peer.size)
    memcpy(base + total - regva_bytes, regva_peer.bytes, regva_peer.size);
#endif
  aiwn_flush_code(base, total);

  /* ---- Debug line map ---- */
  if (dbg) {
    int64_t min = INT64_MAX, slots = CL_DbgInfoSlots(dbg);
    int64_t min_floor = cc && cc->code_ctrl ? cc->code_ctrl->min_ln : 0;
    for (int i = 1; i < ir->n_order; i++) {
      if (!ir->order[i]) continue;
      int line = CL_IrNode(ir, (uint32_t)i)->line;
      if (line && line >= min_floor && min > line) min = line;
    }
    for (unsigned k = 0; k < al->f.nb; k++) {
      const AirBlock *b = &al->f.block[k];
      for (unsigned i = b->start; i < b->end; i++)
        if (al->alloc.last[i])
          air_location(dbg, slots, min, al->f.v[i].line, entry, (unsigned)al->off.value[i], (unsigned)al->code.len);
      air_location(dbg, slots, min, b->line, entry, (unsigned)al->off.end[k], (unsigned)al->code.len);
    }
    if (slots > 0 && !dbg[0]) dbg[0] = entry;
  }

  /* ---- Publish function signature & return ---- */
  uint64_t f64mask = 0;
  for (unsigned i = 0; i < al->f.argc && i < 64; i++)
    if (al->f.param_f64[i]) f64mask |= 1ULL << i;
  fnsig_add((uint64_t)(uintptr_t)entry, (int)al->f.argc, f64mask, al->f.is_vararg);

  if (!al->is_aot) {
    aiwn_tier_track_direct(heap, entry, (uint8_t)(eff_opt >= 2 ? 2 : eff_opt));
#ifdef AIWN_HAVE_HOLYC_REGVA
    if (regva_peer.size)
      holyc_regva_publish(&regva_peer, entry, entry + total - regva_bytes, heap, cc);
#endif
  }
#ifdef AIWN_HAVE_HOLYC_REGVA
  total -= regva_bytes;
#endif
  if (bootstrap && al->is_aot && (AiwnAotInlineEnabled() || AiwnJitInlineEnabled()))
    AiwnAotInlineRemember(cc, &al->f, al->code.bytes, al->code.len);
  if (size) *size = (int64_t)total;
  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0 = 0;
  return entry;
}

#endif /* native/AIR Wasm publication */
