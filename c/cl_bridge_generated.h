#pragma once

/* Generated from cranelift_backend by cbindgen. Do not edit. */

#include <stdint.h>

#define CL_NODE_NONE 4294967295

typedef struct CHashTable CHashTable;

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

typedef void (*HashIterCB)(CHash*, void*);

extern struct CLIrArray CL_IrArrayBuild(struct CCmpCtrl *cc);

extern void CL_GetFuncInfo(struct CCmpCtrl *cc, struct CLFuncInfo *out);

extern int64_t CL_FunMemberCount(struct CCmpCtrl *cc);

extern int32_t CL_FunMemberSlot(struct CCmpCtrl *cc, int64_t i, int64_t *out);

extern int32_t CL_FunMemberRaw(struct CCmpCtrl *cc, int64_t i);

extern const char *CL_CurFuncName(struct CCmpCtrl *cc);

extern const char *CL_AotFunName(struct CCmpCtrl *cc);

extern uint32_t CL_ProArgIndex(struct CCmpCtrl *cc, int64_t i);

extern int64_t CL_ProArgCount(struct CCmpCtrl *cc);

extern int64_t CL_MiscLo(struct CCodeMisc *m);

extern int64_t CL_MiscHi(struct CCodeMisc *m);

extern int64_t CL_MiscInteger(struct CCodeMisc *m);

extern int64_t CL_MiscStrLen(struct CCodeMisc *m);

extern char *CL_MiscStr(struct CCodeMisc *m);

extern struct CCodeMisc *CL_MiscDft(struct CCodeMisc *m);

extern int64_t CL_MiscRangeCount(struct CCodeMisc *m);

extern struct CCodeMisc *CL_MiscRangeAt(struct CCodeMisc *m, int64_t i, int64_t *lo, int64_t *hi);

extern int64_t CL_MiscJmpCount(struct CCodeMisc *m);

extern struct CCodeMisc *CL_MiscJmpAt(struct CCodeMisc *m, int64_t i);

extern void CL_MiscStealStr(struct CCodeMisc *m);

extern int32_t CL_KnownCallsEnabled(void);

extern int32_t CL_IsKnownCallEntry(const struct CLFlatNode *nd, uintptr_t addr);

extern int32_t CL_GlobalKind(struct CHashGlblVar *g);

extern void *CL_GlobalPtr(struct CHashGlblVar *g);

extern void *CL_GlobalOrigPtr(struct CHashGlblVar *g);

extern int32_t CL_GlobalRawType(struct CHashGlblVar *g);

extern int32_t CL_GlobalFunFlags(struct CHashGlblVar *g);

extern int32_t CL_GlobalFunArity(struct CHashGlblVar *g);

extern int32_t CL_GlobalFunArgRaw(struct CHashGlblVar *g, int64_t i);

extern int32_t CL_GlobalFunRetRaw(struct CHashGlblVar *g);

extern const char *CL_GlobalName(struct CHashGlblVar *g);

extern struct CCodeMisc *CL_RelocMiscForName(struct CCmpCtrl *cc, const char *name);

extern struct CCodeMisc *CL_GlobalRelocMisc(struct CCmpCtrl *cc, struct CHashGlblVar *g);

extern const char *CL_RelocName(struct CCodeMisc *m);
extern void *CL_RelocJitTarget(struct CCodeMisc *m);

extern int32_t CL_FunArityByName(const char *name);

extern int32_t CL_FunVargsByName(const char *name);

extern int32_t CL_FunArgRawByName(const char *name, int64_t i);

extern int32_t CL_FunCImportKindByName(const char *name);

extern int32_t CL_FunCImportKindByAddr(void *addr);

extern int32_t CL_FunArgRawByAddr(void *addr, int64_t i);

extern int32_t CL_FunVargsByAddr(void *addr);

extern int32_t CL_FunArgDefaultByName(const char *name, int64_t i, int64_t *out);

extern void *CL_SymValByName(const char *name);

extern int32_t CL_AsmRelocCount(void *relocs);

