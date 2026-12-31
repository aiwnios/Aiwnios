#pragma once
#include "aiwn_arch.h"
#include "aiwn_que.h"
#include <setjmp.h>
#include <stdint.h>

typedef struct CArrayDim {
  struct CArrayDim *next;
  int64_t cnt, total_cnt;
} CArrayDim;
typedef struct CMemberLst {
  struct CMemberLst *next, *last;
  struct CHashClass *member_class;
  CArrayDim dim;
  struct CHashFun *fun_ptr;
  char *str;
#define MLF_STATIC        1
#define MLF_DFT_AVAILABLE 2
#define MLF_HIDDEN        512
  int64_t off, reg, use_cnt, flags;
  // C-side only: index into OptPassRegAlloc's mv[] scratch array, set once
  // when the array is built so the hot IC_LOCAL/IC_ADDR_OF scans are O(1).
  int64_t opt_idx;
  union {
    int64_t dft_val;
    aiwn_f64_t dft_val_flt;
    // USed for MLF_STATIC,this is a heap allocated "static" variable
    char *static_bytes;
  };
} CMemberLst;

#define HTT_INVALID         0
#define HTT_DEFINE_STR      0x1
#define HTT_KEYWORD         0x2
#define HTT_CLASS           0x4
#define HTT_GLBL_VAR        0x8
#define HTT_FUN             0x10
#define HTF_IMPORT          0x20
#define HTF_EXTERN          0x40
#define HTT_IMPORT_SYS_SYM  0x80
#define HTT_EXPORT_SYS_SYM  0x100
#define HTT_IMPORT_SYS_SYM2 0x200 /* Deferred AOT import entry (see loader.c). */

typedef struct CHash {
  char *str;
  int32_t type, use_cnt;
} CHash;
// `CHashTable` is an opaque C11 hash table handle (implemented in c/hash.c): a
// plain hashbrown `name -> entries` map plus an insertion-order list.  C only
// passes the handle back to the functions declared at the bottom of this
// header, so there is no bucket array, type chain or per-task arena to touch.
typedef struct CHashTable CHashTable;
typedef struct CHashDefineStr {
  struct CHash base;
  char *src_link;
  char *name;
  char *data;
} CHashDefineStr;
typedef struct CHashKeyword {
  struct CHash base;
  int64_t tk;
} CHashKeyword;
typedef struct CHashImport {
  CHash base;
  char **address;
} CHashImport;
#define STAR_CNT 5
typedef struct CHashClass {
  CHash base;
  char *src_link;
  char *import_name;
#define REG_ALLOC -1
#define REG_NONE  -2
#define REG_MAYBE -3
  // TODO make a mechanism for assigning hardware regs

// DO NOT TOUCH
#define RT_I0    -2
#define RT_U0    -1
#define RT_UNDEF 0
#define RT_I8i   1
#define RT_U8i   2
#define RT_I16i  3
#define RT_U16i  4
#define RT_I32i  5
#define RT_U32i  6
#define RT_I64i  7
#define RT_U64i  8
#define RT_PTR   9
#define RT_F64   10
#define RT_FUNC  11

#define CLSF_VARGS  1
#define CLSF_FUNPTR 2
// Set by __PrsBindCSymbol for symbols bound to host C code.
#define CLSF_CIMPORT       4 // bound to a C function
#define CLSF_CIMPORT_NAKED 8 // bound to the raw C function (no STK_* wrapper)
#define CLSF_EXPLICIT_REG  16 // function has explicit reg/noreg param or local
#define CLSF_INTERN        32 // _intern compiler intrinsic (fun_ptr holds IC_* opcode)

  int64_t member_cnt, ptr_star_cnt, raw_type, flags, use_cnt, sz;
  struct CHashClass *base_class;
  CMemberLst *members_lst;
  struct CHashClass *fwd_class;
} CHashClass;

typedef struct CHashExport {
  CHash base;
  char *val;
  char *oval;
  int64_t cimport_arity;
  uint8_t cimport_naked;
#if defined(__e2k__) || defined(__e2k)
  // C-only: emitted thunk bytes, never the size class of its allocation.
  uint32_t ffi_text_bytes;
  // Guest exports borrow validated label records from the loaded image.
  uint32_t guest_text_bytes, guest_label_bytes;
  const char *guest_labels;
#endif
} CHashExport;

typedef struct CLParamSlot {
  int32_t raw;
  int8_t kind; /* 0 = frame offset, 1 = GPR reg, 2 = FPR reg */
  int64_t off;
} CLParamSlot;

typedef struct CHashFun {
  CHashClass base;
  char *import_name;
  CHashClass *return_class;
  int64_t argc;
  uint64_t f64_arg_mask; /* bit i = 1 iff parameter i (0..63) has raw_type == RT_F64 */
  uint8_t param_slots_ready;
  CLParamSlot param_slots[16];
  void *fun_ptr;
  void *orig_fun_ptr;
#if defined(__e2k__) || defined(__e2k)
  uint32_t ffi_text_bytes;
#endif
} CHashFun;
typedef struct CHashGlblVar {
  CHash base;
  char *src_link, *import_name;
  CHashClass *var_class;
  void *data_addr;
  CArrayDim dim;
  CHashFun *fun_ptr;
} CHashGlblVar;

void HashAdd(CHash *h, CHashTable *table);
// Remove an entry from this table.  The Rust table caches each entry's HTT_
// type bits so lookups never dereference the CHash; call this instead of
// setting `h->type = HTT_INVALID` to keep that cache exact.
void HashRemove(CHash *h, CHashTable *table);
void HashTableForEach(CHashTable *table, void (*cb)(CHash *, void *),
                      void *user_data);
void HashTableChain(CHashTable *child, CHashTable *parent);
CHashTable *HashTableParent(CHashTable *table);
CHash *HashSingleTableFind(char *str, CHashTable *table, int64_t type,
                           int64_t inst);
CHash *HashFind(char *str, CHashTable *table, int64_t type, int64_t inst);
CHashTable *HashTableNew(void);
