#include <stdio.h>
#pragma once
#include "aiwn_arch.h"
#include "cir.h"
#include "air/abi_profile.h"

// AOT literals use an e2k LTS pair (high word before low), not an ordinary
// uint64_t slot. Keep these record types in sync with Src/KernelA.HH.
enum {
  AIWN_IET_E2K_LITERAL64 = 34, AIWN_IET_E2K_MODULE64 = 35,
  AIWN_IET_E2K_TEXT_EXPORT = 36, AIWN_IET_E2K_LABELLED_EXPORT = 37
};

// Cached env lookups: getenv() is called per compile / per symbol resolve.
int64_t AiwnClDebugCached(void);
int64_t AiwnDumpIRCached(void);
const char *AiwnDumpIRFnCached(void);
int64_t AiwnNoImportCached(void);
int64_t CL_BackendOwnsOptimizations(int64_t is_aot);
int64_t AiwnCirLegacyOpt(void);
#define ERR         (-1ll)
#define INVALID_PTR ((void *)ERR)
typedef struct CHeapCtrl CHeapCtrl;
#include "aiwn_asm.h"
#include "aiwn_hash.h"
#include <stdint.h>
struct CTask;
// This represents a peice of text being lexed(it could be a file macro, or
// such)
typedef struct CLexFile {
  //
  // If we include a file,we put the current file on hold
  // last will point to the "old" file we are in
  //
  struct CLexFile *last;
  char *filename, *text, *dir;
  int64_t ln, col, pos, is_file;
} CLexFile;
#define STR_LEN 144
typedef struct CLexer {
  CLexFile *file;
  //
  // These are our lexer values,I put them in a union to save memory
  //
  int64_t str_len;
  union {
    int64_t integer;
    double flt;
    char string[STR_LEN * 6];
  };
  //
  // Sometimes we are lexing and want to go back a charactor
  // LEXF_USE_LAST_CHAR allows us to simulate this.
  //
#define LEXF_USE_LAST_CHAR 1
#define LEXF_ERROR         2
#define LEXF_NO_EXPAND     4 // Don't expand macros
#define LEXF_UNTIL_NEWLINE 8
  int64_t flags, cur_char;
  int64_t cur_tok;
  /* Per-token lazy keyword cache: populated on first LexCurKw() check for
   * TK_NAME and invalidated on every Lex() advance, eliminating 10-15 repeat
   * HTT_KEYWORD HashFind probes per statement/declaration. */
  int32_t cur_kw;
  uint8_t cur_kw_valid;
  struct CHeapCtrl *hc;
} CLexer;
typedef enum {
  TK_I64 = 0x100,
  TK_F64,
  TK_NAME,
  TK_STR,
  TK_CHR,
  TK_ERR,
  TK_INC_INC,
  TK_DEC_DEC,
  TK_AND_AND,
  TK_XOR_XOR,
  TK_OR_OR,
  TK_EQ_EQ,
  TK_NE,
  TK_LE,
  TK_GE,
  TK_LSH,
  TK_RSH,
  TK_ADD_EQ,
  TK_SUB_EQ,
  TK_MUL_EQ,
  TK_DIV_EQ,
  TK_LSH_EQ,
  TK_RSH_EQ,
  TK_AND_EQ,
  TK_OR_EQ,
  TK_XOR_EQ,
  TK_ARROW,
  TK_DOT_DOT_DOT,
  TK_MOD_EQ,
  TK_KW_UNION,
  TK_KW_CATCH,
  TK_KW_CLASS,
  TK_KW_TRY,
  TK_KW_IF,
  TK_KW_ELSE,
  TK_KW_FOR,
  TK_KW_WHILE,
  TK_KW_EXTERN,
  TK_KW__EXTERN,
  TK_KW_RETURN,
  TK_KW_SIZEOF,
  TK_KW__INTERN,
  TK_KW_DO,
  TK_KW_ASM,
  TK_KW_GOTO,
  TK_KW_BREAK,
  TK_KW_SWITCH,
  TK_KW_START,
  TK_KW_END,
  TK_KW_CASE,
  TK_KW_DEFUALT,
  TK_KW_PUBLIC,
  TK_KW_OFFSET,
  TK_KW_IMPORT,
  TK_KW__IMPORT,
  TK_KW_REG,
  TK_KW_NOREG,
  TK_KW_LASTCLASS,
  TK_KW_NOWARN,
  TK_KW_STATIC,
  TK_KW_LOCK,
  TK_KW_DEFINED,
  TK_KW_INTERRUPT,
  TK_KW_HASERRCODE,
  TK_KW_ARGPOP,
  TK_KW_NOARGPOP,
} LexTok;
typedef struct CCodeCtrl {
  struct CCodeCtrl *next;
  CQue *ir_code; // legacy: NULL after CIR conversion
  CIRArray *ir;  // the single flat index-based IR
  int32_t ir_head_idx; // adopted HolyC arrays keep their real head here
  CQue *code_misc;
  struct CCodeMisc *break_to;
  int64_t final_pass; // See OptPassFinal
  int64_t min_ln;
  char **dbg_info;
  int64_t statics_offset;
  struct CHeapCtrl *hc;
  bool has_target_abi;
  bool cir_prepared;
  AirAbiProfile target_abi;
} CCodeCtrl;
typedef struct CCodeMiscRef {
  struct CCodeMiscRef *next;
  CIRNode *from_ic;
  int32_t *add_to, offset;
  // For arm
  int32_t (*patch_cond_br)(int64_t, int64_t);
  int32_t (*patch_uncond_br)(int64_t);
  int64_t user_data1;
  int64_t user_data2;
  int8_t is_abs64;
  // Used for RISC-V
  int8_t is_jal;     // Not JALR
  int8_t is_4_bytes; // Default is 8 bytes
  // Used for bytecode
  int8_t is_rel;
} CCodeMiscRef;
/* Shared with the self-hosted parser: one record per source interval. */
typedef struct {
  int64_t lo, hi;
  uint64_t label;
} CSwitchRange;
typedef struct {
  int64_t count;
  CSwitchRange ranges[];
} CSwitchRangeTable;

