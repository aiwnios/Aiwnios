// Stage 3 direct IR handoff descriptor.
//
// Only the crossing struct and the pointer types it carries are mirrored here.
// HolyC nodes arrive as C-layout CIRNode/CCodeMisc objects (see c/cir.h and
// c/aiwn_lexparser.h); this header deliberately contains no opcode or raw-type
// translation tables -- RT_* and IC_* already use the C contract in both
// frontends.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct HcCIRArray HcCIRArray;
typedef struct HcCIRNode HcCIRNode;
typedef struct HcCCodeMisc HcCCodeMisc;
typedef struct HcCHashTable HcCHashTable;
typedef struct HcCHashFun HcCHashFun;
typedef struct HcCMemberLst HcCMemberLst;

// Faithful packed mirrors of the TempleOS HolyC hash structures
// (Src/KernelA.HH:628-641, 716-723, 773-777, 823-833).  Every field is copied
// with its HolyC name, order and type -- no padding placeholders.  The C
// frontend's CHash* structs have different alignment, so C code that walks
// HolyC-owned hash entries must use these mirrors.
typedef struct __attribute__((packed)) HcCHash {
  struct HcCHash *next;
  uint8_t *str;
  uint32_t type, use_cnt;
} HcCHash;

typedef struct __attribute__((packed)) HcCHashSrcSym {
  HcCHash base; // CHash fields inherited by CHashSrcSym
  uint8_t *src_link, *idx;
  void *dbg_info;     // CDbgInfo *
  uint8_t *import_name, *import_nameim;
  void *ie_lst;       // CAOTImportExport *
} HcCHashSrcSym;

typedef struct __attribute__((packed)) HcCHashClass {
  HcCHashSrcSym base; // CHashSrcSym fields inherited by CHashClass
  int64_t size, neg_offset;
  uint32_t member_cnt;
  uint8_t ptr_stars_cnt;
  int64_t raw_type;
  uint16_t flags;
  HcCMemberLst *member_lst_and_root, *member_class_base_root,
      *last_in_member_lst;
  struct HcCHashClass *base_class, *fwd_class;
} HcCHashClass;

typedef struct __attribute__((packed)) HcCArrayDim {
  struct HcCArrayDim *next;
  int64_t cnt, total_cnt;
} HcCArrayDim;

// Declaration prefix through the scalar default. Never serialize the
// overlapping static_data_rip or the address of a pointer default.
typedef struct __attribute__((packed)) HcCMemberLst {
  struct HcCMemberLst *next, *left, *right, *left_class_base, *right_class_base;
  uint8_t *str;
  HcCHashClass *member_class, *member_class_base;
  void *meta;
  uint32_t use_cnt;
  uint16_t flags;
  int8_t reg;
  uint8_t cir_local_id;
  int64_t offset, size;
  HcCArrayDim dim;
  uint8_t *static_data;
  int64_t dft_val;
  HcCHashFun *fun_ptr;
} HcCMemberLst;

_Static_assert(offsetof(HcCMemberLst, fun_ptr) == 136, "HolyC CMemberLst.fun_ptr changed");

_Static_assert(offsetof(HcCMemberLst, dft_val) == 128, "HolyC CMemberLst.dft_val changed");

#define HC_MLF_FUN 8u
#define HC_MLF_DOT_DOT_DOT 16u
#define HC_F_DOT_DOT_DOT (1u << 14)

_Static_assert(offsetof(HcCMemberLst, member_class) == 48,
               "HolyC CMemberLst.member_class changed");
_Static_assert(offsetof(HcCMemberLst, flags) == 76,
               "HolyC CMemberLst.flags changed");

typedef struct __attribute__((packed)) HcCHashFun {
  HcCHashClass base;
  HcCHashClass *return_class;
  uint32_t arg_cnt, pad, used_reg_mask, clobbered_reg_mask;
  uint8_t *exe_addr;
  void *ext_lst;
} HcCHashFun;

// Declaration prefix of HolyC's CHashGlblVar (Src/KernelA.HH).
typedef struct __attribute__((packed)) {
  HcCHashSrcSym base;
  int64_t size, flags;
  HcCHashClass *var_class;
  HcCHashFun *fun_ptr;
  HcCArrayDim dim;
  uint8_t *data_addr;
} HcCHashGlblVar;

