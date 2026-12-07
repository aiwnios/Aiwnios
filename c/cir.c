// CIR chunked contiguous arena.  See cir.h.
#include "cir.h"
#include "aiwn_lexparser.h"
#include "aiwn_mem.h"
#include "hc_ir_mirror.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Per-thread ownership registry: arrays handed over by HolyC stay owned by
// their CCmpCtrl and are released by CirFreeAll(), not by CIR_Del().  A small
// open-addressed pointer set keeps the lookup O(1) across ~27k compiles.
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
  size_t cap = borrowed_cap ? borrowed_cap * 2 : 256;
  CIRArray **p = calloc(cap, sizeof *p);
  if (!p)
    return; // CIR_Del() will free the array; safe, just not optimal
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
  if (CIR_IsBorrowed(a))
    return;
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
  if (!borrowed_cap || !a)
    return 0;
  size_t k = borrowed_slot(a, borrowed_cap);
  while (borrowed_set[k]) {
    if (borrowed_set[k] == a)
      return 1;
    k = (k + 1) & (borrowed_cap - 1);
  }
  return 0;
}

static void CIR_AddChunk(CCodeCtrl *cc, CIRArray *a) {
  if (a->nchunk >= a->chunk_cap) {
    int32_t old = a->chunk_cap;
    a->chunk_cap = old ? old * 2 : 4;
    CIRChunk **cc2 = A_CALLOC(sizeof(CIRChunk *) * a->chunk_cap, cc->hc);
    if (old > 0 && a->chunk)
      memcpy(cc2, a->chunk, sizeof(CIRChunk *) * old);
    A_FREE(a->chunk);
    a->chunk = cc2;
  }
  // Each chunk is zeroed once; slots are never reused, so CIR_New does not
  // need to clear individual nodes.
  a->chunk[a->nchunk] = A_CALLOC(sizeof(CIRChunk), cc->hc);
  a->nchunk++;
  a->cap = a->nchunk * CIR_CHUNK_SZ;
}

CIRArray *CIR_Init(CCodeCtrl *cc) {
  CIRArray *a = A_CALLOC(sizeof(CIRArray), cc->hc);
  CIR_AddChunk(cc, a);
  CIRNode *sent = CIR_AT(a, CIR_HEAD);
  sent->op = 0; // IC_END / IC_NOP
  sent->idx = CIR_HEAD;
  sent->order_pos = 0;
  sent->prev = sent->next = CIR_HEAD;
  sent->fwd = sent->arg1 = sent->arg2 = sent->callee = CIR_NONE;
  a->order_cap = 64;
  a->order = A_CALLOC(sizeof(int32_t) * a->order_cap, cc->hc);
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
  // fwd/arg1/arg2/callee stay 0 (CIR_NONE) from the zeroed chunk.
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
  int32_t cap = a->order_cap * 2;
  while (cap < need)
    cap *= 2;
  int32_t *o = A_CALLOC(sizeof(int32_t) * cap, cc->hc);
  memcpy(o, a->order, sizeof(int32_t) * a->n_order);
  A_FREE(a->order);
  a->order = o;
  a->order_cap = cap;
}

void CIR_Emit(CCodeCtrl *cc, CIRNode *n) {
  CIRArray *a = cc->ir;
  if (!a || !n || n->order_pos >= 0)
    return;
  CIR_OrderReserve(cc, a->n_order + 1);
  int32_t pos = a->n_order++;
  a->order[pos] = n->idx;
  n->order_pos = pos;
}

void CIR_OrderInsert(CCodeCtrl *cc, int32_t pos, CIRNode *n) {
  CIRArray *a = cc->ir;
  if (!a || !n || pos < 1 || pos > a->n_order)
    return;
  if (n->order_pos >= 0)
    return; // already emitted; move support can be added if needed
  CIR_OrderReserve(cc, a->n_order + 1);
  memmove(&a->order[pos + 1], &a->order[pos],
          sizeof(int32_t) * (a->n_order - pos));
  a->order[pos] = n->idx;
  a->n_order++;
  n->order_pos = pos;
  for (int32_t i = pos + 1; i < a->n_order; i++)
    CIR_AT(a, a->order[i])->order_pos = i;
}

void CIR_OrderRemove(CCodeCtrl *cc, CIRNode *n) {
  CIRArray *a = cc->ir;
  if (!a || !n || n->order_pos <= 0 || n->order_pos >= a->n_order)
    return;
  // Tombstone instead of memmove + O(n) order_pos fixup: CL_IrArrayBuild
  // skips zero slots, and every surviving node keeps its order_pos.
  a->order[n->order_pos] = 0;
  n->order_pos = -1;
}

void CIR_Del(CCodeCtrl *cc) {
  CIRArray *a = cc->ir;
  if (!a)
    return;
  // Direct handoff: HolyC still owns this array; C only borrows it for the
  // duration of Compile().  CirFreeAll() releases it when the HolyC compiler
  // context dies, after the caller has read the result types.
  if (CIR_IsBorrowed(a))
    goto done;
  for (int32_t i = 0; i < a->nchunk; i++)
    A_FREE(a->chunk[i]);
  A_FREE(a->chunk);
  A_FREE(a->order);
  A_FREE(a);
done:
  cc->ir = NULL;
}
