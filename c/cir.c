// CIR chunked contiguous arena.  See cir.h.
#include "aiwn_dsl.h"
#include "cir.h"
#include "aiwn_lexparser.h"
#include "aiwn_mem.h"
#include "hc_ir_mirror.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Per-thread ownership registry: arrays handed over by HolyC stay owned by
// their CCmpCtrl and are released by CirFreeAll(), not by CIR_Del().
// CIRArray has 0 bytes of padding in its 40-byte HolyC prefix (Src/KernelA.HH
// puts CCmpCtrl *cc at offset 40), so we track borrowed pointers here with:
//   1. An 8-slot inline TLS fast array (zero heap allocs for normal nesting).
//   2. An open-addressed heap spill table for >8 simultaneous borrows.
//   3. Exact backward-shift removal in CIR_Del() + automatic free when empty,
//      eliminating both unbounded growth and pointer-reuse ABA leaks.
enum { CIR_BORROW_FAST_MAX = 8 };
static _Thread_local CIRArray *borrowed_fast[CIR_BORROW_FAST_MAX];
static _Thread_local size_t borrowed_fast_n;
static _Thread_local CIRArray **borrowed_set;
static _Thread_local size_t borrowed_count, borrowed_cap; // cap: 0 or 2^n

static size_t borrowed_slot(CIRArray *a, size_t cap) {
  size_t h = (size_t)(uintptr_t)a;
  h ^= h >> 33;
  h *= 0xff51afd7ed558ccdULL;
  h ^= h >> 33;
  return h & (cap - 1);
}

static void borrowed_grow(void) {
  size_t cap = borrowed_cap ? borrowed_cap * 2 : 64;
  CIRArray **p = calloc(cap, sizeof *p);
  PV(!p);
  DO(borrowed_cap,
     CIRArray *a = borrowed_set[i];
     if (!a) continue;
     size_t k = borrowed_slot(a, cap);
     while (p[k]) k = (k + 1) & (cap - 1);
     p[k] = a);
  free(borrowed_set);
  borrowed_set = p;
  borrowed_cap = cap;
}

void CIR_BorrowAdd(CIRArray *a) {
  PV(!a || CIR_IsBorrowed(a));
  if (borrowed_fast_n < CIR_BORROW_FAST_MAX) {
    borrowed_fast[borrowed_fast_n++] = a;
    return;
  }
  if (borrowed_count * 10 >= borrowed_cap * 7)
    borrowed_grow();
  PV(!borrowed_cap);
  size_t k = borrowed_slot(a, borrowed_cap);
  while (borrowed_set[k])
    k = (k + 1) & (borrowed_cap - 1);
  borrowed_set[k] = a;
  borrowed_count++;
}

int CIR_IsBorrowed(CIRArray *a) {
  P(!a, 0);
  DO(borrowed_fast_n, P(borrowed_fast[i] == a, 1));
  P(!borrowed_cap, 0);
  size_t k = borrowed_slot(a, borrowed_cap);
  while (borrowed_set[k]) {
    P(borrowed_set[k] == a, 1);
    k = (k + 1) & (borrowed_cap - 1);
  }
  return 0;
}

/* Remove a borrowed CIRArray when CIR_Del() detaches it so freed addresses
 * never linger (eliminating ABA pointer-reuse leaks and table bloat). */
static void CIR_BorrowRemove(CIRArray *a) {
  PV(!a);
  DO(borrowed_fast_n,
     if (borrowed_fast[i] == a) {
       borrowed_fast[i] = borrowed_fast[--borrowed_fast_n];
       borrowed_fast[borrowed_fast_n] = NULL;
       return;
     });
  PV(!borrowed_cap);
  size_t mask = borrowed_cap - 1;
  size_t k = borrowed_slot(a, borrowed_cap);
  while (borrowed_set[k]) {
    if (borrowed_set[k] == a) {
      /* Backward-shift deletion preserves open-addressing probe chains with
       * zero tombstones. */
      size_t hole = k;
      size_t cur = (hole + 1) & mask;
      while (borrowed_set[cur]) {
        size_t home = borrowed_slot(borrowed_set[cur], borrowed_cap);
        if (((cur - home) & mask) >= ((cur - hole) & mask)) {
          borrowed_set[hole] = borrowed_set[cur];
          hole = cur;
        }
        cur = (cur + 1) & mask;
      }
      borrowed_set[hole] = NULL;
      borrowed_count--;
      if (borrowed_count == 0) {
        free(borrowed_set);
        borrowed_set = NULL;
        borrowed_cap = 0;
      }
      return;
    }
    k = (k + 1) & mask;
  }
}

