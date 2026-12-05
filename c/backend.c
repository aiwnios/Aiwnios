// AIWN MIR backend.  Faithful C port of cranelift_backend/src/lib.rs: same IR
#include "aiwn_code_ptr.h"

// snapshot, same value semantics, same reloc / AOT side-table contract.  MIR is
// the code generator; every compiler detail is reached through the CL_* bridge.
#include "cl_bridge.h"

#include "aiwn_hash.h"
#include "aiwn_lexparser.h"
#include "aiwn_mem.h"

#include "aiwn_arch.h"
#include "mir-gen.h"
#include "mir.h"
#if AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
#  define AIWN_WASM_EMIT 1
#else
#  define AIWN_WASM_EMIT 0
#endif
#if defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT
#  define AIWN_WASM_HCRT_C 1
#else
#  define AIWN_WASM_HCRT_C 0
#endif
#if AIWN_WASM_EMIT
#  include "aiwn_wasm.h"
extern uint8_t *MIR_wasm_pending(size_t *len);
void MIR_wasm_bundle_begin(MIR_context_t ctx, uint64_t base, unsigned flags);
int MIR_wasm_bundle_count(void);
uint8_t *MIR_wasm_bundle_finish(MIR_context_t ctx, uint64_t data_base,
                                const void *data, size_t data_len,
                                size_t *out_len, int *out_nfuncs);
#endif

#if AIWN_WASM_EMIT
/* The AOT writer serialises the module bytes into the image, but the backend
   only returns a table index for the function address, so publish the buffer
   separately (valid until the next compile). */
static uint8_t *aiwn_wasm_last_module;
static size_t aiwn_wasm_last_module_len;
uint8_t *AiwnWasmLastModuleBytes(void) { return aiwn_wasm_last_module; }
size_t AiwnWasmLastModuleLen(void) { return aiwn_wasm_last_module_len; }
#endif

// AIWN: CPUID is an x86-only instruction; aarch64 has no <cpuid.h> and the
// AVX/VEX-MOVQ selection below is unconditionally disabled there.
#if AIWN_ARCH_X86_64 && (defined(__GNUC__) || defined(__clang__))
#  include <cpuid.h>
#endif

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

// ---------------------------------------------------------------------------
// Options / environment (one-time reads, like the Rust OnceLock caches)
// ---------------------------------------------------------------------------
// AIWN: every knob is read at most once per process.  The 0.999 probability
// tells GCC/Clang to move the getenv initialization to the end of the function
// (a cold block), leaving the hot path as one cached load + predictable branch.
#if defined(__GNUC__) || defined(__clang__)
#  define AIWN_ENV_FIRST(init)                                                 \
    __builtin_expect_with_probability(!(init), 0, 0.999)
#else
#  define AIWN_ENV_FIRST(init) (!(init))
#endif
// AIWN: all knobs are gathered in one place, once per process.  Call sites
// read plain struct fields; no getenv() and no per-knob lazy state remains in
// the backend.  The 0.999 probability keeps the one-time initialization in a
// cold block so the hot path is a single cached load + predictable branch.
typedef struct AiwnEnv {
  int cl_debug, cl_dump, cl_dump_fail, verify, no_avx, flatdump, scdbg,
      blobdbg;
  const char *cl_dump_fn, *gendump;
} AiwnEnv;

static int aiwn_env_flag(const char *name, int zero_is_false) {
  const char *v = getenv(name);
  return v != NULL && (!zero_is_false || strcmp(v, "0"));
}

static AiwnEnv aiwn_env_snapshot(void) {
  static AiwnEnv env;
  static int inited;
  if (AIWN_ENV_FIRST(inited)) {
    env.cl_debug = aiwn_env_flag("AIWN_CL_DEBUG", 0);
    env.cl_dump = aiwn_env_flag("AIWN_CL_DUMP", 0);
    env.cl_dump_fn = getenv("AIWN_CL_DUMP_FN");
    env.cl_dump_fail = aiwn_env_flag("AIWN_CL_DUMP_FAIL", 0);
    env.verify = aiwn_env_flag("AIWN_VERIFY_CODE", 1);
    env.no_avx = aiwn_env_flag("AIWN_NO_AVX", 1);
    env.flatdump = aiwn_env_flag("AIWN_FLATDUMP", 0);
    env.scdbg = aiwn_env_flag("AIWN_SCDBG", 0);
    env.gendump = getenv("AIWN_GENDUMP");
    env.blobdbg = aiwn_env_flag("AIWN_BLOBDBG", 0);
    inited = 1;
  }
  return env;
}

#define AIWN_ENV_FLAG_FN(fn, field)                                            \
  static int fn(void) { return aiwn_env_snapshot().field; }
#define AIWN_ENV_STR_FN(fn, field)                                             \
  static const char *fn(void) { return aiwn_env_snapshot().field; }
AIWN_ENV_FLAG_FN(cl_debug, cl_debug)
AIWN_ENV_FLAG_FN(aiwn_env_cl_dump, cl_dump)
AIWN_ENV_STR_FN(aiwn_env_cl_dump_fn, cl_dump_fn)
AIWN_ENV_FLAG_FN(cl_dump_fail, cl_dump_fail)
AIWN_ENV_FLAG_FN(aiwn_env_verify, verify)
AIWN_ENV_FLAG_FN(aiwn_env_no_avx, no_avx)
AIWN_ENV_FLAG_FN(aiwn_env_flatdump, flatdump)
AIWN_ENV_FLAG_FN(aiwn_env_scdbg, scdbg)
AIWN_ENV_STR_FN(aiwn_env_gendump, gendump)
AIWN_ENV_FLAG_FN(aiwn_env_blobdbg, blobdbg)

// AIWN: AIWN_CL_DUMP_FN=<name> restricts AIWN_CL_DUMP to one function.
static int cl_dump_for(const char *fn) {
  if (!aiwn_env_cl_dump())
    return 0;
  const char *f = aiwn_env_cl_dump_fn();
  if (!f || !*f)
    return 1;
  return fn && !strcmp(f, fn);
}

// ---------------------------------------------------------------------------
// AOT enclosing-function identity
// ---------------------------------------------------------------------------
// AIWN: an AOT body is compiled one statement at a time into a fresh CCmpCtrl
// (`Src/AIWNIOS_CodeGen.HC:AiwniosCompile`), so CL_CurFuncName(acc) is empty
// even though the parser still knows the enclosing CHashFun in `cc->htc.fun`.
// The self-hosted compiler tags `acc` through this bridge before __HC_Compile.
// It is bound lazily from the first CL_Compile: Fs->hash_table is live by then,
// and that first compile happens well before the compiler sources (which
// declare the import) are parsed in BootAiwnios.  The name lives in the
// C-only `backend_user_data0` slot -- the HolyC CCmpCtrl class has a different
// layout, so no cross-file struct field is needed.
static int64_t aiwn_stk_set_aot_fun_name(int64_t *stk) {
  CCmpCtrl *cc = (CCmpCtrl *)(uintptr_t)stk[0];
  const char *name = (const char *)(uintptr_t)stk[1];
  if (!cc)
    return 0;
  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0 =
      (name && *name) ? (int64_t)(uintptr_t)strdup(name) : 0;
  return 0;
}
static void aiwn_bind_aot_name_bridge(void) {
  // AIWN: BootAiwnios binds its C symbols once after *each* bootstrap
  // statement, because `import` declarations create the HTT_FUN entry only
  // when they are parsed.  Binding once in CL_Compile would leave our import
  // pointing at DoNothing, so redo the idempotent bind/resolve here.
  PrsBindCSymbol("CL_AotSetFunName", (void *)aiwn_stk_set_aot_fun_name, 2);
}

static int32_t aiwn_verify_code;
static int32_t aiwn_opt_level[2] = {2, 1};

void CL_SetVerifyCode(int32_t on) {
  aiwn_verify_code = on != 0;
}
int32_t CL_GetVerifyCode(void) {
  return aiwn_verify_code || aiwn_env_verify();
}
void CL_SetOptLevel(int32_t which, int32_t level) {
  if (which >= 0 && which < 2 && level >= 0 && level <= 2)
    aiwn_opt_level[which] = level;
}
int32_t CL_GetOptLevel(int32_t which) {
  return (which >= 0 && which < 2) ? aiwn_opt_level[which] : -1;
}
int32_t CL_OptLevelFromName(const char *name) {
  if (!name)
    return -1;
  // AIWN: match the oracle's case-insensitive option parsing (lib.rs:3637).
  char lower[16];
  size_t i = 0;
  for (; i < sizeof lower - 1 && name[i]; i++) {
    unsigned char ch = (unsigned char)name[i];
    lower[i] = (char)((ch >= 'A' && ch <= 'Z') ? ch + ('a' - 'A') : ch);
  }
  lower[i] = 0;
  if (!strcmp(lower, "none"))
    return 0;
  if (!strcmp(lower, "speed"))
    return 1;
  if (!strcmp(lower, "speed_and_size"))
    return 2;
  return -1;
}

// ---------------------------------------------------------------------------
// Explicit error propagation: no setjmp/longjmp.  FAIL records the message,
// sets a per-compile failure flag and jumps to that function's aiwn_fail
// label; callers use AIWN_PROPAGATE() to forward the failure.  MIR's own error
// callback cannot return a code (its signature is void), so it reports and
// aborts -- exactly as MIR's default handler would.
// ---------------------------------------------------------------------------
static _Thread_local int aiwn_failed;
static _Thread_local char aiwn_err_msg[512];
static _Thread_local MIR_context_t aiwn_open_ctx;
static _Thread_local MIR_item_t aiwn_open_func;

static void aiwn_set_error(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(aiwn_err_msg, sizeof aiwn_err_msg, fmt, ap);
  va_end(ap);
  aiwn_failed = 1;
}
static void __attribute__((noreturn)) aiwn_mir_error(MIR_error_type_t ty,
                                                     const char *fmt, ...) {
  (void)ty;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(aiwn_err_msg, sizeof aiwn_err_msg, fmt, ap);
  va_end(ap);
  fprintf(stderr, "MIR backend: %s\n", aiwn_err_msg);
  abort();
}
#define FAIL(...)                                                              \
  do {                                                                         \
    aiwn_set_error(__VA_ARGS__);                                               \
    goto aiwn_fail;                                                            \
  } while (0)
// AIWN: forward an error recorded by a helper to the caller's cleanup path.
#define AIWN_PROPAGATE()                                                       \
  do {                                                                         \
    if (aiwn_failed)                                                           \
      goto aiwn_fail;                                                          \
  } while (0)

// ---------------------------------------------------------------------------
// Values
// ---------------------------------------------------------------------------

// A call target comes from HolyC's symbol table, so it is usable whenever it
// is not one of the unresolved-symbol sentinels.  There is deliberately no
// address-range test: the old <2GiB check encoded the x86-64 MAP_32BIT code
// heap, and made every AArch64 JIT function fall back to a DoNothing import
// slot.  MIR materialises a full-width pointer and calls through a register
// on both backends, so high and low code addresses are equally valid.
static int aiwn_valid_call_target(void *p, int wasm_aot) {
  if (!p || p == (void *)(uintptr_t)UINT64_MAX || p == CL_DoNothingAddr())
    return 0;
#if AIWN_ARCH_WASM
  if (wasm_aot) {
    uint64_t ip = (uint64_t)(uintptr_t)p;
    uint64_t base = CL_AotBundleBase();
    if (ip < 0x10000)
      return ip != 0; /* host C import slot */
    return ip >= base && ip < base + (uint64_t)MIR_wasm_bundle_count();
  }
#else
  (void) wasm_aot;
#endif
  return 1;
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

static MIR_reg_t new_reg(Be *b, MIR_type_t ty) {
  // AIWN: keep the exact "v%d" names (MIR uses them for dumps and lookups) but
  // format them without snprintf: this runs ~500k times on a bootstrap.
  char name[16];
  int n = b->nregs++, i = (int)sizeof name - 1;
  name[i] = 0;
  do {
    name[--i] = (char)('0' + n % 10);
    n /= 10;
  } while (n);
  name[--i] = 'v';
  return MIR_new_func_reg(b->ctx, b->mf, ty, name + i);
}
static MIR_reg_t new_i64(Be *b) {
  return new_reg(b, MIR_T_I64);
}
static MIR_reg_t new_d(Be *b) {
  return new_reg(b, MIR_T_D);
}
static MIR_op_t rop(MIR_reg_t r) {
  return MIR_new_reg_op(NULL, r);
}
static MIR_op_t iop(int64_t v) {
  return MIR_new_int_op(NULL, v);
}
static MIR_op_t lop(Be *b, MIR_label_t l) {
  if (!l) {
    l = MIR_new_label(b->ctx);
    MIR_append_insn(b->ctx, b->func, l);
  }
  return MIR_new_label_op(b->ctx, l);
}
// AIWN: label creation helper.  MIR keeps the label's `data` scratch free for
// duplication bookkeeping, so leave it NULL here and set it explicitly where
// needed.
static MIR_label_t nl(Be *b, const char *site) {
  (void)site;
  return MIR_new_label(b->ctx);
}
// AIWN: label lookup by the CCodeMisc that names it.  Small functions use a
// linear scan (no allocation); large ones get a pointer-keyed index built by
// the pre-scan, so gotos / switch cases / label definitions stay O(1) instead
// of re-scanning every label at each reference.
static size_t label_hash(CCodeMisc *m) {
  uint64_t x = (uint64_t)(uintptr_t)m;
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ULL;
  return (size_t)(x ^ (x >> 33));
}
static void label_map_insert(Be *b, CCodeMisc *m, int idx) {
  size_t mask = (size_t)b->label_map_cap - 1, h = label_hash(m) & mask;
  while (b->label_map[h])
    h = (h + 1) & mask;
  b->label_map[h] = idx + 1;
}
static int find_label(Be *b, CCodeMisc *m) {
  if (b->label_map) {
    size_t mask = (size_t)b->label_map_cap - 1, h = label_hash(m) & mask;
    while (b->label_map[h]) {
      int idx = b->label_map[h] - 1;
      if (b->labels[idx].m == m)
        return idx;
      h = (h + 1) & mask;
    }
    return -1;
  }
  for (int i = 0; i < b->nlabels; i++)
    if (b->labels[i].m == m)
      return i;
  return -1;
}

static MIR_insn_t emit_arr(Be *b, MIR_insn_code_t code, int nops,
                           MIR_op_t *ops) {
  MIR_insn_t in = MIR_new_insn_arr(b->ctx, code, (size_t)nops, ops);
  MIR_aiwn_set_insn_line(in, (unsigned)b->line);
  MIR_append_insn(b->ctx, b->func, in);
  return in;
}
static MIR_insn_t emit_insn(Be *b, MIR_insn_t in) {
  MIR_aiwn_set_insn_line(in, (unsigned)b->line);
  MIR_append_insn(b->ctx, b->func, in);
  return in;
}
static MIR_insn_t emit2(Be *b, MIR_insn_code_t c, MIR_op_t a,
                        MIR_op_t d); /* fwd */
static MIR_insn_t emit_cast(Be *b, MIR_reg_t dst, MIR_reg_t src) {
  // AIWN: a bitcast between operands of the SAME register class is just a
  // move (e.g. storing a raw F64 rvalue into an F64 variable); MIR's RA would
  // otherwise allocate both sides into XMMs and the movq GPR<->XMM encoding
  // would not match.  Cross-class bitcasts use the AIWN movq instruction.
  int dst_d = MIR_reg_type(b->ctx, dst, b->mf) == MIR_T_D;
  int src_d = MIR_reg_type(b->ctx, src, b->mf) == MIR_T_D;
  if (dst_d == src_d)
    return emit2(b, dst_d ? MIR_DMOV : MIR_MOV, rop(dst), rop(src));
  return emit_insn(b, MIR_aiwn_bitcast(b->ctx, rop(dst), rop(src)));
}
static MIR_insn_t emit0(Be *b, MIR_insn_code_t c) {
  return emit_arr(b, c, 0, NULL);
}
static MIR_insn_t emit1(Be *b, MIR_insn_code_t c, MIR_op_t a) {
  MIR_op_t o[1] = {a};
  return emit_arr(b, c, 1, o);
}
static MIR_insn_t emit2(Be *b, MIR_insn_code_t c, MIR_op_t a, MIR_op_t d) {
  MIR_op_t o[2] = {a, d};
  return emit_arr(b, c, 2, o);
}
static MIR_insn_t emit3(Be *b, MIR_insn_code_t c, MIR_op_t a, MIR_op_t d,
                        MIR_op_t e) {
  MIR_op_t o[3] = {a, d, e};
  return emit_arr(b, c, 3, o);
}
static void mov(Be *b, MIR_reg_t dst, MIR_reg_t src) {
  emit2(b, MIR_MOV, rop(dst), rop(src));
}
static void movi(Be *b, MIR_reg_t dst, int64_t imm) {
  emit2(b, MIR_MOV, rop(dst), iop(imm));
}
// Double constants as bit patterns: MIR's generator has no DMOV-immediate
// form for hard registers, so materialize the bits in a GPR and bitcast.
static MIR_reg_t to_f64(Be *b, MIR_reg_t bits);
static MIR_reg_t int_to_f64(Be *b, MIR_reg_t v, int raw);
static MIR_reg_t dconst(Be *b, uint64_t bits) {
  MIR_reg_t r = new_i64(b);
  movi(b, r, (int64_t)bits);
  return to_f64(b, r);
}
static void addi(Be *b, MIR_reg_t dst, MIR_reg_t a, int64_t imm) {
  emit3(b, MIR_ADD, rop(dst), rop(a), iop(imm));
}
static void bin(Be *b, MIR_insn_code_t c, MIR_reg_t d, MIR_reg_t a,
                MIR_reg_t e) {
  emit3(b, c, rop(d), rop(a), rop(e));
}
static void bini(Be *b, MIR_insn_code_t c, MIR_reg_t d, MIR_reg_t a,
                 int64_t imm) {
  emit3(b, c, rop(d), rop(a), iop(imm));
}
static MIR_op_t *opbuf(Be *b, int n) {
  if (n > b->opcap) {
    int cap = b->opcap ? b->opcap : 16;
    while (cap < n)
      cap *= 2;
    MIR_op_t *p = realloc(b->ops, (size_t)cap * sizeof *p);
    if (!p)
      FAIL("out of memory");
    b->ops = p;
    b->opcap = cap;
  }
  return b->ops;
aiwn_fail:
  return NULL;
}
static Val *valbuf(Be *b, int n) {
  if (n > b->call_val_cap) {
    int cap = b->call_val_cap ? b->call_val_cap : 8;
    while (cap < n)
      cap *= 2;
    Val *p = realloc(b->call_vals, (size_t)cap * sizeof *p);
    if (!p)
      FAIL("out of memory");
    b->call_vals = p;
    b->call_val_cap = cap;
  }
  return b->call_vals;
aiwn_fail:
  return NULL;
}
static MIR_reg_t *regbuf(Be *b, int n) {
  if (n > b->call_reg_cap) {
    int cap = b->call_reg_cap ? b->call_reg_cap : 8;
    while (cap < n)
      cap *= 2;
    MIR_reg_t *p = realloc(b->call_regs, (size_t)cap * sizeof *p);
    if (!p)
      FAIL("out of memory");
    b->call_regs = p;
    b->call_reg_cap = cap;
  }
  return b->call_regs;
aiwn_fail:
  return NULL;
}
static int *flagbuf(Be *b, int n) {
  if (n > b->call_flag_cap) {
    int cap = b->call_flag_cap ? b->call_flag_cap : 8;
    while (cap < n)
      cap *= 2;
    int *p = realloc(b->call_flags, (size_t)cap * sizeof *p);
    if (!p)
      FAIL("out of memory");
    b->call_flags = p;
    b->call_flag_cap = cap;
  }
  return b->call_flags;
aiwn_fail:
  return NULL;
}

static int is_f64(int raw) {
  return raw == RT_F64;
}

// AIWN: HolyC array indexing on an F64[] emits `+` with an IC_F64 byte-offset
// (8.0, 16.0, ...) and an IC_ADDR_OF pointer.  The result node is tagged
// RT_F64, so the generic mixed-arithmetic rule would do an FP add and use the
// resulting bit pattern (e.g. 0x4020000000000000) as the address -- a guaranteed
// fault (observed in MatrixLookAt/Draw.HC and in local F64[] assignments).
// Convert such a constant offset to its integer value instead.
static int64_t f64_byte_offset(uint64_t bits, int *ok) {
  double d;
  memcpy(&d, &bits, sizeof d);
  *ok = isfinite(d) && d == floor(d) && d >= (double)INT64_MIN &&
        d < 9223372036854775808.0;
  return *ok ? (int64_t)d : 0;
}
static int raw_unsigned(int raw) {
  return raw == RT_U8i || raw == RT_U16i || raw == RT_U32i || raw == RT_U64i ||
         raw == RT_PTR;
}
static Val val_base(int raw, uint32_t origin) {
  Val v;
  memset(&v, 0, sizeof v);
  v.raw = raw;
  v.origin = origin;
  v.vargs_n = -1; // AIWN: only __IC_VARGS results carry a real count.
  return v;
}
static Val val_r(MIR_reg_t r, int raw, uint32_t origin) {
  Val v = val_base(raw, origin);
  v.kind = VK_RVALUE;
  v.bits = r;
  return v;
}
static Val val_l(MIR_reg_t a, int raw, uint32_t origin) {
  Val v = val_base(raw, origin);
  v.kind = VK_LVALUE;
  v.addr = a;
  return v;
}
static Val val_reg(MIR_reg_t r, int raw, uint32_t origin) {
  Val v = val_base(raw, origin);
  v.kind = VK_REG;
  v.var = r;
  return v;
}
static Val val_pin(MIR_reg_t shadow, int idx, int raw, uint32_t origin) {
  Val v = val_base(raw, origin);
  v.kind = VK_PINNED;
  v.shadow = shadow;
  v.pin_idx = idx;
  return v;
}

static MIR_type_t load_type(int raw) {
  switch (raw) {
  case RT_I8i:
  case RT_U8i:
    return MIR_T_I8;
  case RT_I16i:
  case RT_U16i:
    return MIR_T_I16;
  case RT_I32i:
  case RT_U32i:
    return MIR_T_I32;
  default:
    return MIR_T_I64;
  }
}
static MIR_reg_t load_from(Be *b, MIR_reg_t addr, int raw) {
  // All HolyC values are 64-bit bit patterns; F64 is loaded as I64 and
  // bit-cast at the point of use (exactly like the Cranelift backend).
  MIR_reg_t r = new_i64(b);
  MIR_type_t ty = load_type(raw);
  if (raw == RT_U8i)
    ty = MIR_T_U8;
  if (raw == RT_U16i)
    ty = MIR_T_U16;
  if (raw == RT_U32i)
    ty = MIR_T_U32;
  emit2(b, MIR_MOV, rop(r), MIR_new_mem_op(b->ctx, ty, 0, addr, 0, 1));
  return r;
}
static void store_to(Be *b, MIR_reg_t addr, int raw, MIR_reg_t bits) {
  if (raw == RT_U0)
    return;
  MIR_type_t ty = load_type(raw);
  if (raw == RT_U8i)
    ty = MIR_T_U8;
  if (raw == RT_U16i)
    ty = MIR_T_U16;
  if (raw == RT_U32i)
    ty = MIR_T_U32;
  if (MIR_reg_type(b->ctx, bits, b->mf) == MIR_T_D) {
    MIR_reg_t i = new_i64(b);
    emit_cast(b, i, bits);
    bits = i;
  }
  emit2(b, MIR_MOV, MIR_new_mem_op(b->ctx, ty, 0, addr, 0, 1), rop(bits));
}

// AIWN: F64 parameter forwarding.  The frontends hand us parameters as frame
// slots, but the host ABI delivers them in XMM registers.  Record the incoming
// D register against its frame offset and let IC_BASE_PTR reads consume it
// directly; only materialize the slot when its address escapes (or a varargs
// call needs the raw argument words).  This keeps F64 values in XMM registers
// end-to-end with no GPR bitcast and no redundant spill/reload.
static int fparam_add(Be *b, int64_t off, MIR_reg_t reg) {
  if (b->nfparams == b->fparamcap) {
    int cap = b->fparamcap ? b->fparamcap * 2 : 8;
    void *p = realloc(b->fparams, (size_t)cap * sizeof *b->fparams);
    if (!p)
      FAIL("out of memory");
    b->fparams = p;
    b->fparamcap = cap;
  }
  int i = b->nfparams++;
  b->fparams[i].off = off;
  b->fparams[i].reg = reg;
  b->fparams[i].live = 1;
  return i + 1;
aiwn_fail:
  return 0;
}
static int fparam_find(Be *b, int64_t off) {
  for (int i = 0; i < b->nfparams; i++)
    if (b->fparams[i].live && b->fparams[i].off == off)
      return i + 1;
  return 0;
}
// AIWN: only F64 can be forwarded: unlike integer parameters it has no narrow
// variant whose value the frame slot's load_type()/store_to() must truncate.
static int fparam_forwardable_raw(int raw) {
  return raw == RT_F64;
}
static void fparam_drop(Be *b, int fp) {
  if (fp > 0 && fp <= b->nfparams)
    b->fparams[fp - 1].live = 0;
}
static void fparam_materialize(Be *b, int fp) {
  if (fp <= 0 || fp > b->nfparams || !b->fparams[fp - 1].live)
    return;
  MIR_reg_t a = new_i64(b);
  addi(b, a, b->frame_base, -b->fparams[fp - 1].off);
  // AIWN: direct XMM store of the bit pattern (MIR_DMOV m64, xmm), never a
  // GPR bitcast.
  emit2(b, MIR_DMOV, MIR_new_mem_op(b->ctx, MIR_T_D, 0, a, 0, 1),
        rop(b->fparams[fp - 1].reg));
  fparam_drop(b, fp);
}
static void fparam_materialize_all(Be *b) {
  for (int i = 0; i < b->nfparams; i++)
    fparam_materialize(b, i + 1);
}

// AIWN: MIR's hard-register names now come from c/aiwn_arch.h: x86 "rax".."r15",
// AArch64 "r0".."r30"/"v0".."v31".  The oracle's get/set_pinned_reg_n are
// modelled by tying a function global register to the matching physical GPR.
#define aiwn_hard_reg_names aiwn_hard_ireg_names

// AIWN: Val.pin_idx is the PHYSICAL register number, not an index into b.pins
// (which holds only the pinned regs live in this function).
static MIR_reg_t pin_reg(Be *b, int idx) {
  for (int p = 0; p < b->npins; p++)
    if (b->pins[p].idx == idx)
      return b->pins[p].reg;
  FAIL("pinned reg R%d not declared", idx);
aiwn_fail:
  return 0;
}

// AIWN: MIR has no CLIF dump, but AIWN_CL_DUMP is also used as the diagnostic
// that reg vars really use the indexed pinned accessors (the oracle's
// get_pinned_reg_n / set_pinned_reg_n).  Print the equivalent access at the
// point where the physical GPR is read/written.
static void dump_pin(Be *b, const char *op, int idx) {
  if (!aiwn_env_cl_dump())
    return;
  fprintf(stderr, "%s %d\n", op, idx);
  (void)b;
}
// AIWN: restore every pinned GPR from its shadow slot before returning
// (oracle set_pinned_reg_n at every IC_RET and at the implicit fallthrough).
static void restore_pins(Be *b) {
  for (int p = 0; p < b->npins; p++) {
    dump_pin(b, "set_pinned_reg_n", b->pins[p].idx);
    emit2(b, MIR_MOV, rop(b->pins[p].reg),
          MIR_new_mem_op(b->ctx, MIR_T_I64, 0, b->pins[p].shadow, 0, 1));
  }
}

static MIR_reg_t ensure_bits(Be *b, Val *v) {
  if (v->kind == VK_RVALUE) {
    MIR_reg_t bits = v->bits;
    if (MIR_reg_type(b->ctx, bits, b->mf) == MIR_T_D) {
      MIR_reg_t i = new_i64(b);
      emit_cast(b, i, bits);
      v->bits = i;
      return i;
    }
    return bits;
  }
  if (v->kind == VK_REG) {
    MIR_reg_t r = new_i64(b);
    if (is_f64(v->raw))
      emit_cast(b, r, v->var);
    else
      mov(b, r, v->var);
    return r;
  }
  // AIWN: a `reg Rn` value lives in the physical GPR (oracle
  // get_pinned_reg_n), not in its address-taking shadow slot.  inline asm
  // writes to Rn must be visible through the variable.
  if (v->kind == VK_PINNED) {
    MIR_reg_t r = new_i64(b);
    dump_pin(b, "get_pinned_reg_n", v->pin_idx);
    mov(b, r, pin_reg(b, v->pin_idx));
    return r;
  }
  MIR_reg_t r = load_from(b, v->addr, v->raw);
  v->bits = r;
  v->kind = VK_RVALUE;
  return r;
}
static void store_lvalue(Be *b, Val *v, int raw, MIR_reg_t bits) {
  if (v->kind == VK_REG) {
    if (is_f64(raw))
      emit_cast(b, v->var, bits);
    else
      mov(b, v->var, bits);
    // AIWN: an assignment through a forwarded F64 parameter updates the
    // register itself; the slot stays dirty until its address escapes.
  } else if (v->kind == VK_PINNED) {
    // AIWN: oracle store_lvalue(): keep the shadow slot current for &var /
    // debug (always a full 64-bit word, lib.rs:703-710), then write the
    // physical register (set_pinned_reg_n).
    store_to(b, v->shadow, RT_I64i, bits);
    dump_pin(b, "set_pinned_reg_n", v->pin_idx);
    mov(b, pin_reg(b, v->pin_idx), bits);
  } else if (v->kind == VK_LVALUE) {
    if (v->fparam) {
      // AIWN: a new value of the same register class can keep the forwarding
      // alias; any other write to the slot makes the register stale.
      if (raw == RT_F64 && MIR_reg_type(b->ctx, bits, b->mf) == MIR_T_D)
        b->fparams[v->fparam - 1].reg = bits;
      else
        fparam_drop(b, v->fparam);
    }
    // AIWN: store in the value's own register class; no cross-class bitcast.
    if (raw == RT_F64 && MIR_reg_type(b->ctx, bits, b->mf) == MIR_T_D)
      emit2(b, MIR_DMOV, MIR_new_mem_op(b->ctx, MIR_T_D, 0, v->addr, 0, 1),
            rop(bits));
    else
      store_to(b, v->addr, raw, bits);
  } else
    FAIL("store to non-lvalue");
aiwn_fail:
  return;
}

// AIWN: the HolyC frontend's runtime calls to the memory builtins arrive as
// an IC_I64 callee holding the FFI-thunk address (lib.rs:2726-2741).  Match
// that address by name so JIT compiles take the same inline path as C-import
// compiles.  CL_SymValByName resolves the same symbol the thunk wraps.
static const char *mem_builtin_name(uint64_t addr) {
  static const char *const names[] = {"MemCpy", "MemMove", "MemSet", "MemCmp"};
  for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
    void *p = CL_SymValByName(names[i]);
    if (p && (uint64_t)(uintptr_t)p == addr)
      return names[i];
  }
  return NULL;
}

