// C <-> AIR backend bridge interface.
//
// The backend never depends directly on the full layout of C compiler structs:
// IR nodes are exposed through the zero-copy CLFlatNode / CLIrArray view, and
// remaining compiler metadata flows through the CL_* accessors declared here.
#pragma once
#include "aiwn_arch.h"
#include <stdint.h>

#define CL_NODE_NONE 4294967295u

// Forward declarations; concrete C types live in aiwn_hash.h / aiwn_lexparser.h.
typedef struct CHash CHash;
typedef struct CHashTable CHashTable;
typedef struct CCmpCtrl CCmpCtrl;
typedef struct CCodeCtrl CCodeCtrl;
typedef struct CCodeMisc CCodeMisc;
typedef struct CHeapCtrl CHeapCtrl;
typedef struct CHashGlblVar CHashGlblVar;
typedef struct CHashFun CHashFun;

typedef struct CLFlatNode {
  int32_t idx;
  int32_t order_pos;
  int32_t op;
  int32_t next;
  int32_t prev;
  int32_t fwd;
  int32_t arg1;
  int32_t arg2;
  int32_t callee;
  int32_t length;
  int32_t raw;
  int32_t flags;
  int32_t line;
  int32_t pad;
  uint64_t integer;
  void *misc2;
  void *misc3;
  void *misc4;
} CLFlatNode;

typedef struct CLIrArray {
  const struct CLFlatNode *const *chunks;
  const int32_t *order;
  int32_t n;
  int32_t n_order;
} CLIrArray;

typedef struct CLFuncInfo {
  int64_t frame_size;
  int64_t param_count;
  int32_t is_vargs;
  int32_t has_cur_fun;
  int32_t strings_on_heap;
  int32_t is_aot;
  int32_t has_explicit_reg;
  int32_t has_frame_addr_taken;
} CLFuncInfo;

typedef struct AsmRelocOut {
  uint32_t off;
  uint8_t width;
  uint8_t kind;
  uint8_t flags;
  uint8_t pad;
  int64_t addend;
  uint8_t name[64];
} AsmRelocOut;

CLIrArray CL_IrArrayBuild(CCmpCtrl *cc);
void CL_GetFuncInfo(CCmpCtrl *cc, CLFuncInfo *out);
int64_t CL_FunMemberCount(CCmpCtrl *cc);
int32_t CL_FunMemberSlot(CCmpCtrl *cc, int64_t i, int64_t *out);
int32_t CL_FunMemberRaw(CCmpCtrl *cc, int64_t i);
int32_t CL_FunMemberParams(CCmpCtrl *cc, unsigned argc, int *raw_out,
                           int *kind_out, int64_t *off_out);
const char *CL_CurFuncName(CCmpCtrl *cc);
const char *CL_AotFunName(CCmpCtrl *cc);
uint32_t CL_ProArgIndex(CCmpCtrl *cc, int64_t i);
int64_t CL_ProArgCount(CCmpCtrl *cc);

int64_t CL_MiscLo(CCodeMisc *m);
int64_t CL_MiscHi(CCodeMisc *m);
int64_t CL_MiscInteger(CCodeMisc *m);
int64_t CL_MiscStrLen(CCodeMisc *m);
char *CL_MiscStr(CCodeMisc *m);
CCodeMisc *CL_MiscDft(CCodeMisc *m);
int64_t CL_MiscRangeCount(CCodeMisc *m);
CCodeMisc *CL_MiscRangeAt(CCodeMisc *m, int64_t i, int64_t *lo, int64_t *hi);
int64_t CL_MiscJmpCount(CCodeMisc *m);
CCodeMisc *CL_MiscJmpAt(CCodeMisc *m, int64_t i);
void CL_MiscStealStr(CCodeMisc *m);

int32_t CL_KnownCallsEnabled(void);
int32_t CL_IsKnownCallEntry(const CLFlatNode *nd, uintptr_t addr);