// Per-thread CIRChunk & CIRArray recycling pools: eliminates ~15k A_CALLOC/A_FREE
// cycles of 22.5 KiB chunks during bootstrap and zeros only the slots actually used.
enum { CIR_CHUNK_POOL_MAX = 16, CIR_ARR_POOL_MAX = 8 };
static _Thread_local CIRChunk *cir_chunk_pool[CIR_CHUNK_POOL_MAX];
static _Thread_local int cir_chunk_pool_n;
static _Thread_local CIRArray *cir_arr_pool[CIR_ARR_POOL_MAX];
static _Thread_local int cir_arr_pool_n;

static CIRChunk *cir_chunk_get(void) {
  if (cir_chunk_pool_n > 0)
    return cir_chunk_pool[--cir_chunk_pool_n];
  return (CIRChunk *)malloc(sizeof(CIRChunk));
}

static void cir_chunk_put(CIRChunk *ch) {
  PV(!ch);
  if (cir_chunk_pool_n < CIR_CHUNK_POOL_MAX) {
    cir_chunk_pool[cir_chunk_pool_n++] = ch;
  } else {
    free(ch);
  }
}

static void CIR_AddChunk(CCodeCtrl *cc, CIRArray *a) {
  (void)cc;
  if (a->nchunk >= a->chunk_cap) {
    int32_t old = a->chunk_cap;
    a->chunk_cap = old ? old * 2 : 4;
    a->chunk = (CIRChunk **)realloc(a->chunk, sizeof(CIRChunk *) * (size_t)a->chunk_cap);
  }
  a->chunk[a->nchunk] = cir_chunk_get();
  a->nchunk++;
  a->cap = a->nchunk * CIR_CHUNK_SZ;
}

CIRArray *CIR_Init(CCodeCtrl *cc) {
  CIRArray *a;
  if (cir_arr_pool_n > 0) {
    a = cir_arr_pool[--cir_arr_pool_n];
    a->n = 0;
    a->cap = 0;
    a->nchunk = 0;
  } else {
    a = (CIRArray *)calloc(1, sizeof(CIRArray));
    a->order_cap = 64;
    a->order = (int32_t *)malloc(sizeof(int32_t) * (size_t)a->order_cap);
  }
  CIR_AddChunk(cc, a);
  CIRNode *sent = CIR_AT(a, CIR_HEAD);
  ZERO_OBJ(*sent);
  sent->op = 0; // IC_END / IC_NOP
  sent->idx = CIR_HEAD;
  sent->order_pos = 0;
  sent->prev = sent->next = CIR_HEAD;
  a->order[0] = CIR_HEAD;
  a->n_order = 1;
  a->n = 0;
  cc->ir = a;
  return a;
}

void CIR_Reserve(CCodeCtrl *cc, int32_t extra) {
  CIRArray *a = cc->ir;
  if (!a)
    a = CIR_Init(cc);
  while (a->n + extra >= a->cap)
    CIR_AddChunk(cc, a);
}

CIRNode *CIR_New(CCodeCtrl *cc) {
  CIRArray *a = cc->ir;
  if (!a)
    a = CIR_Init(cc);
  if (a->n + 1 >= a->cap)
    CIR_AddChunk(cc, a);
  int32_t idx = ++a->n;
  CIRNode *n = CIR_AT(a, idx);
  ZERO_OBJ(*n);
  n->idx = idx;
  n->order_pos = -1;
  int32_t front = CIR_AT(a, CIR_HEAD)->next;
  n->prev = CIR_HEAD;
  n->next = front;
  CIR_AT(a, CIR_HEAD)->next = idx;
  if (front > 0 && front <= a->n)
    CIR_AT(a, front)->prev = idx;
  else
    // first node is also the tail of the physical chain
    CIR_AT(a, CIR_HEAD)->prev = idx;
  return n;
}

// Allocate a node at the TAIL of the physical chain (the old behavior), for
// operators that are created before their operands (CALL/RET): their operands
// are emitted at the front first, then CirInsTail moves this node to the front.
CIRNode *CIR_NewTail(CCodeCtrl *cc) {
  CIRArray *a = cc->ir;
  if (!a)
    a = CIR_Init(cc);
  if (a->n + 1 >= a->cap)
    CIR_AddChunk(cc, a);
  int32_t idx = ++a->n;
  CIRNode *n = CIR_AT(a, idx);
  ZERO_OBJ(*n);
  n->idx = idx;
  n->order_pos = -1;
  int32_t tail = CIR_AT(a, CIR_HEAD)->prev;
  n->prev = tail;
  n->next = CIR_HEAD;
  CIR_AT(a, tail)->next = idx;
  CIR_AT(a, CIR_HEAD)->prev = idx;
  return n;
}