// AIWN: the host ABI types a function by its *declared* signature, not by the
// raw type of an individual expression.  JIT compiles own their CHashFun; AOT
// statement compiles only carry the enclosing name (CL_AotSetFunName), so look
// the same declaration up in the HolyC symbol table.
static CHashFun *declared_fun(Be *b, CCmpCtrl *cc) {
  if (cc->cur_fun)
    return (CHashFun *)cc->cur_fun;
  if (!b->aot_fun_name || !Fs || !Fs->hash_table)
    return NULL;
  CHash *h = HashFind((char *)b->aot_fun_name, Fs->hash_table, HTT_FUN, 1);
  return h ? (CHashFun *)h : NULL;
}
static int fun_ret_f64(CHashFun *fn) {
  return fn && fn->return_class && fn->return_class->raw_type == RT_F64;
}
static int fun_is_vargs(CHashFun *fn) {
  return fn && (fn->base.flags & CLSF_VARGS) != 0;
}
// AIWN: declared parameter raw types, in source order (argc/argv included for
// varargs functions).  Returns the number actually filled.
static int fun_arg_raws(CHashFun *fn, int *out, int max) {
  int n = 0;
  if (!fn)
    return 0;
  for (CMemberLst *m = fn->base.members_lst; m && n < max; m = m->next, n++)
    out[n] = m->member_class ? m->member_class->raw_type : RT_I64i;
  return n;
}

// F64 bitcast/conversion rules from the oracle.
static MIR_reg_t to_f64(Be *b, MIR_reg_t bits) {
  MIR_reg_t r = new_d(b);
  emit_cast(b, r, bits);
  return r;
}
static MIR_reg_t from_f64(Be *b, MIR_reg_t d) {
  MIR_reg_t r = new_i64(b);
  emit_cast(b, r, d);
  return r;
}
// AIWN: the host ABI passes F64 values in XMM registers.  Reuse an existing
// FPR value instead of round-tripping through a GPR; only real bit-pattern /
// integer values need a conversion (or a reinterpretating load).
static MIR_reg_t load_f64(Be *b, MIR_reg_t addr) {
  MIR_reg_t r = new_d(b);
  emit2(b, MIR_DMOV, rop(r), MIR_new_mem_op(b->ctx, MIR_T_D, 0, addr, 0, 1));
  return r;
}
static MIR_reg_t ensure_f64(Be *b, Val *v) {
  if (!is_f64(v->raw))
    return int_to_f64(b, ensure_bits(b, v), v->raw);
  if (v->kind == VK_RVALUE) {
    if (MIR_reg_type(b->ctx, v->bits, b->mf) == MIR_T_D)
      return v->bits;
    return to_f64(b, v->bits);
  }
  if (v->kind == VK_REG) {
    // AIWN: reuse the register itself when it already holds a double (e.g. an
    // incoming F64 parameter); a DMOV copy would only add a needless move.
    if (MIR_reg_type(b->ctx, v->var, b->mf) == MIR_T_D)
      return v->var;
    MIR_reg_t r = new_d(b);
    emit_cast(b, r, v->var);
    return r;
  }
  if (v->kind == VK_LVALUE) {
    MIR_reg_t r = load_f64(b, v->addr);
    v->bits = r;
    v->kind = VK_RVALUE;
    return r;
  }
  return to_f64(b, ensure_bits(b, v));
}
// MIR lowers MIR_UI2D to a call to the host `mir.ui2d` helper.  Its address
// would be baked into an AOT blob and be stale after HCRT2.BIN is reloaded.
// Convert unsigned 64-bit values with native insns: (v>>1) is always within
// the signed range, so (double)(v>>1)*2 + (v&1) is exact for every u64.
static MIR_reg_t uint_to_f64(Be *b, MIR_reg_t v) {
  MIR_reg_t one = new_i64(b), half = new_i64(b), low = new_i64(b);
  MIR_reg_t dh = new_d(b), r = new_d(b), dl = new_d(b);
  movi(b, one, 1);
  bini(b, MIR_URSH, half, v, 1);
  emit2(b, MIR_I2D, rop(dh), rop(half));
  bin(b, MIR_DADD, r, dh, dh);
  bin(b, MIR_AND, low, v, one);
  emit2(b, MIR_I2D, rop(dl), rop(low));
  bin(b, MIR_DADD, r, r, dl);
  return r;
}
static MIR_reg_t int_to_f64(Be *b, MIR_reg_t v, int raw) {
  if (raw_unsigned(raw))
    return uint_to_f64(b, v);
  MIR_reg_t r = new_d(b);
  emit2(b, MIR_I2D, rop(r), rop(v));
  return r;
}
static MIR_reg_t f64_to_int(Be *b, MIR_reg_t d, int raw) {
  // AIWN: saturating conversion matching Cranelift's fcvt_to_{sint,uint}_sat:
  // NaN -> 0; fcvt_to_uint_sat also maps every negative value (including -0.0)
  // to 0 and only saturates positive overflow to UINT64_MAX.  The old code
  // used d <= 0 and returned -1 there, so Round(0.0) stored U64_MAX and
  // StrPrint's %f printed it as 18446744073709.551615 (t03/t120).
  MIR_reg_t r = new_i64(b);
  MIR_label_t hi = nl(b, "f64hi"), lo = nl(b, "f64lo"), nan = nl(b, "f64nan"),
              fin = nl(b, "f64fin");
  MIR_reg_t isnan = new_i64(b);
  bin(b, MIR_DNE, isnan, d, d); // NaN is the only value not equal to itself
  MIR_op_t bn[3] = {lop(b, nan), rop(isnan), iop(0)};
  emit_arr(b, MIR_BNE, 3, bn);
  if (raw_unsigned(raw)) {
    MIR_reg_t z = new_d(b), lim = new_d(b);
    z = dconst(b, 0);
    lim = dconst(b, 0x43F0000000000000ULL); // 2^64
    MIR_reg_t lt = new_i64(b), ge = new_i64(b);
    bin(b, MIR_DLT, lt, d, z); // strict: 0.0 and -0.0 must convert to 0
    bin(b, MIR_DGE, ge, d, lim);
    MIR_op_t b1[3] = {lop(b, hi), rop(ge), iop(0)};
    emit_arr(b, MIR_BNE, 3, b1);
    MIR_op_t b0[3] = {lop(b, lo), rop(lt), iop(0)};
    emit_arr(b, MIR_BNE, 3, b0);
    emit2(b, MIR_D2I, rop(r), rop(d)); // 0 <= d < 2^64 but may exceed 2^63
    MIR_reg_t half = new_d(b), sub = new_d(b), low = new_i64(b),
              half_lt = new_i64(b);
    half = dconst(b, 0x43E0000000000000ULL); // 2^63
    bin(b, MIR_DLT, half_lt, d, half);
    MIR_label_t norm = nl(b, "f64norm");
    MIR_op_t bnorm[3] = {lop(b, norm), rop(half_lt), iop(0)};
    emit_arr(b, MIR_BNE, 3, bnorm);
    bin(b, MIR_DSUB, sub, d, half);
    emit2(b, MIR_D2I, rop(low), rop(sub));
    {
      MIR_reg_t k = new_i64(b);
      movi(b, k, INT64_MIN);
      bin(b, MIR_ADD, r, low, k);
    }
    MIR_append_insn(b->ctx, b->func, norm);
    emit1(b, MIR_JMP, lop(b, fin));
    MIR_append_insn(b->ctx, b->func, lo);
    movi(b, r, 0); // negative (or -0.0) -> 0
    emit1(b, MIR_JMP, lop(b, fin));
    MIR_append_insn(b->ctx, b->func, hi);
    movi(b, r, -1); // UINT64_MAX
    emit1(b, MIR_JMP, lop(b, fin));
  } else {
    MIR_reg_t hl = new_d(b), ll = new_d(b), ge = new_i64(b), le = new_i64(b);
    hl = dconst(b, 0x43E0000000000000ULL); // 2^63
    ll = dconst(b, 0xC3E0000000000000ULL); // -2^63
    bin(b, MIR_DGE, ge, d, hl);
    bin(b, MIR_DLE, le, d, ll);
    MIR_op_t bh[3] = {lop(b, hi), rop(ge), iop(0)};
    emit_arr(b, MIR_BNE, 3, bh);
    MIR_op_t bl[3] = {lop(b, lo), rop(le), iop(0)};
    emit_arr(b, MIR_BNE, 3, bl);
    emit2(b, MIR_D2I, rop(r), rop(d));
    emit1(b, MIR_JMP, lop(b, fin));
    MIR_append_insn(b->ctx, b->func, lo);
    movi(b, r, INT64_MIN);
    emit1(b, MIR_JMP, lop(b, fin));
    MIR_append_insn(b->ctx, b->func, hi);
    movi(b, r, INT64_MAX);
    emit1(b, MIR_JMP, lop(b, fin));
  }
  MIR_append_insn(b->ctx, b->func, nan);
  movi(b, r, 0);
  MIR_append_insn(b->ctx, b->func, fin);
  return r;
}
static MIR_reg_t as_f64(Be *b, MIR_reg_t v, int raw) {
  return is_f64(raw) ? to_f64(b, v) : int_to_f64(b, v, raw);
}
static MIR_reg_t box_float(Be *b, MIR_reg_t v, int dest_raw) {
  return is_f64(dest_raw) ? from_f64(b, v) : f64_to_int(b, v, dest_raw);
}
static MIR_reg_t fmod_inline(Be *b, MIR_reg_t a, MIR_reg_t c, int dest_raw) {
  MIR_reg_t q = new_d(b), qi = new_i64(b), qf = new_d(b), pr = new_d(b),
            rm = new_d(b);
  bin(b, MIR_DDIV, q, a, c);
  // AIWN: the oracle uses fcvt_to_sint_sat for the quotient (lib.rs:868).
  MIR_reg_t qi_sat = f64_to_int(b, q, RT_I64i);
  emit2(b, MIR_MOV, rop(qi), rop(qi_sat));
  emit2(b, MIR_I2D, rop(qf), rop(qi));
  bin(b, MIR_DMUL, pr, qf, c);
  bin(b, MIR_DSUB, rm, a, pr);
  return box_float(b, rm, dest_raw);
}
static MIR_reg_t boolify(Be *b, Val *v) {
  MIR_reg_t bits = ensure_bits(b, v), r = new_i64(b);
  if (is_f64(v->raw)) {
    MIR_reg_t z = new_d(b), f = to_f64(b, bits);
    z = dconst(b, 0);
    bin(b, MIR_DNE, r, f, z);
  } else
    bini(b, MIR_NE, r, bits, 0);
  return r;
}

// MIR has no select insn: branch around it.
static MIR_reg_t select_reg(Be *b, MIR_type_t ty, MIR_reg_t cond, MIR_reg_t a,
                            MIR_reg_t c) {
  MIR_reg_t r = new_reg(b, ty);
  MIR_insn_code_t mv = ty == MIR_T_D ? MIR_DMOV : MIR_MOV;
  MIR_label_t then = nl(b, "sel_then"), end = nl(b, "sel_end");
  MIR_reg_t t = new_i64(b);
  bini(b, MIR_NE, t, cond, 0);
  MIR_op_t br[3] = {lop(b, then), rop(t), iop(0)};
  emit_arr(b, MIR_BNE, 3, br);
  emit2(b, mv, rop(r), rop(c));
  emit1(b, MIR_JMP, lop(b, end));
  MIR_append_insn(b->ctx, b->func, then);
  emit2(b, mv, rop(r), rop(a));
  MIR_append_insn(b->ctx, b->func, end);
  return r;
}

static MIR_reg_t emit_cmp(Be *b, int ty, MIR_reg_t lb, int lr, MIR_reg_t rb,
                          int rr) {
  MIR_reg_t r = new_i64(b);
  if (is_f64(lr) || is_f64(rr)) {
    MIR_reg_t a = as_f64(b, lb, lr), c = as_f64(b, rb, rr);
    MIR_insn_code_t cc = ty == IC_EQ_EQ ? MIR_DEQ
                         : ty == IC_NE  ? MIR_DNE
                         : ty == IC_LT  ? MIR_DLT
                         : ty == IC_GT  ? MIR_DGT
                         : ty == IC_LE  ? MIR_DLE
                                        : MIR_DGE;
    bin(b, cc, r, a, c);
  } else {
    int uns = raw_unsigned(lr) || raw_unsigned(rr);
    MIR_insn_code_t cc = ty == IC_EQ_EQ ? MIR_EQ
                         : ty == IC_NE  ? MIR_NE
                         : ty == IC_LT  ? (uns ? MIR_ULT : MIR_LT)
                         : ty == IC_GT  ? (uns ? MIR_UGT : MIR_GT)
                         : ty == IC_LE  ? (uns ? MIR_ULE : MIR_LE)
                                        : (uns ? MIR_UGE : MIR_GE);
    bin(b, cc, r, lb, rb);
  }
  return r;
}

static MIR_reg_t compound(Be *b, int ty, MIR_reg_t old, int lr, MIR_reg_t rhs,
                          int rr) {
  if (ty == IC_EQ)
    return rhs;
  int f = is_f64(lr) || is_f64(rr);
  MIR_reg_t r = new_i64(b);
  switch (ty) {
  case IC_ADD_EQ:
  case IC_SUB_EQ:
  case IC_MUL_EQ:
  case IC_DIV_EQ: {
    if (f) {
      MIR_insn_code_t op = ty == IC_ADD_EQ   ? MIR_DADD
                           : ty == IC_SUB_EQ ? MIR_DSUB
                           : ty == IC_MUL_EQ ? MIR_DMUL
                                             : MIR_DDIV;
      MIR_reg_t a = as_f64(b, old, lr), c = as_f64(b, rhs, rr), d = new_d(b);
      bin(b, op, d, a, c);
      return box_float(b, d, lr);
    }
    MIR_insn_code_t op = ty == IC_ADD_EQ                          ? MIR_ADD
                         : ty == IC_SUB_EQ                        ? MIR_SUB
                         : ty == IC_MUL_EQ                        ? MIR_MUL
                         : (raw_unsigned(lr) || raw_unsigned(rr)) ? MIR_UDIV
                                                                  : MIR_DIV;
    bin(b, op, r, old, rhs);
    return r;
  }
  case IC_LSH_EQ:
    bin(b, MIR_LSH, r, old, rhs);
    return r;
  case IC_RSH_EQ:
    bin(b, raw_unsigned(lr) ? MIR_URSH : MIR_RSH, r, old, rhs);
    return r;
  case IC_AND_EQ:
    bin(b, MIR_AND, r, old, rhs);
    return r;
  case IC_OR_EQ:
    bin(b, MIR_OR, r, old, rhs);
    return r;
  case IC_XOR_EQ:
    bin(b, MIR_XOR, r, old, rhs);
    return r;
  case IC_MOD_EQ:
    if (f)
      return fmod_inline(b, as_f64(b, old, lr), as_f64(b, rhs, rr), lr);
    bin(b, raw_unsigned(lr) || raw_unsigned(rr) ? MIR_UMOD : MIR_MOD, r, old,
        rhs);
    return r;
  default:
    FAIL("bad compound op");
  }
  return r;
aiwn_fail:
  return 0;
}

// Atomic helpers.  The MIR AIWN ops pack (op | flag << 8) into one INT operand;
// op codes are the MIR integer op codes, flag is lock (0/1) or width in bytes.
static int atomic_width(int raw) {
  switch (raw) {
  case RT_I8i:
  case RT_U8i:
    return 1;
  case RT_I16i:
  case RT_U16i:
    return 2;
  case RT_I32i:
  case RT_U32i:
    return 4;
  default:
    return 8;
  }
}
static MIR_insn_code_t atomic_op(int ty) {
  switch (ty) {
  case IC_ADD_EQ:
  case IC_POST_INC:
  case IC_PRE_INC:
    return MIR_ADD;
  case IC_SUB_EQ:
  case IC_POST_DEC:
  case IC_PRE_DEC:
    return MIR_SUB;
  case IC_AND_EQ:
    return MIR_AND;
  case IC_OR_EQ:
    return MIR_OR;
  case IC_XOR_EQ:
    return MIR_XOR;
  default:
    return MIR_OR;
  }
}
static int rmw_kind(MIR_insn_code_t op) {
  return op == MIR_ADD   ? 0
         : op == MIR_SUB ? 1
         : op == MIR_AND ? 2
         : op == MIR_OR  ? 3
                         : 4;
}
static MIR_reg_t atomic_rmw(Be *b, int raw, MIR_reg_t addr, MIR_insn_code_t op,
                            MIR_reg_t val) {
  MIR_reg_t r = new_i64(b), e;
  int w = atomic_width(raw);
  emit_insn(b, MIR_aiwn_atomic_rmw(b->ctx, rop(r), rop(addr), rop(val),
                                   rmw_kind(op), w));
  if (w == 8)
    return r;
  int sgn = raw == RT_I8i || raw == RT_I16i || raw == RT_I32i;
  MIR_insn_code_t ex = w == 1   ? (sgn ? MIR_EXT8 : MIR_UEXT8)
                       : w == 2 ? (sgn ? MIR_EXT16 : MIR_UEXT16)
                                : (sgn ? MIR_EXT32 : MIR_UEXT32);
  e = new_i64(b);
  emit2(b, ex, rop(e), rop(r));
  return e;
}
static MIR_reg_t emit_bitstring(Be *b, MIR_reg_t addr, MIR_reg_t bit, int ty) {
  int op = (ty == IC_BTS || ty == IC_LBTS)   ? 1
           : (ty == IC_BTR || ty == IC_LBTR) ? 2
           : (ty == IC_BTC || ty == IC_LBTC) ? 3
                                             : 0;
  int lock = ty == IC_LBTC || ty == IC_LBTS || ty == IC_LBTR;
#if AIWN_CAP_BITSTRING_LLSC
  // AIWN: AArch64 bitstring semantics are BYTE based (asm/miscAARCH64.s):
  // byte = bit>>3, mask = 1<<(bit&7), old bit in x0, acquire/release LL/SC
  // for the L variants.  Do the whole operation in one vendored MIR custom
  // insn so RA sees a single op and the generator emits ldaxrb/stlxrb.
  MIR_reg_t res = new_i64(b);
  emit_insn(b, MIR_aiwn_atomic_bit(b->ctx, rop(res), rop(addr), rop(bit), op,
                                   lock));
  return res;
#else
  MIR_reg_t six = new_i64(b), three = new_i64(b), sixty3 = new_i64(b),
            one = new_i64(b);
  movi(b, six, 6);
  movi(b, three, 3);
  movi(b, sixty3, 63);
  movi(b, one, 1);
  MIR_reg_t q = new_i64(b), bo = new_i64(b), a2 = new_i64(b);
  MIR_reg_t bp = new_i64(b), mask = new_i64(b), zero = new_i64(b),
            res = new_i64(b);
  movi(b, zero, 0);
  bin(b, MIR_URSH, q, bit, six);
  bin(b, MIR_LSH, bo, q, three);
  bin(b, MIR_ADD, a2, addr, bo);
  bin(b, MIR_AND, bp, bit, sixty3);
  bin(b, MIR_LSH, mask, one, bp);
  if (lock) {
    /* AIWN: MIR_AIWN_ATOMIC_BIT's raw emitter implements x86
       `lock bts/btr/btc r/m64, r64`: its third operand is the bit INDEX within
       the qword (a2 already includes bit>>6*8), not the bit mask used by the
       non-locked path. */
    emit_insn(b,
              MIR_aiwn_atomic_bit(b->ctx, rop(res), rop(a2), rop(bp), op, 1));
    return res;
  }
  MIR_reg_t word = new_i64(b), masked = new_i64(b);
  emit2(b, MIR_MOV, rop(word), MIR_new_mem_op(b->ctx, MIR_T_I64, 0, a2, 0, 1));
  bin(b, MIR_AND, masked, word, mask);
  bin(b, MIR_NE, res, masked, zero);
  if (op == 1) {
    MIR_reg_t nv = new_i64(b);
    bin(b, MIR_OR, nv, word, mask);
    emit2(b, MIR_MOV, MIR_new_mem_op(b->ctx, MIR_T_I64, 0, a2, 0, 1), rop(nv));
  } else if (op == 2) {
    MIR_reg_t nm = new_i64(b), nv = new_i64(b);
    bini(b, MIR_XOR, nm, mask, -1);
    bin(b, MIR_AND, nv, word, nm);
    emit2(b, MIR_MOV, MIR_new_mem_op(b->ctx, MIR_T_I64, 0, a2, 0, 1), rop(nv));
  } else if (op == 3) {
    MIR_reg_t nv = new_i64(b);
    bin(b, MIR_XOR, nv, word, mask);
    emit2(b, MIR_MOV, MIR_new_mem_op(b->ctx, MIR_T_I64, 0, a2, 0, 1), rop(nv));
  }
  return res;
#endif
}