int32_t CL_GlobalKind(CHashGlblVar *g);
void *CL_GlobalPtr(CHashGlblVar *g);
void *CL_GlobalOrigPtr(CHashGlblVar *g);
int32_t CL_GlobalRawType(CHashGlblVar *g);
int32_t CL_GlobalIsScalar(CHashGlblVar *g);
int32_t CL_GlobalFunFlags(CHashGlblVar *g);
int32_t CL_GlobalFunArity(CHashGlblVar *g);
int32_t CL_GlobalFunArgRaw(CHashGlblVar *g, int64_t i);
int32_t CL_GlobalFunArgIsF64(CHashGlblVar *g, int64_t i);
int32_t CL_GlobalFunRetRaw(CHashGlblVar *g);
const char *CL_GlobalName(CHashGlblVar *g);

CCodeMisc *CL_RelocMiscForName(CCmpCtrl *cc, const char *name);
CCodeMisc *CL_GlobalRelocMisc(CCmpCtrl *cc, CHashGlblVar *g);
const char *CL_RelocName(CCodeMisc *m);
void *CL_RelocJitTarget(CCodeMisc *m);

int32_t CL_FunArityByName(const char *name);
int32_t CL_FunVargsByName(const char *name);
int32_t CL_FunArgRawByName(const char *name, int64_t i);
int32_t CL_FunCImportKindByName(const char *name);
int32_t CL_FunCImportKindByAddr(void *addr);
int32_t CL_FunArgRawByAddr(void *addr, int64_t i);
int32_t CL_FunVargsByAddr(void *addr);
int32_t CL_FunArgDefaultByName(const char *name, int64_t i, int64_t *out);
typedef struct CLFunNamedInfo {
  int32_t found;
  int32_t arity;
  int32_t is_vargs;
  int32_t cimport_kind;
  void *sym_val;
  CHashFun *fun;
} CLFunNamedInfo;
void CL_FunNamedLookup(const char *name, CLFunNamedInfo *out);
int32_t CL_FunArgDefaults(CHashFun *f, int32_t start, int32_t end, int64_t *out);
void *CL_SymValByName(const char *name);

int32_t CL_AsmRelocCount(void *relocs);
void CL_AsmRelocAt(void *relocs, int32_t i, AsmRelocOut *out);
void CL_AsmAddExport(const char *name, uint64_t val, int32_t is_export);
void CL_AotAsmRelocClear(void);
void CL_AotAsmRelocAdd(void *site, const char *name, int64_t offset,
                       int64_t typ, int64_t width);
int64_t CL_AotAsmRelocCount(void);
void CL_AotAsmRelocAt(int64_t i, void **site, char **name, int64_t *offset,
                      int64_t *type);
int32_t CL_FunNodeArity(CHashFun *fun);
int32_t CL_FunNodeFlags(CHashFun *fun);

void *CL_CodeAlloc(CHeapCtrl *heap, int64_t sz);
void *CL_CodeWritePtr(void *exec);
void CL_FinalizeRelocEx(CCodeMisc *m, void *exec_slot, int32_t is_aot);
// WASM forward calls use linear-memory slots filled with table indices, not
// native short-ref sites whose m->addr was preset to a label.
void CL_FinalizeShortReloc(CCodeMisc *m, void *exec_slot);
// The WASM emitter reads the addend from the HolyC-only relocation tail.
int64_t CL_RelocAddend(CCodeMisc *m);
void CL_AddShortRef(CCodeMisc *m, void *exec_addr);
void CL_FinalizeJmpTab(CCodeMisc *m, void *exec_addr);
int64_t CL_DbgInfoSlots(void *dbg_info);
void *CL_DoNothingAddr(void);
void __HC_NoteBadNode(void *p, int64_t ty);

void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity);
void *CL_MakeNearJumpStub(CHeapCtrl *heap, void *target);
void CL_InvalidateNearJumpStubs(CHeapCtrl *heap);
void CL_RegisterFFIThunk(void *addr);
int64_t CL_IsFFIThunk(uint64_t addr);
int64_t CL_FFI_Dispatch(void *fptr, int64_t nargs, int64_t *args);
void *CL_Addr_FFIDispatch(void);

aiwn_f64_t CL_Sin(aiwn_f64_t x);
aiwn_f64_t CL_Cos(aiwn_f64_t x);
aiwn_f64_t CL_Tan(aiwn_f64_t x);
aiwn_f64_t CL_Atan(aiwn_f64_t x);
aiwn_f64_t CL_Pow(aiwn_f64_t x, aiwn_f64_t y);