void CIR_Remove(CCodeCtrl *cc, int32_t node) {
  CIRArray *a = cc->ir;
  PV(!a || !AIWN_BETWEEN(node, 1, a->n));
  int32_t p = CIR_AT(a, node)->prev, nx = CIR_AT(a, node)->next;
  CIR_AT(a, p)->next = nx;
  CIR_AT(a, nx)->prev = p;
  CIR_AT(a, node)->op = 0; // tombstone
  CIR_OrderRemove(cc, CIR_AT(a, node));
}

// Shared growth path for order[] (CIR_Emit, CIR_OrderInsert and
// CodeCtrlAppend).
void CIR_OrderReserve(CCodeCtrl *cc, int32_t need) {
  CIRArray *a = cc->ir;
  PV(!a || need <= a->order_cap);
  int32_t cap = a->order_cap ? a->order_cap * 2 : 64;
  while (cap < need)
    cap *= 2;
  a->order = (int32_t *)realloc(a->order, sizeof(int32_t) * (size_t)cap);
  a->order_cap = cap;
}

void CIR_Emit(CCodeCtrl *cc, CIRNode *n) {
  (void)cc;
  if (n && n->order_pos < 0)
    n->order_pos = 1;
}

void CIR_OrderInsert(CCodeCtrl *cc, int32_t pos, CIRNode *n) {
  (void)cc;
  (void)pos;
  if (n && n->order_pos < 0)
    n->order_pos = 1;
}

void CIR_OrderRemove(CCodeCtrl *cc, CIRNode *n) {
  (void)cc;
  if (n)
    n->order_pos = -1;
}

/* Rebuild dense execution-order array in one O(N) walk of the physical chain
 * (head->prev is oldest/first in execution order), avoiding O(N^2) memmove +
 * order_pos fixups during parsing and optpass rewrites.
 * NOTE: IC_GOTO == 0, so we must check order_pos >= 0 (not n->op != 0). */
void CIR_RebuildOrder(CCodeCtrl *cc) {
  CIRArray *a = cc ? cc->ir : NULL;
  PV(!a || !a->chunk);
  CIR_OrderReserve(cc, a->n + 2);
  a->order[0] = CIR_HEAD;
  CIR_AT(a, CIR_HEAD)->order_pos = 0;
  int32_t pos = 1;
  int32_t cur = CIR_AT(a, CIR_HEAD)->prev;
  while (cur != CIR_HEAD && cur > 0 && cur <= a->n) {
    CIRNode *n = CIR_AT(a, cur);
    if (n->order_pos >= 0) {
      a->order[pos] = cur;
      n->order_pos = pos++;
    }
    cur = n->prev;
  }
  a->n_order = pos;
}

// Flat arity LUT for CIR opcodes (replaces the 120-case switch in ICFwd).
// Encoded as `arity - 1` (delta to ICFwd's pending count):
//   -1 = leaf (0 children)
//    0 = unary (1 child)
//   +1 = binary (2 children)
//   -2 = __IC_VARGS (arity = n->length, delta = length - 1)
//   -3 = IC_CALL / __IC_CALL (arity = n->length + 1, delta = length)
//   -4 = IC_PAREN (invalid / trap)
int8_t cir_arity_lut[512];
int cir_arity_inited; /* 0 = untouched, 1 = being built, 2 = published. */