// ---------------------------------------------------------------------------
// RPN arity (identical to rpn_arity() in the oracle)
// ---------------------------------------------------------------------------
static void rpn_arity(int ty, int64_t len, int *pop, int *push) {
  *push = *pop = 0;
  switch (ty) {
  case IC_I64:
  case IC_F64:
  case IC_STR:
  case IC_CHR:
  case IC_STATIC:
  case IC_BASE_PTR:
  case IC_IREG:
  case IC_FREG:
  case IC_GLOBAL:
  case IC_RELOC:
  case IC_SHORT_ADDR:
    *push = 1;
    return;
  case IC_NOP:
  case __IC_SET_FRAME_SIZE:
  case IC_SUB_PROLOG:
  case __IC_SET_STATIC_DATA:
  case __IC_STATICS_SIZE:
  case IC_LABEL:
  case IC_GOTO:
  case IC_SUB_CALL:
  case IC_SUB_RET:
  case IC_LOCK:
  case IC_RAW_BYTES:
    return;
  case IC_RET:
  case IC_GOTO_IF:
  case __IC_ARG:
  case IC_GET_VARGS_PTR:
  case IC_BOUNDED_SWITCH:
  case IC_UNBOUNDED_SWITCH:
    *pop = 1;
    return;
  case IC_CALL:
  case __IC_CALL:
    *pop = (int)(len > 0 ? len : 0) + 1;
    *push = 1;
    return;
  case __IC_VARGS:
    *pop = (int)(len > 0 ? len : 0);
    *push = 1;
    return;
  case IC_STORE:
    *pop = 2;
    return;
  case IC_NEG:
  case IC_POS:
  case IC_LNOT:
  case IC_BNOT:
  case IC_TO_I64:
  case IC_TO_F64:
  case IC_TO_BOOL:
  case IC_TYPECAST:
  case IC_SQRT:
  case IC_SQR:
  case IC_SQR_I64:
  case IC_SQR_U64:
  case IC_ABS:
  case IC_SIGN_I64:
  case IC_SIN:
  case IC_COS:
  case IC_TAN:
  case IC_ATAN:
  case IC_DEREF:
  case IC_ADDR_OF:
  case IC_POST_INC:
  case IC_POST_DEC:
  case IC_PRE_INC:
  case IC_PRE_DEC:
  case IC_LOAD:
  case IC_FS:
  case IC_GS:
    *pop = 1;
    *push = 1;
    return;
  default:
    *pop = 2;
    *push = 1;
    return;
  }
}
static int is_relcmp(int ty) {
  return ty == IC_LT || ty == IC_GT || ty == IC_LE || ty == IC_GE;
}

// ---------------------------------------------------------------------------
// Data blob helpers
// ---------------------------------------------------------------------------
static void data_push(Be *b, DataItem *d, const void *src, size_t n) {
  if (d->len + n > d->cap) {
    size_t cap = d->cap ? d->cap : 64;
    while (cap < d->len + n)
      cap *= 2;
    unsigned char *p = realloc(d->bytes, cap);
    if (!p)
      FAIL("out of memory");
    d->bytes = p;
    d->cap = cap;
  }
  if (n && src)
    memcpy(d->bytes + d->len, src, n);
  d->len += n;
aiwn_fail:
  return;
}
static DataItem *data_add(Be *b, DataKind kind, size_t align, CCodeMisc *misc) {
  if (b->ndata == b->datacap) {
    int cap = b->datacap ? b->datacap * 2 : 16;
    DataItem *p = realloc(b->data, (size_t)cap * sizeof *p);
    if (!p)
      FAIL("out of memory");
    b->data = p;
    b->datacap = cap;
  }
  DataItem *d = &b->data[b->ndata++];
  memset(d, 0, sizeof *d);
  d->kind = kind;
  d->align = align ? align : 1;
  d->misc = misc;
  return d;
aiwn_fail:
  return NULL;
}
static int find_data(Be *b, DataKind kind, CCodeMisc *m) {
  for (int i = 0; i < b->ndata; i++)
    if (b->data[i].kind == kind && b->data[i].misc == m)
      return i;
  return -1;
}
static size_t align_up(size_t v, size_t a) {
  return (v + a - 1) & ~(a - 1);
}
// AIWN: address of a data item inside the blob.  Emits `lea r, [rip+disp32]`
// (MIR_AIWN_BLOB_REF) with a token recorded for the finalization pass; the
// same encoding serves JIT and AOT because both site and target live in the
// blob (the Rust oracle's colocated/RIP-relative data model).
static MIR_reg_t data_addr(Be *b, int idx, int64_t extra) {
  if (b->nblob_refs == b->blob_ref_cap) {
    int cap = b->blob_ref_cap ? b->blob_ref_cap * 2 : 16;
    void *p = realloc(b->blob_refs, (size_t)cap * sizeof *b->blob_refs);
    if (!p)
      FAIL("out of memory");
    b->blob_refs = p;
    b->blob_ref_cap = cap;
  }
  int token = b->nblob_refs++;
  b->blob_refs[token].idx = idx;
  b->blob_refs[token].extra = extra;
  MIR_reg_t r = new_i64(b);
  emit_insn(b, MIR_aiwn_blob_ref(b->ctx, rop(r), (uint64_t)token));
  if (extra)
    addi(b, r, r, extra);
  return r;
aiwn_fail:
  return 0;
}
// AIWN: oracle helper_call (lib.rs:601-623) loads a helper's address from a
// named reloc slot in AOT (so the module loader can patch it) and embeds the
// host pointer as an iconst only in JIT.  Using a raw movabs in AOT baked a
// bootstrap-time JIT thunk address into HCRT2.BIN, which later faulted.
static MIR_reg_t helper_addr(Be *b, CCmpCtrl *cc, const char *name,
                             void *host) {
  if (!b->is_aot) {
    MIR_reg_t v = new_i64(b);
    movi(b, v, (int64_t)(uintptr_t)host);
    return v;
  }
  CCodeMisc *m = CL_RelocMiscForName(cc, name);
  if (!m)
    FAIL("helper reloc misc missing");
  int idx = find_data(b, DK_RELOC, m);
  if (idx < 0) {
    DataItem *d = data_add(b, DK_RELOC, 8, m);
    data_push(b, d, NULL, 8);
    memset(d->bytes + d->len - 8, 0, 8);
    idx = b->ndata - 1;
  }
  MIR_reg_t slot = data_addr(b, idx, 0), v = new_i64(b);
  emit2(b, MIR_MOV, rop(v), MIR_new_mem_op(b->ctx, MIR_T_I64, 0, slot, 0, 1));
  return v;
aiwn_fail:
  return 0;
}
// AIWN: copy the HolyC assembler's relocation array into backend-owned memory.
static int collect_asm_relocs(const CLFlatNode *nd, AsmReloc **out) {
  void *ptr = nd->misc4;
  int n = CL_AsmRelocCount(ptr);
  *out = NULL;
  if (n <= 0)
    return 0;
  AsmReloc *r = calloc((size_t)n, sizeof *r);
  if (!r)
    FAIL("out of memory");
  for (int i = 0; i < n; i++) {
    AsmRelocOut o;
    memset(&o, 0, sizeof o);
    CL_AsmRelocAt(ptr, i, &o);
    r[i].off = o.off;
    r[i].width = o.width;
    r[i].kind = o.kind;
    r[i].flags = o.flags;
    r[i].addend = o.addend;
    memcpy(r[i].name, o.name, sizeof r[i].name);
    r[i].name[sizeof r[i].name - 1] = 0;
  }
  *out = r;
  return n;
aiwn_fail:
  return 0;
}
static void asm_add_reloc(Be *b, int data_idx, const AsmReloc *r) {
  if (b->nasm_relocs == b->asm_reloc_cap) {
    int cap = b->asm_reloc_cap ? b->asm_reloc_cap * 2 : 8;
    void *p = realloc(b->asm_relocs, (size_t)cap * sizeof *b->asm_relocs);
    if (!p)
      FAIL("out of memory");
    b->asm_relocs = p;
    b->asm_reloc_cap = cap;
  }
  b->asm_relocs[b->nasm_relocs].data_idx = data_idx;
  b->asm_relocs[b->nasm_relocs].r = *r;
  b->nasm_relocs++;
aiwn_fail:
  return;
}
static void asm_write_patch(unsigned char *site, int width, int64_t value) {
  uint64_t u = (uint64_t)value;
  for (int i = 0; i < width; i++)
    site[i] = (unsigned char)(u >> (8 * i));
}
// AIWN: resolve a blob relocation exactly like the oracle's AOT/JIT finalizer
// (lib.rs:3245-3323).  `site` is the absolute patch address, `base` the code
// blob base, `blob_base` the data blob base.
static void asm_resolve_reloc(Be *b, const AsmReloc *r, unsigned char *site,
                              int64_t base, int64_t blob_base) {
  if (r->kind == AIWN_ASM_RELOC_EXPORT) {
    // AIWN: label definitions have width 0 and no patch site.
    if (!b->is_aot)
      CL_AsmAddExport(r->name, (uint64_t)(blob_base + r->addend),
                      (r->flags & AIWN_ASM_RELOC_F_EXPORT) != 0);
    return;
  }
  int w = r->width;
  if (w <= 0 || w > 8)
    FAIL("asm reloc width %d out of range", w);
  int has_name = r->name[0] != 0;
  if (b->is_aot && has_name &&
      (r->kind == AIWN_ASM_RELOC_ABS || r->kind == AIWN_ASM_RELOC_REL)) {
    memset(site, 0, (size_t)w);
    aiwn_flush_code(site, (size_t)w);
    int64_t iet = r->kind == AIWN_ASM_RELOC_REL ? AIWN_IET_REL_I32
                  : w == 4                      ? AIWN_IET_ASM_IMM32
                                                : AIWN_IET_ASM_IMM64;
    // AIWN: HolyC computes `rip = site - machine_code`, and machine_code is
    // the EXEC pointer, so publish the EXEC alias of the patch site.  The
    // zeroing above was made through `site` (the RW alias).
    CL_AotAsmRelocAdd(aiwn_publish_code_ptr(site), r->name, r->addend, iet, w);
    if (cl_debug())
      fprintf(stderr, "asm aot reloc site=%#lx name='%s' iet=%lld w=%d\n",
              (unsigned long)(uintptr_t)site, r->name, (long long)iet, w);
    return;
  }
  int64_t s = r->addend;
  if (r->kind == AIWN_ASM_RELOC_LOCAL) {
    s += blob_base;
    if (r->flags & AIWN_ASM_RELOC_F_REL)
      s -= (int64_t)(uintptr_t)site + w;
  } else if (r->kind == AIWN_ASM_RELOC_REL) {
    s -= (int64_t)(uintptr_t)site + w;
  } else if (r->kind == AIWN_ASM_RELOC_FRAME) {
    s = -s;
  }
  (void)base;
  asm_write_patch(site, w, s);
  aiwn_flush_code(site, (size_t)w);
  if (cl_debug())
    fprintf(stderr,
            "asm reloc site=%#lx kind=%d flags=%#x addend=%#lx -> %#lx\n",
            (unsigned long)(uintptr_t)site, r->kind, r->flags,
            (unsigned long)r->addend, (unsigned long)s);
aiwn_fail:
  return;
}
// AIWN: encode the same inline-asm header the oracle's x64 emitter understands
// (RawAsmBytes); MIR's emitter strips it and reports the patch sites.
static unsigned char *asm_encode_inline(const AsmReloc *relocs, int n,
                                        const unsigned char *body, size_t len,
                                        size_t *out_len) {
  size_t cap = 12 + len, used = 0;
  for (int i = 0; i < n; i++)
    cap += 20 + strlen(relocs[i].name) + 1;
  unsigned char *p = malloc(cap);
  if (!p)
    FAIL("out of memory");
  memcpy(p, "AIWN", 4);
  used = 4;
  uint32_t hdr[2] = {(uint32_t)n, (uint32_t)len};
  memcpy(p + used, hdr, sizeof hdr);
  used += sizeof hdr;
  for (int i = 0; i < n; i++) {
    const AsmReloc *r = &relocs[i];
    size_t nl = strlen(r->name) + 1;
    uint32_t off = r->off, nlen = (uint32_t)nl;
    uint64_t addend = (uint64_t)r->addend;
    memcpy(p + used, &off, 4);
    used += 4;
    p[used++] = r->width;
    p[used++] = r->kind;
    p[used++] = r->flags;
    p[used++] = 0;
    memcpy(p + used, &addend, 8);
    used += 8;
    memcpy(p + used, &nlen, 4);
    used += 4;
    memcpy(p + used, r->name, nl);
    used += nl;
  }
  memcpy(p + used, body, len);
  used += len;
  *out_len = used;
  return p;
aiwn_fail:
  return NULL;
}

static MIR_reg_t reg_slot(Be *b, RegMap *map, int64_t id, MIR_type_t ty) {
  for (int i = 0; i < map->n; i++)
    if (map->ids[i] == id)
      return map->v[i];
  if (map->n == map->cap) {
    int cap = map->cap ? map->cap * 2 : 16;
    MIR_reg_t *v = realloc(map->v, (size_t)cap * sizeof *v);
    int64_t *ids = realloc(map->ids, (size_t)cap * sizeof *ids);
    if (!v || !ids)
      FAIL("out of memory");
    map->v = v;
    map->ids = ids;
    map->cap = cap;
  }
  map->ids[map->n] = id;
  map->v[map->n] = new_reg(b, ty);
  return map->v[map->n++];
aiwn_fail:
  return 0;
}

// ---------------------------------------------------------------------------
// Imports / named calls
// ---------------------------------------------------------------------------
static MIR_item_t get_import(Be *b, const char *name, void *addr) {
  for (int i = 0; i < b->nimports; i++)
    if (!strcmp(b->imports[i].name, name)) {
      if (addr && !b->imports[i].addr) {
        b->imports[i].addr = addr;
        MIR_load_external(b->ctx, name, addr);
      }
      return b->imports[i].item;
    }
  if (b->nimports == b->importcap) {
    int cap = b->importcap ? b->importcap * 2 : 16;
    void *p = realloc(b->imports, (size_t)cap * sizeof *b->imports);
    if (!p)
      FAIL("out of memory");
    b->imports = p;
    b->importcap = cap;
  }
  MIR_item_t it = MIR_new_import(b->ctx, name);
  b->imports[b->nimports].name = strdup(name);
  b->imports[b->nimports].m = NULL;
  b->imports[b->nimports].addr = addr;
  b->imports[b->nimports].item = it;
  b->nimports++;
  if (addr)
    MIR_load_external(b->ctx, name, addr);
  return it;
aiwn_fail:
  return 0;
}
static const char *known_call_name(Be *b, uint64_t addr) {
  for (int i = 0; i < b->ncall_targets; i++)
    if (b->call_targets[i].addr == addr)
      return b->call_targets[i].name;
  if (b->ncall_targets == b->callcap) {
    int cap = b->callcap ? b->callcap * 2 : 16;
    void *p = realloc(b->call_targets, (size_t)cap * sizeof *b->call_targets);
    if (!p)
      FAIL("out of memory");
    b->call_targets = p;
    b->callcap = cap;
  }
  char name[64];
  snprintf(name, sizeof name, "__call_%llx_%d", (unsigned long long)addr,
           b->ncall_targets);
  b->call_targets[b->ncall_targets].name = strdup(name);
  b->call_targets[b->ncall_targets].addr = addr;
  b->ncall_targets++;
  return b->call_targets[b->ncall_targets - 1].name;
aiwn_fail:
  return NULL;
}
static const char *short_name(Be *b, CCodeMisc *m) {
  for (int i = 0; i < b->nshorts; i++)
    if (b->shorts[i].m == m)
      return b->shorts[i].name;
  if (b->nshorts == b->shortcap) {
    int cap = b->shortcap ? b->shortcap * 2 : 16;
    void *p = realloc(b->shorts, (size_t)cap * sizeof *b->shorts);
    if (!p)
      FAIL("out of memory");
    b->shorts = p;
    b->shortcap = cap;
  }
  char name[64];
  snprintf(name, sizeof name, "__shortcall_%d", b->nshorts);
  b->shorts[b->nshorts].name = strdup(name);
  b->shorts[b->nshorts].m = m;
  b->nshorts++;
  return b->shorts[b->nshorts - 1].name;
aiwn_fail:
  return NULL;
}
static CCodeMisc *short_by_name(Be *b, const char *name) {
  for (int i = 0; i < b->nshorts; i++)
    if (!strcmp(b->shorts[i].name, name))
      return b->shorts[i].m;
  return NULL;
}

// AIWN: signatures of compiled HolyC functions, keyed by entry address.  A
// call through a function pointer (IC_I64) has no CHashFun on its callee node,
// but the host ABI still needs the callee's typed prototype: an F64 parameter
// lives in XMM only, and a varargs body expects argc in %ah.  C-import thunks
// are never entered here, so they keep the legacy uniform-i64 ABI.
typedef struct {
  uint64_t addr;    // 0 means empty
  uint64_t f64mask; // bit i: parameter i is MIR_T_D
  uint32_t nargs;
  uint8_t vararg;
} FnSig;
static _Thread_local FnSig *aiwn_fnsigs;
static _Thread_local size_t aiwn_fnsig_cap, aiwn_fnsig_n;
static size_t fnsig_hash(uint64_t addr, size_t mask) {
  uint64_t x = addr >> 4;
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ULL;
  return (size_t)((x ^ (x >> 33)) & (uint64_t)mask);
}
static void fnsig_grow(void) {
  size_t cap = aiwn_fnsig_cap ? aiwn_fnsig_cap * 2 : 64;
  FnSig *p = calloc(cap, sizeof *p);
  if (!p)
    FAIL("out of memory");
  for (size_t i = 0; i < aiwn_fnsig_cap; i++) {
    FnSig s = aiwn_fnsigs[i];
    if (!s.addr)
      continue;
    size_t h = fnsig_hash(s.addr, cap - 1);
    while (p[h].addr)
      h = (h + 1) & (cap - 1);
    p[h] = s;
  }
  free(aiwn_fnsigs);
  aiwn_fnsigs = p;
  aiwn_fnsig_cap = cap;
aiwn_fail:
  return;
}
static void fnsig_add(uint64_t addr, int nargs, uint64_t f64mask, int vararg) {
  if (!addr)
    return;
  if ((aiwn_fnsig_n + 1) * 10 >= aiwn_fnsig_cap * 7)
    fnsig_grow();
  size_t mask = aiwn_fnsig_cap - 1, h = fnsig_hash(addr, mask);
  while (aiwn_fnsigs[h].addr && aiwn_fnsigs[h].addr != addr)
    h = (h + 1) & mask;
  if (!aiwn_fnsigs[h].addr)
    aiwn_fnsig_n++;
  aiwn_fnsigs[h].addr = addr;
  aiwn_fnsigs[h].f64mask = f64mask;
  aiwn_fnsigs[h].nargs = nargs > 0 ? (uint32_t)nargs : 0;
  aiwn_fnsigs[h].vararg = vararg != 0;
}
static const FnSig *fnsig_find(uint64_t addr) {
  if (!addr || !aiwn_fnsig_cap)
    return NULL;
  size_t mask = aiwn_fnsig_cap - 1, h = fnsig_hash(addr, mask);
  while (aiwn_fnsigs[h].addr) {
    if (aiwn_fnsigs[h].addr == addr)
      return &aiwn_fnsigs[h];
    h = (h + 1) & mask;
  }
  return NULL;
}
static MIR_item_t get_proto_ex(Be *b, int nargs, const int *isf, int retf,
                               int vararg_p) {
  MIR_type_t rt = retf ? MIR_T_D : MIR_T_I64, *res = &rt;
  MIR_var_t vars[128];
  char names[128][16];
  if (nargs > 128)
    FAIL("too many call arguments");
  for (int i = 0; i < nargs; i++) {
    vars[i].type = (isf && isf[i]) ? MIR_T_D : MIR_T_I64;
    vars[i].name = names[i];
    vars[i].size = 0;
  }
  for (int i = 0; i < nargs; i++)
    snprintf(names[i], sizeof names[i], "a%d", i);
  static _Thread_local int seq;
  char name[32];
  snprintf(name, sizeof name, "p%d", seq++);
  return vararg_p
             ? MIR_new_vararg_proto_arr(b->ctx, name, 1, res, (size_t)nargs,
                                        vars)
             : MIR_new_proto_arr(b->ctx, name, 1, res, (size_t)nargs, vars);
aiwn_fail:
  return 0;
}
static MIR_item_t get_proto(Be *b, int nargs, const int *isf, int retf) {
  return get_proto_ex(b, nargs, isf, retf, 0);
}
// AIWN: `name` is the callee's stable symbol identity (used by the inlining
// pass); `site_name` is the AOT short-ref call-site symbol.  The two differ
// for short calls: the site name is a per-compile placeholder token, not a
// function identity.  AOT call sites carry the AOT namespace bit so a JIT
// candidate body can never be embedded into an AOT blob (and vice versa).
static MIR_insn_t emit_call(Be *b, const char *name, const char *site_name,
                            MIR_item_t proto, MIR_op_t callee, MIR_reg_t result,
                            MIR_reg_t *args, int nargs) {
  int nops = 2 + (result ? 1 : 0) + nargs;
  MIR_op_t *ops = opbuf(b, nops);
  int k = 0;
  ops[k++] = MIR_new_ref_op(b->ctx, proto);
  ops[k++] = callee;
  if (result)
    ops[k++] = rop(result);
  for (int i = 0; i < nargs; i++)
    ops[k++] = rop(args[i]);
  MIR_insn_t in = emit_arr(b, MIR_CALL, nops, ops);
  if (name)
    in->aiwn_name = _MIR_uniq_string(b->ctx, name);
  if (site_name)
    in->aiwn_site_name = _MIR_uniq_string(b->ctx, site_name);
  // AIWN: keep JIT and AOT bodies in disjoint inline namespaces.  The name is
  // a symbol identity, never a code address; the AOT bit only prevents a JIT
  // thunk from being matched by (or inlined into) an AOT blob.
  in->aiwn_aot = b->is_aot;
  return in;
}

#if AIWN_ARCH_WASM
static int wasm_may_branch_backward(MIR_insn_t insn) {
  if (insn->code == MIR_JMPI)
    return 1;
  if (!MIR_any_branch_code_p(insn->code))
    return 0;
  for (size_t i = 0; i < insn->nops; ++i) {
    MIR_op_t op = insn->ops[i];
    if (op.mode == MIR_OP_LABEL && op.u.label->data == op.u.label)
      return 1;
  }
  return 0;
}

static void wasm_poll_before(Be *b, MIR_insn_t branch, MIR_insn_t poll) {
  MIR_aiwn_set_insn_line(poll, branch->aiwn_line);
  MIR_insert_insn_before(b->ctx, b->func, branch, poll);
}

static void wasm_watch_jit_loops(Be *b) {
#if defined(__EMSCRIPTEN__)
  if (b->is_aot)
    return;
  int64_t poll = (intptr_t)CL_SymValByName("AiwnWasmBreakCheck");
  int64_t yield = (intptr_t)CL_SymValByName("Yield");
  int64_t poll_flag = AiwnWasmPollFlagAddr();
  if (!poll || !yield || !poll_flag)
    return;

  MIR_item_t proto = NULL;
  MIR_reg_t pending = 0, result = 0;
  MIR_context_t ctx = b->ctx;
  for (MIR_insn_t insn = DLIST_HEAD(MIR_insn_t, b->mf->insns); insn;
       insn = DLIST_NEXT(MIR_insn_t, insn)) {
    if (insn->code == MIR_LABEL)
      insn->data = insn;
    if (!wasm_may_branch_backward(insn))
      continue;

    if (!proto) {
      proto = get_proto(b, 0, NULL, 0);
      pending = new_i64(b);
      result = new_i64(b);
    }

    /* Timer-driven shared-memory epoch poll: aiwn_clock_thread sets
     * aiwn_wasm_poll_flag only if the main thread has gone >=50ms without
     * yielding (or keydown sets it immediately on Ctrl+Alt+C/X).  Hot loops
     * execute only 1 byte load + 1 predicted-taken branch with zero counter. */
    MIR_label_t done = MIR_new_label(ctx);
    wasm_poll_before(b, insn, MIR_new_insn(ctx, MIR_MOV, rop(pending),
        MIR_new_mem_op(ctx, MIR_T_U8, poll_flag, 0, 0, 1)));
    wasm_poll_before(b, insn, MIR_new_insn(ctx, MIR_BF, lop(b, done),
                                            rop(pending)));

    MIR_op_t call_ops[] = {MIR_new_ref_op(ctx, proto), iop(poll), rop(result)};
    MIR_insn_t call = MIR_new_insn_arr(ctx, MIR_CALL, 3, call_ops);
    call->aiwn_name = _MIR_uniq_string(ctx, "AiwnWasmBreakCheck");
    wasm_poll_before(b, insn, call);
    wasm_poll_before(b, insn, MIR_new_insn(ctx, MIR_BF, lop(b, done),
                                            rop(result)));
    call_ops[1] = iop(yield);
    wasm_poll_before(b, insn, MIR_new_insn_arr(ctx, MIR_CALL, 3, call_ops));
    wasm_poll_before(b, insn, done);
  }
  for (MIR_insn_t insn = DLIST_HEAD(MIR_insn_t, b->mf->insns); insn;
       insn = DLIST_NEXT(MIR_insn_t, insn))
    if (insn->code == MIR_LABEL)
      insn->data = NULL;
#else
  (void)b;
#endif
}
#endif

// ---------------------------------------------------------------------------
// Code sink: one allocator for code + data blob, all inside the Aiwnios heap.
// ---------------------------------------------------------------------------
typedef struct {
  CHeapCtrl *heap;
  void *exec;
  unsigned char *write;
  size_t extra; // bytes reserved after generated code for the data blob
  size_t total;
  size_t data_off; // blob offset where the data area starts (16-aligned)
} Sink;
static uint8_t *aiwn_code_sink(size_t len, void *ud) {
  Sink *s = ud;
  s->data_off = align_up(len, 16);
  size_t total = s->data_off + s->extra;
  /* AIWN: MIR aligns its RIP-relative constant pool to 16 bytes relative to
     the pointer returned here.  Legacy xorpd/movdqa encode a 16-byte-aligned
     memory operand, so the AOT blob's code base must itself be 16-aligned;
     otherwise the WinMgr task faults in LowPass1's MIR_DNEG. */
  size_t alloc = total + 16;
  void *exec = CL_CodeAlloc(s->heap, (int64_t)alloc);
  if (!exec)
    return NULL;
  unsigned char *raw = (unsigned char *)CL_CodeWritePtr(exec);
  size_t pad = (16 - ((uintptr_t)raw & 15)) & 15;
  s->write = raw + pad;
  s->exec = aiwn_publish_code_ptr(s->write);
  s->total = total;
  memset(s->write, 0, total);
  return s->write;
}

