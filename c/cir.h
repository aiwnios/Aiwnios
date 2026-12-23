// CIR — the single flat, index-based IR of the Aiwnios frontends.
//
// Nodes live in a CHUNKED CONTIGUOUS ARRAY of structs (not an array of pointers
// to individually allocated nodes).  A chunk is CIR_CHUNK_SZ nodes = 80 KiB, so
// a whole chunk fits in L2 and sequential traversal is prefetch-friendly.
// Chunks never move, so CIRNode* stays valid for the lifetime of the IR — opt
// passes can freely hold node pointers while new nodes are appended.
//
// Index 0 is the sentinel (the old `ir_code` head).  Physical order is reverse
// execution order.  Deleted nodes are tombstones (never individually freed).
#pragma once
#include <stdint.h>

#define CIR_NONE 0
#define CIR_HEAD 0

// Contiguous slab size: 256 nodes (~22.5 KiB).  Fits comfortably in E8C2 L2
// even with 4+ nested CodeCtrlPush contexts while keeping 95%+ of functions in
// chunk[0] alone (single base+index lookup, zero shift/mask indirection).
#define CIR_CHUNK_BITS 8
#define CIR_CHUNK_SZ   (1u << CIR_CHUNK_BITS)
#define CIR_CHUNK_MASK (CIR_CHUNK_SZ - 1u)

// The private-scalar tag namespace is 1..127. Incoming arguments use
// declaration IDs 129..192 and retain the original FRAME displacement.
#define CIR_VALUE_ARG_BIAS 129
#define CIR_VALUE_ARG_LIMIT 64

static inline int CIR_ValueArgIndex(int32_t tag) {
  if (tag > -(CIR_VALUE_ARG_BIAS * 16) ||
      tag <= -((CIR_VALUE_ARG_BIAS + CIR_VALUE_ARG_LIMIT) * 16))
    return -1;
  return ((-tag) >> 4) - CIR_VALUE_ARG_BIAS;
}

static inline int CIR_UsesValueArg(uint64_t mask, unsigned i) {
  return i < CIR_VALUE_ARG_LIMIT && (mask & (UINT64_C(1) << i));
}

struct CCmpCtrl;
struct CCodeCtrl;
typedef struct CIRNode CIRNode;

struct CIRNode {
  // ---- hot navigation: fits in the first 16-byte word ----
  int32_t idx;       // index in the arena (O(1) pointer->index lookup)
  int32_t order_pos; // position in CIRArray.order (-1 until emitted)
  int32_t op;        // IC_* opcode
  int32_t next;      // next in physical order
  int32_t prev;      // previous in physical order
  // ---- warm links ----
  int32_t fwd;    // node after this subtree (was ICFwd)
  int32_t arg1;   // first operand root (was ICArgN(r,1))
  int32_t arg2;   // second operand root
  int32_t callee; // CALL callee node (was ICArgN(r,length))
  // ---- payload (the old CRPN scalar fields) ----
  union { int32_t length, local_id; }; // leaves have fixed arity: BASE_PTR carries declaration metadata
  int32_t raw;    // RT_* raw type
  int32_t flags;  // ICF_* flags
  int32_t line;   // source line
  union {
    int64_t integer;
    double flt;
    void *ptr;
    char *str;
    struct CHashClass *iclass;
    struct CHashFun *fun;
    struct CArrayDim *dim;
    struct CHashGlblVar *global;
    struct CCodeMisc *misc;
    struct CMemberLst *local_mem;
  };
  void *misc2, *misc3, *misc4;
};

enum { CIR_ADDR_SCALE = 0x415301, CIR_ADDR_FIELD = 0x415302 };

typedef struct CIRChunk {
  CIRNode node[CIR_CHUNK_SZ];
} CIRChunk;

typedef struct CIRArray {
  CIRChunk **chunk; // stable chunk pointers, indexed by idx >> CIR_CHUNK_BITS
  int32_t n;        // highest allocated index + 1
  int32_t cap;      // total slot capacity (nchunk * CIR_CHUNK_SZ)
  int32_t nchunk;
  int32_t chunk_cap;
  int32_t *order;  // dense EXECUTION-order list of node indices; order[0]=0
  int32_t n_order; // number of emitted nodes + sentinel
  int32_t order_cap;
} CIRArray;

// Direct contiguous slot access: 99.9% of compiles fit in chunk[0] alone
// (single base+index address, zero shift/mask/double-indirection).
static inline CIRNode *cir_node(const CIRArray *a, int32_t i) {
  uint32_t u = (uint32_t)i;
  if (__builtin_expect(a->nchunk == 1, 1))
    return &a->chunk[0]->node[u];
  return &a->chunk[u >> CIR_CHUNK_BITS]->node[u & CIR_CHUNK_MASK];
}

#define CIR_AT(a, i) cir_node((a), (i))

// ---- API (implemented in c/cir.c) ----
CIRArray *CIR_Init(struct CCodeCtrl *cc);
// HolyC-owned arrays are borrowed for the duration of a compile.  The C side
// records them in a per-thread registry so CIR_Del() never frees an array
// whose owner is the HolyC compiler context.
void CIR_BorrowAdd(CIRArray *a);
int CIR_IsBorrowed(CIRArray *a);
CIRNode *CIR_New(struct CCodeCtrl *cc);     // front-insert a zeroed node
CIRNode *CIR_NewTail(struct CCodeCtrl *cc); // tail-allocate (deferred ops)
void CIR_Reserve(struct CCodeCtrl *cc, int32_t extra); // ensure capacity
void CIR_Remove(struct CCodeCtrl *cc, int32_t node);   // tombstone + unlink
void CIR_Del(struct CCodeCtrl *cc);
void CIR_OrderReserve(struct CCodeCtrl *cc, int32_t need);
void CIR_Emit(struct CCodeCtrl *cc, CIRNode *n);
void CIR_OrderInsert(struct CCodeCtrl *cc, int32_t pos, CIRNode *n);
void CIR_OrderRemove(struct CCodeCtrl *cc, CIRNode *n);
void CIR_RebuildOrder(struct CCodeCtrl *cc);
extern int8_t cir_arity_lut[256];
extern int cir_arity_inited;
void cir_init_arity_lut(void);
int32_t CIR_OpArityDeltaSlow(const CIRNode *n);

static inline int32_t CIR_OpArityDelta(const CIRNode *n) {
  /* Acquire pairs with the release in cir_init_arity_lut(): a thread that sees
   * the published state also sees every LUT byte. */
  if (__builtin_expect(__atomic_load_n(&cir_arity_inited, __ATOMIC_ACQUIRE) != 2, 0))
    cir_init_arity_lut();
  uint32_t op = (uint32_t)n->op;
  if (__builtin_expect(op < 256u, 1)) {
    int8_t d = cir_arity_lut[op];
    if (__builtin_expect(d >= -1, 1))
      return (int32_t)d;
  }
  return CIR_OpArityDeltaSlow(n);
}