void cir_init_arity_lut(void) {
  int state = 0;
  if (!__atomic_compare_exchange_n(&cir_arity_inited, &state, 1, 0,
                                   __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE)) {
    /* Another core is building it (or already did): wait for publication. */
    while (__atomic_load_n(&cir_arity_inited, __ATOMIC_ACQUIRE) != 2)
      __atomic_signal_fence(__ATOMIC_SEQ_CST);
    return;
  }
  memset(cir_arity_lut, -128, sizeof cir_arity_lut);
  cir_arity_lut[__IC_VARGS] = -2;
  cir_arity_lut[__IC_CALL] = -3;
  cir_arity_lut[IC_CALL] = -3;
  cir_arity_lut[IC_PAREN] = -4;
  cir_arity_lut[IC_SELECT] = 2;
  cir_arity_lut[IC_BYTE_XLAT] = 2;
  cir_arity_lut[IC_GF2P8AFFINE] = 2;
  cir_arity_lut[IC_BLIT_KEY8] = 3;
  cir_arity_lut[IC_CUSE] = 3;
  static const uint16_t unary_ops[] = {
      IC_GS, IC_FS, IC_GET_VARGS_PTR, IC_TO_F64, IC_TO_I64, IC_TO_BOOL,
      IC_GOTO_IF, IC_TYPECAST, IC_NEG, IC_SQRT, IC_SQR, IC_POS, __IC_ARG,
      IC_DEREF, IC_ADDR_OF, IC_LNOT, IC_BNOT, IC_POST_INC, IC_POST_DEC,
      IC_PRE_INC, IC_PRE_DEC, IC_ARROW, IC_DOT, IC_RET, IC_BOUNDED_SWITCH,
      IC_UNBOUNDED_SWITCH, IC_PREFETCH,
  };
  DO(ARRAY_LEN(unary_ops), cir_arity_lut[unary_ops[i]] = 0);
  static const uint16_t binary_ops[] = {
      IC_COMMA, IC_MAX_F64, IC_MAX_U64, IC_MAX_I64, IC_MIN_F64, IC_MIN_U64,
      IC_MIN_I64, IC_LOAD, IC_STORE, IC_POW, IC_ADD, IC_BT, IC_BTR, IC_BTS,
      IC_BTC, IC_LBTR, IC_LBTS, IC_LBTC, IC_EQ, IC_SUB, IC_DIV, IC_MUL,
      IC_AND, IC_XOR, IC_MOD, IC_OR, IC_LT, IC_GT, IC_AND_AND, IC_OR_OR,
      IC_XOR_XOR, IC_EQ_EQ, IC_NE, IC_LE, IC_GE, IC_LSH, IC_RSH, IC_ADD_EQ,
      IC_SUB_EQ, IC_MUL_EQ, IC_DIV_EQ, IC_LSH_EQ, IC_RSH_EQ, IC_AND_EQ,
      IC_OR_EQ, IC_XOR_EQ, IC_MOD_EQ, IC_ARRAY_ACC,
      IC_CLMUL, IC_CLMUL_HI, IC_BYTE_SCAN_LUT,
  };
  DO(ARRAY_LEN(binary_ops), cir_arity_lut[binary_ops[i]] = 1);
  static const uint8_t leaf_ops[] = {
      IC_LOCK, IC_RAW_BYTES, __IC_STATICS_SIZE, __IC_SET_STATIC_DATA,
      __IC_STATIC_REF, IC_SHORT_ADDR, IC_RELOC, IC_STATIC, IC_BASE_PTR,
      IC_IREG, IC_FREG, IC_LABEL, IC_GOTO, IC_GLOBAL, IC_LOCAL, IC_NOP,
      IC_SUB_CALL, IC_SUB_PROLOG, IC_SUB_RET, IC_NAME, IC_STR, IC_CHR,
      IC_I64, __IC_SET_FRAME_SIZE, IC_F64, IC_SCOPE_END,
  };
  DO(ARRAY_LEN(leaf_ops), cir_arity_lut[leaf_ops[i]] = -1);
  __atomic_store_n(&cir_arity_inited, 2, __ATOMIC_RELEASE);
}

int32_t CIR_OpArityDeltaSlow(const CIRNode *n) {
  uint32_t op = (uint32_t)n->op;
  if (op >= 512u)
    __builtin_trap();
  int8_t d = cir_arity_lut[op];
  if (d == -2)
    return n->length - 1; // __IC_VARGS
  if (d == -3)
    return n->length;     // IC_CALL / __IC_CALL
  if (d == -4)
    abort();              // IC_PAREN
  __builtin_trap();
}

void CIR_Del(CCodeCtrl *cc) {
  CIRArray *a = cc->ir;
  PV(!a);
  // Direct handoff: HolyC still owns this array; C only borrows it for the
  // duration of Compile().  CirFreeAll() releases it when the HolyC compiler
  // context dies, after the caller has read the result types.  Unregister on
  // detach so freed addresses cannot cause ABA collisions later.
  if (CIR_IsBorrowed(a)) {
    CIR_BorrowRemove(a);
    goto done;
  }
  DO(a->nchunk, cir_chunk_put(a->chunk[i]));
  a->nchunk = 0;
  a->n = 0;
  a->cap = 0;
  if (cir_arr_pool_n < CIR_ARR_POOL_MAX) {
    cir_arr_pool[cir_arr_pool_n++] = a;
  } else {
    free(a->chunk);
    free(a->order);
    free(a);
  }
done:
  cc->ir = NULL;
}

#ifndef AIWN_CIR_STANDALONE
/* ==== direct_handoff.c ==== */
// Stage 3 direct IR handoff.  No conversion, no builder calls: HolyC's
// CIRArray and CCodeMisc graph already use the C contract (Stage 1+2+3).
#include "hc_ir_mirror.h"
#include "cir.h"
#include "aiwn_lexparser.h"
#include "aiwn_arch.h"
#include "air/sort.h"
#include "aiwn_backend.h"
#include "air/abi_profile.h"
#include "air/block_inline.h"
#include <stdio.h>
#include <stdatomic.h>