// AIWN: MIR can emit straight into a caller-provided RWX buffer, eliminating
// the temporary result_code buffer and the per-function code memcpy.  The
// capacity comes from MIR's own size estimate; data follows code in the same
// slab allocation, as in the oracle's colocated data model.
static uint8_t *aiwn_code_reserve(size_t capacity, size_t *actual_capacity,
                                  void *ud) {
  Sink *s = ud;
  size_t alloc = capacity + s->extra + 16;
  void *exec = CL_CodeAlloc(s->heap, (int64_t)alloc);
  if (!exec)
    return NULL;
  unsigned char *raw = (unsigned char *)CL_CodeWritePtr(exec);
  size_t pad = (16 - ((uintptr_t)raw & 15)) & 15;
  s->write = raw + pad;
  s->exec = aiwn_publish_code_ptr(s->write);
  s->total = capacity + s->extra;       // provisional; fixed after generation
  s->data_off = align_up(capacity, 16); // provisional
  memset(s->write, 0, capacity + s->extra);
  if (actual_capacity)
    *actual_capacity = capacity;
  return s->write;
}

static void ap(Be *b, MIR_insn_t in) {
  MIR_append_insn(b->ctx, b->func, in);
}

// ---------------------------------------------------------------------------
// compile_impl
// ---------------------------------------------------------------------------
// AIWN: statement/expression compiles have no CCmpCtrl::cur_fun, so
// CL_CurFuncName is empty.  Give those compiles a stable synthetic name from
// their first IR source line for diagnostics only -- MIR's own function name
// stays "fn", and no generated code or symbol identity depends on this string.
static const char *aiwn_compile_dbg_name(const char *name,
                                         const CLIrArray *ir, uint32_t n) {
  static _Thread_local char buf[64];
  if (name && *name)
    return name;
  int64_t line = 0;
  for (uint32_t i = 1; i < n; i++)
    if (CL_IrNode(ir, i)->line) {
      line = CL_IrNode(ir, i)->line;
      break;
    }
  if (line)
    snprintf(buf, sizeof buf, "__stmt_%lld", (long long)line);
  else
    snprintf(buf, sizeof buf, "__stmt");
  return buf;
}

// AIWN: one long-lived MIR context for the whole process, like the Rust
// backend's per-thread ReuseState.  Per-compile MIR_init/MIR_finish freed the
// item memory that live reloc slots and import registrations point into
// (ASAN: heap-use-after-free in SysSymImportsResolve), and it paid context
// setup on every one of ~27k bootstrap compiles.
static _Thread_local MIR_context_t aiwn_tls_ctx;
static _Thread_local int aiwn_tls_ready;
static MIR_context_t aiwn_mir_ctx(void) {
  if (!aiwn_tls_ready) {
    aiwn_tls_ctx = MIR_init();
    MIR_set_error_func(aiwn_tls_ctx, aiwn_mir_error);
    MIR_gen_init(aiwn_tls_ctx);
    aiwn_tls_ready = 1;
  }
  return aiwn_tls_ctx;
}

/* Set only in WASM-emit builds while an AOT bundle is being produced;
   declared unconditionally because compile_impl's success check reads it
   on every target (it is always 0 for native backends). */
static int aiwn_aot_bundle;
#if AIWN_WASM_EMIT
/* AOT images are one WebAssembly module: all compiled functions are emitted
   into a bundle, installed at a fixed table base, and share one data segment
   at the fixed AOT arena.  Function values are therefore stable constants. */
#define AIWN_WASM_BUNDLE_BASE UINT64_C(1048576)

typedef struct { char *name; uint64_t index; } AiwnWasmFun;
static AiwnWasmFun *aiwn_funcs;
static int aiwn_funcs_n, aiwn_funcs_cap;

void CL_AotBundleBegin(void) {
  aiwn_aot_bundle = 1;
  aiwn_funcs_n = 0;
  AiwnWasmDataMark();
  MIR_wasm_bundle_begin(aiwn_mir_ctx(), AIWN_WASM_BUNDLE_BASE,
                        MIR_WASM_EMIT_TABLE64 | MIR_WASM_EMIT_RUNTIME_STACK |
                        MIR_WASM_EMIT_SHARED_MEMORY);
}
int CL_AotBundleActive(void) { return aiwn_aot_bundle; }
uint64_t CL_AotBundleBase(void) { return AIWN_WASM_BUNDLE_BASE; }
void CL_AotFuncAdd(const char *name, uint64_t index) {
  if (!name || !*name)
    return;
  for (int i = 0; i < aiwn_funcs_n; i++)
    if (!strcmp(aiwn_funcs[i].name, name)) {
      aiwn_funcs[i].index = index;
      return;
    }
  if (aiwn_funcs_n == aiwn_funcs_cap) {
    int nc = aiwn_funcs_cap ? aiwn_funcs_cap * 2 : 64;
    AiwnWasmFun *nf = realloc(aiwn_funcs, (size_t)nc * sizeof *nf);
    if (!nf)
      return;
    aiwn_funcs = nf;
    aiwn_funcs_cap = nc;
  }
  aiwn_funcs[aiwn_funcs_n].name = strdup(name);
  aiwn_funcs[aiwn_funcs_n].index = index;
  aiwn_funcs_n++;
}
int CL_AotFuncCount(void) { return aiwn_funcs_n; }
const char *CL_AotFuncName(int k) {
  return k >= 0 && k < aiwn_funcs_n ? aiwn_funcs[k].name : "";
}
uint64_t CL_AotFuncIndex(int k) {
  return k >= 0 && k < aiwn_funcs_n ? aiwn_funcs[k].index : 0;
}
uint8_t *CL_AotBundleFinish(size_t *len, int *nfuncs) {
  aiwn_aot_bundle = 0;
  /* The bytes are [start, used); their baked addresses are arena+start+off,
     so the active data segment must be placed at arena+start. */
  return MIR_wasm_bundle_finish(
      aiwn_mir_ctx(),
      (uint64_t)(uintptr_t)AiwnWasmDataBase() + AiwnWasmDataStart(),
      (uint8_t *)AiwnWasmDataBase() + AiwnWasmDataStart(),
      AiwnWasmDataUsed() - AiwnWasmDataStart(), len, nfuncs);
}

/* Named relocation slots of the current AOT compile.  At load the image
   re-registers each slot so symbol resolution fills it with the value of the
   symbol in *that* process (image table indices are meaningless there). */
typedef struct {
  char *name;
  void *address;
} AiwnWasmSlot;
static AiwnWasmSlot *aiwn_slots;
static int aiwn_slots_n, aiwn_slots_cap;

void CL_AotSlotReset(void) { aiwn_slots_n = 0; }
void CL_AotSlotAdd(const char *name, void *address) {
  /* Unnamed slots are still recorded: the image must be able to zero them at
     load, otherwise a build-process pointer written during the build survives
     into the new process (this is how a stale task pointer reached MAlloc). */
  if (!address)
    return;
  if (aiwn_slots_n == aiwn_slots_cap) {
    int nc = aiwn_slots_cap ? aiwn_slots_cap * 2 : 64;
    AiwnWasmSlot *ns = realloc(aiwn_slots, (size_t)nc * sizeof *ns);
    if (!ns)
      return;
    aiwn_slots = ns;
    aiwn_slots_cap = nc;
  }
  aiwn_slots[aiwn_slots_n].name = strdup(name);
  aiwn_slots[aiwn_slots_n].address = address;
  aiwn_slots_n++;
}
int CL_AotSlotCount(void) { return aiwn_slots_n; }
const char *CL_AotSlotName(int k) {
  return k >= 0 && k < aiwn_slots_n ? aiwn_slots[k].name : "";
}
void *CL_AotSlotAddress(int k) {
  return k >= 0 && k < aiwn_slots_n ? aiwn_slots[k].address : NULL;
}
#endif