typedef struct CCodeMisc {
  CQue base;
#define CMT_LABEL       1
#define CMT_GOTO_LABEL  10 // named HolyC label; see Src/KernelA.HH
#define CMT_JMP_TAB     2
#define CMT_STRING      3
#define CMT_FLOAT_CONST 4
#define CMT_INT_CONST   5 // ARM has constraints on literals
#define CMT_RELOC_U64   6
#define CMT_STATIC_DATA                                                        \
  7 // integer is the offset(in the statics data) str/str_len is the data
#define CMT_SHORT_ADDR 8
#define CMF_STATIC      0x80 // Placeholder for the HolyC function-local statics base
#define CMF_SWITCH_RANGES 0x200 // jmp_tab owns a CSwitchRangeTable
#define CMF_STR_STOLEN  0x400 // CMT_STRING ownership transferred to JIT code; keep str intact for deduped refs
#define CMF_DEFINED    1 // Used with Labels to tell if already defined
#define CMF_JMP_TABLE_TAINTED                                                  \
  2 // Used with jump tables to tell if we tained the floating point registers
  int32_t type, flags;
  // These are used for jump tables
  int64_t lo, hi;
  char *str;
  void *addr;
  union {
    struct CCodeMisc *dft_lab;
    int64_t str_len;
  };
  void **patch_addr;
  union {
#if AIWN_ARCH_WASM
    uint64_t *jmp_tab;
#else
    struct CCodeMisc **jmp_tab;
#endif
    double flt;
    int64_t integer;
  };
  int32_t aot_before_hint; // See __HC_SetAOTRelocBeforeRIP
  int32_t use_cnt;
  int32_t code_off; // Used for riscv_backend.c for choosing big/small jumps
  // The bit is set if the floating point register is alive at this inst
  int64_t freg_alive_bmp;
  CCodeMiscRef *refs;
} CCodeMisc;
typedef struct CCmpCtrl {
  CLexer *lex;
//
// See PrsSwitch,this will make break statements turn into IC_SUB_RET
//
#define CCF_IN_SUBSWITCH_START_BLOCK 0x1
/* Must not collide with HolyC Src/KernelA.HH CCF_PMT (0x002). */
#define CCF_STRINGS_ON_HEAP          0x40000000000LL
#define CCF_AOT_COMPILE              0x4
#define CCF_ICMOV_NO_USE_RAX         0x8
  int64_t flags;
  CHashFun *cur_fun;
  CCodeCtrl *code_ctrl;
  int64_t backend_user_data0;
  int64_t backend_user_data1;
  int64_t backend_user_data2;
  int64_t backend_user_data3;
  int64_t backend_user_data4;
  int64_t backend_user_data5;
  int64_t backend_user_data6;
  int64_t backend_user_data7;
  int64_t backend_user_data8;
  int64_t backend_user_data9;
  int64_t backend_user_data10;
  int64_t backend_user_data11;
  int64_t prolog_stk_sz;
  int64_t used_iregs_bmp;
  int64_t used_fregs_bmp;
  int found_used_iregs;
  int found_used_fregs;
  // Used for returns
  CCodeMisc *epilog_label, *statics_label;
  // In SysV,the fregs are not saved,so i will make a mini function to save them
  CCodeMisc *fregs_save_label, *fregs_restore_label;
  struct CHeapCtrl *hc, *final_hc;
  int64_t is_lock_expr; // lock EXPRESSION;
  // private for AARCH64 for use with IC_LOCK
  // I will use the ldxsr/stxr instructions in a loop
  int64_t aarch64_atomic_loop_start;
  CIRNode *cur_rpn;
  // TempleOS "last expression leaves its value in RAX" rule.  The
  // function-body parser records its last top-level expression here; PrsDecl
  // adds an implicit IC_RET for it when the body has no explicit return.
  CIRNode *fun_last_exp;
  int stmt_lvl, has_return;
} CCmpCtrl;
#define PRSF_CLASS    1
#define PRSF_UNION    2
#define PRSF_FUN_ARGS 4
#define PRSF_EXTERN   8
#define PRSF__EXTERN  0x10
#define PRSF_IMPORT   0x20
#define PRSF__IMPORT  0x40
#define PRSF_STATIC   0x80
#define PRSF__INTERN  0x100
enum {
  IC_GOTO,
  IC_SQR,
  IC_GOTO_IF,
  IC_TO_I64,
  IC_TO_F64,
  IC_LABEL,
  IC_STATIC, // Just a pointer,integer is the pointer
  IC_LOCAL,
  IC_GLOBAL,
  IC_NOP,
  IC_PAREN,
  IC_NEG,
  IC_POS,
  IC_NAME,
  IC_STR, //->code_misc
  IC_CHR,
  IC_POW,
  IC_ADD,
  IC_EQ,
  IC_SUB,
  IC_DIV,
  IC_MUL,
  IC_DEREF,
  IC_AND,
  IC_ADDR_OF,
  IC_XOR,
  IC_MOD,
  IC_OR,
  IC_LT,
  IC_GT,
  IC_LNOT,
  IC_BNOT,
  IC_POST_INC, //->integer is amount
  IC_POST_DEC, //->integer is amount
  IC_PRE_INC,  //->integer is amount
  IC_PRE_DEC,  //->integer is amount
  IC_AND_AND,
  IC_OR_OR,
  IC_XOR_XOR,
  IC_EQ_EQ,
  IC_NE,
  IC_LE,
  IC_GE,
  IC_LSH,
  IC_RSH,
  IC_ADD_EQ,
  IC_SUB_EQ,
  IC_MUL_EQ,
  IC_DIV_EQ,
  IC_LSH_EQ,
  IC_RSH_EQ,
  IC_AND_EQ,
  IC_OR_EQ,
  IC_XOR_EQ,
  IC_ARROW,
  IC_DOT,
  IC_MOD_EQ,
  IC_I64,
  IC_F64,
  IC_ARRAY_ACC,
  IC_RET,
  IC_CALL,
  IC_COMMA,
  IC_UNBOUNDED_SWITCH, //->length is body count
  IC_BOUNDED_SWITCH,   //->length is body count
  IC_SUB_RET,
  IC_SUB_PROLOG,
  IC_SUB_CALL, //->code_misc is the label to IC_SUB_PROLOG
  IC_TYPECAST, //->ir_dim/ir_fun point to the extra silly sauce type info
  //
  // Thes are used by Opt-pass
  //
  IC_BASE_PTR,
  IC_IREG,
  IC_FREG,
  IC_LOAD,
  IC_STORE,
  //
  // These are used by the HolyC side
  //
  __IC_VARGS, // This will create vargs for  __IC_CALL
  __IC_ARG,   // This will write an argument into a destination
  __IC_SET_FRAME_SIZE,
  IC_RELOC,
  __IC_CALL,         // Doesnt do CHashFun specific checks,good for HolyC side
  __IC_STATICS_SIZE, // Used from the HolyC part to allocate a chunk of static
                     // stuff
  __IC_STATIC_REF,   // Offset from static area,see __IC_STATICS_SIZE
  __IC_SET_STATIC_DATA, // CMT_STATIC_DATA will have the silly sauce
  IC_SHORT_ADDR,        // Like a IC_RELOC,but the jump is an AARCH64 short jump
                        // These are "optional"
  IC_BT,
  IC_BTC,
  IC_BTS,
  IC_BTR,
  IC_LBTC,
  IC_LBTS,
  IC_LBTR,
  IC_MAX_I64,
  IC_MIN_I64,
  IC_MAX_U64,
  IC_MIN_U64,
  IC_MAX_F64,
  IC_MIN_F64,
  IC_SIGN_I64,
  IC_SQR_I64,
  IC_SQR_U64,
  IC_ABS,
  IC_SIN,
  IC_COS,
  IC_TAN,
  IC_ATAN,
  IC_RAW_BYTES,
  IC_GET_VARGS_PTR, // Doing this sets the function as a VARGS function
  IC_LOCK, // Lock means "lock EXPRESSION;",it operates on expressions as a
           // whole
  IC_FS,
  IC_GS,
  IC_TO_BOOL,
  IC_SQRT,
  IC_SCOPE_END,
  IC_SELECT,
  /* Hardware intrinsic _intern opcodes (shared numeric contract with Src/KernelA.HH). */
  IC_PREFETCH = 0xDD,
  IC_CLMUL = 0xDE,
  IC_CLMUL_HI = 0xDF,
  IC_CUSE = 0xE0,
  IC_BYTE_XLAT = 0xE1,
  IC_BYTE_SCAN_LUT = 0xE2,
  IC_GF2P8AFFINE = 0xE3,
  IC_BLIT_KEY8 = 0xE4,
  IC_CNT = 0xE4, // MUST BE THE LAST ITEM
};
typedef struct CICArg {
  // Feel free to define more in backend
#define MD_NULL      -1
#define MD_REG       1 // raw_type==RT_F64 for flt register
#define MD_FRAME     2 // ditto
#define MD_PTR       3 // ditto
#define MD_INDIR_REG 4 // ditto
#define MD_I64       5
#define MD_F64       6
#define MD_STATIC    7 // off points to start of function's code
//
// Here's the deal. Arm let's you shift like this (ldr dst,[a,b,lsl 3])
//
// integer is the shift amt
//
#define __MD_ARM_SHIFT 8
//
// X86_64 SIB
//
#define __MD_X86_64_SIB 9
// Like X86_64 but uses LEA
#define __MD_X86_64_LEA_SIB 10
#define MD_CODE_MISC_PTR    11
#define __MD_ARM_SHIFT_ADD  12 // Like lea
#define __MD_ARM_SHIFT_SUB  13 // Like lea
  int32_t mode;
  int32_t raw_type;
  int8_t reg, reg2, fallback_reg;
  // True on enter of things that want to set the flags
  // True/False if the result of the thing set the flags or not
  char want_use_flags; // This is reset by __OptPassFinal
  char set_flags;
  // keep the value in a temp location,good for removing reundant stores
  char keep_in_tmp;
  char keep_in_reg0; // RAX on X86_64
  union {
    CCodeMisc *code_misc;
    int64_t integer;
    int64_t off;
    double flt;
  };
  int8_t __SIB_scale, pop_n_tmp_regs;
  char is_tmp;
  CIRNode *__sib_base_rpn, *__sib_idx_rpn;
} CICArg;
enum {
  ICF_SPILLED = 1, // See PushSpilledTmp in XXX_backend.c
  ICF_DEAD_CODE = 2,
  ICF_TMP_NO_UNDO = 4,
  ICF_PRECOMPUTED =
      8,        // Doesnt re-compile a node,useful for putting in "dummy" values
  ICF_SIB = 16, // Has 2 registers (base and idnex)
  ICF_INDIR_REG = 32,    // Has 1 registers (idnex)
  ICF_STUFF_IN_REG = 64, // Will stuff the result into a register(.stuff_in_reg)
                         // once result is computed
  ICF_LOCK_EXPR = 128,   // Used with lock {}
  ICF_IS_BOOL = 256,
  ICF_NO_JUMP = 512, // Used for eliminating jumps to next instruction
  ICF_SPILLS_TMP_REGS = 1024,
  ICF_DOESNT_SPILL_TMP_REGS = 2048,
  ICF_PUSH_CMP = 0x40000, // Src/KernelA.HH: next ungrouped equality consumes this RHS.
  ICF_SCOPE_BEGIN = 0x00400000, // Begin nested expression control-flow scope (?: / ({...}))
  ICF_SCOPE_END   = 0x00800000, // End scope (also marked on IC_SCOPE_END)
  ICF_SCOPE_YIELD = 0x01000000, // Store top-of-stack expression value into scope phi
  ICF_SCOPE_LOAD  = 0x02000000, // Push current scope phi value (Elvis ?: single-eval)
  ICF_SCOPE_DROP  = 0x04000000, // Reset operand stack to scope base_sp
  ICF_SCOPE_STMT  = 0x10000000, // Statement expression ({...}) scope marker
  ICF_SCOPE_MASK  = ICF_SCOPE_BEGIN | ICF_SCOPE_END | ICF_SCOPE_YIELD |
                    ICF_SCOPE_LOAD | ICF_SCOPE_DROP | ICF_SCOPE_STMT,
};
// The IR node type is CIRNode (see cir.h).  Extra type-analysis pointers that
// used to live as separate CIRNode fields are kept in the node's misc2/3/4
// slots (the C frontend never used those slots); access them through the
// helpers below so the Rust backend can keep the compact CIRNode layout.