/* The initial -b compile and its AOT pass run on this thread. Normal
 * startup and later compilations do not install this callback. */
static _Thread_local int (*bootstrap_import)(const char *);
void AiwnSetBootstrapCompiler(int (*read_only_import)(const char *)) {
  bootstrap_import = read_only_import;
}

int AiwnIsBootstrapBuild(void) {
  return bootstrap_import != NULL;
}

int AiwnBootstrapReadOnlyImport(const char *name) {
  return bootstrap_import && bootstrap_import(name);
}

/* Each root AOT hash table owns one bounded leaf registry. Nothing is
 * keyed by a native code address, and nothing survives module teardown. */
#if defined(__e2k__)
enum { AIR_AOT_LEAVES = 512, AIR_AOT_NAME = 96, AIR_AOT_DEPTH = 4,
       AIR_JIT_MAX_CODE_SIZE = 1024 };
#else
enum { AIR_AOT_LEAVES = 256, AIR_AOT_NAME = 96, AIR_AOT_DEPTH = 4,
       AIR_JIT_MAX_CODE_SIZE = 512 };
#endif
typedef struct {
  HcCHashFun *symbol;
  uintptr_t rip;
  AirInlineLeaf leaf;
  char name[AIR_AOT_NAME];
  unsigned used, code_size;
  uint64_t code_fingerprint;
} AirAotLeaf;
typedef struct AirAotModule {
  struct AirAotModule *next;
  HcCHashTable *table;
  unsigned count;
  AirAotLeaf leaves[AIR_AOT_LEAVES];
} AirAotModule;
static _Thread_local AirAotModule *air_aot_modules;

/* Optional HCRT trailer, outside the existing loader's terminated patch
 * table. Only bootstrap code records templates, and only the boot HCRT
 * loader binds them. Never use a symbol name as the JIT lookup key.
 * In this opt-in mode loaded HCRT functions must not be hot-patched. */
typedef struct {
  uint64_t rip, fingerprint;
  unsigned code_size;
  AirInlineLeaf leaf;
} AirJitLeaf;
typedef struct {
  uint64_t magic, count, record_size;
} AirJitFooter;
#define AIR_JIT_FOOTER UINT64_C(0x31464c544a524941) /* AIRJTLF1 */
static _Thread_local AirJitLeaf jit_save[AIR_AOT_LEAVES];
static _Thread_local unsigned jit_save_n;
static AirJitLeaf jit_load[AIR_AOT_LEAVES];
static uintptr_t jit_base;
static size_t jit_size;
static atomic_uint jit_load_n;

#ifdef __e2k__
#include "e2kconfig.h"
#endif

int AiwnJitInlineEnabled(void) {
#if AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
  return 0;
#else
  /* Read once per process (getenv hoisting): Boot and the CLI set the
   * environment before the first compile, and the answer must not depend on
   * an old HCRT image. -1 = not read yet. */
  static int enabled = -1;
  int e = __atomic_load_n(&enabled, __ATOMIC_RELAXED);
  if (e < 0) {
    const char *opt = getenv("AIWN_BLOCK_JIT_INLINE");
#if defined(__e2k__) && AIWN_E2K_DEFAULT_JIT_INLINE
    if (!opt || !*opt) e = 1;
    else
#endif
    e = opt && !strcmp(opt, "1");
    __atomic_store_n(&enabled, e, __ATOMIC_RELAXED);
  }
  return e;
#endif
}

void AiwnJitInlineSaveHcrt(const char *drive) {
  PV(!jit_save_n || !drive);
  char *path = malloc(strlen(drive) + sizeof "/HCRT2.BIN");
  PV(!path);
  sprintf(path, "%s/HCRT2.BIN", drive);
  FILE *fp = fopen(path, "ab");
  free(path);
  PV(!fp);
  const AirJitFooter footer = { AIR_JIT_FOOTER, jit_save_n, sizeof *jit_save };
  if (fwrite(jit_save, sizeof *jit_save, jit_save_n, fp) == jit_save_n)
    (void)fwrite(&footer, sizeof footer, 1, fp);
  fclose(fp);
}

static uint64_t air_jit_fingerprint(const void *code, unsigned n) {
  const unsigned char *p = code;
  uint64_t h = UINT64_C(14695981039346656037);
  DO(n, h = (h ^ p[i]) * UINT64_C(1099511628211));
  return h;
}

#define AIR_JIT_LEAF_LESS(a, b) ((a).rip < (b).rip)
AIR_DEFINE_SORT(air_jit_leaf_sort, AirJitLeaf, AIR_JIT_LEAF_LESS)

