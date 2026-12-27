// CIR chunked contiguous arena.  See cir.h.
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
  if (!p)
    return;
  for (size_t i = 0; i < borrowed_cap; i++) {
    CIRArray *a = borrowed_set[i];
    if (!a)
      continue;
    size_t k = borrowed_slot(a, cap);
    while (p[k])
      k = (k + 1) & (cap - 1);
    p[k] = a;
  }
  free(borrowed_set);
  borrowed_set = p;
  borrowed_cap = cap;
}

void CIR_BorrowAdd(CIRArray *a) {
  if (!a || CIR_IsBorrowed(a))
    return;
  if (borrowed_fast_n < CIR_BORROW_FAST_MAX) {
    borrowed_fast[borrowed_fast_n++] = a;
    return;
  }
  if (borrowed_count * 10 >= borrowed_cap * 7)
    borrowed_grow();
  if (!borrowed_cap)
    return;
  size_t k = borrowed_slot(a, borrowed_cap);
  while (borrowed_set[k])
    k = (k + 1) & (borrowed_cap - 1);
  borrowed_set[k] = a;
  borrowed_count++;
}

int CIR_IsBorrowed(CIRArray *a) {
  if (!a)
    return 0;
  for (size_t i = 0; i < borrowed_fast_n; i++)
    if (borrowed_fast[i] == a)
      return 1;
  if (!borrowed_cap)
    return 0;
  size_t k = borrowed_slot(a, borrowed_cap);
  while (borrowed_set[k]) {
    if (borrowed_set[k] == a)
      return 1;
    k = (k + 1) & (borrowed_cap - 1);
  }
  return 0;
}

/* Remove a borrowed CIRArray when CIR_Del() detaches it so freed addresses
 * never linger (eliminating ABA pointer-reuse leaks and table bloat). */
static void CIR_BorrowRemove(CIRArray *a) {
  if (!a)
    return;
  for (size_t i = 0; i < borrowed_fast_n; i++) {
    if (borrowed_fast[i] == a) {
      borrowed_fast[i] = borrowed_fast[--borrowed_fast_n];
      borrowed_fast[borrowed_fast_n] = NULL;
      return;
    }
  }
  if (!borrowed_cap)
    return;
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
  if (!ch)
    return;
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
  memset(sent, 0, sizeof *sent);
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
  memset(n, 0, sizeof *n);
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
  memset(n, 0, sizeof *n);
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
  if (!a || node <= 0 || node > a->n)
    return;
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
  if (!a || need <= a->order_cap)
    return;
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
  if (!a || !a->chunk)
    return;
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
int8_t cir_arity_lut[256];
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
  static const uint8_t unary_ops[] = {
      IC_GS, IC_FS, IC_GET_VARGS_PTR, IC_TO_F64, IC_TO_I64, IC_TO_BOOL,
      IC_GOTO_IF, IC_TYPECAST, IC_NEG, IC_SQRT, IC_SQR, IC_POS, __IC_ARG,
      IC_DEREF, IC_ADDR_OF, IC_LNOT, IC_BNOT, IC_POST_INC, IC_POST_DEC,
      IC_PRE_INC, IC_PRE_DEC, IC_ARROW, IC_DOT, IC_RET, IC_BOUNDED_SWITCH,
      IC_UNBOUNDED_SWITCH,
  };
  for (size_t i = 0; i < sizeof(unary_ops); ++i)
    cir_arity_lut[unary_ops[i]] = 0;
  static const uint8_t binary_ops[] = {
      IC_COMMA, IC_MAX_F64, IC_MAX_U64, IC_MAX_I64, IC_MIN_F64, IC_MIN_U64,
      IC_MIN_I64, IC_LOAD, IC_STORE, IC_POW, IC_ADD, IC_BT, IC_BTR, IC_BTS,
      IC_BTC, IC_LBTR, IC_LBTS, IC_LBTC, IC_EQ, IC_SUB, IC_DIV, IC_MUL,
      IC_AND, IC_XOR, IC_MOD, IC_OR, IC_LT, IC_GT, IC_AND_AND, IC_OR_OR,
      IC_XOR_XOR, IC_EQ_EQ, IC_NE, IC_LE, IC_GE, IC_LSH, IC_RSH, IC_ADD_EQ,
      IC_SUB_EQ, IC_MUL_EQ, IC_DIV_EQ, IC_LSH_EQ, IC_RSH_EQ, IC_AND_EQ,
      IC_OR_EQ, IC_XOR_EQ, IC_MOD_EQ, IC_ARRAY_ACC,
  };
  for (size_t i = 0; i < sizeof(binary_ops); ++i)
    cir_arity_lut[binary_ops[i]] = 1;
  static const uint8_t leaf_ops[] = {
      IC_LOCK, IC_RAW_BYTES, __IC_STATICS_SIZE, __IC_SET_STATIC_DATA,
      __IC_STATIC_REF, IC_SHORT_ADDR, IC_RELOC, IC_STATIC, IC_BASE_PTR,
      IC_IREG, IC_FREG, IC_LABEL, IC_GOTO, IC_GLOBAL, IC_LOCAL, IC_NOP,
      IC_SUB_CALL, IC_SUB_PROLOG, IC_SUB_RET, IC_NAME, IC_STR, IC_CHR,
      IC_I64, __IC_SET_FRAME_SIZE, IC_F64, IC_SCOPE_END,
  };
  for (size_t i = 0; i < sizeof(leaf_ops); ++i)
    cir_arity_lut[leaf_ops[i]] = -1;
  __atomic_store_n(&cir_arity_inited, 2, __ATOMIC_RELEASE);
}

int32_t CIR_OpArityDeltaSlow(const CIRNode *n) {
  uint32_t op = (uint32_t)n->op;
  if (op >= 256u)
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
  if (!a)
    return;
  // Direct handoff: HolyC still owns this array; C only borrows it for the
  // duration of Compile().  CirFreeAll() releases it when the HolyC compiler
  // context dies, after the caller has read the result types.  Unregister on
  // detach so freed addresses cannot cause ABA collisions later.
  if (CIR_IsBorrowed(a)) {
    CIR_BorrowRemove(a);
    goto done;
  }
  for (int32_t i = 0; i < a->nchunk; i++)
    cir_chunk_put(a->chunk[i]);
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