#define CIR_HEAD_NODE(cc) CIR_AT((cc)->ir, (cc)->ir_head_idx)
static inline CIRNode *CIR_Next(CCodeCtrl *cc, CIRNode *n) {
  return CIR_AT(cc->ir, n->next);
}
static inline CIRNode *CIR_Prev(CCodeCtrl *cc, CIRNode *n) {
  return CIR_AT(cc->ir, n->prev);
}
static inline CIRNode *CIR_First(CCodeCtrl *cc) {
  return CIR_AT(cc->ir, CIR_HEAD_NODE(cc)->next);
}
static inline CIRNode *CirNew(CCodeCtrl *cc) {
  return CIR_New(cc);
}
static inline CIRNode *CirNewTail(CCodeCtrl *cc) {
  return CIR_NewTail(cc);
}
static inline int32_t CirIdxCached(CCodeCtrl *cc, CIRNode *n) {
  if (!n)
    return CIR_NONE;
  // The node carries its own index: no hash probe, no linear scan on the hot
  // path.  Validate against the code context in case the node came from a
  // different (freed) context.  A failed check can only mean CIR_NONE.
  int32_t v = n->idx;
  if (v > 0 && v <= cc->ir->n && CIR_AT(cc->ir, v) == n)
    return v;
  return CIR_NONE;
}