static char *compile_impl(CCmpCtrl *cc, int64_t *res_sz, char **dbg_info,
                          CHeapCtrl *heap) {
  CLFuncInfo info;
  CL_GetFuncInfo(cc, &info);
  CLIrArray arr = CL_IrArrayBuild(cc);
  if (!arr.order || !arr.chunks || arr.n_order <= 0)
    FAIL("IR view empty");
#define FLAT_AT(i) CL_IrNode(&arr, (uint32_t)(i))
#define FLAT_PREV(i) CL_IrNode(&arr, CL_IrPrevExec(&arr, (uint32_t)(i)))
  int n = arr.n_order;

  if (cl_debug())
    fprintf(stderr, "CL compile aot=%d fun='%s' argc=%lld\n", info.is_aot,
            aiwn_compile_dbg_name(info.is_aot ? CL_AotFunName(cc)
                                              : CL_CurFuncName(cc),
                                  &arr, (uint32_t)n),
            (long long)info.param_count);

  int has_pinned = 0, regvar_regs[AIWN_MAX_REG_VAR + 1] = {0}, label_nodes = 0;
  int64_t statics_size = 0, dbg_min = 0, dbg_max = 0;
  for (int i = 1; i < n; i++) {
    const CLFlatNode *nd = FLAT_AT(i);
    if (nd->op == IC_LABEL && CL_NODE_MISC(nd))
      label_nodes++;
    if ((nd->op == IC_IREG || nd->op == IC_FREG) &&
        nd->integer == (uint64_t)AIWN_PINNED_R15)
      has_pinned = 1;
    if (nd->op == IC_FS || nd->op == IC_GS)
      has_pinned = 1;
    if (nd->op == IC_IREG || nd->op == IC_FREG) {
      int64_t id = (int64_t)nd->integer, r = -1;
      if (id < AIWN_REGVAR_BASE) {
        int64_t k = AIWN_REGVAR_BASE - id;
        if (k >= 0 && k <= AIWN_MAX_REG_VAR)
          r = (int)k;
      }
      /* AIWN: R10/R11 are MIR's default scratch temps, but MIR relocates them
         per function when a global func reg pins one (see mir-gen.c), so they
         can be used as physical reg vars like any other GPR.  x28 is the TLS
         pointer on aarch64 and is never a reg var (aiwn_regvar_valid). */
      if (r >= 0 && aiwn_regvar_valid(r) && r != 4 && r != 5)
        regvar_regs[r] = 1;
    }
    if (nd->op == __IC_STATICS_SIZE && (int64_t)nd->integer > statics_size)
      statics_size = (int64_t)nd->integer;
    if (nd->line) {
      int64_t ln = nd->line;
      if (!dbg_min || ln < dbg_min)
        dbg_min = ln;
      if (ln > dbg_max)
        dbg_max = ln;
    }
  }
  int *nodes = malloc((size_t)n * sizeof *nodes);
  int nnodes = 0;
  for (uint32_t w = 1; w < (uint32_t)n; w++)
    if (arr.order[w])
      nodes[nnodes++] = (int)w;
  if (aiwn_env_flatdump()) { // AIWN: temporary flat-chain debug
    fprintf(stderr, "FLAT[%s]:", CL_CurFuncName(cc));
    for (int i = 0; i < nnodes; i++) {
      const CLFlatNode *dn = FLAT_AT(nodes[i]);
      if (dn->op == IC_IREG || dn->op == IC_FREG)
        fprintf(stderr, " %d(ireg=%lld)", dn->op, (long long)dn->integer);
      else
        fprintf(stderr, " %d", dn->op);
    }
    fprintf(stderr, "\n");
  }

  // Fast path: a single IC_NOP returns 0.
  if (!AIWN_ARCH_WASM && !AIWN_WASM_HCRT_C && nnodes == 1 && FLAT_AT(nodes[0])->op == IC_NOP) {
    // AIWN: x86 `xor eax,eax; ret` vs AArch64 `mov w0,#0; ret`.  This is one
    // of the few places where the backend writes machine bytes directly, so
    // it needs the same arch switch as the MIR emitters.
#if AIWN_CAP_RAW_NOP_AARCH64
    static const unsigned char nop_bytes[8] = {0x00, 0x00, 0x80, 0x52,
                                               0xc0, 0x03, 0x5f, 0xd6};
#else
    static const unsigned char nop_bytes[3] = {0x31, 0xc0, 0xc3};
#endif
    void *exec = CL_CodeAlloc(heap, (int64_t)sizeof nop_bytes);
    if (!exec)
      FAIL("code allocation failed");
    unsigned char *p = (unsigned char *)CL_CodeWritePtr(exec);
    memcpy(p, nop_bytes, sizeof nop_bytes);
    if (res_sz)
      *res_sz = (int64_t)sizeof nop_bytes;
    if (dbg_info)
      dbg_info[0] = (char *)exec;
    free(nodes);
    return (char *)exec;
  }

  Be b;
  memset(&b, 0, sizeof b);
  b.ctx = aiwn_mir_ctx();
  b.ir = &arr;
  b.n = n;
  b.is_aot = info.is_aot != 0;
  b.aot_fun_name =
      b.is_aot ? (const char *)(uintptr_t)cc->backend_user_data0 : NULL;
  b.strings_on_heap = info.strings_on_heap != 0;
  b.frame_size = info.frame_size > 0 ? (int)info.frame_size : 0;
  b.statics_idx = SIZE_MAX;
  // AIWN: an F64 result is returned in XMM0 (SysV) AND RAX (the i64 bit
  // pattern TempleOS leaves in the last-expression register).
  b.ret_f64 = fun_ret_f64(declared_fun(&b, cc));

  // ---- MIR module (data items are created inside it) -------------------
  b.mod = MIR_new_module(b.ctx, "aiwn");
  aiwn_open_ctx = b.ctx;

  // ---- data layout ----------------------------------------------------
  if (statics_size > 0) {
    DataItem *d = data_add(&b, DK_BYTES, 8, NULL);
    data_push(&b, d, NULL, (size_t)statics_size);
    memset(d->bytes, 0, d->len);
    b.statics_idx = b.ndata - 1;
  }
  for (int k = 0; k < nnodes; k++) {
    const CLFlatNode *nd = FLAT_AT(nodes[k]);
    if (nd->op == IC_STR && !b.strings_on_heap && CL_NODE_MISC(nd) &&
        find_data(&b, DK_BYTES, (CCodeMisc *)CL_NODE_MISC(nd)) < 0) {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      DataItem *d = data_add(&b, DK_BYTES, 1, m);
      int64_t len = CL_MiscStrLen(m);
      if (len > 0 && CL_MiscStr(m))
        data_push(&b, d, CL_MiscStr(m), (size_t)len);
    }
    if (nd->op == IC_RELOC && CL_NODE_MISC(nd) &&
        find_data(&b, DK_RELOC, (CCodeMisc *)CL_NODE_MISC(nd)) < 0) {
      DataItem *d = data_add(&b, DK_RELOC, 8, (CCodeMisc *)CL_NODE_MISC(nd));
      data_push(&b, d, NULL, 8);
      memset(d->bytes + d->len - 8, 0, 8);
    }
  }
  {
    for (int k = 0; k < nnodes; k++) {
      const CLFlatNode *nd = FLAT_AT(nodes[k]);
      if (nd->op == IC_GLOBAL && CL_NODE_MISC(nd)) {
        CHashGlblVar *g = (CHashGlblVar *)CL_NODE_MISC(nd);
        int kind = CL_GlobalKind(g);
        void *p = CL_GlobalPtr(g);
        if ((kind == 2 && (b.is_aot || !p)) ||
            (kind == 1 && !aiwn_valid_call_target(p, b.is_aot))) {
          CCodeMisc *m = CL_GlobalRelocMisc(cc, g);
          if (m && find_data(&b, DK_RELOC, m) < 0) {
            DataItem *d = data_add(&b, DK_RELOC, 8, m);
            data_push(&b, d, NULL, 8);
            memset(d->bytes + d->len - 8, 0, 8);
          }
        }
      }
    }
  }
  if (b.is_aot) {
    for (int k = 0; k < nnodes; k++) {
      const CLFlatNode *nd = FLAT_AT(nodes[k]);
      if ((nd->op == IC_BOUNDED_SWITCH || nd->op == IC_UNBOUNDED_SWITCH) &&
          CL_NODE_MISC(nd)) {
        CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
        int64_t cnt = CL_MiscJmpCount(m);
        if (cnt > 0 && find_data(&b, DK_JMPTAB, m) < 0) {
          DataItem *d = data_add(&b, DK_JMPTAB, 8, m);
          data_push(&b, d, NULL, (size_t)cnt * 8);
          memset(d->bytes + d->len - (size_t)cnt * 8, 0, (size_t)cnt * 8);
        }
      }
    }
  }
  AIWN_PROPAGATE(); // data_add()/data_push() failures during layout
  // AIWN: data layout is computed AFTER the IR walk.  IC_SHORT_ADDR adds a
  // DK_SHORT item while lowering (see case IC_SHORT_ADDR), i.e. after this
  // point; assigning offsets earlier left that item at off=0 and made its
  // finalization overwrite the string/reloc items at the start of the blob.

  // ---- MIR module / function ------------------------------------------
  // AIWN: the host ABI passes F64 parameters in XMM registers only.  Use the
  // declared parameter types on both sides of a call; no GPR shadow argument
  // is emitted for a float.  RAX remains the primary (i64 bit-pattern) return.
  // AIWN: MIR returns the i64 bit pattern in RAX (TempleOS last-expression
  // rule); F64 functions additionally publish the same bits in XMM0 with a
  // custom insn just before RET, so host-ABI callers see the SysV result too.
  // AIWN: SysV uses MIR's native two-result RET (I64->RAX, D->XMM0).  Win64
  // rejects nres>1, so publish XMM0 with a custom insn and return RAX only.
  MIR_type_t rts[2] = {MIR_T_I64, MIR_T_D};
  MIR_type_t *rt = rts;
  int nres = 1;
#if !AIWN_WIN64
  if (b.ret_f64)
    nres = 2;
#endif
  int np = info.param_count > 0 ? (int)info.param_count : 1;
  int *praw = flagbuf(&b, np);
  MIR_var_t *vars = calloc((size_t)np, sizeof *vars);
  MIR_reg_t *params = malloc((size_t)np * sizeof *params);
  for (int64_t i = 0; i < info.param_count; i++) {
    char name[24];
    snprintf(name, sizeof name, "arg%lld", (long long)i);
    if (info.has_cur_fun) {
      praw[i] = CL_FunMemberRaw(cc, i);
    } else {
      uint32_t argi = CL_ProArgIndex(cc, i);
      praw[i] =
          argi > 1 && argi < (uint32_t)n ? FLAT_PREV(argi)->raw : RT_I64i;
    }
    vars[i].type = praw[i] == RT_F64 ? MIR_T_D : MIR_T_I64;
    vars[i].name = strdup(name);
    vars[i].size = 0;
  }
  // AIWN: the JIT compiler has cur_fun on its CCmpCtrl; an AOT body gets its
  // stable name from CL_AotSetFunName instead.  "fn" is the anonymous fallback
  // for statement compiles that are not part of a function body.
  const char *fname = b.is_aot ? b.aot_fun_name : CL_CurFuncName(cc);
  /* AOT bodies live in the image's bundle and are never callable in the build
     process.  A JIT compile in the same MIR context must not have its imports
     linked to an AOT function item of the same HolyC name (that item's
     machine_code is a bundle index, not a table address), so give AOT items a
     distinct linkage name. */
  const char *mname = fname && *fname ? fname : "fn";
#if AIWN_WASM_EMIT
  char aot_mname[256];
  if (b.is_aot) {
    snprintf(aot_mname, sizeof aot_mname, "aiwn$aot$%s", mname);
    mname = aot_mname;
  }
#endif
  int vararg_p = info.is_vargs || fun_is_vargs(declared_fun(&b, cc));
  if (vararg_p)
    b.func = MIR_new_vararg_func_arr(b.ctx, mname,
                                     (size_t)nres, rt, (size_t)info.param_count,
                                     vars);
  else
    b.func = MIR_new_func_arr(b.ctx, mname, (size_t)nres, rt,
                              (size_t)info.param_count, vars);
  aiwn_open_func = b.func;
  b.mf = b.func->u.func;
  b.mf->aiwn_aot = b.is_aot;
  for (int64_t i = 0; i < info.param_count; i++) {
    char name[24];
    snprintf(name, sizeof name, "arg%lld", (long long)i);
    params[i] = MIR_reg(b.ctx, name, b.mf);
  }
  free(vars);

  // The data blob lives AFTER the generated code in the same allocation (the
  // sink reserves data_total bytes for it), exactly like the Rust backend's
  // code+data blob.  data_addr() emits MIR_AIWN_BLOB_REF (`lea r, [rip+X]`)
  // per reference; the disp32 is finalized below once code_len is known.
  // Position-independent, so JIT and AOT share one encoding.

  // Frame: ALLOCA gives the base; frame_base = base + frame_size.
  int64_t min_off = 0;
  for (int i = 1; i < n; i++) {
    const CLFlatNode *nd = FLAT_AT(i);
    if (nd->op == IC_BASE_PTR && (int64_t)nd->integer < min_off)
      min_off = (int64_t)nd->integer;
  }
  int neg_span = (int)(-min_off);
  int frame_bytes =
      (int)align_up((size_t)b.frame_size + (size_t)neg_span + 16, 16);
  if (frame_bytes < 16)
    frame_bytes = 16;
  b.frame_alloc = new_i64(&b);
  emit2(&b, MIR_ALLOCA, rop(b.frame_alloc), iop(frame_bytes));
  b.frame_base = new_i64(&b);
  addi(&b, b.frame_base, b.frame_alloc, b.frame_size);

  // Physical pinned regs (global func regs) with shadow slots; save incoming.
  // AIWN: each pinned GPR gets its OWN stack slot, exactly like the oracle's
  // `scratch_slot(b, 8)` saves (lib.rs:1553-1558).  Computing the slot address
  // as `frame_alloc + 16*(r-1)` wrote past the end of the HolyC frame whenever
  // the highest live reg id (e.g. R15 for Fs/Gs) exceeded the number of pinned
  // regs, clobbering the saved RBP/return address.
  for (int r = 0; r <= AIWN_MAX_REG_VAR; r++) {
    // x28 is the TLS pointer; it is never a general-purpose pin on aarch64.
    if (!aiwn_regvar_valid(r))
      continue;
    if (!regvar_regs[r] && !(has_pinned && r == AIWN_PINNED_GPR))
      continue;
    char ln[24];
    const char *rn = aiwn_hard_reg_names[r];
    snprintf(ln, sizeof ln, "pin%d", r);
    MIR_reg_t g = MIR_new_global_func_reg(b.ctx, b.mf, MIR_T_I64, ln, rn);
    MIR_reg_t sh = new_i64(&b);
    emit2(&b, MIR_ALLOCA, rop(sh), iop(8));
    if (b.npins == b.pincap) {
      int cap = b.pincap ? b.pincap * 2 : 8;
      void *p = realloc(b.pins, (size_t)cap * sizeof *b.pins);
      if (!p)
        FAIL("out of memory");
      b.pins = p;
      b.pincap = cap;
    }
    b.pins[b.npins].reg = g;
    b.pins[b.npins].shadow = sh;
    b.pins[b.npins].idx = r;
    b.npins++;
    emit2(&b, MIR_MOV, MIR_new_mem_op(b.ctx, MIR_T_I64, 0, sh, 0, 1), rop(g));
  }
  b.sub_ret = new_i64(&b);
  movi(&b, b.sub_ret, 0);

  // ---- pre-scan control-flow metadata --------------------------------
  // AIWN: one continuation label per IC_SUB_CALL node (oracle
  // lib.rs:1738-1746). The continuation label is placed right after the
  // sub-call's jump, so the IC_SUB_RET dispatch resumes at the call site.
  MIR_label_t *sub_cont_idx = calloc((size_t)nnodes + 1, sizeof *sub_cont_idx);
  b.sub_ids = calloc((size_t)nnodes + 1, sizeof *b.sub_ids);
  if (!b.sub_ids)
    FAIL("out of memory");
  int nsub = 0;
  for (int k = 0; k < nnodes; k++)
    if (FLAT_AT(nodes[k])->op == IC_SUB_CALL) {
      sub_cont_idx[k] = nl(&b, "subcont");
      // AIWN: continuation id = execution ordinal (oracle lib.rs:1741-1742).
      // Precomputed here instead of re-walking the IR at every sub-call/ret.
      b.sub_ids[k] = ++nsub;
    }
  if (label_nodes > 8) {
    int cap = 16;
    while (cap < 2 * label_nodes)
      cap *= 2;
    b.label_map = calloc((size_t)cap, sizeof *b.label_map);
    if (!b.label_map)
      FAIL("out of memory");
    b.label_map_cap = cap;
  }
  for (int k = 0; k < nnodes; k++) {
    const CLFlatNode *nd = FLAT_AT(nodes[k]);
    if (nd->op != IC_LABEL || !CL_NODE_MISC(nd))
      continue;
    CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
    int found = find_label(&b, m);
    if (found < 0) {
      if (b.nlabels == b.labelcap) {
        int cap = b.labelcap ? b.labelcap * 2 : 16;
        void *p = realloc(b.labels, (size_t)cap * sizeof *b.labels);
        if (!p)
          FAIL("out of memory");
        b.labels = p;
        b.labelcap = cap;
      }
      found = b.nlabels++;
      b.labels[found].m = m;
      b.labels[found].label = nl(&b, "prescan");
      if (b.label_map)
        label_map_insert(&b, m, found);
    }
    b.labels[found].last = k;
  }
  MIR_label_t *sc_begin = calloc((size_t)nnodes + 1, sizeof *sc_begin);
  MIR_label_t *sc_after = calloc((size_t)nnodes + 1, sizeof *sc_after);
  int *sc_kind = calloc((size_t)nnodes + 1, sizeof *sc_kind);
  int *sc_op_at = calloc((size_t)nnodes + 1, sizeof *sc_op_at);
  int *sc_op_for_rhs = calloc((size_t)nnodes + 1, sizeof *sc_op_for_rhs);
  MIR_reg_t *sc_phi = calloc((size_t)nnodes + 1, sizeof *sc_phi);
  MIR_label_t *sc_skip = calloc((size_t)nnodes + 1, sizeof *sc_skip);
  {
    int *sim = malloc((size_t)nnodes * sizeof *sim);
    int top = 0;
    for (int k = 0; k < nnodes; k++) {
      const CLFlatNode *nd = FLAT_AT(nodes[k]);
      int pop, push;
      rpn_arity(nd->op, nd->length, &pop, &push);
      if ((nd->op == IC_AND_AND || nd->op == IC_OR_OR) && top >= 2) {
        int rhs = sim[top - 1];
        sc_begin[rhs] = nl(&b, "sc_begin");
        sc_after[rhs] = nl(&b, "sc_after");
        sc_kind[rhs] = nd->op;
        sc_op_for_rhs[rhs] = k + 1;
      }
      if (pop > 0 && pop <= top) {
        int start = sim[top - pop];
        top -= pop;
        for (int j = 0; j < push; j++)
          sim[top++] = start;
      } else
        for (int j = 0; j < push; j++)
          sim[top++] = k;
    }
    free(sim);
    for (int i = 0; i < nnodes; i++)
      if (sc_op_for_rhs[i])
        sc_op_at[sc_op_for_rhs[i] - 1] = i + 1;
    free(sc_op_for_rhs);
  }
  unsigned char *chain = calloc((size_t)n + 1, 1);
  for (int k = 0; k < nnodes; k++) {
    int r = nodes[k];
    if (!is_relcmp(FLAT_AT(r)->op) || r <= 1)
      continue;
    uint32_t nx = CL_IrPrevExec(&arr, (uint32_t)r);
    uint32_t nxt = nx == CL_NODE_NONE ? CL_NODE_NONE
                                     : CL_IrLink(&arr, FLAT_AT(nx)->fwd);
    if (nxt == CL_NODE_NONE || nxt >= (uint32_t)n || !is_relcmp(FLAT_AT(nxt)->op))
      continue;
    uint32_t a1 = CL_IrLink(&arr, FLAT_AT(r)->arg1);
    if (a1 != CL_NODE_NONE && a1 < (uint32_t)n)
      chain[a1] = 1;
  }
  MIR_label_t sub_ret_default = nl(&b, "subret_dflt");
  int sub_ret_default_placed = 0;

  // ---- prologue: parameters -------------------------------------------
  if (info.has_cur_fun) {
    for (int64_t i = 0; i < info.param_count; i++) {
      int64_t off = 0;
      int kind = CL_FunMemberSlot(cc, i, &off), raw = CL_FunMemberRaw(cc, i);
      Val dest;
      if (kind == 0) {
        MIR_reg_t a = new_i64(&b);
        addi(&b, a, b.frame_base, -off);
        dest = val_l(a, raw, 0);
      } else if (kind == 1) {
        int idx = -1;
        for (int p = 0; p < b.npins; p++)
          if (b.pins[p].idx == off)
            idx = p;
        dest = idx >= 0
                   ? val_pin(b.pins[idx].shadow, (int)off, raw, 0)
                   : val_reg(reg_slot(&b, &b.ireg, off, MIR_T_I64), raw, 0);
      } else if (kind == 2) {
        dest = val_reg(reg_slot(&b, &b.freg, off, MIR_T_D), raw, 0);
      } else
        FAIL("bad member slot kind %d for arg %lld", kind, (long long)i);
      // AIWN: keep an F64 parameter in its incoming XMM register; the HolyC
      // frame slot is only materialized if something actually needs its bits.
      if (kind == 0 && fparam_forwardable_raw(praw[i]))
        dest.fparam = fparam_add(&b, off, params[i]);
      else
        store_lvalue(&b, &dest, raw, params[i]);
      if (info.is_vargs && i == info.param_count - 1)
        b.argv_reg = params[i];
    }
  } else {
    int64_t cnt = CL_ProArgCount(cc);
    if (cnt != info.param_count)
      FAIL("prologue arg mismatch %lld vs %lld", (long long)cnt,
           (long long)info.param_count);
    for (int64_t i = 0; i < cnt; i++) {
      uint32_t argi = CL_ProArgIndex(cc, i);
      if (argi == CL_NODE_NONE || argi <= 1 || argi >= (uint32_t)n)
        FAIL("prologue arg dest out of range");
      const CLFlatNode *dn = FLAT_PREV(argi);
      int raw = dn->raw;
      Val dest;
      int forwarded = 0;
      if (dn->op == IC_BASE_PTR) {
        MIR_reg_t a = new_i64(&b);
        addi(&b, a, b.frame_base, -(int64_t)dn->integer);
        dest = val_l(a, raw, 0);
        // AIWN: forward the incoming XMM register instead of spilling it.
        if (fparam_forwardable_raw(praw[i])) {
          dest.fparam = fparam_add(&b, (int64_t)dn->integer, params[i]);
          forwarded = 1;
        }
      } else if (dn->op == IC_IREG) {
        int64_t id = (int64_t)dn->integer;
        int target = -1, idx = -1;
        // AIWN: `reg Rn` parameters arrive encoded like locals (-2000-n, or
        // -1001 for R15), not as the raw physical id.  Decode them here or the
        // argument is stored to a stack slot and never loaded into the GPR.
        if (id < AIWN_REGVAR_BASE && id >= AIWN_REGVAR_BASE - AIWN_MAX_REG_VAR) {
          int k = (int)(AIWN_REGVAR_BASE - id);
          if (aiwn_regvar_valid(k))
            target = k;
        }
        else if (id == AIWN_PINNED_R15)
          target = 15;
        if (target >= 0)
          for (int p = 0; p < b.npins; p++)
            if (b.pins[p].idx == target)
              idx = p;
        dest = idx >= 0 ? val_pin(b.pins[idx].shadow, target, raw, 0)
                        : val_reg(reg_slot(&b, &b.ireg, id, MIR_T_I64), raw, 0);
      } else if (dn->op == IC_FREG) {
        dest = val_reg(reg_slot(&b, &b.freg, (int64_t)dn->integer, MIR_T_D),
                       raw, 0);
      } else
        FAIL("unsupported prologue dest type %d", dn->op);
      if (FLAT_AT(argi)->op == IC_GET_VARGS_PTR)
        b.argv_reg = params[i];
      if (!forwarded)
        store_lvalue(&b, &dest, raw, params[i]);
    }
  }
  // AIWN: a varargs body reads the raw argument words from its frame, so all
  // forwarded F64 parameters must be present there before the body runs.
  if (vararg_p)
    fparam_materialize_all(&b);
  AIWN_PROPAGATE(); // prologue helpers (store_lvalue), pin/reg setup

  // ---- main lowering loop --------------------------------------------
  Val *stack = malloc(((size_t)nnodes + 8) * sizeof *stack);
  int sp = 0;
  for (int k = 0; k < nnodes; k++) {
    int r = nodes[k];
    const CLFlatNode *nd = FLAT_AT(r);
    int ty = nd->op;
    b.line = nd->line;
    AIWN_PROPAGATE(); // a helper used by a previous node failed

    if (sc_op_at[k]) {
      int rhs = sc_op_at[k] - 1;
      if (aiwn_env_scdbg())
        fprintf(stderr, "SC-MERGE at node %d (op %d) rhs=%d phi=%d\n", k, ty,
                rhs, sc_phi[rhs]);
      if (sp < 1)
        FAIL("short-circuit rhs underflow");
      Val rv = stack[--sp];
      // AIWN: MIR has no block params, so the && / || result must be one
      // register that BOTH paths store before the merge label (the oracle
      // merges through a Cranelift block param; lib.rs sc_active).
      MIR_reg_t merged = sc_phi[rhs] ? sc_phi[rhs] : new_i64(&b);
      bini(&b, MIR_NE, merged, ensure_bits(&b, &rv), 0);
      if (sc_kind[rhs] == IC_OR_OR) {
        // ||: the RHS path must jump over the skip code, which carries the
        // true-side constant and could only be placed here (after the RHS).
        emit1(&b, MIR_JMP, lop(&b, sc_after[rhs]));
        ap(&b, sc_skip[rhs]); // the skip label
        movi(&b, merged, 1);
      }
      ap(&b, sc_after[rhs]);
      stack[sp++] = val_r(merged, RT_I64i, (uint32_t)r);
      continue; // the && / || node is already consumed
    }
    if (sc_begin[k]) {
      if (aiwn_env_scdbg())
        fprintf(stderr, "SC-BEGIN at node %d (op %d) kind=%d\n", k, ty,
                sc_kind[k]);
      if (sp < 1)
        FAIL("short-circuit lhs underflow");
      Val lhs = stack[--sp];
      MIR_reg_t c = new_i64(&b);
      bini(&b, MIR_NE, c, ensure_bits(&b, &lhs), 0);
      int is_and = sc_kind[k] == IC_AND_AND;
      MIR_label_t skip = nl(&b, "sc_skip");
      sc_skip[k] = skip;
      MIR_reg_t phi = new_i64(&b);
      sc_phi[k] = phi;
      if (is_and) {
        // &&: c != 0 -> RHS; c == 0 falls into the skip code below.
        MIR_op_t br1[3] = {lop(&b, sc_begin[k]), rop(c), iop(0)};
        emit_arr(&b, MIR_BNE, 3, br1);
        ap(&b, skip);
        movi(&b, phi, 0);
        emit1(&b, MIR_JMP, lop(&b, sc_after[k]));
        ap(&b, sc_begin[k]);
      } else {
        // ||: c != 0 -> skip code (emitted at the merge); c == 0 -> RHS.
        MIR_op_t br1[3] = {lop(&b, skip), rop(c), iop(0)};
        emit_arr(&b, MIR_BNE, 3, br1);
        ap(&b, sc_begin[k]);
      }
    }
    if (ty == IC_LABEL) {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int li = find_label(&b, m);
      if (li >= 0 && b.labels[li].last == k)
        ap(&b, b.labels[li].label);
      sp = 0;
      continue;
    }

    switch (ty) {
    case IC_NOP:
    case __IC_SET_FRAME_SIZE:
    case __IC_ARG:
    case IC_SUB_PROLOG:
      break;
    case IC_LOAD: {
      if (sp < 1)
        FAIL("load underflow");
      Val src = stack[--sp];
      MIR_reg_t ptr = ensure_bits(&b, &src);
      stack[sp++] =
          val_r(load_from(&b, ptr, nd->raw), nd->raw, (uint32_t)r);
      break;
    }
    case IC_STORE: {
      if (sp < 2)
        FAIL("store underflow");
      Val val = stack[--sp], dest = stack[--sp];
      // AIWN: a store through an opaque pointer may target a forwarded
      // parameter slot; materialize those slots before the write.
      int known_frame_slot = dest.kind == VK_LVALUE &&
                             dest.origin < (uint32_t)n &&
                             FLAT_AT(dest.origin)->op == IC_BASE_PTR;
      if (!dest.fparam && !known_frame_slot)
        fparam_materialize_all(&b);
      MIR_reg_t bits = ensure_bits(&b, &val);
      store_lvalue(&b, &dest, nd->raw, bits);
      break;
    }
    case IC_FS:
    case IC_GS: {
      // AIWN: segment-relative loads are pure IR.  The offset operand is
      // always an IC_I64 constant produced from __Fs/__Gs; no C helper exists.
      if (sp < 1)
        FAIL("fs/gs underflow");
      Val op = stack[--sp];
      if (!(op.origin < (uint32_t)n && FLAT_AT(op.origin)->op == IC_I64))
        FAIL("fs/gs offset must be a constant");
      MIR_reg_t sg = new_i64(&b);
      emit_insn(&b, MIR_aiwn_seg_load(b.ctx, rop(sg), ty == IC_GS,
                                      (int64_t)FLAT_AT(op.origin)->integer));
      stack[sp++] = val_r(sg, RT_I64i, (uint32_t)r);
      break;
    }
    case IC_LOCK:
      break;
    case __IC_SET_STATIC_DATA: {
      if (b.statics_idx == SIZE_MAX)
        FAIL("__IC_SET_STATIC_DATA without statics area");
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int64_t off = CL_MiscInteger(m), len = CL_MiscStrLen(m);
      // AIWN: oracle clamps negative offsets to 0 (lib.rs:1940).
      if (off < 0)
        off = 0;
      DataItem *d = &b.data[b.statics_idx];
      if (len > 0 && off + len <= (int64_t)d->len)
        memcpy(d->bytes + off, CL_MiscStr(m), (size_t)len);
      else if (len > 0)
        FAIL("__IC_SET_STATIC_DATA out of range");
      break;
    }
    case IC_I64:
    case IC_CHR: {
      int raw = nd->raw;
      if (raw == RT_F64)
        raw = RT_I64i;
      MIR_reg_t v = new_i64(&b);
      movi(&b, v, (int64_t)nd->integer);
      Val x = val_r(v, raw, (uint32_t)r);
      int64_t ip = (int64_t)nd->integer;
      if (ip >= 0x10000 && aiwn_valid_call_target((void *)(uintptr_t)ip, b.is_aot))
        x.known_addr = ip;
      stack[sp++] = x;
      break;
    }
    case IC_F64: {
      MIR_reg_t v = new_i64(&b);
      movi(&b, v, (int64_t)nd->integer);
      stack[sp++] = val_r(v, RT_F64, (uint32_t)r);
      break;
    }
    case IC_STR: {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      if (b.strings_on_heap) {
        MIR_reg_t v = new_i64(&b);
        movi(&b, v, m && CL_MiscStr(m) ? (int64_t)(uintptr_t)CL_MiscStr(m) : 0);
        CL_MiscStealStr(m);
        stack[sp++] = val_r(v, nd->raw, (uint32_t)r);
      } else {
        int idx = find_data(&b, DK_BYTES, m);
        if (idx < 0)
          FAIL("string data item missing");
        stack[sp++] = val_r(data_addr(&b, idx, 0), nd->raw, (uint32_t)r);
      }
      break;
    }
    case IC_BASE_PTR: {
      MIR_reg_t a = new_i64(&b);
      addi(&b, a, b.frame_base, -(int64_t)nd->integer);
      Val x = val_l(a, nd->raw, (uint32_t)r);
      // AIWN: consume an unescaped F64 parameter straight from its incoming
      // XMM register.  Keep the slot address so &param can materialize it.
      // The alias is recorded even when this node is typed as a pointer
      // (e.g. `&param`), so taking the address invalidates the register.
      int fp = fparam_find(&b, (int64_t)nd->integer);
      if (fp) {
        x.fparam = fp;
        if (is_f64(nd->raw)) {
          x = val_reg(b.fparams[fp - 1].reg, nd->raw, (uint32_t)r);
          x.addr = a;
          x.fparam = fp;
        }
      }
      stack[sp++] = x;
      break;
    }
    case IC_IREG:
    case IC_FREG: {
      int64_t id = (int64_t)nd->integer;
      if (ty == IC_IREG && id < AIWN_REGVAR_BASE &&
          id >= AIWN_REGVAR_BASE - AIWN_MAX_REG_VAR &&
          aiwn_regvar_valid((int)(AIWN_REGVAR_BASE - id))) {
        int target = (int)(AIWN_REGVAR_BASE - id), idx = -1;
        for (int p = 0; p < b.npins; p++)
          if (b.pins[p].idx == target)
            idx = p;
        stack[sp++] = idx >= 0 ? val_pin(b.pins[idx].shadow, target,
                                         nd->raw, (uint32_t)r)
                               : val_reg(reg_slot(&b, &b.ireg, id, MIR_T_I64),
                                         nd->raw, (uint32_t)r);
      } else if (ty == IC_IREG && id == AIWN_PINNED_R15) {
        int idx = -1;
        for (int p = 0; p < b.npins; p++)
          if (b.pins[p].idx == 15)
            idx = p;
        stack[sp++] = idx >= 0 ? val_pin(b.pins[idx].shadow, 15, nd->raw,
                                         (uint32_t)r)
                               : val_reg(reg_slot(&b, &b.ireg, id, MIR_T_I64),
                                         nd->raw, (uint32_t)r);
      } else {
        stack[sp++] = val_reg(reg_slot(&b, ty == IC_IREG ? &b.ireg : &b.freg,
                                       id, ty == IC_IREG ? MIR_T_I64 : MIR_T_D),
                              nd->raw, (uint32_t)r);
      }
      break;
    }
    case IC_STATIC: {
      MIR_reg_t a = new_i64(&b);
      movi(&b, a, (int64_t)nd->integer);
      stack[sp++] = val_l(a, nd->raw, (uint32_t)r);
      break;
    }
    case __IC_STATIC_REF: {
      if (b.statics_idx == SIZE_MAX)
        FAIL("__IC_STATIC_REF without statics area");
      stack[sp++] =
          val_l(data_addr(&b, (int)b.statics_idx, (int64_t)nd->integer),
                nd->raw, (uint32_t)r);
      break;
    }
    case IC_GLOBAL: {
      CHashGlblVar *g = (CHashGlblVar *)CL_NODE_MISC(nd);
      int kind = CL_GlobalKind(g);
      if (kind == 1) {
        void *f = CL_GlobalPtr(g);
        if (aiwn_valid_call_target(f, b.is_aot)) {
          MIR_reg_t v = new_i64(&b);
          movi(&b, v, (int64_t)(uintptr_t)f);
          Val x = val_r(v, RT_FUNC, (uint32_t)r);
          x.known_addr = (int64_t)(uintptr_t)f;
          stack[sp++] = x;
        } else {
          CCodeMisc *m = CL_GlobalRelocMisc(cc, g);
          int idx = find_data(&b, DK_RELOC, m);
          if (idx < 0)
            FAIL("global reloc slot missing");
          MIR_reg_t slot = data_addr(&b, idx, 0), v = new_i64(&b);
          emit2(&b, MIR_MOV, rop(v),
                MIR_new_mem_op(b.ctx, MIR_T_I64, 0, slot, 0, 1));
          stack[sp++] = val_r(v, RT_FUNC, (uint32_t)r);
        }
      } else if (kind == 2) {
        if (cl_debug())
          fprintf(stderr, "GLBL-JIT name=%s addr=%p raw=%d\n", CL_GlobalName(g),
                  CL_GlobalPtr(g), CL_GlobalRawType(g));
        void *p = CL_GlobalPtr(g);
        // AIWN: the oracle fails compilation on an unresolved JIT global
        // (lib.rs:2076-2084) rather than silently emitting a NULL slot.
        if (!b.is_aot && !p)
          FAIL("unresolved global");
        if (b.is_aot || !p) {
          CCodeMisc *m = CL_GlobalRelocMisc(cc, g);
          int idx = find_data(&b, DK_RELOC, m);
          if (idx < 0)
            FAIL("global reloc slot missing");
          MIR_reg_t slot = data_addr(&b, idx, 0), a = new_i64(&b);
          emit2(&b, MIR_MOV, rop(a),
                MIR_new_mem_op(b.ctx, MIR_T_I64, 0, slot, 0, 1));
          stack[sp++] = val_l(a, CL_GlobalRawType(g), (uint32_t)r);
        } else {
          MIR_reg_t a = new_i64(&b);
          movi(&b, a, (int64_t)(uintptr_t)p);
          stack[sp++] = val_l(a, CL_GlobalRawType(g), (uint32_t)r);
        }
      } else
        FAIL("global kind unknown");
      break;
    }
    case IC_RELOC: {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      const char *nm = CL_RelocName(m);
      if (!b.is_aot && nm && *nm) {
        void *p = CL_SymValByName(nm);
        if (p) {
          MIR_reg_t v = new_i64(&b);
          movi(&b, v, (int64_t)(uintptr_t)p);
#if AIWN_WASM_EMIT
          int64_t addend = CL_RelocAddend(m);
          if (addend) {
            MIR_reg_t c = new_i64(&b);
            movi(&b, c, addend);
            bin(&b, MIR_ADD, v, v, c);
          }
#endif
          Val x = val_r(v, nd->raw, (uint32_t)r);
          stack[sp++] = x;
          break;
        }
      }
      int idx = find_data(&b, DK_RELOC, m);
      if (idx < 0)
        FAIL("reloc slot missing");
      MIR_reg_t slot = data_addr(&b, idx, 0), v = new_i64(&b);
      emit2(&b, MIR_MOV, rop(v),
            MIR_new_mem_op(b.ctx, MIR_T_I64, 0, slot, 0, 1));
      // AIWN: the self-hosted compiler folds `global + constant` (array
      // element indices and friends) into the reloc misc's HolyC-tail offset.
      // The wasm loader resolves slots by name only (no addend), so the
      // backend must add it here; the native loader applies the IET offset
      // word itself, and native JIT miscs are C-layout (byte 156 is not the
      // HolyC tail) -- adding it on native double-applies/corrupts (fb0d0f8
      // broke native RUN; verified by bisect).
#if AIWN_WASM_EMIT
      int64_t addend = CL_RelocAddend(m);
      if (addend) {
        MIR_reg_t c = new_i64(&b);
        movi(&b, c, addend);
        bin(&b, MIR_ADD, v, v, c);
      }
#endif
      Val x = val_r(v, nd->raw, (uint32_t)r);
      stack[sp++] = x;
      break;
    }
    case IC_SHORT_ADDR: {
      // AIWN: AOT-only address-of-label value.  The oracle uses a colocated
      // sym_ref (lib.rs:2991-3000 -> 591-599): a PC-relative disp32 that
      // FillInShortCalls patches with `fun->exe_addr - (rip+4)`.  Emit the
      // same shape with a blob-ref `lea dst,[rip+disp32]` whose site is
      // registered as a short ref instead of a blob-internal address.
      // On AArch64 a sym_ref cannot be a materialized function address with
      // ADR (limited to +/-1 MiB), so use the same relocation-slot model as
      // DK_RELOC: ADR to the slot, then load the 64-bit address from it.  The
      // HolyC AOT writer patches that slot with IET_IMM_I64.
      if (!b.is_aot)
        FAIL("IC_SHORT_ADDR outside AOT");
      CCodeMisc *sm = (CCodeMisc *)CL_NODE_MISC(nd);
      if (!sm)
        FAIL("IC_SHORT_ADDR without a symbol");
      int idx = find_data(&b, DK_SHORT, sm);
      if (idx < 0) {
        DataItem *d = data_add(&b, DK_SHORT, 8, sm);
        data_push(&b, d, NULL, 8);
        memset(d->bytes + d->len - 8, 0, 8);
        idx = b.ndata - 1;
      }
      MIR_reg_t v = data_addr(&b, idx, 0);
#if AIWN_CAP_DEREF_VIA_LOAD
      MIR_reg_t a = new_i64(&b);
      emit2(&b, MIR_MOV, rop(a),
            MIR_new_mem_op(b.ctx, MIR_T_I64, 0, v, 0, 1));
      stack[sp++] = val_r(a, nd->raw, (uint32_t)r);
#else
      stack[sp++] = val_r(v, nd->raw, (uint32_t)r);
#endif
      break;
    }
    case IC_DEREF: {
      if (sp < 1)
        FAIL("deref underflow");
      Val src = stack[--sp];
      if (nd->raw == RT_FUNC) {
        if (src.kind == VK_LVALUE) {
          Val x = val_r(ensure_bits(&b, &src), RT_FUNC, (uint32_t)r);
          x.addr = src.addr;
          x.known_addr = src.known_addr;
          stack[sp++] = x;
        } else
          stack[sp++] = val_l(ensure_bits(&b, &src), RT_FUNC, (uint32_t)r);
      } else {
        // AIWN: a forwarded F64 parameter has both a value and a frame
        // address; a dereference needs the slot, so materialize it first.
        if (src.fparam && src.kind == VK_REG) {
          fparam_materialize(&b, src.fparam);
          src = val_l(src.addr, src.raw, src.origin);
        }
        // AIWN: stock-quirk repair (lib.rs:2161-2177).  The Src compiler's
        // IMM_I64->IMM_F64 pass can hand us an F64 constant whose VALUE is
        // the address; use the value, not its IEEE-754 bit pattern.
        MIR_reg_t ptr = 0;
        if (src.origin < (uint32_t)n && FLAT_AT(src.origin)->op == IC_F64) {
          uint64_t bits = FLAT_AT(src.origin)->integer;
          double f;
          memcpy(&f, &bits, sizeof f);
          if (isfinite(f) && f >= 65536.0 && f < 140737488355328.0 &&
              f == trunc(f)) {
            ptr = new_i64(&b);
            movi(&b, ptr, (int64_t)f);
          }
        }
        if (!ptr)
          ptr = ensure_bits(&b, &src);
        stack[sp++] = val_l(ptr, nd->raw, (uint32_t)r);
      }
      break;
    }
    case IC_ADDR_OF: {
      if (sp < 1)
        FAIL("addr_of underflow");
      Val src = stack[--sp];
      if (src.fparam)
        fparam_materialize(&b, src.fparam);
      MIR_reg_t a = src.kind == VK_LVALUE   ? src.addr
                    : src.kind == VK_REG    ? src.addr
                    : src.kind == VK_PINNED ? src.shadow
                                            : src.bits;
      if (!a)
        FAIL("addr_of of value without address");
      // AIWN: the parser tags ADDR_OF of an F64[] element as RT_F64 (its
      // element type), but the value is an address.  Keeping RT_F64 here makes
      // call marshalling run the F64->I64 numeric conversion on the bit
      // pattern, passing NULL instead of the array address (MatrixLookAt ->
      // MatrixInvert).  An address is always a pointer.
      stack[sp++] = val_r(a, RT_PTR, (uint32_t)r);
      break;
    }
    case IC_COMMA: {
      if (sp < 2)
        FAIL("comma underflow");
      Val right = stack[--sp];
      sp--;
      stack[sp++] = val_r(ensure_bits(&b, &right), nd->raw, (uint32_t)r);
      break;
    }
    case IC_EQ:
    case IC_ADD_EQ:
    case IC_SUB_EQ:
    case IC_MUL_EQ:
    case IC_DIV_EQ:
    case IC_LSH_EQ:
    case IC_RSH_EQ:
    case IC_AND_EQ:
    case IC_OR_EQ:
    case IC_XOR_EQ:
    case IC_MOD_EQ: {
      if (sp < 2)
        FAIL("assign underflow");
      Val right = stack[--sp], lhs = stack[--sp];
      if (lhs.kind == VK_RVALUE && !lhs.bits)
        FAIL("assignment to non-lvalue");
      int lr = lhs.raw;
      MIR_reg_t rb = ensure_bits(&b, &right);
      if (ty == IC_EQ && is_f64(lr) != is_f64(right.raw))
        rb = is_f64(lr) ? int_to_f64(&b, rb, right.raw)
                        : box_float(&b, to_f64(&b, rb), lr);
      int done = 0;
      if ((lhs.kind == VK_REG || lhs.kind == VK_PINNED) && ty != IC_EQ) {
        MIR_reg_t old = ensure_bits(&b, &lhs);
        rb = compound(&b, ty, old, lr, rb, right.raw);
      } else if (lhs.kind == VK_LVALUE && ty != IC_EQ &&
                 (nd->flags & ICF_LOCK_EXPR) && !is_f64(lr) &&
                 (ty == IC_ADD_EQ || ty == IC_SUB_EQ || ty == IC_AND_EQ ||
                  ty == IC_OR_EQ || ty == IC_XOR_EQ)) {
        MIR_reg_t prev = atomic_rmw(&b, lr, lhs.addr, atomic_op(ty), rb);
        MIR_insn_code_t op = ty == IC_ADD_EQ   ? MIR_ADD
                             : ty == IC_SUB_EQ ? MIR_SUB
                             : ty == IC_AND_EQ ? MIR_AND
                             : ty == IC_OR_EQ  ? MIR_OR
                                               : MIR_XOR;
        bin(&b, op, rb, prev, rb);
        stack[sp++] = val_r(rb, lr, (uint32_t)r);
        done = 1;
      } else if (lhs.kind == VK_LVALUE && ty != IC_EQ) {
        MIR_reg_t old = load_from(&b, lhs.addr, lr);
        rb = compound(&b, ty, old, lr, rb, right.raw);
      } else if (lhs.kind != VK_REG && lhs.kind != VK_PINNED &&
                 lhs.kind != VK_LVALUE && ty != IC_EQ) {
        MIR_reg_t old = ensure_bits(&b, &lhs);
        rb = compound(&b, ty, old, lr, rb, right.raw);
      }
      if (!done) {
        if (lhs.kind == VK_RVALUE) {
          // AIWN: assignment to a true non-lvalue (no reg, pin, or
          // address).  Stock's ic_eq discards the store (a
          // register-to-register move nobody reads) and the expression
          // value is the computed result; reachable from ordinary HolyC
          // like `A && b = c` (TempleCraft.HC:1201).
          // Note: compound() already ran above for non-IC_EQ when
          // lhs.kind != VK_REG/VK_PIN/VK_LVALUE.
        } else
          store_lvalue(&b, &lhs, lr, rb);
        stack[sp++] = val_r(rb, lr, (uint32_t)r);
      }
      break;
    }
    case IC_POST_INC:
    case IC_POST_DEC:
    case IC_PRE_INC:
    case IC_PRE_DEC: {
      if (sp < 1)
        FAIL("incdec underflow");
      Val lhs = stack[--sp];
      int raw = lhs.raw, amt = (int)nd->integer;
      int inc = ty == IC_POST_INC || ty == IC_PRE_INC;
      int post = ty == IC_POST_INC || ty == IC_POST_DEC;
      MIR_reg_t old, nv, rv;
      if (lhs.kind == VK_REG || lhs.kind == VK_PINNED) {
        old = ensure_bits(&b, &lhs);
        if (is_f64(raw)) {
          MIR_reg_t f = to_f64(&b, old), am = new_i64(&b), dl, res = new_d(&b);
          movi(&b, am, amt);
          dl = int_to_f64(&b, am, RT_I64i);
          bin(&b, inc ? MIR_DADD : MIR_DSUB, res, f, dl);
          nv = from_f64(&b, res);
        } else {
          nv = new_i64(&b);
          bini(&b, inc ? MIR_ADD : MIR_SUB, nv, old, amt);
        }
        store_lvalue(&b, &lhs, raw, nv);
        stack[sp++] = val_r(post ? old : nv, raw, (uint32_t)r);
        break;
      }
      MIR_reg_t addr = lhs.addr;
      if (!addr)
        FAIL("incdec non-lvalue");
      if ((nd->flags & ICF_LOCK_EXPR) && !is_f64(raw)) {
        MIR_reg_t wide = new_i64(&b);
        movi(&b, wide, amt);
        MIR_reg_t prev =
            atomic_rmw(&b, raw, addr, inc ? MIR_ADD : MIR_SUB, wide);
        rv = post ? prev : new_i64(&b);
        if (!post)
          bin(&b, inc ? MIR_ADD : MIR_SUB, rv, prev, wide);
        stack[sp++] = val_r(rv, raw, (uint32_t)r);
        break;
      }
      old = load_from(&b, addr, raw);
      if (is_f64(raw)) {
        MIR_reg_t am = new_i64(&b), dl, res = new_d(&b), f = to_f64(&b, old);
        movi(&b, am, amt);
        dl = int_to_f64(&b, am, RT_I64i);
        bin(&b, inc ? MIR_DADD : MIR_DSUB, res, f, dl);
        {
          MIR_reg_t bits = from_f64(&b, res);
          store_to(&b, addr, raw, bits);
          rv = post ? old : bits;
        }
      } else {
        nv = new_i64(&b);
        bini(&b, inc ? MIR_ADD : MIR_SUB, nv, old, amt);
        store_to(&b, addr, raw, nv);
        rv = post ? old : nv;
      }
      stack[sp++] = val_r(rv, raw, (uint32_t)r);
      break;
    }
    case IC_ADD:
    case IC_SUB:
    case IC_MUL:
    case IC_DIV:
    case IC_MOD:
    case IC_AND:
    case IC_OR:
    case IC_XOR:
    case IC_LSH:
    case IC_RSH:
    case IC_POW:
    case IC_MAX_I64:
    case IC_MIN_I64:
    case IC_MAX_U64:
    case IC_MIN_U64:
    case IC_MAX_F64:
    case IC_MIN_F64:
    case IC_BT:
    case IC_BTC:
    case IC_BTS:
    case IC_BTR:
    case IC_LBTC:
    case IC_LBTS:
    case IC_LBTR: {
      if (sp < 2)
        FAIL("binop underflow");
      Val right = stack[--sp], left = stack[--sp];
      int lr = left.raw, rr = right.raw;
      // AIWN: an F64 operand must stay in XMM.  ensure_bits() would bitcast
      // it to a GPR, and as_f64() would bitcast straight back; consume the
      // D value directly instead.  Bitstring ops still need raw bits.
      int fop = (ty < IC_BT || ty > IC_LBTR) &&
                (is_f64(nd->raw) || (is_f64(lr) && is_f64(rr)));
      // AIWN: see f64_byte_offset() -- recognize ADDR_OF +/- F64 byte offset.
      int ptr_off = 0;
      int64_t ptr_imm = 0;
      const CLFlatNode *ln = left.origin < (uint32_t)n
                                 ? FLAT_AT(left.origin) : NULL;
      const CLFlatNode *rn = right.origin < (uint32_t)n
                                 ? FLAT_AT(right.origin) : NULL;
      const CLFlatNode *cn = NULL;
      if ((ty == IC_ADD || ty == IC_SUB) && fop && ln && rn) {
        if (ln->op == IC_ADDR_OF && rn->op == IC_F64)
          cn = rn;
        else if (rn->op == IC_ADDR_OF && ln->op == IC_F64 &&
                 ty == IC_ADD)
          cn = ln;
        if (cn)
          ptr_imm = f64_byte_offset((uint64_t)cn->integer, &ptr_off);
      }
      MIR_reg_t lb = 0, rb = 0, res;
      if (!fop) {
        lb = ensure_bits(&b, &left);
        rb = ensure_bits(&b, &right);
      }
#define F64_ARG(v) (fop ? ensure_f64(&b, &(v)) : as_f64(&b, lb, (v).raw))
      if (ty >= IC_BT && ty <= IC_LBTR) {
        res = emit_bitstring(&b, lb, rb, ty);
      } else if (ty == IC_POW) {
        MIR_reg_t a = F64_ARG(left), c = F64_ARG(right), d = new_d(&b);
        MIR_item_t pr = get_proto(&b, 2, (int[]){1, 1}, 1);
        MIR_reg_t faddr = helper_addr(&b, cc, "CL_Pow", &CL_Pow);
        MIR_reg_t aa[2] = {a, c};
        emit_call(&b, "CL_Pow", NULL, pr, rop(faddr), d, aa, 2);
        res = from_f64(&b, d);
      } else if (ty == IC_ADD || ty == IC_SUB || ty == IC_MUL || ty == IC_DIV) {
        if (ptr_off) {
          // Pointer + integral F64 byte offset: keep it in the integer domain.
          int addr_left = ln->op == IC_ADDR_OF;
          MIR_reg_t p = ensure_bits(&b, addr_left ? &left : &right);
          MIR_reg_t d = new_i64(&b);
          if (ptr_imm == 0)
            movi(&b, d, 0);
          if (ty == IC_SUB && addr_left) {
            if (ptr_imm)
              bini(&b, MIR_SUB, d, p, ptr_imm);
            else
              bin(&b, MIR_SUB, d, p, d);
          } else {
            if (ptr_imm)
              bini(&b, MIR_ADD, d, p, ptr_imm);
            else
              bin(&b, MIR_ADD, d, p, d);
          }
          res = d;
        } else if (fop) {
          MIR_reg_t a = ensure_f64(&b, &left), c = ensure_f64(&b, &right),
                    d = new_d(&b);
          bin(&b,
              ty == IC_ADD   ? MIR_DADD
              : ty == IC_SUB ? MIR_DSUB
              : ty == IC_MUL ? MIR_DMUL
                             : MIR_DDIV,
              d, a, c);
          res = from_f64(&b, d);
        } else {
          res = new_i64(&b);
          MIR_insn_code_t op = ty == IC_ADD   ? MIR_ADD
                               : ty == IC_SUB ? MIR_SUB
                               : ty == IC_MUL ? MIR_MUL
                               : (raw_unsigned(lr) || raw_unsigned(rr))
                                   ? MIR_UDIV
                                   : MIR_DIV;
          bin(&b, op, res, lb, rb);
        }
      } else {
        res = new_i64(&b);
        switch (ty) {
        case IC_AND:
          bin(&b, MIR_AND, res, lb, rb);
          break;
        case IC_OR:
          bin(&b, MIR_OR, res, lb, rb);
          break;
        case IC_XOR:
          bin(&b, MIR_XOR, res, lb, rb);
          break;
        case IC_LSH:
          bin(&b, MIR_LSH, res, lb, rb);
          break;
        case IC_RSH:
          bin(&b, raw_unsigned(lr) ? MIR_URSH : MIR_RSH, res, lb, rb);
          break;
        case IC_MOD:
          if (fop)
            res = fmod_inline(&b, ensure_f64(&b, &left), ensure_f64(&b, &right),
                              nd->raw);
          else
            bin(&b, raw_unsigned(lr) || raw_unsigned(rr) ? MIR_UMOD : MIR_MOD,
                res, lb, rb);
          break;
        case IC_MAX_I64:
        case IC_MIN_I64:
        case IC_MAX_U64:
        case IC_MIN_U64:
        case IC_MAX_F64:
        case IC_MIN_F64: {
          MIR_reg_t choose = new_i64(&b);
          if (is_f64(nd->raw)) {
            MIR_reg_t a = ensure_f64(&b, &left), c = ensure_f64(&b, &right);
            bin(&b, ty == IC_MAX_F64 ? MIR_DGE : MIR_DLE, choose, a, c);
            res = select_reg(&b, MIR_T_D, choose, a, c);
          } else {
            MIR_insn_code_t op = ty == IC_MAX_I64   ? MIR_GE
                                 : ty == IC_MIN_I64 ? MIR_LE
                                 : ty == IC_MAX_U64 ? MIR_UGE
                                                    : MIR_ULE;
            bin(&b, op, choose, lb, rb);
            res = select_reg(&b, MIR_T_I64, choose, lb, rb);
          }
          break;
        }
        default:
          FAIL("pow unsupported");
        }
      }
#undef F64_ARG
      stack[sp++] = val_r(res, nd->raw, (uint32_t)r);
      break;
    }
    case IC_EQ_EQ:
    case IC_NE:
    case IC_LT:
    case IC_GT:
    case IC_LE:
    case IC_GE: {
      if (sp < 2)
        FAIL("cmp underflow");
      Val right = stack[--sp], left = stack[--sp];
      int rr = right.raw, link = chain[r] || left.chain_hi != 0;
      // AIWN: F64 comparisons consume the D value directly; only chained
      // relational compares reuse the previous I64 operand.
      int fcmp = !link && (is_f64(left.raw) || is_f64(rr));
      MIR_reg_t rb, lb, lr;
      if (fcmp) {
        MIR_reg_t a = ensure_f64(&b, &left), z = ensure_f64(&b, &right);
        MIR_insn_code_t cc = ty == IC_EQ_EQ ? MIR_DEQ
                             : ty == IC_NE  ? MIR_DNE
                             : ty == IC_LT  ? MIR_DLT
                             : ty == IC_GT  ? MIR_DGT
                             : ty == IC_LE  ? MIR_DLE
                                            : MIR_DGE;
        MIR_reg_t c = new_i64(&b);
        bin(&b, cc, c, a, z);
        stack[sp++] = val_r(c, nd->raw, (uint32_t)r);
        break;
      }
      rb = ensure_bits(&b, &right);
      if (link && left.chain_hi) {
        lb = left.chain_hi;
        lr = left.chain_hi_raw;
      } else {
        lr = left.raw;
        lb = ensure_bits(&b, &left);
      }
      MIR_reg_t c = emit_cmp(&b, ty, lb, lr, rb, rr);
      if (link && left.chain_bool) {
        MIR_reg_t comb = new_i64(&b);
        bin(&b, MIR_AND, comb, left.chain_bool, c);
        c = comb;
      }
      Val x = val_r(c, nd->raw, (uint32_t)r);
      if (link) {
        x.chain_hi = rb;
        x.chain_hi_raw = rr;
        x.chain_bool = c;
      }
      stack[sp++] = x;
      break;
    }
    case IC_AND_AND:
    case IC_OR_OR:
    case IC_XOR_XOR: {
      if (sp < 2)
        FAIL("logic underflow");
      Val right = stack[--sp], left = stack[--sp];
      MIR_reg_t a = boolify(&b, &left), c = boolify(&b, &right),
                r2 = new_i64(&b);
      bin(&b,
          ty == IC_AND_AND ? MIR_AND
          : ty == IC_OR_OR ? MIR_OR
                           : MIR_XOR,
          r2, a, c);
      stack[sp++] = val_r(r2, nd->raw, (uint32_t)r);
      break;
    }
    case IC_NEG:
    case IC_POS:
    case IC_LNOT:
    case IC_BNOT:
    case IC_TO_BOOL:
    case IC_TO_I64:
    case IC_TO_F64:
    case IC_TYPECAST:
    case IC_SQRT:
    case IC_SQR:
    case IC_SQR_I64:
    case IC_SQR_U64:
    case IC_ABS:
    case IC_SIGN_I64:
    case IC_SIN:
    case IC_COS:
    case IC_TAN:
    case IC_ATAN: {
      if (sp < 1)
        FAIL("unop underflow");
      Val src = stack[--sp];
      int sr = src.raw, tr = nd->raw;
      MIR_reg_t v = ensure_bits(&b, &src), res;
      if (ty == IC_POS || ty == IC_TYPECAST) {
        if (src.kind == VK_LVALUE) {
          stack[sp++] = val_l(src.addr, tr, (uint32_t)r);
          break;
        }
        res = v;
      } else if (ty == IC_NEG) {
        if (is_f64(sr)) {
          MIR_reg_t d = new_d(&b);
          emit_insn(&b, MIR_aiwn_dneg(b.ctx, rop(d), rop(to_f64(&b, v))));
          res = from_f64(&b, d);
        } else {
          MIR_reg_t z = new_i64(&b);
          movi(&b, z, 0);
          res = new_i64(&b);
          bin(&b, MIR_SUB, res, z, v);
        }
      } else if (ty == IC_LNOT) {
        {
          MIR_reg_t bv = boolify(&b, &src);
          res = new_i64(&b);
          bini(&b, MIR_XOR, res, bv, 1);
        }
      } else if (ty == IC_BNOT) {
        res = new_i64(&b);
        bini(&b, MIR_XOR, res, v, -1);
      } else if (ty == IC_TO_BOOL) {
        res = boolify(&b, &src);
      } else if (ty == IC_TO_I64) {
        res = is_f64(sr) ? f64_to_int(&b, to_f64(&b, v), tr) : v;
      } else if (ty == IC_TO_F64) {
        res = is_f64(sr) ? v : from_f64(&b, int_to_f64(&b, v, sr));
      } else if (ty == IC_SQRT) {
        MIR_reg_t f = as_f64(&b, v, sr), d = new_d(&b);
        emit_insn(&b, MIR_aiwn_dsqrt(b.ctx, rop(d), rop(f)));
        res = from_f64(&b, d);
      } else if (ty == IC_SQR || ty == IC_SQR_I64 || ty == IC_SQR_U64) {
        if (is_f64(sr) || is_f64(tr)) {
          MIR_reg_t d = new_d(&b), f = as_f64(&b, v, sr);
          bin(&b, MIR_DMUL, d, f, f);
          res = from_f64(&b, d);
        } else {
          res = new_i64(&b);
          bin(&b, MIR_MUL, res, v, v);
        }
      } else if (ty == IC_ABS) {
        if (is_f64(sr)) {
          MIR_reg_t f = to_f64(&b, v), z = dconst(&b, 0);
          MIR_reg_t c = new_i64(&b);
          bin(&b, MIR_DLT, c, f, z);
          res = new_d(&b);
          MIR_reg_t nf = new_d(&b);
          emit_insn(&b, MIR_aiwn_dneg(b.ctx, rop(nf), rop(f)));
          MIR_label_t th = nl(&b, "fmod_th"), en = nl(&b, "fmod_en");
          MIR_op_t br[3] = {lop(&b, th), rop(c), iop(0)};
          emit_arr(&b, MIR_BNE, 3, br);
          emit2(&b, MIR_DMOV, rop(res), rop(f));
          emit1(&b, MIR_JMP, lop(&b, en));
          ap(&b, th);
          emit2(&b, MIR_DMOV, rop(res), rop(nf));
          ap(&b, en);
          res = from_f64(&b, res);
        } else {
          MIR_reg_t c = new_i64(&b), n = new_i64(&b);
          bini(&b, MIR_LT, c, v, 0);
          bini(&b, MIR_XOR, n, v, -1);
          addi(&b, n, n, 1);
          res = select_reg(&b, MIR_T_I64, c, n, v);
        }
      } else if (ty == IC_SIGN_I64) {
        MIR_reg_t z = new_i64(&b), o = new_i64(&b), m = new_i64(&b);
        movi(&b, z, 0);
        movi(&b, o, 1);
        movi(&b, m, -1);
        MIR_reg_t gt = new_i64(&b), lt = new_i64(&b);
        bin(&b, MIR_GT, gt, v, z);
        bin(&b, MIR_LT, lt, v, z);
        res = select_reg(&b, MIR_T_I64, gt, o, z);
        res = select_reg(&b, MIR_T_I64, lt, m, res);
      } else if (ty == IC_SIN || ty == IC_COS || ty == IC_TAN ||
                 ty == IC_ATAN) {
        const char *nm = ty == IC_SIN   ? "CL_Sin"
                         : ty == IC_COS ? "CL_Cos"
                         : ty == IC_TAN ? "CL_Tan"
                                        : "CL_Atan";
        void *ad = ty == IC_SIN   ? (void *)&CL_Sin
                   : ty == IC_COS ? (void *)&CL_Cos
                   : ty == IC_TAN ? (void *)&CL_Tan
                                  : (void *)&CL_Atan;
        MIR_reg_t d = new_d(&b), f = as_f64(&b, v, sr);
        MIR_item_t pr = get_proto(&b, 1, (int[]){1}, 1);
        MIR_reg_t faddr = helper_addr(&b, cc, nm, ad);
        MIR_reg_t aa[1] = {f};
        emit_call(&b, nm, NULL, pr, rop(faddr), d, aa, 1);
        res = from_f64(&b, d);
      } else
        FAIL("unsupported unop");
      stack[sp++] = val_r(res, tr, (uint32_t)r);
      break;
    }
    case IC_RET: {
      if (sp < 1)
        FAIL("return underflow");
      Val v = stack[--sp];
      // AIWN: publish the SAME double in XMM0 without a GPR->XMM bitcast on
      // the way out.  RAX still carries the i64 bit pattern for TempleOS's
      // last-expression rule.
      MIR_reg_t dret = (b.ret_f64 && is_f64(v.raw)) ? ensure_f64(&b, &v) : 0;
      MIR_reg_t bits = ensure_bits(&b, &v);
      restore_pins(&b);
      if (b.ret_f64) {
#if AIWN_WIN64
        MIR_reg_t pub = new_i64(&b);
        mov(&b, pub, bits);
        emit_insn(&b, MIR_aiwn_set_xmm0(b.ctx, rop(pub)));
        emit1(&b, MIR_RET, rop(bits));
#else
        // AIWN: two distinct return operands -- MIR maps res[0]=I64 to RAX
        // and res[1]=D to XMM0.  The `+0` keeps the operands from being
        // coalesced into one value, which would drop a return register.
        MIR_reg_t d_bits = new_i64(&b);
        bini(&b, MIR_ADD, d_bits, bits, 0);
        MIR_op_t rr[2] = {rop(bits), rop(dret ? dret : to_f64(&b, d_bits))};
        emit_arr(&b, MIR_RET, 2, rr);
#endif
      } else
        emit1(&b, MIR_RET, rop(bits));
      break;
    }
    case IC_CALL:
    case __IC_CALL: {
      int nargs = nd->length > 0 ? nd->length : 0;
      uint32_t fn = CL_IrLink(&arr, nd->callee);
      if (fn == CL_NODE_NONE) fn = 0;
      if (fn >= (uint32_t)n)
        FAIL("call callee out of range");
      const CLFlatNode *fnode = FLAT_AT(fn);
      if (sp < nargs + 1)
        FAIL("call arg underflow");
      Val *pv = valbuf(&b, nargs > 0 ? nargs : 1);
      for (int i = 0; i < nargs; i++)
        pv[i] = stack[--sp];
      // Postfix pop order is right-to-left; the oracle reverses the popped
      // args so the call passes them left-to-right (lib.rs popped.reverse()).
      for (int i = 0; i < nargs / 2; i++) {
        Val t = pv[i];
        pv[i] = pv[nargs - 1 - i];
        pv[nargs - 1 - i] = t;
      }
      Val callee = stack[--sp];
      // AIWN: varargs callees take (fixed..., argc, argv), but both
      // frontends already emit the argc IC_I64 node in the call's arg list
      // (c/optpass.c "Pass argc"), so the popped+reversed args map straight
      // onto the callee's parameters — no insertion here (matches oracle).
      MIR_reg_t *ba = regbuf(&b, nargs > 0 ? nargs : 1);
      for (int i = 0; i < nargs; i++)
        ba[i] = ensure_bits(&b, &pv[i]);
      CHashGlblVar *fg = (CHashGlblVar *)CL_NODE_MISC(fnode);
      const char *cname = "";
      if (fnode->op == IC_RELOC || fnode->op == IC_SHORT_ADDR)
        cname = CL_RelocName((CCodeMisc *)CL_NODE_MISC(fnode));
      else if (fnode->op == IC_GLOBAL && fg)
        cname = CL_GlobalName(fg);
      if (b.is_aot && cname && *cname) {
        int ar = CL_FunArityByName(cname);
        if (ar > nargs && !CL_FunVargsByName(cname)) {
          ba = regbuf(&b, ar);
          for (int i = nargs; i < ar; i++) {
            int64_t def = 0;
            CL_FunArgDefaultByName(cname, i, &def);
            ba[i] = new_i64(&b);
            movi(&b, ba[i], def);
          }
          nargs = ar;
        }
      }
      MIR_reg_t ret = new_i64(&b);
      int is_cimport = fnode->op == IC_GLOBAL && fg && CL_GlobalKind(fg) == 1 &&
                       (CL_GlobalFunFlags(fg) & CLSF_CIMPORT);
      int handled = 0;
#if AIWN_WASM_EMIT
      // These are generated-code context operations, not host C calls.  A host
      // setjmp cannot capture an auxiliary WebAssembly module's pc/locals.
      if ((AIWN_ARCH_WASM || (AIWN_WASM_HCRT_C && b.is_aot)) && !strcmp(cname, "AIWNIOS_SetJmp")) {
        if (nargs != 1) FAIL("AIWNIOS_SetJmp expects one WasmState pointer");
        MIR_op_t ops[2] = {rop(ret), rop(ba[0])};
        emit_arr(&b, MIR_AIWN_SETJMP, 2, ops);
        handled = 1;
      } else if ((AIWN_ARCH_WASM || (AIWN_WASM_HCRT_C && b.is_aot)) && !strcmp(cname, "AIWNIOS_LongJmp")) {
        if (nargs != 1) FAIL("AIWNIOS_LongJmp expects one WasmState pointer");
        emit1(&b, MIR_AIWN_LONGJMP, rop(ba[0]));
        movi(&b, ret, 0);
        handled = 1;
      } else if ((AIWN_ARCH_WASM || (AIWN_WASM_HCRT_C && b.is_aot)) && !strcmp(cname, "TaskContextSetRIP")) {
        if (nargs != 2) FAIL("TaskContextSetRIP expects state and table function");
        MIR_op_t ops[2] = {rop(ba[0]), rop(ba[1])};
        emit_arr(&b, MIR_AIWN_CONTEXT_SET_RIP, 2, ops);
        movi(&b, ret, 0);
        handled = 1;
      }
#endif
      const char *memname = cname;
      int mem_builtin = 0;
      // AIWN: JIT calls from the HolyC frontend use an IC_I64 callee with
      // the thunk address instead of an IC_GLOBAL C import.
      if (!is_cimport && !b.is_aot && fnode->op == IC_I64 && nargs >= 3) {
        const char *nm = mem_builtin_name(fnode->integer);
        if (nm) {
          memname = nm;
          mem_builtin = 1;
        }
      }
      if (!handled && (is_cimport || mem_builtin) && nargs >= 3 &&
          (!strcmp(memname, "MemCpy") || !strcmp(memname, "MemMove") ||
           !strcmp(memname, "MemSet") || !strcmp(memname, "MemCmp"))) {
        int cmp = !strcmp(memname, "MemCmp");
        int isset = !strcmp(memname, "MemSet");
        // AIWN: the MIR backend inlines constant sizes up to 128 bytes with
        // YMM/XMM MOVDQU and 8/4/2/1-byte GPR tails.  Like the oracle's
        // mem_intrinsic, read constants from the ORIGINAL IR node (the Val's
        // origin), never from the already-lowered GPR argument.  Dynamic or
        // larger sizes keep the host libc call below.
        int64_t sz = -1, ch = -1;
        if (pv[2].origin < (uint32_t)n) {
          const CLFlatNode *sn = FLAT_AT(pv[2].origin);
          if (sn->op == IC_I64 && sn->integer >= 0 && sn->integer <= 128)
            sz = sn->integer;
        }
        if (isset && sz > 0 && pv[1].origin < (uint32_t)n) {
          const CLFlatNode *cn = FLAT_AT(pv[1].origin);
          if ((cn->op == IC_CHR || cn->op == IC_I64) && cn->integer >= 0 &&
              cn->integer <= 255)
            ch = cn->integer;
        }
        if (sz >= 0 && (!isset || sz == 0 || ch >= 0)) {
          if (sz == 0) {
            if (cmp)
              movi(&b, ret, 0);
            else
              mov(&b, ret, ba[0]);
          } else if (cmp) {
            MIR_reg_t rbool = new_i64(&b);
            emit_insn(&b, MIR_aiwn_memcmp_small(b.ctx, rop(rbool), rop(ba[0]),
                                                rop(ba[1]), (size_t)sz));
            mov(&b, ret, rbool);
          } else if (isset) {
            emit_insn(&b, MIR_aiwn_memset_small(b.ctx, rop(ba[0]), (size_t)sz,
                                                (unsigned int)ch));
            mov(&b, ret, ba[0]);
          } else {
            emit_insn(&b, MIR_aiwn_memcpy_small(b.ctx, rop(ba[0]), rop(ba[1]),
                                                (size_t)sz));
            mov(&b, ret, ba[0]);
          }
          handled = 1;
        }
        if (!handled) {
          MIR_item_t pr = get_proto(&b, 3, NULL, 0);
          void *libf = isset ? (void *)&memset
                       : cmp ? (void *)&memcmp
                             : (void *)&memmove;
          // AIWN: the oracle lowers C imports as call_indirect through an
          // iconst of the raw host address (lib.rs:2753-2774), never a direct
          // call.  A direct E8 cannot represent a host pointer in AOT code (it
          // is outside the low-2GiB code heap) and gets relocated to a random
          // code-heap function.  Mirror the oracle: movabs the address, then
          // call through the register.
          MIR_reg_t faddr = new_i64(&b);
          movi(&b, faddr, (int64_t)(uintptr_t)libf);
          MIR_reg_t rr = new_i64(&b);
          emit_call(&b, memname, NULL, pr, rop(faddr), rr, ba, 3);
          if (cmp)
            bini(&b, MIR_NE, ret, rr, 0);
          else
            mov(&b, ret, ba[0]);
          handled = 1;
        }
      } else if (!handled && is_cimport) {
        void *orig = CL_GlobalOrigPtr(fg);
        if (!orig)
          FAIL("C import '%s' has no original pointer", cname);
        if (CL_GlobalFunFlags(fg) & CLSF_CIMPORT_NAKED) {
          int argc = CL_GlobalFunArity(fg);
          int *ifs = calloc((size_t)(argc > 0 ? argc : 1), sizeof *ifs);
          MIR_reg_t *ca = malloc((size_t)(argc > 0 ? argc : 1) * sizeof *ca);
          for (int i = 0; i < argc; i++) {
            int ra = CL_GlobalFunArgRaw(fg, i);
            ifs[i] = ra == RT_F64;
            MIR_reg_t v = i < nargs ? ba[i] : new_i64(&b);
            if (i >= nargs)
              movi(&b, v, 0);
            ca[i] = ifs[i] ? to_f64(&b, v) : v;
          }
          int rf = CL_GlobalFunRetRaw(fg) == RT_F64;
          MIR_item_t pr = get_proto(&b, argc, ifs, rf);
          MIR_reg_t faddr = new_i64(&b);
          movi(&b, faddr, (int64_t)(uintptr_t)orig);
          MIR_reg_t dr = rf ? new_d(&b) : ret;
          emit_call(&b, cname, NULL, pr, rop(faddr), dr, ca, argc);
          if (rf)
            emit_cast(&b, ret, dr);
          free(ifs);
          free(ca);
        } else {
          // AIWN: MIR_ALLOCA is a *dynamic* stack allocation: on x86-64 it
          // emits `sub rsp,size; mov reg,rsp` and the space is only
          // reclaimed by the function epilogue.  Repeating it at a call site
          // inside a loop therefore leaks `size` bytes per iteration.  The
          // oracle (Cranelift) uses a function-level explicit stack slot for
          // this argument array (lib.rs:1210 arg_array_slot).  Win64 task
          // stacks are only 2 MiB, so Cmp()'s arg-array allocas exhaust the
          // guard page; use MIR's documented scoped-allocation pair
          // (MIR.md "MIR_BSTART and MIR_BEND") to reclaim the slot after
          // each call.  mir-gen-x86_64 emits BSTART/BEND as `mov reg,rsp`
          // / `mov rsp,reg`, i.e. one balanced frame per call.  Keep the
          // Linux lowering (and its code checksum) unchanged.
#if AIWN_WIN64
          MIR_reg_t mark = new_i64(&b);
          emit1(&b, MIR_BSTART, rop(mark));
#endif
          MIR_reg_t slot = new_i64(&b);
          emit2(&b, MIR_ALLOCA, rop(slot),
                iop((int64_t)align_up((size_t)nargs * 8, 16)));
          for (int i = 0; i < nargs; i++)
            emit2(&b, MIR_MOV,
                  MIR_new_mem_op(b.ctx, MIR_T_I64, i * 8, slot, 0, 1),
                  rop(ba[i]));
          MIR_item_t pr = get_proto(&b, 1, NULL, 0);
          MIR_reg_t faddr = new_i64(&b);
          movi(&b, faddr, (int64_t)(uintptr_t)orig);
          MIR_reg_t aa[1] = {slot};
          emit_call(&b, cname, NULL, pr, rop(faddr), ret, aa, 1);
#if AIWN_WIN64
          emit1(&b, MIR_BEND, rop(mark));
#endif
        }
        handled = 1;
      }
      if (!handled) {
        // Direct HolyC call: F64 arguments go to XMM registers ONLY; every
        // other argument stays in a GPR (or on the stack) as its i64 bit
        // pattern.  Results remain in RAX -- the TempleOS "last expression"
        // convention -- so the result prototype stays I64.
        CHashFun *hf = (CHashFun *)fnode->misc3;
        uint64_t call_addr = fnode->op == IC_I64 ? (uint64_t)fnode->integer
                             : callee.known_addr ? (uint64_t)callee.known_addr
                                                 : 0;
        const FnSig *sig = hf ? NULL : fnsig_find(call_addr);
        int argc = hf ? CL_FunNodeArity(hf) : sig ? (int)sig->nargs : -1;
        int orig_nargs = nargs;
        if (argc > 0 && argc != nargs) {
          if (argc > nargs) {
            ba = regbuf(&b, argc);
            for (int i = nargs; i < argc; i++) {
              ba[i] = new_i64(&b);
              movi(&b, ba[i], 0);
            }
          }
          // The oracle also truncates extra arguments to the declared arity.
          nargs = argc;
        }
        // AIWN: only a real HolyC function (CHashFun on the callee node)
        // has the typed host-ABI prototype.  An IC_I64 callee is an FFI
        // thunk or a raw function pointer: the STK_* wrapper / thunk still
        // takes i64 bit patterns in GPRs, so keep its uniform i64 ABI.
        int cap = nargs > 0 ? nargs : 1;
        int *isf = flagbuf(&b, cap);
        int declared = hf ? fun_arg_raws(hf, isf, cap) : 0;
        // fun_arg_raws stores raw type codes; get_proto_ex wants booleans.
        for (int i = 0; i < nargs; i++) {
          if (hf && i < declared)
            isf[i] = isf[i] == RT_F64;
          else if (sig)
            isf[i] = i < 64 && (sig->f64mask >> i) & 1;
          // AIWN: an AOT HolyC function loaded from HCRT2.BIN has no entry
          // in the JIT signature registry.  Its frontends already inserted
          // IC_TO_F64/IC_TO_I64 to match the declaration, so the argument's
          // raw type is the declared parameter type.  AOT direct calls are
          // emitted as IC_SHORT_ADDR (E8 rel32), not IC_I64, so accepting
          // only IC_I64 here left every F64 argument in a GPR: Clamp/Max
          // then read garbage from XMM1/XMM2, breaking WinMgr's idle-factor
          // and FPS math.  Keep the raw-address exclusions for C math
          // builtins, whose STK_* thunks really do take i64 bit patterns.
          else if (fnode->op == IC_SHORT_ADDR ||
                   (fnode->op == IC_I64 && call_addr != 0 &&
                    !mem_builtin_name(call_addr) &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Sin") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Cos") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Tan") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Atan") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Pow") &&
                    call_addr !=
                        (uint64_t)(uintptr_t)CL_SymValByName("Pow10") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Sqrt") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Arg") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Atan2")))
            isf[i] = i < orig_nargs && is_f64(pv[i].raw);
          else
            isf[i] = 0;
        }
        for (int i = 0; i < orig_nargs && i < nargs; i++) {
          if (isf[i])
            ba[i] = ensure_f64(&b, &pv[i]);
        }
        // A defaulted F64 argument was materialized as i64 bits above.
        for (int i = orig_nargs; i < nargs; i++)
          if (isf[i])
            ba[i] = to_f64(&b, ba[i]);
        // AIWN: the frontend marks each variadic call with an IC_I64 argc
        // node followed by __IC_VARGS.  That is the reliable indicator even
        // when the callee is an AOT entry with no CHashFun in this process.
        int has_vargs_node = orig_nargs >= 2 &&
                             pv[orig_nargs - 1].origin < (uint32_t)n &&
                             FLAT_AT(pv[orig_nargs - 1].origin)->op == __IC_VARGS;
        int is_vargs =
            fun_is_vargs(hf) || (sig && sig->vararg) || has_vargs_node;
        MIR_item_t pr = get_proto_ex(&b, nargs, isf, 0, is_vargs);
        MIR_op_t cop;
        const char *cn2 = NULL;
        if (b.is_aot && fnode->op == IC_SHORT_ADDR) {
          // AOT short call: the disp32 is finalized by the HolyC AOT
          // writer (FillInShortCalls) once every function in the module
          // has an address, so the callee value here is only a placeholder
          // that keeps the E8 conversion in int32 range.  An unresolved
          // target must NOT become a NULL-address import (MIR_link aborts
          // on undefined imports); 0x8 is never a valid code address.
          cn2 = short_name(&b, (CCodeMisc *)CL_NODE_MISC(fnode));
          void *tgt = cname ? CL_SymValByName(cname) : NULL;
          if (!tgt)
            tgt = (void *)(uintptr_t)0x8;
          MIR_item_t im = get_import(&b, cn2, tgt);
          cop = MIR_new_ref_op(b.ctx, im);
        } else if (callee.known_addr) {
          cn2 = known_call_name(&b, (uint64_t)callee.known_addr);
          MIR_item_t im =
              get_import(&b, cn2, (void *)(uintptr_t)callee.known_addr);
          cop = MIR_new_ref_op(b.ctx, im);
        } else {
          cop = rop(ensure_bits(&b, &callee));
        }
        // AIWN: cn2 is a per-compile import token (AOT short ref or an
        // address-derived name), never a stable callee identity.  Only the
        // AOT short-call path needs it as a call-site symbol; the inline
        // pass uses the HolyC symbol name in cname.
        MIR_insn_t ci = emit_call(
            &b, cname, b.is_aot && fnode->op == IC_SHORT_ADDR ? cn2 : NULL, pr,
            cop, ret, ba, nargs);
        // AIWN: MIR sets %al to the number of XMM registers used for a
        // vararg call (SysV).  HolyC additionally puts the argument count
        // (the IC_I64 argc node, capped at 256) in %ah.  The frontend
        // always materializes argc as a constant IC_I64; keep a register
        // fallback for hand-built IR.
        if (is_vargs && orig_nargs >= 2) {
          int ai = orig_nargs - 2; // argc is immediately before the argv array
          ci->aiwn_vargc_p = 1;
          if (ai < orig_nargs && pv[ai].origin < (uint32_t)n &&
              (FLAT_AT(pv[ai].origin)->op == IC_I64 ||
               FLAT_AT(pv[ai].origin)->op == IC_F64)) {
            int64_t cnt = (int64_t)FLAT_AT(pv[ai].origin)->integer;
            if (cnt < 0)
              cnt = 0;
            if (cnt > 256)
              cnt = 256;
            ci->aiwn_vargc = cnt;
          } else {
            MIR_reg_t vr = ensure_bits(&b, &pv[ai]);
            MIR_reg_t lim = new_i64(&b), capped = new_i64(&b), gt = new_i64(&b);
            movi(&b, lim, 256);
            bini(&b, MIR_GT, gt, vr, 256);
            capped = select_reg(&b, MIR_T_I64, gt, lim, vr);
            ci->aiwn_vargc_reg = capped;
          }
        }
      }
      stack[sp++] = val_r(ret, nd->raw, (uint32_t)r);
      break;
    }
    case __IC_VARGS: {
      int cnt = nd->length > 0 ? nd->length : 0;
      if (sp < cnt)
        FAIL("vargs underflow");
      // AIWN: varargs reads raw argument words out of the caller's frame.
      fparam_materialize_all(&b);
      MIR_reg_t *vals = regbuf(&b, cnt > 0 ? cnt : 1);
      for (int i = 0; i < cnt; i++) {
        Val v = stack[--sp];
        vals[cnt - 1 - i] = ensure_bits(&b, &v);
      }
      MIR_reg_t slot = new_i64(&b);
      emit2(&b, MIR_ALLOCA, rop(slot),
            iop((int64_t)align_up((size_t)cnt * 8, 16)));
      for (int i = 0; i < cnt; i++)
        emit2(&b, MIR_MOV, MIR_new_mem_op(b.ctx, MIR_T_I64, i * 8, slot, 0, 1),
              rop(vals[i]));
      Val av = val_r(slot, RT_I64i, (uint32_t)r);
      // AIWN: HolyC varargs callees take (fixed..., argc, argv); remember
      // the extras count so IC_CALL can insert the argc argument.
      av.vargs_n = cnt;
      stack[sp++] = av;
      break;
    }
    case IC_GET_VARGS_PTR: {
      if (sp < 1)
        FAIL("getvargs underflow");
      Val dest = stack[--sp];
      MIR_reg_t v = new_i64(&b);
      if (b.argv_reg)
        mov(&b, v, b.argv_reg);
      else
        movi(&b, v, 0);
      store_lvalue(&b, &dest, RT_I64i, v);
      break;
    }
    case IC_GOTO: {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int li = find_label(&b, m);
      if (li >= 0)
        emit1(&b, MIR_JMP, lop(&b, b.labels[li].label));
      break;
    }
    case IC_GOTO_IF: {
      if (sp < 1)
        FAIL("goto_if underflow");
      Val c = stack[--sp];
      MIR_reg_t t = new_i64(&b);
      bini(&b, MIR_NE, t, ensure_bits(&b, &c), 0);
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int li = find_label(&b, m);
      if (li < 0)
        FAIL("goto_if target missing");
      MIR_label_t target = b.labels[li].label;
      MIR_label_t nxt = nl(&b, "gotoif_nxt");
      MIR_op_t br[3] = {lop(&b, target), rop(t), iop(0)};
      emit_arr(&b, MIR_BNE, 3, br);
      ap(&b, nxt);
      break;
    }
    case IC_BOUNDED_SWITCH:
    case IC_UNBOUNDED_SWITCH: {
      if (sp < 1)
        FAIL("switch underflow");
      Val val = stack[--sp];
      MIR_reg_t bits = ensure_bits(&b, &val);
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int64_t cnt = CL_MiscJmpCount(m), lo = CL_MiscLo(m);
      CCodeMisc *dm = CL_MiscDft(m);
      int di = dm ? find_label(&b, dm) : -1;
      MIR_label_t dft = di >= 0 ? b.labels[di].label : NULL;
      // AIWN: an unmatched switch value with no default label traps through
      // a NULL indirect jump (oracle lib.rs:2880-2894).  The trap must live
      // in its own MIR block: MIR treats `jmpi` as a terminator and drops
      // every instruction appended after it in the same block, which used
      // to silently remove the whole case chain.  Jump *around* the trap
      // block here, then emit the cases after the resume label.
      int computed_jump = 0;
      if (!dft && ty == IC_UNBOUNDED_SWITCH && cnt > 0 && !b.is_aot) {
        // AIWN: TempleOS `switch [x]` is an unconditional computed jump:
        // index a table of case-label addresses with no bounds check and
        // no default fallback.  An out-of-range x reads whatever lies past
        // the table, exactly as stock does.  The table is built here (the
        // HolyC compiler's own table is not available at compile time) and
        // its entries are filled after MIR places the labels.
        MIR_label_t *labs = calloc((size_t)cnt, sizeof *labs);
        if (!labs)
          FAIL("out of memory");
        int have = 0;
        for (int64_t i = 0; i < cnt; i++) {
          CCodeMisc *tm = CL_MiscJmpAt(m, i);
          if (!tm)
            continue;
          int li = find_label(&b, tm);
          if (li >= 0) {
            labs[i] = b.labels[li].label;
            have++;
          }
        }
        if (have == cnt) {
          // AIWN: MIR_LADDR resolves each case label to its final code
          // address during generation; store them in a stack-resident
          // table indexed by the switch value.  No post-gen patching.
          b.jtab_slot = new_i64(&b);
          emit2(&b, MIR_ALLOCA, rop(b.jtab_slot),
                iop((int64_t)align_up((size_t)cnt * 8, 16)));
          for (int64_t i = 0; i < cnt; i++) {
            MIR_reg_t a = new_i64(&b);
            emit2(&b, MIR_LADDR, rop(a), lop(&b, labs[i]));
            emit2(&b, MIR_MOV,
                  MIR_new_mem_op(b.ctx, MIR_T_I64, (int64_t)i * 8, b.jtab_slot,
                                 0, 1),
                  rop(a));
          }
          computed_jump = 1;
          // AIWN: keep the compare chain below: it makes every case label
          // reachable so MIR keeps their blocks.  The computed jump at the
          // end overrides it at runtime.
        }
        free(labs);
      }
      if (!dft) {
        dft = nl(&b, "sw_dft");
        MIR_label_t resume = nl(&b, "sw_resume");
        emit1(&b, MIR_JMP, lop(&b, resume));
        ap(&b, dft);
        emit1(&b, MIR_JMPI, iop(-1)); // trap: jump through NULL (-1 is not a pc)
        ap(&b, resume);
      }
      if (ty == IC_BOUNDED_SWITCH) {
        int64_t hi = CL_MiscHi(m);
        MIR_reg_t below = new_i64(&b), above = new_i64(&b), oor = new_i64(&b);
        bini(&b, MIR_LT, below, bits, lo);
        bini(&b, MIR_GT, above, bits, hi);
        bin(&b, MIR_OR, oor, below, above);
        MIR_op_t br[3] = {lop(&b, dft), rop(oor), iop(0)};
        emit_arr(&b, MIR_BNE, 3, br);
        MIR_label_t inside = nl(&b, "sw_inside");
        ap(&b, inside);
      }
      for (int64_t i = 0; i < cnt; i++) {
        CCodeMisc *tm = CL_MiscJmpAt(m, i);
        int li = find_label(&b, tm);
        if (li < 0)
          continue;
        MIR_label_t target = b.labels[li].label;
        MIR_reg_t c = new_i64(&b);
        bini(&b, MIR_EQ, c, bits, lo + i);
        MIR_op_t br[3] = {lop(&b, target), rop(c), iop(0)};
        emit_arr(&b, MIR_BNE, 3, br);
        ap(&b, nl(&b, "sw_chain"));
      }
      if (computed_jump) {
        // AIWN: TempleOS `switch [x]` dispatches unconditionally through
        // the table, with no bounds check and no default fallback.
        MIR_reg_t base = b.jtab_slot;
        MIR_reg_t idx = new_i64(&b), slot = new_i64(&b), target = new_i64(&b);
        bini(&b, MIR_SUB, idx, bits, lo);
#if AIWN_WASM_EMIT
        /* On native an out-of-range switch value reads whatever follows the
           table and faults.  In wasm every pc is a valid integer, so reading
           past the table would silently dispatch to another entry; trap
           instead (unsigned compare also rejects negative indices). */
        MIR_label_t sw_oor = nl(&b, "sw_oor");
        {
          MIR_reg_t inr = new_i64(&b);
          bini(&b, MIR_ULT, inr, idx, (int64_t) cnt); // in range?
          MIR_op_t br[3] = {lop(&b, sw_oor), rop(inr), iop(0)};
          emit_arr(&b, MIR_BEQ, 3, br); // jump to the trap when not in range
        }
#endif
        bini(&b, MIR_LSH, idx, idx, 3);
        bin(&b, MIR_ADD, slot, base, idx);
        emit2(&b, MIR_MOV, rop(target),
              MIR_new_mem_op(b.ctx, MIR_T_I64, 0, slot, 0, 1));
        emit1(&b, MIR_JMPI, rop(target));
#if AIWN_WASM_EMIT
        ap(&b, sw_oor);
        emit1(&b, MIR_JMPI, iop(-1)); // not a pc: the emitter traps
#endif
      } else
        emit1(&b, MIR_JMP, lop(&b, dft));
      break;
    }
    case IC_SUB_CALL: {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int li = find_label(&b, m);
      if (li < 0)
        FAIL("sub_call target missing");
      MIR_label_t target = b.labels[li].label;
      movi(&b, b.sub_ret, b.sub_ids[k]);
      emit1(&b, MIR_JMP, lop(&b, target));
      ap(&b,
         sub_cont_idx[k]); // the dispatch resumes here (oracle pending block)
      break;
    }
    case IC_SUB_RET: {
      for (int j = 0; j < nnodes; j++) {
        int id = b.sub_ids[j];
        if (!id || !sub_cont_idx[j])
          continue;
        MIR_reg_t c = new_i64(&b);
        bini(&b, MIR_EQ, c, b.sub_ret, id);
        MIR_op_t br[3] = {lop(&b, sub_cont_idx[j]), rop(c), iop(0)};
        emit_arr(&b, MIR_BNE, 3, br);
      }
      emit1(&b, MIR_JMP, lop(&b, sub_ret_default));
      if (!sub_ret_default_placed) { // place the trap target exactly once
        ap(&b, sub_ret_default);
        sub_ret_default_placed = 1;
      }
      emit1(&b, MIR_JMPI, iop(-1)); // trap (-1 is not a pc)
      break;
    }
    case IC_RAW_BYTES: {
      if (nd->integer == 0 || nd->length <= 0)
        FAIL("raw asm: null/empty blob");
      const unsigned char *body = (const unsigned char *)(uintptr_t)nd->integer;
      size_t len = (size_t)nd->length;
      AsmReloc *relocs = NULL;
      int nreloc = collect_asm_relocs(nd, &relocs);
      int inline_ok = !b.is_aot;
      for (int i = 0; i < nreloc; i++)
        if (relocs[i].kind >= AIWN_ASM_RELOC_EXPORT)
          inline_ok = 0;
      uint64_t id = 100 + (uint64_t)r;
      if (inline_ok) {
        // JIT with only ABS/REL records: emit the bytes in the function body
        // with the oracle's AIWN header; MIR reports the patch sites after
        // code placement and the backend resolves them (see below).
        size_t enc_len = 0;
        unsigned char *enc =
            asm_encode_inline(relocs, nreloc, body, len, &enc_len);
        MIR_aiwn_set_raw_bytes(b.ctx, b.func, id, enc, enc_len);
        ap(&b, MIR_aiwn_raw_bytes(b.ctx, id));
        free(enc);
      } else {
        // AOT (or blob-relative relocs): call a tiny code blob whose prologue
        // installs the HolyC frame base, exactly as in lib.rs:3066-3102.
#if AIWN_CAP_FRAME_PTR_FROM_V0
        // AIWN: the AOT blob is called with the frame base in v0 (F64 bits).
        // Install it in x29 (the AArch64 HolyC frame pointer) around the
        // inline-asm body and preserve the caller's x29/x30 backchain.  The
        // old x86 wrapper bytes were still being emitted on aarch64, so a
        // `PAUSE` inline asm blob jumped straight into x86 instructions.
        static const unsigned char prologue[8] = {
            0xfd, 0x7b, 0xbf, 0xa9, // stp x29,x30,[sp,#-16]!
            0x1d, 0x00, 0x66, 0x9e, // fmov x29,d0
        };
        static const unsigned char epilogue[8] = {
            0xfd, 0x7b, 0xc1, 0xa8, // ldp x29,x30,[sp],#16
            0xc0, 0x03, 0x5f, 0xd6, // ret
        };
        // The assembler appends `ret` to the body; drop it so the wrapper's
        // epilogue restores x29/x30 before returning.
        size_t body_len =
            (len >= 4 && body[len - 4] == 0xc0 && body[len - 3] == 0x03 &&
             body[len - 2] == 0x5f && body[len - 1] == 0xd6)
                ? len - 4
                : len;
#else
        static const unsigned char prologue[6] = {0x55, 0x66, 0x48,
                                                  0x0f, 0x7e, 0xc5};
        size_t body_len = body[len - 1] == 0xc3 ? len - 1 : len;
        static const unsigned char epilogue[2] = {0x5d, 0xc3};
#endif
        int idx = b.ndata;
        // AIWN: append straight into the data item instead of staging a
        // temporary malloc'd blob and copying it again.
        DataItem *d = data_add(&b, DK_BYTES, 16, NULL);
        data_push(&b, d, prologue, sizeof prologue);
        data_push(&b, d, body, body_len);
        data_push(&b, d, epilogue, sizeof epilogue);
        for (int i = 0; i < nreloc; i++) {
          AsmReloc rr = relocs[i];
          rr.off += (uint32_t)sizeof prologue;
          asm_add_reloc(&b, idx, &rr);
        }
        MIR_reg_t addr = data_addr(&b, idx, 0);
        MIR_reg_t fbits = to_f64(&b, b.frame_base);
        MIR_item_t pr = get_proto(&b, 1, (int[]){1}, 0);
        MIR_reg_t aa[1] = {fbits};
        emit_call(&b, NULL, NULL, pr, rop(addr), new_i64(&b), aa, 1);
      }
      free(relocs);
      break;
    }
    case IC_LOCAL:
    case IC_ARROW:
    case IC_DOT:
    case IC_ARRAY_ACC:
    case IC_PAREN:
    case IC_NAME:
    case __IC_STATICS_SIZE:
      FAIL("unsupported IC node %d", ty);
    default:
      FAIL("unhandled IC node %d", ty);
    }
  }
  AIWN_PROPAGATE(); // last lowering node's helper failed