static int air_jit_leaf_cmp(const void *a, const void *b) {
  const AirJitLeaf *x = a, *y = b;
  return (x->rip > y->rip) - (x->rip < y->rip);
}

void AiwnJitInlineBindHcrt(const void *image, size_t size, const void *base,
                          size_t code_size) {
  PV(!AiwnJitInlineEnabled() || size < sizeof(AirJitFooter));
  const unsigned char *end = (const unsigned char *)image + size;
  AirJitFooter footer = AIWN_LOAD_AS(AirJitFooter, end - sizeof footer);
  PV(footer.magic != AIR_JIT_FOOTER || !footer.count || footer.count > AIR_AOT_LEAVES ||
     footer.record_size != sizeof *jit_load);
  size_t records = (size_t)footer.count * sizeof *jit_load;
  PV(records > size - sizeof footer || code_size > size - sizeof footer - records);
  PV(atomic_load_explicit(&jit_load_n, memory_order_relaxed));
  memcpy(jit_load, end - sizeof footer - records, records);
  unsigned n = 0;
  DO(footer.count,
     const AirJitLeaf *e = &jit_load[i];
     if (e->rip >= code_size || !e->code_size || e->code_size > AIR_JIT_MAX_CODE_SIZE ||
         e->code_size > code_size - (size_t)e->rip ||
         e->leaf.n > AIR_INLINE_VALUES || e->leaf.argc > AIR_INLINE_ARGS ||
         e->leaf.result >= e->leaf.n) continue;
     if (air_jit_fingerprint((const unsigned char *)base + e->rip, e->code_size) !=
         e->fingerprint) continue;
     jit_load[n++] = *e);
  air_jit_leaf_sort(jit_load, n);
  DOr(i, 1, n, PV(jit_load[i - 1].rip == jit_load[i].rip));
  jit_base = (uintptr_t)base;
  jit_size = code_size;
  atomic_store_explicit(&jit_load_n, n, memory_order_release);
}

unsigned AiwnJitInlineCount(void) {
  return atomic_load_explicit(&jit_load_n, memory_order_acquire);
}

int AiwnJitInlineApply(AirFunction *f, unsigned block, unsigned value,
                       uintptr_t addr, unsigned count) {
  P(!count || addr < jit_base || addr - jit_base >= jit_size, 0);
  AirJitLeaf key = {.rip = addr - jit_base};
  const AirJitLeaf *e = bsearch(&key, jit_load, count, sizeof *jit_load, air_jit_leaf_cmp);
  return e && air_jit_fingerprint((const void *)addr, e->code_size) == e->fingerprint &&
         air_inline_splice_bounded(f, block, value, &e->leaf, AIWN_JIT_INLINE_CALLER_VALUES);
}

int AiwnAotInlineEnabled(void) {
  P(!AiwnIsBootstrapBuild(), 0);
  /* No cached process-global mutation or repeated getenv per function. */
  static _Thread_local int enabled = -1;
  if (enabled < 0) {
    const char *opt = getenv("AIWN_BLOCK_AOT_INLINE");
#if defined(__e2k__) && AIWN_E2K_DEFAULT_AOT_INLINE
    if (!opt || !*opt) enabled = AIWN_E2K_DEFAULT_AOT_INLINE;
    else
#elif defined(__s390x__)
    /* IBM z15-z17: 128KB I-L1 (256B lines) + 36MB L2 + 6-wide pipeline (Primer v5 p. 59). */
    if (!opt || !*opt) enabled = 2;
    else
#endif
    enabled = !opt || !*opt || !strcmp(opt, "0") ? 0 : !strcmp(opt, "2") ? 2 : 1;
  }
  return enabled;
}

static HcCHashFun *air_aot_local_fun(HcCHashTable *table, const char *name) {
  P(!table || !name || !*name, NULL);
  uint64_t idx = HcHashMix(HcHashStr((const uint8_t *)name)) & (uint64_t)table->mask;
  LIST_WALK(HcCHash, h, table->body[idx],
            if (!(h->type & (HC_HTT_FUN | HC_HTT_GLBL_VAR)) ||
                strcmp((const char *)h->str, name)) continue;
            P((h->type & (HC_HTT_FUN | HC_HTF_RESOLVE | HC_HTF_IMPORT)) !=
                  (HC_HTT_FUN | HC_HTF_RESOLVE), NULL);
            return (HcCHashFun *)h);
  return NULL;
}

static AirAotModule *air_aot_find(HcCHashTable *table) {
  LIST_WALK(AirAotModule, m, air_aot_modules, P(m->table == table, m));
  return NULL;
}