typedef struct __attribute__((packed)) {
  HcCHashSrcSym base;
  int64_t val;
} HcCHashExport;

_Static_assert(offsetof(HcCHashGlblVar, dim) == 104, "HolyC CHashGlblVar.dim changed");
_Static_assert(offsetof(HcCHashGlblVar, data_addr) == 128, "HolyC CHashGlblVar.data_addr changed");
_Static_assert(offsetof(HcCHashExport, val) == 72, "HolyC CHashExport.val changed");
#define HC_GVF_FUN     1u
#define HC_GVF_ARRAY   32u

#define HC_GVF_IMPORT  2u
#define HC_GVF_EXTERN  4u
#define HC_GVF_ALIAS   16u
_Static_assert(offsetof(HcCHashGlblVar, flags) == 80, "HolyC CHashGlblVar.flags changed");

typedef struct __attribute__((packed)) HcCHashTable {
  struct HcCHashTable *next;
  int64_t mask, locked_flags;
  HcCHash **body;
} HcCHashTable;

// HolyC HTt_* bit values (Src/KernelA.HH:643-661).  C's HTT_* constants use
// different bit numbers, so mirror lookups must use HC_HTT_* instead.
#define HC_HTT_EXPORT_SYS_SYM 0x1ULL
#define HC_HTT_IMPORT_SYS_SYM 0x2ULL
#define HC_HTT_DEFINE_STR     0x4ULL
#define HC_HTT_GLBL_VAR       0x8ULL
#define HC_HTT_CLASS          0x10ULL
#define HC_HTT_INTERNAL_TYPE  0x20ULL
#define HC_HTT_FUN            0x40ULL
#define HC_HTT_WORD           0x80ULL
#define HC_HTT_DICT_WORD      0x100ULL
#define HC_HTT_KEYWORD        0x200ULL
#define HC_HTT_ASM_KEYWORD    0x400ULL
#define HC_HTT_OPCODE         0x800ULL
#define HC_HTT_REG            0x1000ULL
#define HC_HTT_FILE           0x2000ULL
#define HC_HTT_MODULE         0x4000ULL
#define HC_HTT_HELP_FILE      0x8000ULL
#define HC_HTT_FRAME_PTR      0x10000ULL

#define HC_HTF_IMPORT     0x04000000u
#define HC_HTF_RESOLVE    0x20000000u
#define HC_CF_EXTERN      1u       /* bit Cf_EXTERN (0) in CHashClass.flags */
#define HC_CF_EXPLICIT_REG (1u << 2) /* bit Cf_EXPLICIT_REG (2) in CHashClass.flags */
#define HC_CF_FRAME_ADDR_TAKEN (1u << 3) /* bit Cf_FRAME_ADDR_TAKEN (3) in CHashClass.flags */
#define HC_FF_INTERNAL    (1u << 12) /* bit Ff_INTERNAL (12) in CHashFun.flags */

// Faithful port of HashStr/HashMix/HashFind from Src/KHashA.HC:1-49.  The
// chain order, inst/decrement and use_cnt update are kept exactly.
// NOTE: HolyC I64 right-shift is ARITHMETIC (signed int64_t >>), so HcHashMix
// MUST shift signed int64_t to land in the exact same bucket as Src/KHashA.HC!
static inline int64_t HcHashStr(const uint8_t *s) {
  uint64_t h = 5381;
  while (*s)
    h += (h << 5) + h + (uint64_t)(uint8_t)*s++;
  return (int64_t)h;
}
static inline int64_t HcHashMix(int64_t h) {
  h ^= h >> 16;
  h = (int64_t)((uint64_t)h * 0x9E3779B97F4A7C15ULL);
  h ^= h >> 15;
  return h;
}
static inline HcCHash *HcHashFind(const uint8_t *needle, HcCHashTable *table,
                                  uint64_t mask, int inst) {
  uint64_t h = HcHashMix(HcHashStr(needle));
  HcCHash *ret = NULL;
  while (table) {
    uint64_t idx = h & (uint64_t)table->mask;
    for (ret = table->body[idx]; ret; ret = ret->next) {
      if (ret->type & mask)
        if (!strcmp((const char *)ret->str, (const char *)needle))
          if (!--inst) {
            ret->use_cnt++;
            return ret;
          }
    }
    table = table->next;
  }
  return NULL;
}