#if AIWN_ARCH_WASM
  wasm_watch_jit_loops(&b);
#endif

  // Fallthrough return.
  restore_pins(&b);
  if (b.ret_f64) {
#if AIWN_WIN64
    MIR_reg_t z = new_i64(&b), pub = new_i64(&b);
    movi(&b, z, 0);
    mov(&b, pub, z);
    emit_insn(&b, MIR_aiwn_set_xmm0(b.ctx, rop(pub)));
    emit1(&b, MIR_RET, rop(z));
#else
    MIR_reg_t z = new_i64(&b), dz = new_i64(&b);
    movi(&b, z, 0);
    movi(&b, dz, 0);
    MIR_op_t rr[2] = {rop(z), rop(to_f64(&b, dz))};
    emit_arr(&b, MIR_RET, 2, rr);
#endif
  } else
    emit1(&b, MIR_RET, iop(0));

  // AIWN: MIR_output() for all ~27k bootstrap compiles takes longer than the
  // harnesses' timeout.  With no AIWN_CL_DUMP_FN filter, emit a compact
  // per-function line (the pinned-accessor lines come from dump_pin); with a
  // filter, dump the full MIR of just that function.
  if (cl_dump_for(b.aot_fun_name ? b.aot_fun_name : CL_CurFuncName(cc)) ||
      cl_dump_fail()) {
    const char *filter = aiwn_env_cl_dump_fn();
    if (filter && *filter) {
      MIR_output(b.ctx, stderr);
      fprintf(stderr, "\n");
    } else
      fprintf(stderr, "CLIF: fn nodes=%d aot=%d pins=%d\n", nnodes, b.is_aot,
              b.npins);
  }
  { // AIWN: temporary gen dump for && / || miscompile debugging
    static int gen_dbg_on = -1;
    if (gen_dbg_on < 0) {
      gen_dbg_on = aiwn_env_gendump() != NULL;
      if (gen_dbg_on)
        MIR_gen_set_debug_file(b.ctx, stderr);
    }
    if (gen_dbg_on)
      MIR_gen_set_debug_level(b.ctx, 1000);
  }
  MIR_finish_func(b.ctx);
  MIR_finish_module(b.ctx);
  aiwn_open_func = NULL; // AIWN: the fail-path cleanup must not double-finish
  aiwn_open_ctx = NULL;

  // ---- generate -------------------------------------------------------
  // The sink places the data area right after the code in the same
  // allocation, so the blob handed to the HolyC AOT writer is complete.
  Sink sink;
  memset(&sink, 0, sizeof sink);
  sink.heap = heap;
  // AIWN: lay out the blob only now, once every data_add() (including the
  // DK_SHORT items created by IC_SHORT_ADDR lowering) has run.  The oracle
  // assigns data indices in add_data() and fixes the blob size at the end of
  // the compile, not before lowering.
  {
    size_t cur = 0;
    for (int i = 0; i < b.ndata; i++) {
      cur = align_up(cur, b.data[i].align);
      b.data[i].off = cur;
      cur += b.data[i].len;
    }
    // AIWN: the oracle returns a 16-aligned total code+data size (lib.rs:3181).
    b.data_total = align_up(cur, 16);
  }
  sink.extra = b.data_total;
  // AIWN: Cranelift's "speed" and "speed_and_size" are the same setting;
  // MIR has no such split, so always use its fullest supported level (2)
  // on native.  The wasm JIT path exits before machinize/RA (V8 redoes
  // the work), so level 1 there -- level 2's SSA/coalescing passes are
  // pure fixed cost per tiny JIT function.  AOT bundle keeps level 2.
  (void)aiwn_opt_level;