void CL_SetVerifyCode(int32_t on);
int32_t CL_GetVerifyCode(void);
void CL_SetOptLevel(int32_t which, int32_t level);
int32_t CL_GetOptLevel(int32_t which);
int32_t CL_OptLevelFromName(const char *name);
int64_t CL_TierGetStats(int64_t which);
int AiwnIsHcrtAddr(const void *addr);
int64_t CL_TierLookup(const void *addr, void **code_out, int64_t *size_out,
                      int64_t *pgo_out);
char *CL_Compile(CCmpCtrl *cctrl, int64_t *res_sz, char **dbg_info,
                 CHeapCtrl *heap);
void CL_AotNativeBatchBegin(void);
int64_t CL_AotNativeBatchActive(void);
void CL_AotNativeBatchDiscard(void);
int64_t CL_AotNativeBatchStage(CCmpCtrl *cc, int64_t min_ln, int64_t max_ln);
void CL_AotNativeBatchCompileAll(void);
void *CL_AotNativeBatchPublish(CCmpCtrl *cc, int64_t slot_id, int64_t final_rip,
                               int64_t *size, char **dbg, CHeapCtrl *heap);
int64_t CL_AotNativeBatchPad(int64_t slot_id, int64_t rip);
void CL_AotNativeBatchResetIfDrained(void);

// Shared argument-home proof, used only by the value-aware lowerers.
uint64_t CL_PrepareValueArgs(CCmpCtrl *cc, const CLFuncInfo *info);

#include "cir.h"

// CLFlatNode is a zero-copy view of c/cir.h CIRNode.  Keep the mirror
// honest: any layout change must fail the build, never silently reinterpret a
// field.
_Static_assert(__builtin_offsetof(CLFlatNode, length) ==
                   __builtin_offsetof(CIRNode, local_id),
               "typed-local field mismatch");
_Static_assert(sizeof(CLFlatNode) == sizeof(CIRNode),
               "CLFlatNode no longer mirrors CIRNode");
_Static_assert(__builtin_offsetof(CLFlatNode, op) ==
                   __builtin_offsetof(CIRNode, op),
               "CLFlatNode.op changed");
_Static_assert(__builtin_offsetof(CLFlatNode, integer) ==
                   __builtin_offsetof(CIRNode, integer),
               "CLFlatNode.integer changed");
_Static_assert(__builtin_offsetof(CLFlatNode, misc3) ==
                   __builtin_offsetof(CIRNode, misc3),
               "CLFlatNode.misc3 changed");
_Static_assert(__builtin_offsetof(CLFlatNode, misc4) ==
                   __builtin_offsetof(CIRNode, misc4),
               "CLFlatNode.misc4 changed");

// The flat "index" of the backend is an execution-order slot in CIRArray.order.
// Node data is never copied: resolve the slot to the borrowed arena node.
#define CL_IR_CHUNK_BITS CIR_CHUNK_BITS
#define CL_IR_CHUNK_MASK CIR_CHUNK_MASK

// CIRNode's payload union aliases pointer members with `integer`.
#define CL_NODE_MISC(nd) ((void *)(uintptr_t)(nd)->integer)

static inline const CLFlatNode *CL_IrNode(const CLIrArray *a, uint32_t exec) {
  uint32_t phys = (uint32_t)a->order[exec];
  if (__builtin_expect(phys < CIR_CHUNK_SZ, 1))
    return (const CLFlatNode *)a->chunks[0] + phys;
  return (const CLFlatNode *)a->chunks[phys >> CL_IR_CHUNK_BITS] +
         (phys & CL_IR_CHUNK_MASK);
}

// CIRNode tree links are arena indices.  Translate one to an execution-order
// slot only if it still names a live node of this compile (the old generation
// tag did the same job without touching stale arena slots).
static inline uint32_t CL_IrLink(const CLIrArray *a, int32_t phys) {
  if (phys <= 0)
    return CL_NODE_NONE;
  uint32_t u = (uint32_t)phys;
  const CLFlatNode *nd = __builtin_expect(u < CIR_CHUNK_SZ, 1)
                             ? (const CLFlatNode *)a->chunks[0] + u
                             : (const CLFlatNode *)a->chunks[u >> CL_IR_CHUNK_BITS] +
                                   (u & CL_IR_CHUNK_MASK);
  int32_t pos = nd->order_pos;
  if (pos > 0 && pos < a->n_order && a->order[pos] == phys)
    return (uint32_t)pos;
  return CL_NODE_NONE;
}