static inline void HcHashAdd(HcCHash *h, HcCHashTable *table) {
  uint64_t idx = HcHashMix(HcHashStr(h->str)) & (uint64_t)table->mask;
  h->next = table->body[idx];
  table->body[idx] = h;
}

_Static_assert(sizeof(HcCHash) == 24, "HolyC CHash layout changed");
_Static_assert(offsetof(HcCHash, type) == 16, "HolyC CHash.type changed");
_Static_assert(sizeof(HcCHashSrcSym) == 72, "HolyC CHashSrcSym layout changed");
_Static_assert(offsetof(HcCHashSrcSym, src_link) == 24,
               "HolyC CHashSrcSym.src_link changed");
_Static_assert(offsetof(HcCHashClass, size) == 72,
               "HolyC CHashClass.size changed");
_Static_assert(offsetof(HcCHashClass, ptr_stars_cnt) == 92,
               "HolyC CHashClass.ptr_stars_cnt changed");
_Static_assert(offsetof(HcCHashClass, raw_type) == 93,
               "HolyC CHashClass.raw_type changed");
_Static_assert(offsetof(HcCHashClass, flags) == 101,
               "HolyC CHashClass.flags changed");
_Static_assert(sizeof(HcCHashClass) == 143,
               "HolyC CHashClass star-variant stride changed");
_Static_assert(offsetof(HcCHashFun, exe_addr) == 167,
               "HolyC CHashFun executable offset changed");
_Static_assert(sizeof(HcCHashTable) == 32, "HolyC CHashTable layout changed");
_Static_assert(offsetof(HcCHashTable, body) == 24,
               "HolyC CHashTable.body changed");

// PrsClassNew() allocates one contiguous CHashClass block and walks it with
// `tmpc++` (Src/PrsLib.HC:44-58), so the star-variant stride is sizeof the
// faithful mirror, not the C frontend's CHashClass stride.
static inline HcCHashClass *HcClassBase(HcCHashClass *hc) {
  return (HcCHashClass *)((char *)hc - sizeof(HcCHashClass));
}

// Filled by AiwniosCompile in HolyC and passed by pointer through the single
// FFI crossing.  All fields are pointers or plain values already available
// there; no HolyC layout is reinterpreted on the C side.
typedef struct HcHandoffMeta {
  void *acc;                      // C CCmpCtrl from __HC_CmpCtrlNew
  void *cc2;                      // C CCodeCtrl from __HC_CodeCtrlPush
  HcCIRArray *arr;                // HolyC CIRArray, borrowed for one compile
  HcCIRNode *head;                // HolyC cc->coc.coc_ir_head
  HcCCodeMisc *misc_head;         // HolyC cc->coc.coc_next_misc (sentinel)
  HcCCodeMisc *misc_last;         // HolyC cc->coc.coc_last_misc
  HcCHashTable *glbl_ht;          // HolyC cc->htc.glbl_hash_table
  HcCHashTable *fs_ht;            // HolyC Fs->hash_table
  void **cache_whine_oob;         // &cg_whine_oob (HolyC globals)
  void **cache_fs_load, **cache_gs_load;
  void **cache_fs_sym, **cache_gs_sym;
  int64_t cc_flags;
  int64_t aot_rip;
  int64_t dbg_min_line, dbg_max_line;
  char *stat_nam;
  int64_t internal_i64;
  HcCHashFun *fun;                // HolyC cc->htc.fun (NULL for statements)
  HcCMemberLst *mlst;             // fun->member_lst_and_root
  int64_t member_cnt, argc, fun_size;
  int64_t *statics_sz;
  int64_t *reported_min_ln, *reported_max_ln;
  char **undef_label;
  // HolyC CCF_AOT_COMPILE is decoded by the caller; the C flag has a
  // different bit number.
  int64_t is_aot;
} HcHandoffMeta;