/* Begin (0), validate and dispose (1), or cancel (-1). At finish, repeat
 * the short linker's local lookup before writing the module. Both symbol
 * identity and final code offset must still match each inlined call. */
int64_t AiwnAotInlineScope(int64_t *args) {
  P(!AiwnAotInlineEnabled() &&
        !(AiwnIsBootstrapBuild() && AiwnJitInlineEnabled()), 1);
  HcCHashTable *table = (HcCHashTable *)(uintptr_t)args[0];
  P(!table, 1);
  if (args[1] == 0) {
    unsigned depth = 0;
    LIST_WALK(AirAotModule, m, air_aot_modules, P(m->table == table, 1); depth++);
    if (depth >= AIR_AOT_DEPTH) return 1;
    AirAotModule *m = calloc(1, sizeof *m);
    if (!m) return 1; /* No registry means no inlining. */
    m->table = table;
    m->next = air_aot_modules;
    air_aot_modules = m;
    return 1;
  }
  AirAotModule **link = &air_aot_modules;
  while (*link && (*link)->table != table) link = &(*link)->next;
  if (!*link) return 1;
  AirAotModule *m = *link;
  *link = m->next;
  int okay = 1;
  if (args[1] == 1) {
    for (unsigned i = 0; i < m->count; i++) {
      const AirAotLeaf *e = &m->leaves[i];
      if (!e->used) continue;
      HcCHashFun *final = air_aot_local_fun(table, e->name);
      if (final && final == e->symbol && (uintptr_t)final->exe_addr == e->rip)
        continue;
      /* Some headers emit a definition again in the same module. Only
       * accept a rebound symbol if its actual final body has the identical
       * typed, pure AIR template. Keep the existing guard otherwise. */
      int equivalent = 0;
      if (final) {
        uintptr_t rip = (uintptr_t)final->exe_addr;
        for (unsigned j = m->count; j;) {
          const AirAotLeaf *replacement = &m->leaves[--j];
          if (replacement->symbol != final || replacement->rip != rip ||
              strcmp(replacement->name, e->name)) continue;
          equivalent = air_inline_same_template(&e->leaf, &replacement->leaf);
          break;
        }
      }
      if (!equivalent) {
        okay = 0;
        break;
      }
    }
  }
  if (okay && args[1] == 1 && AiwnIsBootstrapBuild() && AiwnJitInlineEnabled()) {
    jit_save_n = 0;
    for (unsigned i = 0; i < m->count; i++) {
      const AirAotLeaf *e = &m->leaves[i];
      HcCHashFun *fn = air_aot_local_fun(table, e->name);
      if (fn != e->symbol || (uintptr_t)fn->exe_addr != e->rip || !e->code_size) continue;
      jit_save[jit_save_n++] = (AirJitLeaf){e->rip, e->code_fingerprint, e->code_size, e->leaf};
    }
  }
  free(m);
  return okay;
}

void AiwnAotInlineRememberAt(CCmpCtrl *cc, const AirFunction *f,
                             const void *code, size_t code_size,
                             uintptr_t rip_override) {
  HcCHashTable *table = (HcCHashTable *)(uintptr_t)cc->backend_user_data1;
  HcCHashFun *fun = (HcCHashFun *)(uintptr_t)cc->backend_user_data2;
  uintptr_t rip = rip_override ? rip_override : (uintptr_t)cc->backend_user_data3;
  AirAotModule *m = air_aot_find(table);
  PV(!m || !fun || m->count == AIR_AOT_LEAVES ||
     (!rip_override && (uintptr_t)fun->exe_addr != rip));
  const char *name = (const char *)fun->base.base.base.str;
  PV(!name || strlen(name) >= AIR_AOT_NAME ||
     air_aot_local_fun(table, name) != fun);
  AirInlineLeaf leaf;
  PV(!air_inline_extract(f, &leaf));
  AirAotLeaf *e = &m->leaves[m->count++];
  e->symbol = fun;
  e->rip = rip;
  e->leaf = leaf;
  if (code_size && code_size <= AIR_JIT_MAX_CODE_SIZE && AiwnJitInlineEnabled()) {
    e->code_size = (unsigned)code_size;
    e->code_fingerprint = air_jit_fingerprint(code, e->code_size);
  }
  strcpy(e->name, name);
}

void AiwnAotInlineRemember(CCmpCtrl *cc, const AirFunction *f,
                           const void *code, size_t code_size) {
  AiwnAotInlineRememberAt(cc, f, code, code_size, 0);
}