static inline void CirMoveAfter(CCodeCtrl *cc, int32_t ni, int32_t after) {
  CIRArray *a = cc->ir;
  int32_t hp = CIR_AT(a, 0)->prev;
  int32_t p = CIR_AT(a, ni)->prev, nx = CIR_AT(a, ni)->next;
  // Unlink from the current position first: the insertion below assumes the
  // node is detached and does not repair its old neighbours.
  CIR_AT(a, p)->next = nx;
  CIR_AT(a, nx)->prev = p;
  int32_t an = CIR_AT(a, after)->next;
  CIR_AT(a, ni)->prev = after;
  CIR_AT(a, ni)->next = an;
  CIR_AT(a, after)->next = ni;
  CIR_AT(a, an)->prev = ni;
  if (hp == ni)
    CIR_AT(a, 0)->prev = p;
  if (after == hp)
    CIR_AT(a, 0)->prev = ni;
}
// Physical-chain surgery only (no order[] update).
static inline void CirPhysMoveAfter(CCodeCtrl *cc, CIRNode *n, CIRNode *to) {
  if (!n || !to)
    return;
  int32_t ni = CirIdxCached(cc, n), ti = CirIdxCached(cc, to);
  if (ni <= 0 || ti < 0 || ni == ti)
    return;
  if (CIR_AT(cc->ir, ni)->prev == ti)
    return;
  CirMoveAfter(cc, ni, ti);
}
static inline void CirInsAfter(CCodeCtrl *cc, CIRNode *n, CIRNode *to) {
  if (!n || !to)
    return;
  CirPhysMoveAfter(cc, n, to);
  // Physically after `to` == executes before `to`.
  CIR_OrderInsert(cc, to->order_pos, n);
}
static inline void CirInsBefore(CCodeCtrl *cc, CIRNode *n, CIRNode *before) {
  if (!n || !before)
    return;
  int32_t bi = CirIdxCached(cc, before);
  if (bi < 0)
    return;
  CirPhysMoveAfter(cc, n, CIR_AT(cc->ir, CIR_AT(cc->ir, bi)->prev));
  // Physically before `before` == executes after `before`.
  CIR_OrderInsert(cc, before->order_pos + 1, n);
}
static inline void CirInsTail(CCodeCtrl *cc, CIRNode *n) {
  if (!n)
    return;
  int32_t ni = CirIdxCached(cc, n);
  if (ni <= 0)
    return;
  // Normal nodes were front-inserted by CIR_New; only the deferred CALL/RET
  // nodes (allocated with CIR_NewTail) still need the physical move.
  if (CIR_AT(cc->ir, ni)->prev != CIR_HEAD)
    CirMoveAfter(cc, ni, CIR_HEAD);
  CIR_Emit(cc, n);
}
static inline void CirRem(CCodeCtrl *cc, CIRNode *n) {
  CIR_Remove(cc, CirIdxCached(cc, n));
}
// Type-analysis pointers that the compact CIRNode union cannot hold alongside
// an integer/flt payload.  The C frontend never uses misc2/3/4 itself.
static inline CHashClass *CIR_Class(CIRNode *n) {
  return (CHashClass *)n->misc2;
}
static inline void CIR_SetClass(CIRNode *n, CHashClass *c) {
  n->misc2 = (void *)c;
}
// Borrowed IR carries both HolyC-layout and C-layout CHashClass pointers:
// HolyC emits the former, C's opt passes attach the latter (via HashFind) to
// synthesized nodes.  HcClassIsHoly() discriminates by raw_type placement;
// C's aligned struct reads the wrong bytes for raw_type/ptr_star_cnt on the
// HolyC classes, and the pointer-star stride differs too (143 B in HolyC vs
// sizeof(CHashClass) in C).
#include "hc_ir_mirror.h"
// Borrowed HolyC IR can carry C-layout classes too: the C opt passes attach
// classes from C's own hash table (HashFind("I64i"/"U8i"/...)) to synthesized
// nodes, while nodes emitted by HolyC carry HolyC's packed CHashClass.
// Discriminate by where a plausible raw_type lives: HolyC packs it at byte
// 93, C aligns it at 56.  Reading the wrong layout produced bogus element
// widths (e.g. 0xd700000000000000 for a U8* subtraction in DefineLstLoad and
// 100/64 instead of 10/8 for the internal-type tables in CMiscInit).
static inline int HcClassIsHoly(CCodeCtrl *cc, CHashClass *c) {
  if (!c || !CIR_IsBorrowed(cc->ir))
    return 0;
  int64_t hraw = ((HcCHashClass *)c)->raw_type;
  int64_t craw = c->raw_type;
  int hok = RT_I0 <= hraw && hraw <= RT_FUNC;
  int cok = RT_I0 <= craw && craw <= RT_FUNC;
  return hok && !cok;
}
static inline int64_t CIR_ClassRaw(CCodeCtrl *cc, CIRNode *n) {
  CHashClass *c = CIR_Class(n);
  if (!c)
    return RT_UNDEF;
  if (HcClassIsHoly(cc, c))
    return ((HcCHashClass *)c)->raw_type;
  return c->raw_type;
}
static inline int64_t CIR_ClassStars(CCodeCtrl *cc, CIRNode *n) {
  CHashClass *c = CIR_Class(n);
  if (!c)
    return 0;
  if (HcClassIsHoly(cc, c))
    return ((HcCHashClass *)c)->ptr_stars_cnt;
  return c->ptr_star_cnt;
}
static inline CHashFun *CIR_Fun(CIRNode *n) {
  return (CHashFun *)n->misc3;
}
static inline void CIR_SetFun(CIRNode *n, CHashFun *f) {
  n->misc3 = (void *)f;
}
static inline CArrayDim *CIR_Dim(CIRNode *n) {
  return (CArrayDim *)n->misc4;
}
static inline void CIR_SetDim(CIRNode *n, CArrayDim *d) {
  n->misc4 = (void *)d;
}
// index<->pointer helpers for the structural links
// Copy only the payload of a designated initializer, preserving the structural
// links that CIR_New() already wired up.
static inline void CirSet(CIRNode *n, CIRNode v) {
  n->op = v.op;
  n->length = v.length;
  n->raw = v.raw;
  n->flags = v.flags;
  n->line = v.line;
  __builtin_memcpy(&n->integer, &v.integer, 8);
  n->misc2 = v.misc2;
  n->misc3 = v.misc3;
  n->misc4 = v.misc4;
}
static inline CHashFun **CIR_FunAddr(CIRNode *n) {
  return (CHashFun **)&n->misc3;
}