#if AIWN_WASM_EMIT
  MIR_gen_set_optimize_level(b.ctx, b.is_aot ? 2 : 1);
#else
  MIR_gen_set_optimize_level(b.ctx, 2);
#endif
  MIR_gen_set_verify(b.ctx, CL_GetVerifyCode());
  MIR_gen_set_code_sink(b.ctx, aiwn_code_sink, &sink); // fallback
  MIR_gen_set_code_buffer_reserve(b.ctx, aiwn_code_reserve, &sink);
#if AIWN_WASM_EMIT
  /* Native BLOB_REF is RIP-relative to a colocated data blob.  An auxiliary
     WebAssembly module instead shares the host's linear memory: place the JIT
     data there and turn each token into an absolute i64 address before MIR's
     level-2 mid-end runs.  The allocation has code lifetime, just like the
     table entry that references it. */
  if (b.data_total && (AIWN_ARCH_WASM || b.is_aot)) {
    /* AIWN: AOT needs the same treatment -- its string/static/jump-table data
       must live at absolute linear-memory addresses too (the aux module cannot
       RIP-relate to a blob that is never loaded). */
    unsigned char *wasm_data;
    if (b.is_aot) {
      /* AOT code is reloaded in another process, so its data must live at an
         address that process can reproduce: the stable BSS arena. */
      wasm_data = AiwnWasmDataAlloc((size_t)b.data_total);
    } else {
      wasm_data = calloc(1, b.data_total);
      if (!wasm_data)
        FAIL("out of memory for WASM data blob");
    }
    for (int i = 0; i < b.ndata; i++) {
      DataItem *d = &b.data[i];
      if (d->bytes && d->len)
        memcpy(wasm_data + d->off, d->bytes, d->len);
    }
    for (MIR_insn_t insn = DLIST_HEAD(MIR_insn_t, b.mf->insns), next; insn;
         insn = next) {
      next = DLIST_NEXT(MIR_insn_t, insn);
      if (insn->code != MIR_AIWN_BLOB_REF)
        continue;
      size_t tok = (size_t)insn->aiwn_imm0;
      if (tok >= (size_t)b.nblob_refs)
        FAIL("WASM blob ref token out of range");
      int idx = b.blob_refs[tok].idx;
      if (idx < 0 || idx >= b.ndata)
        FAIL("WASM blob ref item out of range");
      int64_t target = (int64_t)(uintptr_t)(wasm_data + b.data[idx].off +
                                            b.blob_refs[tok].extra);
      /* BLOB_REF has only its output operand; do not append ops[1] in place. */
      MIR_insn_t mov = MIR_new_insn(b.ctx, MIR_MOV, insn->ops[0],
                                    MIR_new_int_op(b.ctx, target));
      mov->aiwn_line = insn->aiwn_line;
      DLIST_INSERT_BEFORE(MIR_insn_t, b.mf->insns, insn, mov);
      MIR_remove_insn(b.ctx, b.func, insn);
    }
    for (int i = 0; i < b.ndata; i++) {
      DataItem *d = &b.data[i];
      if (!d->misc)
        continue;
      if (d->kind == DK_RELOC) {
        CL_FinalizeRelocEx(d->misc, wasm_data + d->off, 0);
        if (b.is_aot)
          CL_AotSlotAdd(CL_RelocName(d->misc), wasm_data + d->off);
      } else if (d->kind == DK_SHORT) {
        CL_FinalizeShortReloc(d->misc, wasm_data + d->off);
        if (b.is_aot)
          CL_AotSlotAdd(CL_RelocName(d->misc), wasm_data + d->off);
      }
    }
  }