// Shared builtin/intrinsic classifier for the AIR backend.
typedef enum CLBuiltinKind {
  CL_BI_NONE = 0,
  CL_BI_MEMCPY,
  CL_BI_MEMSET,
  CL_BI_MEMCMP,
  CL_BI_FLOOR,
  CL_BI_CEIL,
  CL_BI_TRUNC,
  CL_BI_ABS,
  CL_BI_SQRT,
  CL_BI_SQR,
  CL_BI_BSF,
  CL_BI_BSR,
  CL_BI_BCNT,
  CL_BI_CLAMP,
  CL_BI_MAT4X4_MUL_XYZ,
  CL_BI_MAT4X4_MUL_MAT4X4,
  CL_BI_QSORT_I64,
  CL_BI_QUE_INS,
  CL_BI_QUE_REM,
  CL_BI_SHA256,
  CL_BI_SHA512,
  CL_BI_SHA3_256,
  CL_BI_SHA3_512,
  CL_BI_SHAKE256,
  CL_BI_HMAC_SHA256,
  CL_BI_AES128_GCM_ENC,
  CL_BI_AES128_GCM_DEC,
  CL_BI_X25519,
  CL_BI_ED25519_SIGN,
  CL_BI_STRCPY,
  CL_BI_MATMUL_F32,
  CL_BI_MATMUL_F64,
  CL_BI_VEC_ADD_F32,
  CL_BI_VEC_RELU_F32,
  CL_BI_VEC_GELU_F32,
  CL_BI_SOFTMAX_F32,
  CL_BI_MAT4X4_BATCH_I32,
} CLBuiltinKind;

typedef struct CLBuiltinInfo {
  int32_t kind;
  int32_t cmp_bool_only;
  int64_t const_size;
  int32_t const_byte;
} CLBuiltinInfo;

const char *CL_MemBuiltinName(uint64_t addr);
int CL_ClassifyBuiltinCall(const CLIrArray *ir, uint32_t call_node,
                           const char *cname, int is_cimport, int is_aot,
                           int nargs, const uint32_t *arg_origins,
                           CLBuiltinInfo *out);

// The node preceding `exec` in execution order.  Tombstoned order[] slots are
// skipped, matching the dense snapshot the backend used to consume.
static inline uint32_t CL_IrPrevExec(const CLIrArray *a, uint32_t exec) {
  while (exec > 1) {
    exec--;
    if (a->order[exec])
      return exec;
  }
  return CL_NODE_NONE;
}

/* HolyC inline-asm effect contracts. The assembler registers a packed
 * contract for its emitted blob data pointer and the AIR backend consumes it
 * when that raw asm is lowered. No other pass reads or writes this table. */
void AirAsmContractRegister(const void *key, uint64_t regs, uint64_t meta);
int AirAsmContractFind(const void *key, uint64_t *regs, uint64_t *meta);
void AiwnHcrtLlvmLtoFinish(void);

/* ==== backend/aot_inline_bridge.h ==== */
/* Native AOT leaf inlining, shared by the direct handoff and AIR. */
#include <stdint.h>
#include <stddef.h>
struct CCmpCtrl;

void AiwnSetBootstrapCompiler(int (*read_only_import)(const char *name));
int AiwnIsBootstrapBuild(void);
int AiwnBootstrapReadOnlyImport(const char *name);
int AiwnAotInlineEnabled(void);
int64_t AiwnAotInlineScope(int64_t *args);
enum { AIWN_JIT_INLINE_CALLER_VALUES = 2048 };
int AiwnJitInlineEnabled(void);
void AiwnJitInlineSaveHcrt(const char *drive);
void AiwnJitInlineBindHcrt(const void *image, size_t size, const void *base,
                          size_t code_size);
char *AiwnLoadHcrt(char *image, int64_t size);