extern char *Compile(struct CCmpCtrl *cctrl, int64_t *sz, char **dbg_info,
                     struct CHeapCtrl *);
void ICFree(CCodeCtrl *cc, CIRNode *ic);
CHashClass *PrsClassNew(void);
char *PrsArray(CCmpCtrl *ccmp, CHashClass *base, CArrayDim *dim,
               char *write_to);
int64_t PrsFunArgs(CCmpCtrl *ccmp, CHashFun *fun);
int64_t PrsArrayDim(CCmpCtrl *ccmp, CArrayDim *to);
double PrsF64(CCmpCtrl *ccmp);
int64_t PrsI64(CCmpCtrl *ccmp);
int64_t _PrsStmt(CCmpCtrl *ccmp);
int64_t ParseWarn(CCmpCtrl *ctrl, char *fmt, ...);
int64_t ParseExpr(CCmpCtrl *ccmp, int64_t flags);
int64_t AssignRawTypeToNode(CCmpCtrl *ccmp, CIRNode *rpn);
void SysSymImportsResolve(char *sym, int64_t flags);
CIRNode *ParserDumpIR(CCodeCtrl *cc, CIRNode *rpn, int64_t indent);
CIRNode *ICArgN(CCodeCtrl *cc, CIRNode *rpn, int64_t n);
CIRNode *ICFwd(CCodeCtrl *cc, CIRNode *rpn);
CCmpCtrl *CmpCtrlNew(CLexer *lex);
CMemberLst *MemberFind(char *needle, CHashClass *cls);
CHashClass *PrsClass(CCmpCtrl *cctrl, int64_t flags);
int64_t PrsDecl(CCmpCtrl *ccmp, CHashClass *base, CHashClass *add_to,
                int64_t *is_func_decl, int64_t flags, char *import_name);
