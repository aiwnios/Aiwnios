// Private data shared by the lowering and code-generation passes.

// ---------------------------------------------------------------------------
// Constants (mirrors ir_constants.rs, generated from the same C headers)
// ---------------------------------------------------------------------------
#define AIWN_PINNED_R15  (-1001)
#define AIWN_REGVAR_BASE (-2000)

// AIWN: host ABI is selected at COMPILE TIME, never at runtime.  MIR's x86-64
// generator already uses _WIN32 for RCX/RDX/R8/R9 + XMM0-3 + shadow space;
// these constants describe the same split for the backend's F64 lowering.
#if AIWN_ARCH_WASM
#  define AIWN_WIN64 0 // aiwn_arch.h supplies the linear-memory argument limits
#elif defined(_WIN32) || defined(_WIN64)
#  define AIWN_WIN64            1
#  define AIWN_MAX_INT_REG_ARGS 4
#  define AIWN_MAX_FP_REG_ARGS  4
#else
#  define AIWN_WIN64            0
#  define AIWN_MAX_INT_REG_ARGS 6
#  define AIWN_MAX_FP_REG_ARGS  8
#endif

#define AIWN_ASM_RELOC_ABS      0
#define AIWN_ASM_RELOC_REL      1
#define AIWN_ASM_RELOC_EXPORT   2
#define AIWN_ASM_RELOC_FRAME    3
#define AIWN_ASM_RELOC_LOCAL    4
#define AIWN_ASM_RELOC_F_EXPORT 1
#define AIWN_ASM_RELOC_F_REL    2

#define AIWN_IET_REL_I32   8
#define AIWN_IET_ASM_IMM32 13
#define AIWN_IET_ASM_IMM64 14

// AIWN: every code patch is made through the RW alias of the Aiwnios code
// heap.  Instruction-cache maintenance (where the target needs it) must name
// the EXEC alias: OpenBSD/NetBSD map the same pages twice under W^X.
static void aiwn_flush_code(void *rw_site, size_t len) {
  void *exec = aiwn_publish_code_ptr(rw_site);
  AIWN_CLEAR_CACHE((char *)exec, (char *)exec + len);
}

typedef enum { VK_RVALUE, VK_LVALUE, VK_REG, VK_PINNED } ValKind;
typedef struct {
  ValKind kind;
  MIR_reg_t bits, addr, var, shadow;
  int pin_idx;
  int raw;
  uint32_t origin;
  MIR_reg_t chain_hi;
  int chain_hi_raw;
  MIR_reg_t chain_bool;
  int64_t known_addr; // absolute call target from the symbol table, 0 if unknown
  int vargs_n;    // AIWN: for a __IC_VARGS result, the extras count (-1 else)
  /* AIWN: 1-based index of a forwarded F64-parameter frame slot, or 0.  The
     slot is materialized on demand when its address escapes, so the incoming
     XMM register can be consumed directly. */
  int fparam;
} Val;

typedef struct {
  MIR_reg_t *v;
  int64_t *ids;
  int cap, n;
} RegMap;

/* AIWN: DK_SHORT is a placeholder data item whose blob-ref disp32 is a short
   reference (patched by FillInShortCalls with a *relative* displacement), not
   a blob-internal absolute address like the other kinds. */
typedef enum { DK_BYTES, DK_RELOC, DK_JMPTAB, DK_SHORT } DataKind;
typedef struct {
  DataKind kind;
  unsigned char *bytes;
  size_t len, cap, align, off;
  CCodeMisc *misc;
} DataItem;

/* AIWN: Rust-owned copy of one CAsmReloc (the flat array the HolyC assembler
   publishes on IC_RAW_BYTES). */
typedef struct {
  uint32_t off;
  uint8_t width, kind, flags;
  int64_t addend;
  char name[AIWN_ASM_RELOC_NAME_MAX];
} AsmReloc;

typedef struct {
  MIR_context_t ctx;
  MIR_module_t mod;
  MIR_item_t func;
  MIR_func_t mf;
  /* AIWN: stable enclosing-function name of an AOT statement compile, supplied
     by CL_AotSetFunName.  Empty for non-function AOT compiles (global inits,
     asm blocks) and for JIT compiles. */
  const char *aot_fun_name;
  const CLIrArray *ir;
  int n, is_aot, strings_on_heap, line, nregs;
  DataItem *data;
  int ndata, datacap;
  size_t data_total;
  /* AIWN: blob-data references (see data_addr).  Each call site gets a token;
     after generation the token maps to (item, extra) for the disp32 fixup. */
  struct {
    int idx;
    int64_t extra;
  } *blob_refs;
  int nblob_refs, blob_ref_cap;
  size_t statics_idx;
  struct {
    CCodeMisc *m;
    char *name;
    void *addr;
    MIR_item_t item;
  } *imports;
  int nimports, importcap;
  struct {
    uint64_t addr;
    char *name;
  } *call_targets;
  int ncall_targets, callcap;
  struct {
    CCodeMisc *m;
    char *name;
  } *shorts;
  int nshorts, shortcap;
  struct {
    CCodeMisc *m;
    MIR_label_t label;
    int last;
  } *labels;
  int nlabels, labelcap;
  /* AIWN: open-addressing index over labels[] for functions with many labels.
     Slots hold index+1 (0 means empty); built once in the label pre-scan. */
  int *label_map, label_map_cap;
  int *
      sub_ids; // IC_SUB_CALL continuation ordinals, precomputed in the pre-scan
  /* AIWN: computed-jump table for no-default `switch [x]` lives in a stack
     slot filled with MIR_LADDR values (resolved by MIR at generation). */
  MIR_reg_t jtab_slot;
  /* AIWN: inline-asm relocations of blob-wrapped asm blocks (JIT blob-relative
     relocs and every AOT block), applied once the blob has been placed. */
  struct {
    int data_idx;
    AsmReloc r;
  } *asm_relocs;
  int nasm_relocs, asm_reloc_cap;
  MIR_reg_t sub_ret;
  MIR_reg_t argv_reg;
  /* AIWN: an F64-returning function returns the double in XMM0 (SysV) and
     also writes the i64 bit pattern to RAX (TempleOS last-expression rule). */
  int ret_f64;
  MIR_reg_t frame_alloc, frame_base;
  int frame_size, regvar_base;
  /* AIWN: F64 parameters arrive in XMM registers.  Until a slot's address
     escapes (or varargs needs the raw argument words), keep the value in the
     incoming register instead of spilling it to the HolyC frame.  Integer
     parameters still use their slots: the frontend relies on the slot store's
     declared width to truncate narrow (I8/I16/I32) arguments. */
  struct {
    int64_t off;
    MIR_reg_t reg;
    int live;
  } *fparams;
  int nfparams, fparamcap;
  struct {
    MIR_reg_t reg, shadow;
    int idx;
  } *pins;
  int npins, pincap;
  RegMap ireg, freg;
  /* AIWN: scratch buffers for IC_CALL / __IC_VARGS.  A node's values are
     consumed before the next node, so one buffer per kind serves every node
     in the function instead of malloc/free per call site. */
  Val *call_vals;
  int call_val_cap;
  MIR_reg_t *call_regs;
  int call_reg_cap;
  int *call_flags; /* AIWN: per-argument MIR_T_D flags for the next call */
  int call_flag_cap;
  MIR_op_t *ops;
  int opcap;
  unsigned char *base;
  void *exec;
  size_t code_len, total;
} Be;