#endif
  MIR_load_module(b.ctx, b.mod);
  MIR_link(b.ctx, NULL, NULL);
  void *entry = MIR_gen(b.ctx, b.func);
#if AIWN_WASM_EMIT
  if (aiwn_aot_bundle && b.is_aot) {
    /* MIR_wasm_bundle_gen already appended the body; `entry` is BASE+ordinal.
       There is no standalone module and no build-time table link.  A JIT
       compile that happens *inside* an AOT pass (#exe blocks, initializer
       evaluation) is NOT in the bundle: MIR_gen late-links it and returns its
       live table index, so it must take the normal single-module path. */
    if (b.aot_fun_name && *b.aot_fun_name)
      CL_AotFuncAdd(b.aot_fun_name, (uint64_t)(uintptr_t)entry);
    b.code_len = 0;
    b.base = NULL;
    b.exec = entry;
    b.total = 0;
    goto wasm_finalize;
  }
#ifndef AIWN_MIR_WASM_NATIVE_JIT
  size_t wasm_module_len = 0;
  sink.write = MIR_wasm_pending(&wasm_module_len);
  entry = (void *)(uintptr_t)AiwnWasmLateLink();
  b.func->u.func->machine_code = entry;
  b.func->u.func->call_addr = entry;
  sink.exec = entry;
  b.code_len = wasm_module_len;
#endif /* AIWN_MIR_WASM_NATIVE_JIT */
#endif
  // AIWN: register finished bodies as inlining candidates for later compiles.
  // The pass is conservative (small, payload-free, no pinned regs) and matches
  // call sites by the stable HolyC symbol name, so recycled code addresses and
  // AOT short-call placeholders are never used as identities.  AOT bodies are
  // registered in the AOT namespace (b.mf->aiwn_aot), and only ever inline
  // other AOT bodies -- a JIT thunk address must never land in a module blob.
  if ((b.is_aot && b.aot_fun_name && *b.aot_fun_name) || !b.is_aot)
    MIR_aiwn_register_inline_candidate(b.ctx, b.func);
  b.code_len = MIR_gen_get_code_size(b.ctx);
  if (!entry || (!aiwn_aot_bundle && (!sink.write || b.code_len == 0)))
    FAIL("code generation failed");
#if AIWN_WASM_EMIT
#ifndef AIWN_MIR_WASM_NATIVE_JIT
  /* AIWN: AOT compiles emit one aux module per function too (no bundles), so
     they late-link exactly like JIT bodies: the module bytes land in the AOT
     code-heap reservation (the image records them) and the published code
     pointer is the stable table index.  Calls between generated functions go
     through call_indirect on that index, so no byte patching is needed. */
  b.base = sink.write;
  b.exec = entry; /* stable table index published by the late-link start fn */
  b.total = wasm_module_len;
  aiwn_wasm_last_module = (uint8_t *) sink.write;
  aiwn_wasm_last_module_len = wasm_module_len;
  goto wasm_finalize;
#endif /* AIWN_MIR_WASM_NATIVE_JIT */
#endif
  // AIWN: the reservation was sized from MIR's conservative estimate; lay out
  // the data blob from the ACTUAL code size so AOT checksums stay stable.
  sink.data_off = align_up(b.code_len, 16);
  sink.total = sink.data_off + sink.extra;
  b.base = sink.write;
  b.exec = sink.exec;
  b.total = sink.total;
  unsigned char *data_blob = b.base + sink.data_off;
  (void)data_blob;
  // AIWN: MIR reports blob-ref sites once; both the disp32 fixup and the
  // IC_SHORT_ADDR short-ref registration below consume the same arrays.
  uint64_t *blob_tokens = NULL;
  size_t *blob_offs = NULL;
  size_t nblob_refs = MIR_get_blob_ref_sites(b.ctx, &blob_tokens, &blob_offs);

  // ---- inline JIT asm relocations -------------------------------------
  // AIWN: MIR's raw-bytes emitter reports each AIWN header record with its
  // final code address.  Resolve them now, like the oracle's
  // ctx.finalize_relocs() pass.
  {
    MIR_aiwn_asm_reloc_t *ar = NULL;
    size_t nar = MIR_get_asm_reloc_sites(b.ctx, &ar);
    for (size_t i = 0; i < nar; i++) {
      AsmReloc rr;
      memset(&rr, 0, sizeof rr);
      rr.off = ar[i].off;
      rr.width = ar[i].width;
      rr.kind = ar[i].kind;
      rr.flags = ar[i].flags;
      rr.addend = ar[i].addend;
      memcpy(rr.name, ar[i].name, sizeof rr.name);
      asm_resolve_reloc(&b, &rr, (unsigned char *)(uintptr_t)ar[i].site,
                        (int64_t)(uintptr_t)b.exec,
                        (int64_t)(uintptr_t)b.exec + (int64_t)sink.data_off);
    }
    free(ar);
  }
  AIWN_PROPAGATE(); // asm_resolve_reloc() failure

  // ---- data blob finalization -----------------------------------------
  // Copy every data item into the blob (reloc slots, strings, statics, jump
  // tables).  All addresses below are blob-internal and final.
  for (int i = 0; i < b.ndata; i++) {
    DataItem *d = &b.data[i];
    if (d->bytes && d->len)
      memcpy(data_blob + d->off, d->bytes, d->len);
  }
  // AIWN: apply relocations of blob-wrapped inline asm now that the data blob
  // has its final address (oracle lib.rs:3245-3323).
  for (int i = 0; i < b.nasm_relocs; i++) {
    AsmReloc *rr = &b.asm_relocs[i].r;
    DataItem *d = &b.data[b.asm_relocs[i].data_idx];
    if (rr->off + rr->width > d->len)
      FAIL("asm reloc outside its blob");
    asm_resolve_reloc(&b, rr, data_blob + d->off + rr->off,
                      (int64_t)(uintptr_t)b.exec,
                      (int64_t)(uintptr_t)b.exec + (int64_t)sink.data_off);
  }
  // AIWN: finalize every MIR_AIWN_BLOB_REF.  Site and target are both in the
  // same blob; PC-relative encodings (x86 lea / AArch64 adr) therefore survive
  // module relocation without any load-time relocation record.  Never bake a
  // compile-time absolute base into these instructions: AOT modules are
  // copied to a base with a different page offset.
  for (size_t i = 0; i < nblob_refs; i++) {
    size_t tok = (size_t)blob_tokens[i];
    if (tok >= (size_t)b.nblob_refs)
      FAIL("blob ref token out of range");
    int idx = b.blob_refs[tok].idx;
    int64_t extra = b.blob_refs[tok].extra;
    if (idx < 0 || idx >= b.ndata)
      FAIL("blob ref item out of range");
    int64_t target = (int64_t)sink.data_off + (int64_t)b.data[idx].off + extra;
#if AIWN_CAP_BLOB_REF_ADR
    // AArch64 BLOB_REF is `adr xDst,#imm21; add xDst,xDst,#lo2`, both with
    // zero placeholders.  ADR's imm21 is the SIGNED BYTE offset: immlo (bits
    // 30:29) holds its low two bits, immhi (bits 23:5) the remaining 19.  The
    // ADD handles data items that are not 4-byte aligned.  A blob-relative
    // displacement is correct at both compile-time and load-time addresses;
    // range is +/-1 MiB, far larger than any statement's blob (~37 KiB max).
    uint32_t *site = (uint32_t *)(void *)(b.base + blob_offs[i]);
    uint32_t dst = site[0] & 0x1fu;
    int64_t disp = target - (int64_t)blob_offs[i];
    int64_t aligned = disp & ~3;
    if (aligned < -(1 << 20) || aligned >= (1 << 20))
      FAIL("blob ref ADR overflow");
    site[0] = 0x10000000u | dst | ((uint32_t)(aligned & 3) << 29) |
              ((uint32_t)((aligned >> 2) & 0x7ffff) << 5);
    site[1] = 0x91000000u | ((uint32_t)(disp & 3) << 10) | (dst << 5) | dst;
    aiwn_flush_code(site, 8);
    if (aiwn_env_blobdbg())
      fprintf(stderr,
              "BLOBREF tok=%zu site=%zu target=%lld a64=%08x/%08x disp=%lld\n",
              tok, (size_t)blob_offs[i], (long long)target, site[0], site[1],
              (long long)disp);
#else
    if (b.data[idx].kind == DK_SHORT)
      continue; /* AIWN: short-ref site, registered below */
    int64_t disp = target - ((int64_t)blob_offs[i] + 4);
    int32_t d32 = (int32_t)disp;
    if ((int64_t)d32 != disp)
      FAIL("blob ref disp32 overflow");
    if (aiwn_env_blobdbg())
      fprintf(stderr,
              "BLOBREF tok=%zu site=%zu target=%lld data_off=%zu code_len=%zu "
              "disp=%lld\n",
              tok, (size_t)blob_offs[i], (long long)target, sink.data_off,
              b.code_len, (long long)disp);
    memcpy(b.base + blob_offs[i], &d32, 4);
    aiwn_flush_code(b.base + blob_offs[i], 4);
#endif
  }
  // Reloc slots: JIT patches them through the import mechanism (the slot
  // address is final here); AOT hands the blob slot to CL_FinalizeRelocEx,
  // whose misc->addr the HolyC AOT writer turns into IET entries.
  for (int i = 0; i < b.ndata; i++) {
    DataItem *d = &b.data[i];
    if (d->kind != DK_RELOC || !d->misc)
      continue;
    void *slot = (void *)(uintptr_t)(data_blob + d->off);
    if (!b.is_aot) {
      // Match the oracle: unresolved JIT imports point at DoNothing, not NULL.
      uint64_t dn = (uint64_t)(uintptr_t)CL_DoNothingAddr();
      memcpy(data_blob + d->off, &dn, 8);
    }
    CL_FinalizeRelocEx((CCodeMisc *)d->misc, slot, b.is_aot);
  }
  for (int i = 0; i < b.ndata; i++) {
    DataItem *d = &b.data[i];
    if (d->kind == DK_JMPTAB && d->misc)
      CL_FinalizeJmpTab((CCodeMisc *)d->misc,
                        (void *)(uintptr_t)(data_blob + d->off));
  }

  // ---- E8 call sites: AOT short refs / IET entries --------------------
  // MIR reports each E8's disp32 field as an absolute blob address (the
  // sink buffer), which is exactly what CL_AddShortRef records for
  // FillInShortCalls to patch once the AOT layout is final.
  size_t *call_offs = NULL;
  const char **call_names = NULL;
  size_t ncalls = MIR_get_call_sites(b.ctx, &call_offs, &call_names);
  for (size_t i = 0; i < ncalls; i++) {
    CCodeMisc *m = short_by_name(&b, call_names[i]);
    if (m) {
      void *site = (void *)(uintptr_t)call_offs[i];
      CL_AddShortRef(m, site);
    }
  }
  if (call_offs)
    free(call_offs);
  if (call_names)
    free(call_names);

  // ---- IC_SHORT_ADDR value sites ---------------------------------------
  // AIWN: a short-address value is a `lea dst,[rip+disp32]` emitted through
  // MIR_AIWN_BLOB_REF against a DK_SHORT placeholder.  Its disp32 is a short
  // ref (FillInShortCalls writes `fun->exe_addr - (rip+4)`), not a
  // blob-internal address, so register the site with CL_AddShortRef exactly
  // like the oracle's colocated sym_ref.  The old movabs-magic emulation
  // mixed a build-time high half with a patched low half and produced calls
  // into unrelated code/data.
  for (size_t i = 0; i < nblob_refs; i++) {
    size_t tok = (size_t)blob_tokens[i];
    if (tok >= (size_t)b.nblob_refs)
      FAIL("blob ref token out of range");
    int idx = b.blob_refs[tok].idx;
    if (idx < 0 || idx >= b.ndata || b.data[idx].kind != DK_SHORT)
      continue;
    if (!b.data[idx].misc)
      FAIL("short-addr site without a symbol");
    /* AIWN: MIR_get_blob_ref_sites reports offsets from the sink buffer;
       CL_AddShortRef needs the absolute blob address (the AOT writer
       computes rip as addr - machine_code).  On AArch64 the patch target is
       the 8-byte slot the ADR loads from, not the ADR instruction itself. */
#if AIWN_CAP_SHORTREF_PTR_SLOT
    void *site =
        (void *)(uintptr_t)(b.base + sink.data_off + (size_t)b.data[idx].off);
#else
    void *site = (void *)(uintptr_t)(b.base + blob_offs[i]);
#endif
    if (aiwn_env_scdbg())
      fprintf(stderr, "SHORT-ADDR site=%#lx misc=%p\n",
              (unsigned long)blob_offs[i], (void *)b.data[idx].misc);
    CL_AddShortRef(b.data[idx].misc, site);
  }
  free(blob_tokens);
  free(blob_offs);

  // ---- dbg_info -------------------------------------------------------
  // DbgInfo contract: slot 0 = function start, then one entry per source
  // line indexed by (line - min_line), each holding the ABSOLUTE code
  // address of the line's first instruction.  aiwn_line_offs records the
  // first emission offset per line (first-or-keep, like the oracle's
  // get_srclocs_sorted + or_insert).
  if (dbg_info) {
    size_t *lines = NULL, *offs = NULL;
    size_t nl = MIR_gen_get_line_map(b.ctx, &lines, &offs);
    int64_t slots = CL_DbgInfoSlots(dbg_info);
    for (size_t i = 0; i < nl; i++) {
      int64_t idx = (int64_t)lines[i] - dbg_min;
      if (idx > 0 && idx < slots)
        dbg_info[idx] = (char *)(b.exec + offs[i]);
    }
    dbg_info[0] = (char *)b.exec;
    if (lines)
      free(lines);
    if (offs)
      free(offs);
  }

#if AIWN_WASM_EMIT
wasm_finalize:
#endif
  if (res_sz)
    *res_sz = (int64_t)b.total;
  if (cl_debug())
    fprintf(
        stderr,
        "FUNC '%s' at %p size %zu aot=%d nodes=%d lines=%lld..%lld verify=%d\n",
        aiwn_compile_dbg_name(fname && *fname ? fname : CL_CurFuncName(cc),
                              &arr, (uint32_t)n),
        b.exec, b.total, b.is_aot, nnodes, (long long)dbg_min,
        (long long)dbg_max, CL_GetVerifyCode());

  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0 = 0;
  free(nodes);
  free(params);
  free(stack);
  free(sub_cont_idx);
  free(b.sub_ids);
  free(b.fparams);
  free(sc_begin);
  free(sc_phi);
  free(sc_skip);
  free(sc_after);
  free(sc_kind);
  free(sc_op_at);
  free(chain);
  free(b.label_map);
  // AIWN: publish the entry address so later function-pointer calls can use
  // this function's typed prototype (XMM for F64, %ah for varargs).
  {
    uint64_t mask = 0;
    // AIWN: recompute here -- `praw` shares the scratch buffer that call
    // lowering reuses for per-argument MIR_T_D flags, so its contents at the
    // end of the walk are no longer the declared parameter types.
    for (int64_t i = 0; i < info.param_count && i < 64; i++) {
      int raw = info.has_cur_fun ? CL_FunMemberRaw(cc, i) : RT_I64i;
      if (!info.has_cur_fun) {
        uint32_t argi = CL_ProArgIndex(cc, i);
        if (argi > 1 && argi < (uint32_t)n)
          raw = FLAT_PREV(argi)->raw;
      }
      if (raw == RT_F64)
        mask |= 1ULL << (unsigned)i;
    }
    fnsig_add((uint64_t)(uintptr_t)b.exec, (int)info.param_count, mask,
              vararg_p);
  }
  free(b.call_vals);
  free(b.call_regs);
  free(b.call_flags);
  free(b.blob_refs);
  free(b.asm_relocs);
  for (int i = 0; i < b.ndata; i++)
    free(b.data[i].bytes);
  free(b.data);
  for (int i = 0; i < b.nimports; i++)
    free(b.imports[i].name);
  free(b.imports);
  for (int i = 0; i < b.ncall_targets; i++)
    free(b.call_targets[i].name);
  free(b.call_targets);
  for (int i = 0; i < b.nshorts; i++)
    free(b.shorts[i].name);
  free(b.shorts);
  free(b.labels);
  free(b.pins);
  free(b.ireg.v);
  free(b.ireg.ids);
  free(b.freg.v);
  free(b.freg.ids);
  free(b.ops);
  return (char *)b.exec;
aiwn_fail:
  // AIWN: explicit error path (no longjmp).  The MIR context is
  // long-lived; close the module/function so the next compile works.
  if (aiwn_open_func)
    MIR_finish_func(aiwn_open_ctx);
  if (aiwn_open_ctx)
    MIR_finish_module(aiwn_open_ctx);
  aiwn_open_ctx = NULL;
  aiwn_open_func = NULL;
  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0 = 0;
  return NULL;
}

// ---------------------------------------------------------------------------
// C entry point
// ---------------------------------------------------------------------------
char *CL_Compile(CCmpCtrl *cctrl, int64_t *res_sz, char **dbg_info,
                 CHeapCtrl *heap) {
  aiwn_bind_aot_name_bridge();
  // AIWN: match Cranelift's -march=native choice for raw bitcasts: VEX VMOVQ
  // when AVX is available, SSE2 MOVQ otherwise (Core 2 Duo and friends).
  static int vex_selected;
  // AIWN: CPUID runs exactly once per process; tell GCC/Clang this is the
  // unlikely path so the hot CL_Compile prologue stays a single test/branch.
#if defined(__GNUC__) || defined(__clang__)
#  define AIWN_ONCE_UNLIKELY(c) __builtin_expect_with_probability((c), 0, .999)
#else
#  define AIWN_ONCE_UNLIKELY(c) (c)
#endif
  if (AIWN_ONCE_UNLIKELY(!vex_selected)) {
    vex_selected = 1;
    // AIWN: query CPUID directly.  glibc's __builtin_cpu_supports() can be
    // initialized from the host auxv, which reports host features even under
    // qemu-user with a pre-AVX -cpu model; CPUID reflects the emulated ISA.
#if AIWN_ARCH_X86_64 && (defined(__GNUC__) || defined(__clang__))
    unsigned eax, ebx, ecx, edx;
    int avx = 0;
    if (__get_cpuid(1, &eax, &ebx, &ecx, &edx))
      avx = (ecx & (1u << 28)) != 0;
    // AIWN: explicit conservative override, useful when a CPUID/auxv
    // mismatch (e.g. qemu-user -cpu) would otherwise select VEX code.
    if (aiwn_env_no_avx())
      avx = 0;
    _MIR_aiwn_set_use_vex_movq(avx);
#else
    _MIR_aiwn_set_use_vex_movq(0);
#endif
  }
#undef AIWN_ONCE_UNLIKELY
  CL_AotAsmRelocClear();
  aiwn_open_ctx = NULL;
  aiwn_open_func = NULL;
  aiwn_failed = 0;
  char *result = compile_impl(cctrl, res_sz, dbg_info, heap);
  // AIWN: report an explicit propagation failure once, at the API boundary,
  // exactly where the old setjmp handler printed it.
  if (!result && aiwn_failed)
    fprintf(stderr, "MIR backend: %s\n", aiwn_err_msg);
  return result;
}