int64_t PrsTry(CCmpCtrl *cctrl);
int64_t ParseErr(CCmpCtrl *ctrl, char *fmt, ...);
int64_t PrsReturn(CCmpCtrl *ccmp);
int64_t PrsGoto(CCmpCtrl *ccmp);
int64_t PrsLabel(CCmpCtrl *ccmp);
int64_t PrsScope(CCmpCtrl *ccmp);
int64_t PrsSwitch(CCmpCtrl *cctrl);
int64_t PrsFor(CCmpCtrl *ccmp);
int64_t PrsWhile(CCmpCtrl *ccmp);
int64_t PrsDo(CCmpCtrl *ccmp);
int64_t PrsIf(CCmpCtrl *ccmp);
int64_t PrsStmt(CCmpCtrl *ccmp);
int64_t PrsKw(CCmpCtrl *ccmp, int64_t kwt);
CCodeMisc *CodeMiscNew(CCmpCtrl *ccmp, int64_t type);
CHashClass *PrsType(CCmpCtrl *ccmp, CHashClass *base, char **name,
                    CHashFun **fun, CArrayDim *dim);

void TaskInit(struct CTask *task, void *addr, int64_t stk_sz);
struct CHeapCtrl *HeapCtrlInit(struct CHeapCtrl *ct, struct CTask *task,
                               int64_t is_code_heap);