extern void CL_AsmRelocAt(void *relocs, int32_t i, struct AsmRelocOut *out);

extern void CL_AsmAddExport(const char *name, uint64_t val, int32_t is_export);

extern void CL_AotAsmRelocClear(void);

extern void CL_AotAsmRelocAdd(void *site,
                              const char *name,
                              int64_t offset,
                              int64_t typ,
                              int64_t width);

extern int32_t CL_FunNodeArity(struct CHashFun *fun);

extern void *CL_CodeAlloc(struct CHeapCtrl *heap, int64_t sz);

extern void *CL_CodeWritePtr(void *exec);

extern void CL_FinalizeRelocEx(struct CCodeMisc *m, void *exec_slot, int32_t is_aot);

extern void CL_FinalizeShortReloc(struct CCodeMisc *m, void *exec_slot);

extern int64_t CL_RelocAddend(struct CCodeMisc *m);

extern void CL_AddShortRef(struct CCodeMisc *m, void *exec_addr);

extern void CL_FinalizeJmpTab(struct CCodeMisc *m, void *exec_addr);

extern int64_t CL_DbgInfoSlots(void *dbg_info);

extern void *CL_DoNothingAddr(void);

extern void __HC_NoteBadNode(void *p, int64_t ty);

extern void *CL_MakeFFIThunk(struct CHeapCtrl *heap, void *fptr, int64_t arity);

extern int64_t CL_FFI_Dispatch(void *fptr, int64_t nargs, int64_t *args);

extern void *CL_Addr_FFIDispatch(void);

extern double CL_Sin(double x);

extern double CL_Cos(double x);

extern double CL_Tan(double x);

extern double CL_Atan(double x);

extern double CL_Pow(double x, double y);

void CL_SetVerifyCode(int32_t on);

int32_t CL_GetVerifyCode(void);

void CL_SetOptLevel(int32_t which, int32_t level);

int32_t CL_GetOptLevel(int32_t which);

int32_t CL_OptLevelFromName(const char *name);

char *CL_Compile(struct CCmpCtrl *cctrl, int64_t *res_sz, char **dbg_info, struct CHeapCtrl *heap);

struct CHashTable *HashTableNew(void);

uint64_t HashTableGen(struct CHashTable *table);

void HashTableChain(struct CHashTable *child, struct CHashTable *parent);

void HashAdd(CHash *h, struct CHashTable *table);

void HashRemove(CHash *h, struct CHashTable *table);

CHash *HashFind(char *s, struct CHashTable *table, int64_t typ, int64_t inst);

CHash *HashSingleTableFind(char *s, struct CHashTable *table, int64_t typ, int64_t inst);

void HashTableForEach(struct CHashTable *table, HashIterCB cb, void *ud);

void CL_InlineStats(int64_t *out);

extern void *AiwnWasmDataBase(void);

extern uintptr_t AiwnWasmDataUsed(void);

extern void AiwnWasmDataMark(void);

extern uintptr_t AiwnWasmDataStart(void);

extern void *AiwnWasmDataAlloc(uintptr_t n);

void CL_AotBundleBegin(void);

int32_t CL_AotBundleActive(void);

uint64_t CL_AotBundleBase(void);

void CL_AotFuncAdd(const char *name, uint64_t index);

int32_t CL_AotFuncCount(void);

const char *CL_AotFuncName(int32_t k);

uint64_t CL_AotFuncIndex(int32_t k);

uint8_t *CL_AotBundleFinish(uintptr_t *len, int32_t *nfuncs);

void CL_AotSlotReset(void);

int32_t CL_AotSlotCount(void);

const char *CL_AotSlotName(int32_t k);

void *CL_AotSlotAddress(int32_t k);

extern int32_t AiwnWasmLateLink(void);

extern int64_t AiwnWasmPollFlagAddr(void);

uint8_t *MIR_wasm_pending(uintptr_t *len);

uint8_t *AiwnWasmLastModuleBytes(void);

uintptr_t AiwnWasmLastModuleLen(void);