void AiwnAotInlineFinalizeRip(CCmpCtrl *cc, uintptr_t old_rip,
                              uintptr_t new_rip, const void *code,
                              size_t code_size) {
  HcCHashTable *table = (HcCHashTable *)(uintptr_t)cc->backend_user_data1;
  HcCHashFun *fun = (HcCHashFun *)(uintptr_t)cc->backend_user_data2;
  AirAotModule *m = air_aot_find(table);
  if (!m || !fun) return;
  for (unsigned i = m->count; i;) {
    AirAotLeaf *e = &m->leaves[--i];
    if (e->symbol == fun && e->rip == old_rip) {
      e->rip = new_rip;
      if (code && code_size && code_size <= AIR_JIT_MAX_CODE_SIZE && AiwnJitInlineEnabled()) {
        e->code_size = (unsigned)code_size;
        e->code_fingerprint = air_jit_fingerprint(code, e->code_size);
      }
      break;
    }
  }
}

int AiwnAotInlineApply(CCmpCtrl *cc, AirFunction *f, unsigned block,
                        unsigned value, const char *name, int trace) {
  HcCHashTable *table = (HcCHashTable *)(uintptr_t)cc->backend_user_data1;
  AirAotModule *m = air_aot_find(table);
  P(!m || !cc->backend_user_data2 || !m->count, 0);
  HcCHashFun *fun = air_aot_local_fun(table, name);
  P(!fun, 0);
  uintptr_t rip = (uintptr_t)fun->exe_addr;
  P(rip >= (uintptr_t)cc->backend_user_data3, 0); /* Recursion/forward. */
  for (unsigned i = m->count; i;) {
    AirAotLeaf *e = &m->leaves[--i];
    if (e->symbol != fun || e->rip != rip || strcmp(e->name, name)) continue;
    if (!air_inline_splice(f, block, value, &e->leaf)) return 0;
    e->used = 1;
    if (trace) {
      const HcCHashFun *caller = (const HcCHashFun *)(uintptr_t)cc->backend_user_data2;
      fprintf(stderr, "block-inline caller='%s' callee='%s'\n",
              caller->base.base.base.str, e->name);
    }
    return 1;
  }
  return 0;
}

// Defined in parser.c; takes the relocation array registered by the HolyC
// assembler for a blob's byte buffer.
CAsmRelocArray *asm_reloc_take(char *bytes);

// One crossing: adopt the HolyC array as the C code context's IR for the
// following __HC_Compile().  The array is registered as borrowed: CIR_Del()
// skips it and HolyC's CirFreeAll() remains the single owner, so cc->ir stays
// valid after Compile().
int64_t __HC_DirectHandoff(HcHandoffMeta *m) {
  CCodeCtrl *cc2 = m->cc2;
  CIR_Del(cc2); // discard the empty C IR CodeCtrlPush made
  cc2->ir = (CIRArray *)m->arr;
  CIR_BorrowAdd(cc2->ir);
  cc2->ir_head_idx = m->head ? ((CIRNode *)m->head)->idx : CIR_HEAD;
  cc2->min_ln = m->dbg_min_line;
  CIR_AT(cc2->ir, CIR_HEAD)->op = IC_NOP;
  CCmpCtrl *acc = m->acc;
  // Borrow the declared signature for JIT return ABI selection.
  // Top-level thunks have no function signature.
  acc->backend_user_data4 = (intptr_t)m->fun;
  int is_aot = (m->is_aot & 1) != 0;
  int has_raw_bytes = (m->is_aot & 2) != 0;
  acc->backend_user_data5 = is_aot ? (intptr_t)m->glbl_ht : 0;
  if (is_aot) {
    const AirAbiProfile *target = air_abi_target_current_profile();
    if (target) {
      cc2->target_abi = *target;
      cc2->has_target_abi = true;
    }
  }
#if AIWN_ARCH_E2K
  // e2k packet placement needs the published entry residue even with AOT
  // inlining disabled.
  acc->backend_user_data3 = is_aot ? m->aot_rip : 0;
#endif
  if (air_aot_modules) {
    acc->backend_user_data1 = is_aot ? (intptr_t)m->glbl_ht : 0;
    acc->backend_user_data2 = is_aot ? (intptr_t)m->fun : 0;
    acc->backend_user_data3 = is_aot ? m->aot_rip : 0;
  }
  // Only walk for inline-asm relocation tables when IC_RAW_BYTES was emitted;
  // 99.9% of compiles pay O(1) absolute zero-copy handoff.
  if (has_raw_bytes) {
    DOr(e, 1, cc2->ir->n_order,
        CIRNode *nd = CIR_AT(cc2->ir, cc2->ir->order[e]);
        if (nd->op == IC_RAW_BYTES && nd->integer)
          nd->misc4 = asm_reloc_take((char *)(uintptr_t)nd->integer));
  }
  return 0;
}

#endif /* AIWN_CIR_STANDALONE */