void TaskExit(void);

extern _Thread_local struct CTask *HolyFs;
extern _Thread_local struct CTask *Fs;

void AiwnPrepareCIRForCompile(CCmpCtrl *cctrl);
char *OptPassFinal(CCmpCtrl *cctrl, int64_t *res_sz, char **dbg_info,
                   struct CHeapCtrl *heap);

void LexerDump(CLexer *lex);
CLexer *LexerNew(char *filename, char *text);
void LexerDel(CLexer *lex);
int64_t Lex(CLexer *lex);
int64_t LexAdvChr(CLexer *lex);
char *LexSrcLink(CLexer *lex, void *task);

uint64_t ToUpper(uint64_t ch);
char *WhichFun(char *fptr);

//
// These are used by optpass
//
#if defined(__x86_64__)
enum {
  RAX = 0,
  RCX = 1,
  RDX = 2,
  RBX = 3,
  RSP = 4,
  RBP = 5,
  RSI = 6,
  RDI = 7,
  R8 = 8,
  R9 = 9,
  R10 = 10,
  R11 = 11,
  R12 = 12,
  R13 = 13,
  R14 = 14,
  R15 = 15,
  RIP = 16
};
#  define AIWNIOS_IREG_START 10
#  define AIWNIOS_IREG_CNT                                                     \
    (15 - AIWNIOS_IREG_START + 1 - 1 +                                         \
     2) //-1 for R13 as it is wierd,+2 for RSI/RDI
#  define AIWNIOS_REG_FP         RBP
#  define AIWNIOS_REG_SP         RSP
#  define AIWNIOS_TMP_IREG_POOP  R8
#  define AIWNIOS_TMP_IREG_POOP2 RCX
#  define AIWNIOS_TMP_IREG_START 0
#  define AIWNIOS_TMP_IREG_CNT   2
#  define AIWNIOS_FREG_START     6
#  define AIWNIOS_TMP_FREG_START 3
#  define AIWNIOS_TMP_FREG_CNT   (5 - 3 + 1)
#  define AIWNIOS_FREG_CNT       (15 - 6 + 1)
#elif (defined(__OpenBSD__) || defined(__NetBSD__) || defined(__linux__) ||    \
       defined(__FreeBSD__)) &&                                                \
    (defined(_M_ARM64) || defined(__aarch64__))
#  define AIWNIOS_IREG_START     19
#  define AIWNIOS_IREG_CNT       (27 - 19 + 1)
#  define AIWNIOS_REG_FP         ARM_REG_FP
#  define AIWNIOS_REG_SP         ARM_REG_SP
#  define AIWNIOS_TMP_IREG_POOP  18 // Platform register,I use it as a poo poo
#  define AIWNIOS_TMP_IREG_POOP2 17 // I use it as a second poo poo ALWAYS
#  define AIWNIOS_TMP_IREG_START 8
#  define AIWNIOS_TMP_IREG_CNT   (16 - 8 + 1)
#  define AIWNIOS_FREG_START     8
#  define AIWNIOS_FREG_CNT       (15 - 8 + 1)
#  define AIWNIOS_TMP_FREG_START 16
#  define AIWNIOS_TMP_FREG_CNT   (31 - 16 + 1)
#elif defined(__APPLE__) && (defined(_M_ARM64) || defined(__aarch64__))
#  define AIWNIOS_IREG_START     19
#  define AIWNIOS_IREG_CNT       (27 - 19 + 1)
#  define AIWNIOS_REG_FP         ARM_REG_FP
#  define AIWNIOS_REG_SP         ARM_REG_SP
#  define AIWNIOS_TMP_IREG_POOP  16
#  define AIWNIOS_TMP_IREG_POOP2 17 // I use it as a second poo poo ALWAYS
#  define AIWNIOS_TMP_IREG_START 8
#  define AIWNIOS_TMP_IREG_CNT   (15 - 8 + 1)
#  define AIWNIOS_FREG_START     8
#  define AIWNIOS_FREG_CNT       (15 - 8 + 1)
#  define AIWNIOS_TMP_FREG_START 16
#  define AIWNIOS_TMP_FREG_CNT   (31 - 16 + 1)
#endif
#if defined(__riscv__) || defined(__riscv)
#  define AIWNIOS_IREG_START   0
#  define AIWNIOS_FREG_START   0
#  define AIWNIOS_TMP_IREG_CNT 3
#  define AIWNIOS_TMP_FREG_CNT 3
#  define AIWNIOS_IREG_CNT     (27 - 18 + 1 + 1)
#  define AIWNIOS_FREG_CNT     (27 - 18 + 1 + 2)
#endif

int64_t X86PushReg(char *to, int64_t reg);
int64_t X86MovRegReg(char *to, int64_t a, int64_t b);
int64_t X86AndImm(char *to, int64_t a, int64_t b);
int64_t X86SubImm32(char *to, int64_t a, int64_t b);
int64_t X86MovImm(char *to, int64_t a, int64_t off);
int64_t X86LeaSIB(char *to, int64_t a, int64_t s, int64_t i, int64_t b,
                  int64_t off);
int64_t X86CallReg(char *to, int64_t reg);
int64_t X86AddImm32(char *to, int64_t a, int64_t b);
int64_t X86PopReg(char *to, int64_t reg);
int64_t X86Ret(char *to, int64_t ul);
int64_t X86Leave(char *to, int64_t ul);
int64_t X86JmpReg(char *to, int64_t r);

CCodeCtrl *CodeCtrlPush(CCmpCtrl *ccmp);
CCodeCtrl *CodeCtrlPop(CCmpCtrl *ccmp);
void CodeCtrlDel(CCodeCtrl *ctrl);

// ---- Inline-asm relocations carried on an IC_RAW_BYTES node ----------------
// Serialized as a flat POD array on the IR node's `misc4` field and patched
// once the raw code blob is placed in the code heap.  Layout is shared with
// the HolyC assembler writer, so field sizes and offsets are ABI-fixed.
#define AIWN_ASM_RELOC_NAME_MAX 64
typedef struct CAsmReloc {
  uint32_t off;  // byte offset of the patch site inside the blob
  uint8_t width; // 1, 2, 4 or 8
  uint8_t kind;  // 0=ABS, 1=REL, 2=EXPORT, 3=FRAME, 4=LOCAL
  uint8_t flags; // bit0=HTF_EXPORT, bit1=LOCAL reloc is relative
  uint8_t pad;
  int64_t
      addend; // resolved value; for LOCAL/EXPORT: blob-relative label offset
  char name[AIWN_ASM_RELOC_NAME_MAX]; // NUL-padded symbol/label name
} CAsmReloc;

typedef struct CAsmRelocArray {
  int32_t n;
  CAsmReloc v[];
} CAsmRelocArray;

// PrsAsmBlk registers the flat reloc array for a blob (keyed by its data
// pointer); __HC_ICAdd_RawBytesEx picks it up later from AiwniosCompile.
void __HC_AsmRelocRegister(char *bytes, CAsmReloc *relocs, int64_t nreloc);
void __HC_ICSetLock(CIRNode *l);


CCodeMisc *__HC_CodeMiscJmpTableNew(CCmpCtrl *ccmp, CCodeMisc *labels,
                                    void **table_address, int64_t hi);
CCodeMisc *__HC_CodeMiscStrNew(CCmpCtrl *ccmp, char *str, int64_t sz);
CCodeMisc *__HC_CodeMiscLabelNew(CCmpCtrl *ccmp, void **);
CCmpCtrl *__HC_CmpCtrlNew(void);
CCodeCtrl *__HC_CodeCtrlPush(CCmpCtrl *ccmp);
CCodeCtrl *__HC_CodeCtrlPop(CCmpCtrl *ccmp);
char *__HC_Compile(CCmpCtrl *ccmp, int64_t *sz, char **dbg_info,
                   struct CHeapCtrl *heap);
int64_t IsCmdLineMode(void);
int64_t IsCmdLineMode2(void);
CCodeMisc *AddRelocMisc(CCmpCtrl *cctrl, char *name);
void __HC_ICSetLine(CIRNode *r, int64_t ln);
char *Load(char *fbuf, int64_t size);

void ImportSymbolsToHolyC(void (*cb)(char *name, void *addr));
void ImportSymbolsToHolyCDirect(void *hc_ht, void *adam_data_heap);
CCmpCtrl *CmpCtrlDel(CCmpCtrl *d);

void __HC_SetAOTRelocBeforeRIP(CIRNode *r, int64_t off);
int64_t __HC_CodeMiscIsUsed(CCodeMisc *cm);
extern CCodeMiscRef *CodeMiscAddRef(CCodeMisc *misc, int32_t *addr);
extern void __HC_CodeMiscInterateThroughRefs(
    CCodeMisc *cm, void (*fptr)(void *addr, void *user_data), void *user_data);

extern void *GenFFIBinding(CHeapCtrl *heap, void *fptr, int64_t arity);
extern void *GenFFIBindingNaked(CHeapCtrl *heap, void *fptr, int64_t arity);
extern void PrsBindCSymbolNaked(char *name, void *ptr, int64_t arity);
extern void PrsBindCSymbol(char *name, void *ptr, int64_t arity);
void __HC_CmpCtrl_SetAOT(CCmpCtrl *cc);
void __HC_CmpCtrl_ClearAOT(CCmpCtrl *cc);


extern int64_t DolDocDumpIR(CCodeCtrl *cc, char *to, int64_t, CIRNode *);
