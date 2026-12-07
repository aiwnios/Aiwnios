/* AIWN: MIR -> WebAssembly module generator (non-bytecode WASM backend).
 *
 * Included by mir-gen.cc on wasm32, in place of the x86-64 / aarch64 machine
 * generator.  It emits a *new WebAssembly module* (LEB128 sections, passive
 * element segment, `start` patch function) that late-links into the main
 * module's memory and indirect function table.  No host machine code, no
 * executable memory, no W^X machinery.  See WASM_ASSESSMENT.md W1/W3/§3.2.
 *
 * Design: MIR pseudo registers become i64 wasm locals; a pc-dispatch loop
 * (one `if (pc == k)` per MIR instruction) preserves arbitrary MIR control
 * flow without needing structured-CFG recovery.  f64 values are kept as i64
 * bit patterns and reinterpreted around f64 ops.
 */

#include <string.h>

/* ------------------------------ byte buffer ------------------------------ */

typedef struct {
  uint8_t *data;
  size_t len, cap;
  MIR_alloc_t alloc;
  int failed;
} wasm_buf_t;

static int wb_reserve (wasm_buf_t *b, size_t n) {
  if (b->failed)
    return 0;
  if (n <= b->cap - b->len)
    return 1;
  if (n > SIZE_MAX - b->len) {
    b->failed = 1;
    return 0;
  }
  size_t need = b->len + n;
  size_t cap = b->cap ? b->cap : 256;
  while (cap < need)
    cap = cap <= SIZE_MAX / 2 ? cap * 2 : need;
  uint8_t *data = (uint8_t *) realloc (b->data, cap);
  if (!data) {
    b->failed = 1;
    return 0;
  }
  b->data = data;
  b->cap = cap;
  return 1;
}

static void wb_putc (wasm_buf_t *b, uint8_t c) {
  if (wb_reserve (b, 1))
    b->data[b->len++] = c;
}

static void wb_write (wasm_buf_t *b, const void *p, size_t n) {
  if (n && wb_reserve (b, n)) {
    memcpy (b->data + b->len, p, n);
    b->len += n;
  }
}

static void wb_u32 (wasm_buf_t *b, uint32_t v) {
  do {
    uint8_t byte = v & 0x7f;
    v >>= 7;
    wb_putc (b, byte | (v ? 0x80 : 0));
  } while (v);
}

static void wb_i32 (wasm_buf_t *b, int32_t v) {
  int32_t u = v;
  int more;
  do {
    uint8_t byte = (uint8_t) u & 0x7f;
    u >>= 7;
    more = !((u == 0 && (byte & 0x40) == 0) || (u == -1 && (byte & 0x40) != 0));
    wb_putc (b, byte | (more ? 0x80 : 0));
  } while (more);
}

static void wb_i64 (wasm_buf_t *b, int64_t v) {
  int64_t u = v;
  int more;
  do {
    uint8_t byte = (uint8_t) u & 0x7f;
    u >>= 7;
    more = !((u == 0 && (byte & 0x40) == 0) || (u == -1 && (byte & 0x40) != 0));
    wb_putc (b, byte | (more ? 0x80 : 0));
  } while (more);
}

static void wb_str (wasm_buf_t *b, const char *s) {
  size_t n = strlen (s);
  wb_u32 (b, (uint32_t) n);
  wb_write (b, s, n);
}

static void wb_section (wasm_buf_t *b, uint8_t id, wasm_buf_t *body) {
  if (body->failed) {
    b->failed = 1;
    return;
  }
  wb_putc (b, id);
  wb_u32 (b, (uint32_t) body->len);
  wb_write (b, body->data, body->len);
}

/* Name sections give both browser stacks and profiler samples the right
   module-local symbol. A table slot is never a wasm function index. */
static void wb_debug_names (wasm_buf_t *out, const char *module, wasm_buf_t *functions) {
  wasm_buf_t names = {0}, modname = {0};
  wb_str (&modname, module);
  wb_str (&names, "name");
  wb_section (&names, 0, &modname);
  wb_section (&names, 1, functions);
  if (functions->failed || names.failed || modname.failed)
    out->failed = 1;
  wb_section (out, 0, &names);
  free (names.data);
  free (modname.data);
}

/* -------------------------------- opcodes -------------------------------- */

enum {
  W_UNREACHABLE = 0x00,
  W_NOP = 0x01,
  W_BLOCK = 0x02,
  W_LOOP = 0x03,
  W_IF = 0x04,
  W_ELSE = 0x05,
  W_END = 0x0b,
  W_THROW = 0x08,
  W_THROW_REF = 0x0a,
  W_BR = 0x0c,
  W_BR_TABLE = 0x0e,
  W_RETURN = 0x0f,
  W_CALL = 0x10,
  W_CALL_INDIRECT = 0x11,
  W_RETURN_CALL_INDIRECT = 0x12,
  W_DROP = 0x1a,
  W_TRY_TABLE = 0x1f,
  W_LOCAL_GET = 0x20,
  W_LOCAL_SET = 0x21,
  W_GLOBAL_GET = 0x23,
  W_GLOBAL_SET = 0x24,
  W_I32_LOAD = 0x28,
  W_I64_LOAD = 0x29,
  W_F64_LOAD = 0x2b,
  W_I64_LOAD8_S = 0x30,
  W_I64_LOAD8_U = 0x31,
  W_I64_LOAD16_S = 0x32,
  W_I64_LOAD16_U = 0x33,
  W_I64_LOAD32_S = 0x34,
  W_I64_LOAD32_U = 0x35,
  W_I32_STORE = 0x36,
  W_I64_STORE = 0x37,
  W_F64_STORE = 0x39,
  W_I64_STORE8 = 0x3c,
  W_I64_STORE16 = 0x3d,
  W_I64_STORE32 = 0x3e,
  W_I32_CONST = 0x41,
  W_I64_CONST = 0x42,
  W_I32_EQZ = 0x45,
  W_I32_EQ = 0x46,
  W_I32_LTU = 0x49,
  W_I32_GE_U = 0x4f,
  W_I32_ADD = 0x6a,
  W_I32_OR = 0x72,
  W_I64_EQZ = 0x50,
  W_I64_EQ = 0x51,
  W_I64_NE = 0x52,
  W_I64_LTS = 0x53,
  W_I64_LTU = 0x54,
  W_I64_GT_U = 0x56,
  W_I64_GTS = 0x55,
  W_I64_GTU = 0x56,
  W_I64_LES = 0x57,
  W_I64_LEU = 0x58,
  W_I64_GES = 0x59,
  W_I64_GEU = 0x5a,
  W_F64_EQ = 0x61,
  W_F64_NE = 0x62,
  W_F64_LT = 0x63,
  W_F64_GT = 0x64,
  W_F64_LE = 0x65,
  W_F64_GE = 0x66,
  W_I64_ADD = 0x7c,
  W_I64_SUB = 0x7d,
  W_I64_MUL = 0x7e,
  W_SELECT = 0x1b,
  W_I64_CLZ = 0x79,
  W_I64_CTZ = 0x7a,
  W_I64_POPCNT = 0x7b,
  W_I64_DIVS = 0x7f,
  W_I64_DIVU = 0x80,
  W_I64_REMS = 0x81,
  W_I64_REMU = 0x82,
  W_I64_AND = 0x83,
  W_I64_OR = 0x84,
  W_I64_XOR = 0x85,
  W_I64_SHL = 0x86,
  W_I64_SHRS = 0x87,
  W_I64_SHRU = 0x88,
  W_I32_WRAP_I64 = 0xa7,
  W_I64_EXTEND_I32_S = 0xac,
  W_I64_EXTEND_I32_U = 0xad,
  W_F64_ABS = 0x99,
  W_F64_NEG = 0x9a,
  W_F64_CEIL = 0x9b,
  W_F64_FLOOR = 0x9c,
  W_F64_TRUNC = 0x9d,
  W_F64_SQRT = 0x9f,
  W_F64_ADD = 0xa0,
  W_F64_SUB = 0xa1,
  W_F64_MUL = 0xa2,
  W_F64_DIV = 0xa3,
  W_I64_TRUNC_SAT_F64_S = 0x06, /* 0xfc subopcode */
  W_F64_CONVERT_I64_S = 0xb9,
  W_F64_CONVERT_I64_U = 0xba,
  W_F64_REINTERPRET_I64 = 0xbf,
  W_I64_REINTERPRET_F64 = 0xbd,
  W_REF_NULL = 0xd0,
  W_REF_IS_NULL = 0xd1,
  W_TABLE_GET = 0x25,
  W_ATOMIC_PREFIX = 0xfe,
  W_I64_ATOMIC_LOAD = 0x11,
  W_I64_ATOMIC_RMW_AND = 0x2d,
  W_I64_ATOMIC_RMW_OR = 0x34,
  W_I64_ATOMIC_RMW_XOR = 0x3b,
  W_MISC_PREFIX = 0xfc,
  W_TABLE_INIT = 0x0c,
  W_TABLE_GROW = 0x0f,
  W_TABLE_SIZE = 0x10,
  W_SIMD_PREFIX = 0xfd
};
enum {
  W_V128_LOAD = 0x00,
  W_V128_STORE = 0x0b,
  W_V128_CONST = 0x0c,
  W_V128_OR = 0x50,
  W_V128_XOR = 0x51,
  W_V128_ANY_TRUE = 0x53
};
enum { W_I32 = 0x7f, W_I64 = 0x7e, W_V128 = 0x7b, W_F64 = 0x7c, W_FUNCREF = 0x70, W_EXNREF = 0x69 };

/* --------------------------- MIR -> wasm IR ------------------------------ */

typedef struct {
  uint32_t local;
  char assigned;
} wvar_t;

#define WASM_YIELD_MAGIC INT64_C(0x4149574e594c4431) /* "AIWNYLD1" */
#define WASM_CONTEXT_SLOT 32
#define WASM_STATE_PC 8
#define WASM_STATE_FUNC 16
#define WASM_STATE_RBP 24
#define WASM_STATE_RESUME 32
#define WASM_STATE_FRAME_TOP 40
#define WASM_STATE_LOCALS 48
#define WASM_ALLOC_TOP_SLOT 64
#define WASM_ALLOC_HEAP_START 0x100000
#define WASM_FUNC_NARGS 16
/* Must match AIWN_WASM_BUNDLE_BASE in c/backend.c: the first table index of
   the AOT image bundle.  Variable indirect calls at/above the bundle end
   go through the __aiwn_jit_call import (worker link-on-demand). */
#define AIWN_BUNDLE_BASE_CONST INT64_C(1048576)

typedef struct {
  MIR_context_t ctx;
  MIR_alloc_t alloc;
  MIR_item_t func;
  wasm_buf_t body;
  wvar_t *vars;
  size_t nvars;
  uint32_t nlocals;
  uint32_t pc_local, retval_local;
  uint32_t eh_state_local, eh_code_local, setjmp_resume_local, setjmp_result_local,
      alloca_base_local, exn_local, call_callee_local,
      bundle_end_global; /* defined __aiwn_bundle_end global, or UINT32_MAX */
  int failed;
  MIR_insn_t *insns;
  size_t ninsns;
  int table64;
  int runtime_stack;
  uint32_t imported_funcs;
  uint64_t self_index; /* bundle functions: the function's own table index */
  int per_task_frames; /* allocate frame scratch from the task cell */
  uint32_t frame_cell_import; /* import index of __aiwn_frame_cell */
  uint32_t task_switch_import; /* import index of __aiwn_task_switch */
  uint32_t frame_cell_local; /* address of the task's frame-top cell */
  uint32_t scratch_local[3]; /* MIR_AIWN_ATOMIC_BIT: bit, mask, word */
} wgen_t;

/* AIWN: AOT bundles.  An AOT image is one WebAssembly module holding every
   compiled function, instead of one module per function.  Function bodies are
   emitted as MIR_gen() reaches them and are stored here by ordinal; the
   module's element segment installs them all at a fixed base, so function
   values are stable constants (base + ordinal) and intra-bundle calls are
   direct wasm calls. */
typedef struct {
  MIR_item_t func;
  wasm_buf_t body;
  int ready;
} wbundle_entry_t;

typedef struct {
  MIR_context_t ctx;
  uint64_t base;
  unsigned flags;
  int table64, runtime_stack;
  wbundle_entry_t *e;
  int n, cap;
} wbundle_t;

static wbundle_t *aiwn_bundle;

static int wbundle_ordinal (MIR_item_t func) {
  wbundle_t *bu = aiwn_bundle;
  if (bu == NULL || func == NULL)
    return -1;
  for (int i = 0; i < bu->n; i++)
    if (bu->e[i].func == func)
      return i;
  if (bu->n == bu->cap) {
    int nc = bu->cap ? bu->cap * 2 : 64;
    wbundle_entry_t *ne = (wbundle_entry_t *) realloc (bu->e, (size_t) nc * sizeof *ne);
    if (ne == NULL)
      return -1;
    memset (ne + bu->cap, 0, (size_t) (nc - bu->cap) * sizeof *ne);
    bu->e = ne;
    bu->cap = nc;
  }
  bu->e[bu->n].func = func;
  bu->e[bu->n].ready = 0;
  return bu->n++;
}

#ifdef __cplusplus
extern "C" {
#endif
void MIR_wasm_bundle_begin (MIR_context_t ctx, uint64_t base, unsigned flags) {
  if (aiwn_bundle != NULL) {
    for (int i = 0; i < aiwn_bundle->n; i++)
      free (aiwn_bundle->e[i].body.data);
    free (aiwn_bundle->e);
    free (aiwn_bundle);
    aiwn_bundle = NULL;
  }
  wbundle_t *bu = (wbundle_t *) calloc (1, sizeof *bu);
  if (bu == NULL)
    return;
  bu->ctx = ctx;
  bu->base = base;
  bu->flags = flags;
  bu->table64 = (flags & MIR_WASM_EMIT_TABLE64) != 0;
  bu->runtime_stack = (flags & MIR_WASM_EMIT_RUNTIME_STACK) != 0;
  aiwn_bundle = bu;
}

int MIR_wasm_bundle_active (void) { return aiwn_bundle != NULL; }
/* Stable table-slot count; used by the backend to reject data pointers
 * masquerading as call targets in WASM AOT images. */
int MIR_wasm_bundle_count (void) { return aiwn_bundle ? aiwn_bundle->n : 0; }
#ifdef __cplusplus
}
#endif

static void wfail (wgen_t *w, const char *msg) {
  if (!w->failed) {
    w->failed = 1;
    fprintf (stderr, "MIR-wasm: %s\n", msg);
  }
}

static uint32_t wvar_local (wgen_t *w, MIR_reg_t var) {
  if (var == MIR_NON_VAR) {
    wfail (w, "non-var operand");
    return 0;
  }
  if (w->nvars <= (size_t) var) {
    size_t nn = ((size_t) var) + 16;
    if (w->runtime_stack && !w->self_index && nn < w->nvars * 2)
      nn = w->nvars * 2;
    wvar_t *nv = (wvar_t *) realloc (w->vars, nn * sizeof *nv);
    if (nv == NULL) {
      wfail (w, "out of memory");
      return 0;
    }
    memset (nv + w->nvars, 0, (nn - w->nvars) * sizeof *nv);
    w->vars = nv;
    w->nvars = nn;
  }
  if (!w->vars[var].assigned) {
    w->vars[var].assigned = 1;
    w->vars[var].local = w->nlocals++;
  }
  /* Four i64 ABI parameters precede the i32 dispatch pc and MIR locals. */
  return w->vars[var].local + 1 + WASM_FUNC_NARGS;
}

static void w_get (wgen_t *w, MIR_op_t op, int as_f64) {
  wasm_buf_t *b = &w->body;
  switch (op.mode) {
  case MIR_OP_VAR:
  case MIR_OP_REG:
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, wvar_local (w, op.u.var));
    if (as_f64)
      wb_putc (b, W_F64_REINTERPRET_I64);
    break;
  case MIR_OP_INT:
  case MIR_OP_UINT:
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, op.u.i);
    if (as_f64)
      wb_putc (b, W_F64_REINTERPRET_I64);
    break;
  case MIR_OP_DOUBLE: {
    uint64_t bits;
    memcpy (&bits, &op.u.d, 8);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, (int64_t) bits);
    if (as_f64)
      wb_putc (b, W_F64_REINTERPRET_I64);
    break;
  }
  case MIR_OP_REF: {
    MIR_item_t item = op.u.ref;
    while (item && item->ref_def)
      item = item->ref_def;
    if (aiwn_bundle != NULL && aiwn_bundle->ctx == w->ctx &&
        w->func->u.func->aiwn_aot && item != NULL &&
        item->item_type == MIR_func_item && item != w->func &&
        item->u.func->aiwn_aot) {
      int ord = wbundle_ordinal (item);
      if (ord >= 0) {
        wb_putc (b, W_I64_CONST);
        wb_i64 (b, (int64_t) (aiwn_bundle->base + (uint64_t) ord));
        break;
      }
    }
    if (item == w->func) {
      wb_putc (b, W_GLOBAL_GET);
      wb_u32 (b, 0);
      wb_putc (b, W_I64_EXTEND_I32_U);
      break;
    }
    void *addr = NULL;
    if (item && item->item_type == MIR_func_item)
      addr = item->u.func->call_addr ? item->u.func->call_addr : item->u.func->machine_code;
    if (!addr && item)
      addr = item->addr;
    if (!addr) {
      fprintf (stderr, "MIR-wasm: unresolved ref %s\n",
               item ? MIR_item_name (w->ctx, item) : "<null>");
      wfail (w, "unresolved function reference");
      wb_putc (b, W_UNREACHABLE);
      break;
    }
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, (int64_t) (uintptr_t) addr);
    break;
  }
  default:
    fprintf (stderr, "MIR-wasm: unsupported operand mode %d\n", (int) op.mode);
    wfail (w, "unsupported MIR operand mode");
    wb_putc (b, W_UNREACHABLE);
    break;
  }
}

static void w_set_raw (wgen_t *w, uint32_t local, int from_f64) {
  if (from_f64)
    wb_putc (&w->body, W_I64_REINTERPRET_F64);
  wb_putc (&w->body, W_LOCAL_SET);
  wb_u32 (&w->body, local);
}

static void w_set (wgen_t *w, MIR_reg_t var, int from_f64) {
  w_set_raw (w, wvar_local (w, var), from_f64);
}

static void w_addr (wgen_t *w, MIR_mem_t *m) {
  /* AIWN: MEMORY64 is part of the target ABI, not an optional optimisation.
   * Keep every address component i64: wrapping here would silently alias
   * pointers separated by 4 GiB.  MIR scale is the byte multiplier. */
  wasm_buf_t *b = &w->body;
  if (m->base != MIR_NON_VAR) {
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, wvar_local (w, m->base));
  } else {
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, 0);
  }
  if (m->index != MIR_NON_VAR) {
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, wvar_local (w, m->index));
    if (m->scale != 1) {
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, m->scale);
      wb_putc (b, W_I64_MUL);
    }
    wb_putc (b, W_I64_ADD);
  }
  if (m->disp) {
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, m->disp);
    wb_putc (b, W_I64_ADD);
  }
}

static uint8_t w_load_op (MIR_type_t t) {
  switch (t) {
  case MIR_T_I8: return W_I64_LOAD8_S;
  case MIR_T_U8: return W_I64_LOAD8_U;
  case MIR_T_I16: return W_I64_LOAD16_S;
  case MIR_T_U16: return W_I64_LOAD16_U;
  case MIR_T_I32: return W_I64_LOAD32_S;
  case MIR_T_U32: return W_I64_LOAD32_U;
  case MIR_T_D: return W_F64_LOAD;
  default: return W_I64_LOAD;
  }
}
static uint8_t w_store_op (MIR_type_t t) {
  switch (t) {
  case MIR_T_I8: case MIR_T_U8: return W_I64_STORE8;
  case MIR_T_I16: case MIR_T_U16: return W_I64_STORE16;
  case MIR_T_I32: case MIR_T_U32: return W_I64_STORE32;
  case MIR_T_D: return W_F64_STORE;
  default: return W_I64_STORE;
  }
}

static uint32_t w_label_pc (wgen_t *w, MIR_insn_t target) {
  for (size_t i = 0; i < w->ninsns; i++)
    if (w->insns[i] == target)
      return (uint32_t) i;
  wfail (w, "branch to unknown MIR label");
  return 0;
}

static void w_goto (wgen_t *w, uint32_t pc) {
  wb_putc (&w->body, W_I32_CONST);
  wb_i32 (&w->body, (int32_t) pc);
  wb_putc (&w->body, W_LOCAL_SET);
  wb_u32 (&w->body, w->pc_local);
  /* The loop bottom re-dispatches whenever pc < ninsns. */
}

static void w_simd (wgen_t *w, uint32_t op) {
  wb_putc (&w->body, W_SIMD_PREFIX);
  wb_u32 (&w->body, op);
}

/* Alignment hint = log2 of the access width.  Declaring the natural
 * alignment lets the engine use aligned loads/stores; declaring 0 (1 byte)
 * for every access forces the slow unaligned path on every bulk copy. */
static void w_memarg (wgen_t *w, unsigned width, unsigned off) {
  wb_u32 (&w->body, width == 16 ? 4 : width == 8 ? 3 : width == 4 ? 2
                    : width == 2 ? 1 : 0);
  wb_u32 (&w->body, off);
}

static uint8_t w_unsigned_load (unsigned width) {
  switch (width) {
  case 8: return W_I64_LOAD;
  case 4: return W_I64_LOAD32_U;
  case 2: return W_I64_LOAD16_U;
  default: return W_I64_LOAD8_U;
  }
}

static uint8_t w_narrow_store (unsigned width) {
  switch (width) {
  case 8: return W_I64_STORE;
  case 4: return W_I64_STORE32;
  case 2: return W_I64_STORE16;
  default: return W_I64_STORE8;
  }
}

/* Emit one exact-width copy.  The caller chooses forward/backward order, so
 * this is memmove-safe even when the source and destination overlap. */
/* Up to eight vector chunks (plus a scalar tail) fit in a small bounded
   operand stack. Push each destination and loaded value first, then store in
   reverse order. No store can clobber any overlapping source bytes and no
   runtime direction branch or second copy of the Wasm body is needed. */
static void w_memcpy_small (wgen_t *w, MIR_op_t dst, MIR_op_t src, size_t size) {
  unsigned chunks[12], n = 0;
  size_t off = 0;
  for (unsigned width = 16; width; width >>= 1)
    while (size - off >= width) {
      chunks[n++] = width;
      w_get (w, dst, 0);
      w_get (w, src, 0);
      if (width == 16)
        w_simd (w, W_V128_LOAD);
      else
        wb_putc (&w->body, w_unsigned_load (width));
      w_memarg (w, width, (unsigned) off);
      off += width;
    }
  while (n > 0) {
    unsigned width = chunks[--n];
    off -= width;
    if (width == 16)
      w_simd (w, W_V128_STORE);
    else
      wb_putc (&w->body, w_narrow_store (width));
    w_memarg (w, width, (unsigned) off);
  }
}

static void w_memset_chunk (wgen_t *w, MIR_op_t dst, int64_t off, unsigned width,
                            unsigned byte, uint64_t magic) {
  w_get (w, dst, 0);
  if (off) {
    wb_putc (&w->body, W_I64_CONST);
    wb_i64 (&w->body, off);
    wb_putc (&w->body, W_I64_ADD);
  }
  if (width == 16) {
    w_simd (w, W_V128_CONST);
    for (unsigned i = 0; i < 16; i++)
      wb_putc (&w->body, (uint8_t) byte);
    w_simd (w, W_V128_STORE);
  } else {
    wb_putc (&w->body, W_I64_CONST);
    wb_i64 (&w->body, (int64_t) magic);
    wb_putc (&w->body, w_narrow_store (width));
  }
  w_memarg (w, width, 0);
}

static void w_memcmp_chunk (wgen_t *w, MIR_op_t lhs, MIR_op_t rhs, int64_t off, unsigned width) {
  w_get (w, lhs, 0);
  if (width == 16) {
    w_simd (w, W_V128_LOAD);
  } else {
    wb_putc (&w->body, w_unsigned_load (width));
  }
  w_memarg (w, width, (unsigned) off);
  w_get (w, rhs, 0);
  if (width == 16) {
    w_simd (w, W_V128_LOAD);
  } else {
    wb_putc (&w->body, w_unsigned_load (width));
  }
  w_memarg (w, width, (unsigned) off);
  if (width == 16)
    w_simd (w, W_V128_XOR);
  else
    wb_putc (&w->body, W_I64_XOR);
}

static void w_abs_load (wgen_t *w, int64_t off) {
  if (w->per_task_frames && off == WASM_ALLOC_TOP_SLOT) {
    /* The task's own frame top, never the shared Emscripten __stack_pointer:
     * one global would let concurrent JSPI task stacks allocate overlapping
     * frame storage (and colliding SETJMP pads, which re-enter the wrong
     * frame). */
    wb_putc (&w->body, W_LOCAL_GET);
    wb_u32 (&w->body, w->frame_cell_local);
    wb_putc (&w->body, W_I64_LOAD);
    wb_u32 (&w->body, 3);
    wb_u32 (&w->body, 0);
    return;
  }
  if (w->runtime_stack && off == WASM_ALLOC_TOP_SLOT) {
    wb_putc (&w->body, W_GLOBAL_GET);
    wb_u32 (&w->body, 1); /* Emscripten's mutable i64 __stack_pointer */
    return;
  }
  wb_putc (&w->body, W_I64_CONST);
  wb_i64 (&w->body, off);
  wb_putc (&w->body, W_I64_LOAD);
  wb_u32 (&w->body, 3);
  wb_u32 (&w->body, 0);
}

static void w_set_alloc_top (wgen_t *w, uint32_t local) {
  if (w->per_task_frames) {
    wb_putc (&w->body, W_LOCAL_GET);
    wb_u32 (&w->body, w->frame_cell_local);
    wb_putc (&w->body, W_LOCAL_GET);
    wb_u32 (&w->body, local);
    wb_putc (&w->body, W_I64_STORE);
    wb_u32 (&w->body, 3);
    wb_u32 (&w->body, 0);
    return;
  }
  if (w->runtime_stack) {
    wb_putc (&w->body, W_LOCAL_GET);
    wb_u32 (&w->body, local);
    wb_putc (&w->body, W_GLOBAL_SET);
    wb_u32 (&w->body, 1);
    return;
  }
  wb_putc (&w->body, W_I64_CONST);
  wb_i64 (&w->body, WASM_ALLOC_TOP_SLOT);
  wb_putc (&w->body, W_LOCAL_GET);
  wb_u32 (&w->body, local);
  wb_putc (&w->body, W_I64_STORE);
  wb_u32 (&w->body, 3);
  wb_u32 (&w->body, 0);
}

static void w_state_addr (wgen_t *w, int64_t off) {
  wb_putc (&w->body, W_LOCAL_GET);
  wb_u32 (&w->body, w->eh_state_local);
  if (off) {
    wb_putc (&w->body, W_I64_CONST);
    wb_i64 (&w->body, off);
    wb_putc (&w->body, W_I64_ADD);
  }
}

static void w_state_load (wgen_t *w, int64_t off) {
  w_state_addr (w, off);
  wb_putc (&w->body, W_I64_LOAD);
  wb_u32 (&w->body, 3);
  wb_u32 (&w->body, 0);
}

static void w_state_store_const (wgen_t *w, int64_t off, int64_t value) {
  w_state_addr (w, off);
  wb_putc (&w->body, W_I64_CONST);
  wb_i64 (&w->body, value);
  wb_putc (&w->body, W_I64_STORE);
  wb_u32 (&w->body, 3);
  wb_u32 (&w->body, 0);
}

static void w_state_store_func (wgen_t *w) {
  w_state_addr (w, WASM_STATE_FUNC);
  if (w->self_index) {
    /* One bundle module: every function knows its own stable table index. */
    wb_putc (&w->body, W_I64_CONST);
    wb_i64 (&w->body, (int64_t) w->self_index);
  } else {
    wb_putc (&w->body, W_GLOBAL_GET);
    wb_u32 (&w->body, 0); /* aux instance's late-link table index */
    wb_putc (&w->body, W_I64_EXTEND_I32_U);
  }
  wb_putc (&w->body, W_I64_STORE);
  wb_u32 (&w->body, 3);
  wb_u32 (&w->body, 0);
}

static void w_save_state (wgen_t *w, size_t next_pc) {
  w_state_store_const (w, 0, WASM_YIELD_MAGIC);
  w_state_store_const (w, WASM_STATE_PC, (int64_t) next_pc);
  w_state_store_func (w);
  w_state_store_const (w, WASM_STATE_RESUME, 0);
  w_state_addr (w, WASM_STATE_RBP);
  wb_putc (&w->body, W_LOCAL_GET);
  wb_u32 (&w->body, w->alloca_base_local);
  wb_putc (&w->body, W_I64_STORE);
  wb_u32 (&w->body, 3);
  wb_u32 (&w->body, 0);
  w_state_addr (w, WASM_STATE_FRAME_TOP);
  w_abs_load (w, WASM_ALLOC_TOP_SLOT);
  wb_putc (&w->body, W_I64_STORE);
  wb_u32 (&w->body, 3);
  wb_u32 (&w->body, 0);
  for (size_t i = 0; i < w->nvars; i++) {
    if (!w->vars[i].assigned)
      continue;
    w_state_addr (w, WASM_STATE_LOCALS + (int64_t) w->vars[i].local * 8);
    wb_putc (&w->body, W_LOCAL_GET);
    wb_u32 (&w->body, w->vars[i].local + 1 + WASM_FUNC_NARGS);
    wb_putc (&w->body, W_I64_STORE);
    wb_u32 (&w->body, 3);
    wb_u32 (&w->body, 0);
  }
}

/* A standalone shared-memory probe selects its state through memory[32].
 * The Emscripten runtime supplies an instance-local resume-state global. */
static void w_context_load (wgen_t *w) {
  if (!w->runtime_stack) {
    w_abs_load (w, WASM_CONTEXT_SLOT);
    return;
  }
  wb_putc (&w->body, W_GLOBAL_GET);
  wb_u32 (&w->body, 2);
}

static void w_emit_resume (wgen_t *w) {
  wasm_buf_t *b = &w->body;
  w_context_load (w);
  wb_putc (b, W_LOCAL_SET);
  wb_u32 (b, w->eh_state_local);
  wb_putc (b, W_LOCAL_GET);
  wb_u32 (b, w->eh_state_local);
  wb_putc (b, W_I64_EQZ);
  wb_putc (b, W_I32_EQZ);
  wb_putc (b, W_IF);
  wb_putc (b, 0x40);
  w_state_load (w, 0);
  wb_putc (b, W_I64_CONST);
  wb_i64 (b, WASM_YIELD_MAGIC);
  wb_putc (b, W_I64_EQ);
  wb_putc (b, W_IF);
  wb_putc (b, 0x40);
  /* AIWN: the saved continuation is only ours if it names this function.
   * A yield in another needs_frame function on this task (or an EH unwind
   * past w_emit_completed) leaves magic+pc behind in the shared state;
   * restoring it here would dispatch into this loop with a foreign locals
   * image (Varoom MPUpdateWin: instant throw(0) before its first insn). */
  w_state_load (w, WASM_STATE_FUNC);
  if (w->self_index) {
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, (int64_t) w->self_index);
  } else {
    wb_putc (b, W_GLOBAL_GET);
    wb_u32 (b, 0); /* aux instance's late-link table index */
    wb_putc (b, W_I64_EXTEND_I32_U);
  }
  wb_putc (b, W_I64_EQ);
  wb_putc (b, W_IF);
  wb_putc (b, 0x40);
  w_state_load (w, WASM_STATE_PC);
  wb_putc (b, W_I32_WRAP_I64);
  wb_putc (b, W_LOCAL_SET);
  wb_u32 (b, w->pc_local);
  /* pc==0 redirects to a fresh function (TaskContextSetRIP/Break), so the old
     module's local layout must not be restored.  A continuation restores all
     locals plus the SetJmp return value. */
  wb_putc (b, W_LOCAL_GET);
  wb_u32 (b, w->pc_local);
  wb_putc (b, W_I32_EQZ);
  wb_putc (b, W_I32_EQZ);
  wb_putc (b, W_IF);
  wb_putc (b, 0x40);
  w_state_load (w, WASM_STATE_RBP);
  wb_putc (b, W_LOCAL_SET);
  wb_u32 (b, w->alloca_base_local);
  w_state_load (w, WASM_STATE_FRAME_TOP);
  wb_putc (b, W_LOCAL_SET);
  wb_u32 (b, w->eh_code_local);
  w_set_alloc_top (w, w->eh_code_local);
  for (size_t i = 0; i < w->nvars; i++) {
    if (!w->vars[i].assigned)
      continue;
    w_state_load (w, WASM_STATE_LOCALS + (int64_t) w->vars[i].local * 8);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, w->vars[i].local + 1 + WASM_FUNC_NARGS);
  }
  w_state_load (w, WASM_STATE_RESUME);
  wb_putc (b, W_LOCAL_SET);
  wb_u32 (b, w->setjmp_resume_local);
  wb_putc (b, W_ELSE); /* fresh task entry: adopt the task's allocated stack */
  w_state_load (w, WASM_STATE_RBP);
  wb_putc (b, W_LOCAL_SET);
  wb_u32 (b, w->alloca_base_local);
  w_set_alloc_top (w, w->alloca_base_local);
  wb_putc (b, W_END); /* continuation / fresh entry */
  wb_putc (b, W_END); /* func match */
  wb_putc (b, W_END); /* magic */
  wb_putc (b, W_END); /* state pointer */
}

static void w_emit_completed (wgen_t *w) {
  wasm_buf_t *b = &w->body;
  w_set_alloc_top (w, w->alloca_base_local);
  w_context_load (w);
  wb_putc (b, W_LOCAL_SET);
  wb_u32 (b, w->eh_state_local);
  wb_putc (b, W_LOCAL_GET);
  wb_u32 (b, w->eh_state_local);
  wb_putc (b, W_I64_EQZ);
  wb_putc (b, W_I32_EQZ);
  wb_putc (b, W_IF);
  wb_putc (b, 0x40);
  w_state_load (w, 0);
  wb_putc (b, W_I64_CONST);
  wb_i64 (b, WASM_YIELD_MAGIC);
  wb_putc (b, W_I64_EQ);
  wb_putc (b, W_IF);
  wb_putc (b, 0x40);
  w_state_store_const (w, 0, 0);
  wb_putc (b, W_END);
  wb_putc (b, W_END);
}

static void w_emit_compare (wgen_t *w, MIR_insn_code_t c, MIR_op_t lhs, MIR_op_t rhs);
static void w_rel (wgen_t *w, MIR_insn_code_t c, MIR_op_t lhs, MIR_op_t rhs) {
  w_emit_compare (w, c, lhs, rhs);
}

/* Integer and f64 comparisons share their opcode layout with MIR's compare
 * and compare-and-branch instructions.  Emit the native WASM comparison so
 * branches receive the required i32 condition without lossy i64 round-trips. */
static int w_cmp_kind (MIR_insn_code_t c) {
  switch (c) {
  case MIR_EQ: case MIR_EQS: case MIR_NE: case MIR_NES:
  case MIR_LT: case MIR_LTS: case MIR_ULT: case MIR_ULTS:
  case MIR_LE: case MIR_LES: case MIR_ULE: case MIR_ULES:
  case MIR_GT: case MIR_GTS: case MIR_UGT: case MIR_UGTS:
  case MIR_GE: case MIR_GES: case MIR_UGE: case MIR_UGES:
  case MIR_BEQ: case MIR_BEQS: case MIR_BNE: case MIR_BNES:
  case MIR_BLT: case MIR_BLTS: case MIR_UBLT: case MIR_UBLTS:
  case MIR_BLE: case MIR_BLES: case MIR_UBLE: case MIR_UBLES:
  case MIR_BGT: case MIR_BGTS: case MIR_UBGT: case MIR_UBGTS:
  case MIR_BGE: case MIR_BGES: case MIR_UBGE: case MIR_UBGES:
    return 1;
  case MIR_FEQ: case MIR_DEQ: case MIR_FNE: case MIR_DNE:
  case MIR_FLT: case MIR_DLT: case MIR_FLE: case MIR_DLE:
  case MIR_FGT: case MIR_DGT: case MIR_FGE: case MIR_DGE:
  case MIR_FBEQ: case MIR_DBEQ: case MIR_FBNE: case MIR_DBNE:
  case MIR_FBLT: case MIR_DBLT: case MIR_FBLE: case MIR_DBLE:
  case MIR_FBGT: case MIR_DBGT: case MIR_FBGE: case MIR_DBGE:
    return 2;
  default:
    return 0;
  }
}

static uint8_t w_cmp_opcode (MIR_insn_code_t c) {
  switch (c) {
  case MIR_EQ: case MIR_EQS: case MIR_BEQ: case MIR_BEQS: return W_I64_EQ;
  case MIR_NE: case MIR_NES: case MIR_BNE: case MIR_BNES: return W_I64_NE;
  case MIR_LT: case MIR_LTS: case MIR_BLT: case MIR_BLTS: return W_I64_LTS;
  case MIR_ULT: case MIR_ULTS: case MIR_UBLT: case MIR_UBLTS: return W_I64_LTU;
  case MIR_LE: case MIR_LES: case MIR_BLE: case MIR_BLES: return W_I64_LES;
  case MIR_ULE: case MIR_ULES: case MIR_UBLE: case MIR_UBLES: return W_I64_LEU;
  case MIR_GT: case MIR_GTS: case MIR_BGT: case MIR_BGTS: return W_I64_GTS;
  case MIR_UGT: case MIR_UGTS: case MIR_UBGT: case MIR_UBGTS: return W_I64_GTU;
  case MIR_GE: case MIR_GES: case MIR_BGE: case MIR_BGES: return W_I64_GES;
  case MIR_UGE: case MIR_UGES: case MIR_UBGE: case MIR_UBGES: return W_I64_GEU;
  case MIR_FEQ: case MIR_DEQ: case MIR_FBEQ: case MIR_DBEQ: return W_F64_EQ;
  case MIR_FNE: case MIR_DNE: case MIR_FBNE: case MIR_DBNE: return W_F64_NE;
  case MIR_FLT: case MIR_DLT: case MIR_FBLT: case MIR_DBLT: return W_F64_LT;
  case MIR_FLE: case MIR_DLE: case MIR_FBLE: case MIR_DBLE: return W_F64_LE;
  case MIR_FGT: case MIR_DGT: case MIR_FBGT: case MIR_DBGT: return W_F64_GT;
  default: return W_F64_GE;
  }
}

static void w_emit_compare (wgen_t *w, MIR_insn_code_t c, MIR_op_t lhs, MIR_op_t rhs) {
  int f64 = w_cmp_kind (c) == 2;
  w_get (w, lhs, f64);
  w_get (w, rhs, f64);
  wb_putc (&w->body, w_cmp_opcode (c));
}

/* AIWN: shared arg/call emission for the jit_call trampoline paths. */
static void w_emit_generated_args (wgen_t *w, wasm_buf_t *b, MIR_insn_t insn,
                                   size_t first, size_t nargs) {
  size_t a;
  for (a = 0; a < WASM_FUNC_NARGS; a++) {
    if (a < nargs)
      w_get (w, insn->ops[first + a], 0);
    else {
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, 0);
    }
  }
}
static void w_emit_direct_generated_call (wgen_t *w, wasm_buf_t *b,
                                          MIR_insn_t insn, size_t first,
                                          size_t nargs) {
  w_emit_generated_args (w, b, insn, first, nargs);
  wb_putc (b, W_LOCAL_GET);
  wb_u32 (b, w->call_callee_local);
  if (!w->table64)
    wb_putc (b, W_I32_WRAP_I64);
  wb_putc (b, W_CALL_INDIRECT);
  wb_u32 (b, 1);
  wb_u32 (b, 0);
}
static void w_emit_jit_import_call (wgen_t *w, wasm_buf_t *b, MIR_insn_t insn,
                                    size_t first, size_t nargs,
                                    uint32_t importfn) {
  wb_putc (b, W_LOCAL_GET);
  wb_u32 (b, w->call_callee_local);
  wb_putc (b, W_I64_CONST);
  wb_i64 (b, (int64_t) nargs);
  w_emit_generated_args (w, b, insn, first, nargs);
  wb_putc (b, W_CALL);
  wb_u32 (b, importfn);
}

static int w_emit_insn (wgen_t *w, MIR_insn_t insn, size_t k) {
  int terminates = 0;
  wasm_buf_t *b = &w->body;
  MIR_insn_code_t c = insn->code;
  switch (c) {
  case MIR_LABEL:
    break;
  case MIR_USE:
    break;
  case MIR_MOV:
  case MIR_FMOV:
  case MIR_DMOV: {
    int f = c != MIR_MOV;
    if (insn->ops[0].mode == MIR_OP_MEM || insn->ops[0].mode == MIR_OP_VAR_MEM) {
      MIR_mem_t *m = &insn->ops[0].u.mem;
      w_addr (w, m);
      w_get (w, insn->ops[1], f && m->type == MIR_T_D);
      wb_putc (b, w_store_op (m->type));
      wb_u32 (b, m->type == MIR_T_I8 || m->type == MIR_T_U8 ? 0
                : m->type == MIR_T_I16 || m->type == MIR_T_U16 ? 1
                : m->type == MIR_T_I32 || m->type == MIR_T_U32 ? 2 : 3);
      wb_u32 (b, 0);
    } else if (insn->ops[1].mode == MIR_OP_MEM || insn->ops[1].mode == MIR_OP_VAR_MEM) {
      MIR_mem_t *m = &insn->ops[1].u.mem;
      w_addr (w, m);
      wb_putc (b, w_load_op (m->type));
      wb_u32 (b, m->type == MIR_T_I8 || m->type == MIR_T_U8 ? 0
                : m->type == MIR_T_I16 || m->type == MIR_T_U16 ? 1
                : m->type == MIR_T_I32 || m->type == MIR_T_U32 ? 2 : 3);
      wb_u32 (b, 0);
      w_set (w, insn->ops[0].u.var, f && m->type == MIR_T_D);
    } else {
      w_get (w, insn->ops[1], f);
      w_set (w, insn->ops[0].u.var, f);
    }
    break;
  }
  case MIR_EXT8: case MIR_EXT16: case MIR_EXT32: {
    int shift = c == MIR_EXT8 ? 56 : c == MIR_EXT16 ? 48 : 32;
    w_get (w, insn->ops[1], 0);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, shift);
    wb_putc (b, W_I64_SHL);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, shift);
    wb_putc (b, W_I64_SHRS);
    w_set (w, insn->ops[0].u.var, 0);
    break;
  }
  case MIR_UEXT8: case MIR_UEXT16: case MIR_UEXT32:
    w_get (w, insn->ops[1], 0);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, c == MIR_UEXT8 ? 0xff : c == MIR_UEXT16 ? 0xffff : INT64_C(0xffffffff));
    wb_putc (b, W_I64_AND);
    w_set (w, insn->ops[0].u.var, 0);
    break;
  case MIR_I2D: case MIR_UI2D:
    w_get (w, insn->ops[1], 0);
    wb_putc (b, c == MIR_I2D ? W_F64_CONVERT_I64_S : W_F64_CONVERT_I64_U);
    w_set (w, insn->ops[0].u.var, 1);
    break;
  case MIR_D2I:
    w_get (w, insn->ops[1], 1);
    wb_putc (b, W_MISC_PREFIX);
    wb_u32 (b, W_I64_TRUNC_SAT_F64_S);
    w_set (w, insn->ops[0].u.var, 0);
    break;
  case MIR_NEG: case MIR_NEGS:
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, 0);
    w_get (w, insn->ops[1], 0);
    wb_putc (b, W_I64_SUB);
    w_set (w, insn->ops[0].u.var, 0);
    break;
  case MIR_DNEG: case MIR_AIWN_DNEG:
    w_get (w, insn->ops[1], 1);
    wb_putc (b, W_F64_NEG);
    w_set (w, insn->ops[0].u.var, 1);
    break;
  case MIR_AIWN_DSQRT:
    w_get (w, insn->ops[1], 1);
    wb_putc (b, W_F64_SQRT);
    w_set (w, insn->ops[0].u.var, 1);
    break;
  case MIR_AIWN_WASM_F64_UNOP:
    w_get (w, insn->ops[1], 1);
    wb_putc (b, (uint8_t) insn->aiwn_imm0);
    w_set (w, insn->ops[0].u.var, 1);
    break;
  case MIR_AIWN_WASM_BITSCAN:
    /* imm0 == 0: Bsf(x) = x == 0 ? -1 : i64.ctz(x)
       imm0 == 1: Bsr(x) = x == 0 ? -1 : (63 - i64.clz(x))
       imm0 == 2: BCnt(x) = i64.popcnt(x) */
    if (insn->aiwn_imm0 == 2) {
      w_get (w, insn->ops[1], 0);
      wb_putc (b, W_I64_POPCNT);
    } else {
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, -1);
      if (insn->aiwn_imm0) {
        wb_putc (b, W_I64_CONST);
        wb_i64 (b, 63);
        w_get (w, insn->ops[1], 0);
        wb_putc (b, W_I64_CLZ);
        wb_putc (b, W_I64_SUB);
      } else {
        w_get (w, insn->ops[1], 0);
        wb_putc (b, W_I64_CTZ);
      }
      w_get (w, insn->ops[1], 0);
      wb_putc (b, W_I64_EQZ);
      wb_putc (b, W_SELECT);
    }
    w_set (w, insn->ops[0].u.var, 0);
    break;
  case MIR_AIWN_WASM_SELECT:
  case MIR_AIWN_WASM_DSELECT:
    /* Every MIR register is an i64 bit container in wasm locals, so select
       on raw i64 bits works for both I64 and D without reinterpret ops. */
    w_get (w, insn->ops[2], 0);
    w_get (w, insn->ops[3], 0);
    w_get (w, insn->ops[1], 0);
    wb_putc (b, W_I64_EQZ);
    wb_putc (b, W_I32_EQZ);
    wb_putc (b, W_SELECT);
    w_set (w, insn->ops[0].u.var, 0);
    break;
  case MIR_AIWN_I2D_BITS:
  case MIR_AIWN_D2I_BITS:
    /* Every MIR value is already an i64 bit container in this backend. */
    w_get (w, insn->ops[1], 0);
    w_set (w, insn->ops[0].u.var, 0);
    break;
  case MIR_ADD: case MIR_ADDS: case MIR_SUB: case MIR_SUBS:
  case MIR_MUL: case MIR_MULS: case MIR_AND: case MIR_ANDS:
  case MIR_OR: case MIR_ORS: case MIR_XOR: case MIR_XORS:
  case MIR_LSH: case MIR_LSHS: case MIR_RSH: case MIR_RSHS:
  case MIR_URSH: case MIR_URSHS: case MIR_DIV: case MIR_DIVS:
  case MIR_UDIV: case MIR_UDIVS: case MIR_MOD: case MIR_MODS:
  case MIR_UMOD: case MIR_UMODS: {
    uint8_t op = W_I64_ADD;
    switch (c) {
    case MIR_ADD: case MIR_ADDS: op = W_I64_ADD; break;
    case MIR_SUB: case MIR_SUBS: op = W_I64_SUB; break;
    case MIR_MUL: case MIR_MULS: op = W_I64_MUL; break;
    case MIR_AND: case MIR_ANDS: op = W_I64_AND; break;
    case MIR_OR: case MIR_ORS: op = W_I64_OR; break;
    case MIR_XOR: case MIR_XORS: op = W_I64_XOR; break;
    case MIR_LSH: case MIR_LSHS: op = W_I64_SHL; break;
    case MIR_RSH: case MIR_RSHS: op = W_I64_SHRS; break;
    case MIR_URSH: case MIR_URSHS: op = W_I64_SHRU; break;
    case MIR_DIV: case MIR_DIVS: op = W_I64_DIVS; break;
    case MIR_UDIV: case MIR_UDIVS: op = W_I64_DIVU; break;
    case MIR_MOD: case MIR_MODS: op = W_I64_REMS; break;
    default: op = W_I64_REMU; break;
    }
    w_get (w, insn->ops[1], 0);
    w_get (w, insn->ops[2], 0);
    wb_putc (b, op);
    w_set (w, insn->ops[0].u.var, 0);
    break;
  }
  case MIR_FADD: case MIR_DADD: case MIR_FSUB: case MIR_DSUB:
  case MIR_FMUL: case MIR_DMUL: case MIR_FDIV: case MIR_DDIV: {
    uint8_t op = W_F64_ADD;
    switch (c) {
    case MIR_FADD: case MIR_DADD: op = W_F64_ADD; break;
    case MIR_FSUB: case MIR_DSUB: op = W_F64_SUB; break;
    case MIR_FMUL: case MIR_DMUL: op = W_F64_MUL; break;
    default: op = W_F64_DIV; break;
    }
    w_get (w, insn->ops[1], 1);
    w_get (w, insn->ops[2], 1);
    wb_putc (b, op);
    w_set (w, insn->ops[0].u.var, 1);
    break;
  }
  case MIR_EQ: case MIR_EQS: case MIR_NE: case MIR_NES:
  case MIR_LT: case MIR_LTS: case MIR_ULT: case MIR_ULTS:
  case MIR_LE: case MIR_LES: case MIR_ULE: case MIR_ULES:
  case MIR_GT: case MIR_GTS: case MIR_UGT: case MIR_UGTS:
  case MIR_GE: case MIR_GES: case MIR_UGE: case MIR_UGES:
  case MIR_FEQ: case MIR_DEQ: case MIR_FNE: case MIR_DNE:
  case MIR_FLT: case MIR_DLT: case MIR_FLE: case MIR_DLE:
  case MIR_FGT: case MIR_DGT: case MIR_FGE: case MIR_DGE:
    w_rel (w, c, insn->ops[1], insn->ops[2]);
    wb_putc (b, W_I64_EXTEND_I32_U);
    w_set (w, insn->ops[0].u.var, 0);
    break;
  case MIR_JMP:
    w_goto (w, w_label_pc (w, insn->ops[0].u.label));
    terminates = 1;
    break;
  case MIR_LADDR:
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, w_label_pc (w, insn->ops[1].u.label));
    w_set (w, insn->ops[0].u.var, 0);
    break;
  case MIR_JMPI: {
    /* MIR warns that jmpi terminates its block; keep it out of line and let
       the dispatch loop select the saved label pc on the next iteration.
       A computed jump must land inside this function: HolyC treats a jump
       through a non-label value (the backend's "jump through NULL" trap idiom,
       or an out-of-range `switch [x]` index) as undefined behaviour, and on
       native it faults.  In wasm every pc is a plain integer, so an unchecked
       jump would silently resume at an arbitrary instruction -- trap instead
       and publish the offending target in the aux scratch memory (offset 16,
       counter at 24) for the page poller. */
    w_get (w, insn->ops[0], 0);
    wb_putc (b, W_I32_WRAP_I64);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, w->pc_local);
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, w->pc_local);
    wb_putc (b, W_I32_CONST);
    wb_i32 (b, (int32_t) w->ninsns);
    wb_putc (b, W_I32_GE_U);
    wb_putc (b, W_IF);
    wb_putc (b, 0x40);
    wb_putc (b, W_I32_CONST);
    wb_i32 (b, 16);
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, w->pc_local);
    wb_putc (b, W_I64_EXTEND_I32_U);
    wb_putc (b, W_I64_STORE);
    wb_u32 (b, 0x40 | 3); /* multi-memory flag + natural align */
    wb_u32 (b, 1);        /* memory 1: __aiwn_scratch */
    wb_u32 (b, 0);
    wb_putc (b, W_UNREACHABLE);
    wb_putc (b, W_END);
    terminates = 1;
    break;
  }
  case MIR_BT:
  case MIR_BTS:
  case MIR_BF:
  case MIR_BFS: {
    /* Select fallthrough first; a taken conditional branch overwrites it. */
    w_goto (w, (uint32_t) k + 1);
    w_get (w, insn->ops[1], 0);
    if (c == MIR_BT || c == MIR_BTS) {
      /* call_indirect/if conditions are i32: turn nonzero i64 into 1. */
      wb_putc (b, W_I64_EQZ);
      wb_putc (b, W_I32_EQZ);
    } else {
      /* BF/BFS branch when the i64 condition is zero. */
      wb_putc (b, W_I64_EQZ);
    }
    wb_putc (b, W_IF);
    wb_putc (b, 0x40);
    w_goto (w, w_label_pc (w, insn->ops[0].u.label));
    wb_putc (b, W_END);
    terminates = 1;
    break;
  }
  case MIR_BEQ: case MIR_BEQS: case MIR_BNE: case MIR_BNES:
  case MIR_BLT: case MIR_BLTS: case MIR_UBLT: case MIR_UBLTS:
  case MIR_BLE: case MIR_BLES: case MIR_UBLE: case MIR_UBLES:
  case MIR_BGT: case MIR_BGTS: case MIR_UBGT: case MIR_UBGTS:
  case MIR_BGE: case MIR_BGES: case MIR_UBGE: case MIR_UBGES:
  case MIR_FBEQ: case MIR_DBEQ: case MIR_FBNE: case MIR_DBNE:
  case MIR_FBLT: case MIR_DBLT: case MIR_FBLE: case MIR_DBLE:
  case MIR_FBGT: case MIR_DBGT: case MIR_FBGE: case MIR_DBGE:
    w_goto (w, (uint32_t) k + 1);
    w_rel (w, c, insn->ops[1], insn->ops[2]);
    wb_putc (b, W_IF);
    wb_putc (b, 0x40);
    w_goto (w, w_label_pc (w, insn->ops[0].u.label));
    wb_putc (b, W_END);
    terminates = 1;
    break;
  case MIR_AIWN_WASM_MEMORY_COPY:
  case MIR_AIWN_WASM_MEMORY_FILL: {
    const int fill = c == MIR_AIWN_WASM_MEMORY_FILL;
    const int guard_zero = insn->ops[2].mode != MIR_OP_INT;
    if (guard_zero) {
      /* A zero-size no-op must not validate either address. */
      w_get (w, insn->ops[2], 0);
      wb_putc (b, W_I64_EQZ);
      wb_putc (b, W_I32_EQZ);
      wb_putc (b, W_IF);
      wb_putc (b, 0x40);
    }
    w_get (w, insn->ops[0], 0);
    w_get (w, insn->ops[1], 0);
    if (fill) wb_putc (b, W_I32_WRAP_I64); /* memory.fill consumes i32, uses low byte */
    w_get (w, insn->ops[2], 0);
    wb_putc (b, W_MISC_PREFIX);
    wb_u32 (b, fill ? 11 : 10); /* memory.fill / memory.copy */
    wb_u32 (b, 0); /* destination: shared application memory64 */
    if (!fill) wb_u32 (b, 0); /* source memory for memory.copy only */
    if (guard_zero) wb_putc (b, W_END);
    break;
  }
  case MIR_AIWN_MEMCPY_SMALL: {
    size_t size = (size_t) insn->aiwn_imm0;
    if (size == 0 || size > 128) {
      wfail (w, "small memcpy size is outside 1..128");
      break;
    }
    w_memcpy_small (w, insn->ops[0], insn->ops[1], size);
    break;
  }
  case MIR_AIWN_MEMSET_SMALL: {
    size_t size = (size_t) insn->aiwn_imm0;
    unsigned byte = (unsigned) insn->aiwn_imm1;
    uint64_t magic = (uint64_t) byte * 0x0101010101010101ULL;
    int64_t off = 0;
    size_t remain = size;
    if (size == 0 || size > 128 || byte > 255) {
      wfail (w, "small memset metadata is invalid");
      break;
    }
    for (unsigned width = 16; width; width >>= 1) {
      while (remain >= width) {
        w_memset_chunk (w, insn->ops[0], off, width, byte, magic);
        off += (int64_t) width;
        remain -= width;
      }
    }
    break;
  }
  case MIR_AIWN_MEMCMP_SMALL: {
    size_t size = (size_t) insn->aiwn_imm0;
    int64_t off = 0;
    size_t remain = size;
    if (size == 0 || size > 128) {
      wfail (w, "small memcmp size is outside 1..128");
      break;
    }
    int have_vec = 0, have_tail = 0;
    while (remain >= 16) {
      w_memcmp_chunk (w, insn->ops[1], insn->ops[2], off, 16);
      if (have_vec) w_simd (w, W_V128_OR);
      have_vec = 1;
      off += 16;
      remain -= 16;
    }
    if (have_vec) w_simd (w, W_V128_ANY_TRUE);
    for (unsigned width = 8; width; width >>= 1)
      if (remain >= width) {
        w_memcmp_chunk (w, insn->ops[1], insn->ops[2], off, width);
        if (have_tail) wb_putc (b, W_I64_OR);
        have_tail = 1;
        off += width;
        remain -= width;
      }
    if (have_tail) {
      wb_putc (b, W_I64_EQZ);
      wb_putc (b, W_I32_EQZ);
      if (have_vec) wb_putc (b, W_I32_OR);
    }
    wb_putc (b, W_I64_EXTEND_I32_U);
    w_set (w, insn->ops[0].u.var, 0);
    break;
  }
  case MIR_AIWN_YIELD:
    if (!w->task_switch_import) {
      /* Aux/JIT modules have no host task-switch import: keep the legacy
       * return-magic path (their caller performs the context switch). */
      w_get (w, insn->ops[0], 0);
      wb_putc (b, W_LOCAL_SET);
      wb_u32 (b, w->eh_state_local);
      w_save_state (w, k + 1);
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, MIR_WASM_YIELD_RESULT);
      wb_putc (b, W_RETURN);
      terminates = 1;
      break;
    }
    /* Pure-wasm task switch.  The current frame's state area already holds
     * this function's index; save its pc and locals there, ask the host to
     * make the next task current (one wasm call, no promise/microtask), then
     * tail-call the next task's entry.  Its resume prologue restores the saved
     * locals and dispatches at the saved pc.  Tail calls keep the wasm stack
     * constant no matter how many times tasks switch. */
    w_save_state (w, k + 1);
    w_get (w, insn->ops[0], 0); /* next task */
    wb_putc (b, W_CALL);
    wb_u32 (b, w->task_switch_import);
    wb_putc (b, W_GLOBAL_SET);     /* returned next state pointer */
    wb_u32 (b, 2);
    wb_putc (b, W_GLOBAL_GET);     /* target function index from its state */
    wb_u32 (b, 2);
    wb_putc (b, W_I64_LOAD);
    wb_u32 (b, 3);
    wb_u32 (b, 16);               /* WASM_STATE_FUNC */
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, w->eh_code_local);
    for (size_t a = 0; a < WASM_FUNC_NARGS; a++) {
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, 0);
    }
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, w->eh_code_local);
    if (!w->table64)
      wb_putc (b, W_I32_WRAP_I64);
    wb_putc (b, W_RETURN_CALL_INDIRECT);
    wb_u32 (b, 1);
    wb_u32 (b, 0);
    terminates = 1;
    break;
  case MIR_ALLOCA: {
    if (w->runtime_stack) {
      /* Emscripten stacks grow down.  Return the aligned allocation address
         and publish it as the new stack pointer, just like native alloca. */
      w_get (w, insn->ops[1], 0);
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, 15);
      wb_putc (b, W_I64_ADD);
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, -16);
      wb_putc (b, W_I64_AND);
      wb_putc (b, W_LOCAL_SET);
      wb_u32 (b, w->eh_code_local);
      w_abs_load (w, WASM_ALLOC_TOP_SLOT);
      wb_putc (b, W_LOCAL_GET);
      wb_u32 (b, w->eh_code_local);
      wb_putc (b, W_I64_SUB);
      wb_putc (b, W_LOCAL_SET);
      wb_u32 (b, w->eh_code_local);
      wb_putc (b, W_LOCAL_GET);
      wb_u32 (b, w->eh_code_local);
      w_set (w, insn->ops[0].u.var, 0);
      w_set_alloc_top (w, w->eh_code_local);
    } else {
      w_abs_load (w, WASM_ALLOC_TOP_SLOT);
      w_set (w, insn->ops[0].u.var, 0);
      w_get (w, insn->ops[0], 0);
      w_get (w, insn->ops[1], 0);
      wb_putc (b, W_I64_ADD);
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, 15);
      wb_putc (b, W_I64_ADD);
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, -16);
      wb_putc (b, W_I64_AND);
      wb_putc (b, W_LOCAL_SET);
      wb_u32 (b, w->eh_code_local);
      w_set_alloc_top (w, w->eh_code_local);
    }
    break;
  }
  case MIR_BSTART:
    w_abs_load (w, WASM_ALLOC_TOP_SLOT);
    w_set (w, insn->ops[0].u.var, 0);
    break;
  case MIR_BEND:
    w_get (w, insn->ops[0], 0);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, w->eh_code_local);
    w_set_alloc_top (w, w->eh_code_local);
    break;
  case MIR_AIWN_SETJMP:
    /* Native setjmp returns twice.  `setjmp_result_local` is the second-return
       flag: 0 on the first pass (arm this frame and stamp the pad), 1 when the
       catch handler re-enters at this instruction after a LONGJMP.  The pad is
       NOT re-armed on the second return: throw() already did SysUntry, so the
       CExcept is no longer on the task's exception queue. */
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, w->setjmp_result_local);
    wb_putc (b, W_I64_EQZ);
    wb_putc (b, W_IF);
    wb_putc (b, 0x40);
    w_get (w, insn->ops[1], 0);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, w->setjmp_resume_local);
    /* Stamp the pad with its own address: throw() copies the pad to a local
       before longjmp, so the cookie (not the address) is what identifies the
       target frame. */
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, w->setjmp_resume_local);
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, w->setjmp_resume_local);
    wb_putc (b, W_I64_STORE);
    wb_u32 (b, 3);
    wb_u32 (b, 0);
    /* pad[1] = k (this SETJMP): throw() copies the pad, so the copy carries
       the correct resume pc even when a nested setjmp ran later.  Resuming at
       k (not k+1) re-executes SETJMP, which then returns 1. */
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, w->setjmp_resume_local);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, 8);
    wb_putc (b, W_I64_ADD);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, (int64_t) k);
    wb_putc (b, W_I64_STORE);
    wb_u32 (b, 3);
    wb_u32 (b, 0);
    /* A setjmp-armed state may be the continuation a task switch lands on:
     * native longjmp resumes inside this same function, but our wasm tail
     * call needs the owning function's stable table index. */
    w_state_addr (w, WASM_STATE_FUNC);
    if (w->self_index) {
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, (int64_t) w->self_index);
    } else {
      wb_putc (b, W_GLOBAL_GET);
      wb_u32 (b, 0);
      wb_putc (b, W_I64_EXTEND_I32_U);
    }
    wb_putc (b, W_I64_STORE);
    wb_u32 (b, 3);
    wb_u32 (b, 0);
    wb_putc (b, W_END);
    /* result = setjmp_result_local; clear the flag */
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, w->setjmp_result_local);
    w_set (w, insn->ops[0].u.var, 0);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, 0);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, w->setjmp_result_local);
    break;
  case MIR_AIWN_LONGJMP:
    /* Unwind with wasm EH.  The payload is (cookie, resume pc): the cookie
       (pad[0], stamped by SETJMP with the pad's own address) lets the owning
       frame recognise the throw, and the pc (pad[1]) travels WITH the
       exception.  It must not pass through the shared scratch memory: with
       per-task JSPI stacks a longjmp on one task would otherwise overwrite
       the resume pc another task's handler is about to read. */
    w_get (w, insn->ops[0], 0);
    wb_putc (b, W_I64_LOAD);   /* cookie stamped by SETJMP */
    wb_u32 (b, 3);
    wb_u32 (b, 0);
    w_get (w, insn->ops[0], 0);
    wb_putc (b, W_I64_LOAD);   /* pad[1]: the stamped resume pc */
    wb_u32 (b, 3);
    wb_u32 (b, 8);
    wb_putc (b, W_THROW);
    wb_u32 (b, 0);
    terminates = 1;
    break;
  case MIR_AIWN_CONTEXT_SET_RIP:
    w_get (w, insn->ops[0], 0);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, w->eh_state_local);
    w_state_store_const (w, 0, WASM_YIELD_MAGIC);
    w_state_store_const (w, WASM_STATE_PC, 0);
    w_state_store_const (w, WASM_STATE_RESUME, 1);
    w_state_addr (w, WASM_STATE_FUNC);
    w_get (w, insn->ops[1], 0);
    wb_putc (b, W_I64_STORE);
    wb_u32 (b, 3);
    wb_u32 (b, 0);
    break;
  case MIR_AIWN_THROW:
    /* One module-local HolyC tag carries both the saved continuation and the
       TempleOS exception code.  catch_ref in the function wrapper additionally
       preserves the engine's exnref for debugger inspection/rethrow. */
    w_get (w, insn->ops[0], 0);
    w_get (w, insn->ops[1], 0);
    wb_putc (b, W_THROW);
    wb_u32 (b, 0);
    terminates = 1;
    break;
  case MIR_RET: {
    if (insn->nops > 0)
      w_get (w, insn->ops[insn->nops - 1], 0);
    else {
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, 0);
    }
    w_set_raw (w, w->retval_local, 0);
    w_goto (w, (uint32_t) w->ninsns);
    terminates = 1;
    break;
  }
  case MIR_CALL:
  case MIR_INLINE:
  case MIR_INLAY: {
    /* Native target_machinize similarly turns undecayed INLINE/INLAY into a
       normal call.  MIR layout is proto, callee, optional result(s), args. */
    MIR_item_t proto = insn->ops[0].mode == MIR_OP_REF ? insn->ops[0].u.ref : NULL;
    size_t nres = proto && proto->item_type == MIR_proto_item ? proto->u.proto->nres : 1;
    if (nres > 1) {
      wfail (w, "multi-result calls are not implemented");
      break;
    }
    size_t first = 2 + nres, nargs = insn->nops - first;
    if (nargs > WASM_FUNC_NARGS) {
      wfail (w, "more than 16 call arguments");
      break;
    }
    if (aiwn_bundle != NULL && aiwn_bundle->ctx == w->ctx &&
        w->func->u.func->aiwn_aot && insn->ops[1].mode == MIR_OP_REF) {
      MIR_item_t target = insn->ops[1].u.ref;
      while (target && target->ref_def)
        target = target->ref_def;
      if (target != NULL && target->item_type == MIR_func_item &&
          target->u.func->aiwn_aot) {
        int ord = wbundle_ordinal (target);
        if (ord < 0) {
          wfail (w, "bundle ordinal allocation failed");
          break;
        }
        for (size_t a = 0; a < WASM_FUNC_NARGS; a++) {
          if (a < nargs)
            w_get (w, insn->ops[first + a], 0);
          else {
            wb_putc (b, W_I64_CONST);
            wb_i64 (b, 0);
          }
        }
        wb_putc (b, W_CALL);
        wb_u32 (b, (uint32_t) (w->imported_funcs + ord)); /* imported functions first */
        if (nres)
          w_set (w, insn->ops[2].u.var, 0);
        else
          wb_putc (b, W_DROP);
        break;
      }
    }
    /* The bundle's task switch is a dedicated Suspending import: the JS
       function parks this wasm stack directly, so no JS adapter frame sits
       between the suspended stack and the engine. */
    if (w->runtime_stack && aiwn_bundle != NULL && aiwn_bundle->ctx == w->ctx &&
        w->func != NULL && w->func->u.func->aiwn_aot &&
        insn->ops[1].mode == MIR_OP_REF && nargs == 2) {
      MIR_item_t yt = insn->ops[1].u.ref;
      while (yt && yt->ref_def)
        yt = yt->ref_def;
      if (yt && yt->item_type == MIR_import_item &&
          !strcmp (MIR_item_name (w->ctx, yt), "AiwnWasmYield")) {
        w_get (w, insn->ops[first], 0);
        w_get (w, insn->ops[first + 1], 0);
        wb_putc (b, W_CALL);
        wb_u32 (b, 1); /* env.__aiwn_yield(self, next) */
        if (nres)
          w_set (w, insn->ops[2].u.var, 0);
        else
          wb_putc (b, W_DROP);
        break;
      }
    }
    /* MIR may simplify a host C import to an immediate table index.  Such an
       index has its own C signature, so use the JS FFI adapter; generated
       references keep the direct call_indirect path. */
    int host_ffi = w->runtime_stack && insn->ops[1].mode != MIR_OP_REF;
    /* AIWN: an immediate callee at/above the bundle base is a generated
     * function (bundle or JIT), not a host C import (those live at low
     * Emscripten table indices).  Route it through the generated-call
     * dispatch below (same-segment direct call) instead of the nested
     * __aiwn_ffi_suspend segment -- aux code calls bundle math helpers
     * (D3Sub, TaskValidate, ...) pervasively in hot loops, and a JSPI
     * segment per call is orders of magnitude slower. */
    if (w->runtime_stack && insn->ops[1].mode == MIR_OP_INT &&
        insn->ops[1].u.i >= AIWN_BUNDLE_BASE_CONST)
      host_ffi = 0;
    /* The task switch parks the calling wasm stack.  Its call site must use
       the Suspending FFI import so V8 can suspend across the JS adapter; all
       other host calls use the plain import and return synchronously (a
       suspending import call allocates a stack segment and, done millions of
       times during load, exhausts V8's stack memory). */
    /* Bootstrap/JIT modules are single-function modules: every call between
       them crosses JS, and generated HolyC can Yield at any depth.  Their FFI
       calls therefore keep the old promisified path.  AOT bundle code makes
       intra-image calls as direct wasm calls, so only the task-switch C import
       needs the Suspending import. */
    /* AIWN: host calls default to the plain trampoline import (same
     * segment, no JS).  Only imports that genuinely suspend cross the
     * Suspending import: the latch break poll (awaits an event-loop
     * turn), the task switch, and the EM_ASYNC profiler entries.  The
     * previous aux-wide default paid a JSPI segment per C call. */
    int suspend_ffi = 0;
    if (insn->aiwn_name &&
        (!strcmp (insn->aiwn_name, "AiwnWasmBreakCheck") ||
         !strcmp (insn->aiwn_name, "AiwnWasmProfStart") ||
         !strcmp (insn->aiwn_name, "AiwnWasmProfStop")))
      suspend_ffi = 1;
    if (w->runtime_stack && !suspend_ffi && insn->ops[1].mode == MIR_OP_REF) {
      MIR_item_t t = insn->ops[1].u.ref;
      while (t && t->ref_def)
        t = t->ref_def;
      if (t && t->item_type == MIR_import_item) {
        const char *nm = MIR_item_name (w->ctx, t);
        if (nm && (!strcmp (nm, "AiwnWasmYield") ||
                   !strcmp (nm, "AiwnWasmProfStart") ||
                   !strcmp (nm, "AiwnWasmProfStop")))
          suspend_ffi = 1;
      }
    }
    if (w->runtime_stack && insn->ops[1].mode == MIR_OP_REF) {
      MIR_item_t target = insn->ops[1].u.ref;
      while (target && target->ref_def)
        target = target->ref_def;
      host_ffi = target && target->item_type == MIR_import_item;
    }
    int bundle_ctx = aiwn_bundle != NULL && aiwn_bundle->ctx == w->ctx &&
                     w->func != NULL && w->func->u.func->aiwn_aot;
    if (host_ffi && bundle_ctx) {
      /* Runtime dispatch.  A callee at or above the bundle base is one of the
         image's own functions: call it directly through the table with the
         uniform ABI.  That keeps the whole call chain inside wasm (JSPI can
         suspend it) and avoids a JS round trip per call.  Anything else is a
         C import with its own signature and goes through the host adapter. */
      w_get (w, insn->ops[1], 0);
      wb_putc (b, W_LOCAL_SET);
      wb_u32 (b, w->call_callee_local);
      wb_putc (b, W_LOCAL_GET);
      wb_u32 (b, w->call_callee_local);
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, (int64_t) aiwn_bundle->base);
      wb_putc (b, W_I64_GEU);
      wb_putc (b, W_IF);
      wb_putc (b, W_I64); /* if (result i64) */
      if (w->bundle_end_global != UINT32_MAX)
        {
          /* callee < __aiwn_bundle_end ? direct call_indirect : jit_call */
          wb_putc (b, W_LOCAL_GET);
          wb_u32 (b, w->call_callee_local);
          wb_putc (b, W_GLOBAL_GET);
          wb_u32 (b, w->bundle_end_global);
          wb_putc (b, W_I64_LTU);
          wb_putc (b, W_IF);
          wb_putc (b, W_I64);
        }
      for (size_t a = 0; a < WASM_FUNC_NARGS; a++) {
        if (a < nargs)
          w_get (w, insn->ops[first + a], 0);
        else {
          wb_putc (b, W_I64_CONST);
          wb_i64 (b, 0);
        }
      }
      wb_putc (b, W_LOCAL_GET);
      wb_u32 (b, w->call_callee_local);
      if (!w->table64)
        wb_putc (b, W_I32_WRAP_I64);
      wb_putc (b, W_CALL_INDIRECT);
      wb_u32 (b, 1);
      wb_u32 (b, 0);
      if (w->bundle_end_global != UINT32_MAX)
        {
          /* JIT-range callee: if its table slot is already linked on this
           * thread, call it directly in this segment (a Yield inside it
           * then parks this segment, exactly like a bundle callee).  Only
           * a missing slot (worker link-on-demand) goes through the
           * __aiwn_jit_call import, which instantiates the module first. */
          wb_putc (b, W_ELSE);
          /* AIWN: size-check first -- table.get traps on an out-of-range
           * index (worker tables lag main's JIT growth). */
          wb_putc (b, W_LOCAL_GET);
          wb_u32 (b, w->call_callee_local);
          wb_putc (b, W_MISC_PREFIX);
          wb_putc (b, W_TABLE_SIZE);
          wb_u32 (b, 0);
          if (!w->table64)
            wb_putc (b, W_I64_EXTEND_I32_U);
          wb_putc (b, W_I64_LTU);
          wb_putc (b, W_IF);
          wb_putc (b, W_I64);
          wb_putc (b, W_LOCAL_GET);
          wb_u32 (b, w->call_callee_local);
          if (!w->table64)
            wb_putc (b, W_I32_WRAP_I64);
          wb_putc (b, W_TABLE_GET);
          wb_u32 (b, 0);
          wb_putc (b, W_REF_IS_NULL);
          wb_putc (b, W_IF);
          wb_putc (b, W_I64);
          w_emit_jit_import_call (w, b, insn, first, nargs, 4);
          wb_putc (b, W_ELSE);
          w_emit_direct_generated_call (w, b, insn, first, nargs);
          wb_putc (b, W_END);
          wb_putc (b, W_ELSE);
          w_emit_jit_import_call (w, b, insn, first, nargs, 4);
          wb_putc (b, W_END);
          wb_putc (b, W_END);
        }
      wb_putc (b, W_ELSE);
      if (nargs >= 2) {
        /* An indirect call to the task-switch C wrapper must use the
           Suspending import too: the same function is reached both through a
           direct named import and through its extern function pointer. */
        wb_putc (b, W_LOCAL_GET);
        wb_u32 (b, w->call_callee_local);
        wb_putc (b, W_GLOBAL_GET);
        wb_u32 (b, 3); /* env.__aiwn_yield_index (globals: table, sp, resume, yield) */
        wb_putc (b, W_I64_EQ);
        wb_putc (b, W_IF);
        wb_putc (b, W_I64);
        w_get (w, insn->ops[first], 0);
        w_get (w, insn->ops[first + 1], 0);
        wb_putc (b, W_CALL);
        wb_u32 (b, 1); /* env.__aiwn_yield */
        wb_putc (b, W_ELSE);
      }
      wb_putc (b, W_LOCAL_GET);
      wb_u32 (b, w->call_callee_local);
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, (int64_t) nargs);
      for (size_t a = 0; a < WASM_FUNC_NARGS; a++) {
        if (a < nargs)
          w_get (w, insn->ops[first + a], 0);
        else {
          wb_putc (b, W_I64_CONST);
          wb_i64 (b, 0);
        }
      }
      wb_putc (b, W_CALL);
      /* AIWN: the bundle has no __aiwn_ffi_suspend import (import 1 is
       * __aiwn_yield); EM_ASYNC_JS C entries suspend in-seg via the
       * trampoline, so this is always import 0 here. */
      wb_u32 (b, 0);
      if (nargs >= 2)
        wb_putc (b, W_END);
      wb_putc (b, W_END);
    } else if (host_ffi) {
      w_get (w, insn->ops[1], 0); /* JS FFI's first argument is the table index */
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, (int64_t) nargs); /* arity: convert/call exactly this many */
      for (size_t a = 0; a < WASM_FUNC_NARGS; a++) {
        if (a < nargs)
          w_get (w, insn->ops[first + a], 0);
        else {
          wb_putc (b, W_I64_CONST);
          wb_i64 (b, 0);
        }
      }
      wb_putc (b, W_CALL);
      wb_u32 (b, suspend_ffi ? 1 : 0); /* env.__aiwn_ffi[_suspend](...) */
    } else if (w->bundle_end_global != UINT32_MAX) {
      /* Variable/generated indirect call in a runtime-stack aux module:
         bundle-range callees call directly; JIT callees at/above
         __aiwn_bundle_end go through __aiwn_jit_call so a worker thread
         (whose table lacks the main thread's JIT modules) links the
         callee on demand from the shared registry before calling. */
      w_get (w, insn->ops[1], 0);
      wb_putc (b, W_LOCAL_SET);
      wb_u32 (b, w->call_callee_local);
      wb_putc (b, W_LOCAL_GET);
      wb_u32 (b, w->call_callee_local);
      wb_putc (b, W_I64_CONST);
      wb_i64 (b, (int64_t) AIWN_BUNDLE_BASE_CONST);
      wb_putc (b, W_I64_GEU);
      wb_putc (b, W_IF);
      wb_putc (b, W_I64);
      wb_putc (b, W_LOCAL_GET);
      wb_u32 (b, w->call_callee_local);
      wb_putc (b, W_GLOBAL_GET);
      wb_u32 (b, w->bundle_end_global);
      wb_putc (b, W_I64_LTU);
      wb_putc (b, W_IF);
      wb_putc (b, W_I64);
      for (size_t a = 0; a < WASM_FUNC_NARGS; a++) {
        if (a < nargs)
          w_get (w, insn->ops[first + a], 0);
        else {
          wb_putc (b, W_I64_CONST);
          wb_i64 (b, 0);
        }
      }
      wb_putc (b, W_LOCAL_GET);
      wb_u32 (b, w->call_callee_local);
      if (!w->table64)
        wb_putc (b, W_I32_WRAP_I64);
      wb_putc (b, W_CALL_INDIRECT);
      wb_u32 (b, 1);
      wb_u32 (b, 0);
      wb_putc (b, W_ELSE);
      /* JIT-range callee: linked slot -> direct same-segment call; missing
       * slot (or index past this thread's table) -> __aiwn_jit_call
       * link-on-demand (see the bundle branch). */
      wb_putc (b, W_LOCAL_GET);
      wb_u32 (b, w->call_callee_local);
      wb_putc (b, W_MISC_PREFIX);
      wb_putc (b, W_TABLE_SIZE);
      wb_u32 (b, 0);
      if (!w->table64)
        wb_putc (b, W_I64_EXTEND_I32_U);
      wb_putc (b, W_I64_LTU);
      wb_putc (b, W_IF);
      wb_putc (b, W_I64);
      wb_putc (b, W_LOCAL_GET);
      wb_u32 (b, w->call_callee_local);
      if (!w->table64)
        wb_putc (b, W_I32_WRAP_I64);
      wb_putc (b, W_TABLE_GET);
      wb_u32 (b, 0);
      wb_putc (b, W_REF_IS_NULL);
      wb_putc (b, W_IF);
      wb_putc (b, W_I64);
      w_emit_jit_import_call (w, b, insn, first, nargs, 3);
      wb_putc (b, W_ELSE);
      w_emit_direct_generated_call (w, b, insn, first, nargs);
      wb_putc (b, W_END);
      wb_putc (b, W_ELSE);
      w_emit_jit_import_call (w, b, insn, first, nargs, 3);
      wb_putc (b, W_END);
      wb_putc (b, W_END);
      wb_putc (b, W_ELSE);
      for (size_t a = 0; a < WASM_FUNC_NARGS; a++) {
        if (a < nargs)
          w_get (w, insn->ops[first + a], 0);
        else {
          wb_putc (b, W_I64_CONST);
          wb_i64 (b, 0);
        }
      }
      wb_putc (b, W_LOCAL_GET);
      wb_u32 (b, w->call_callee_local);
      if (!w->table64)
        wb_putc (b, W_I32_WRAP_I64);
      wb_putc (b, W_CALL_INDIRECT);
      wb_u32 (b, 1);
      wb_u32 (b, 0);
      wb_putc (b, W_END);
    } else {
      for (size_t a = 0; a < WASM_FUNC_NARGS; a++) {
        if (a < nargs)
          w_get (w, insn->ops[first + a], 0);
        else {
          wb_putc (b, W_I64_CONST);
          wb_i64 (b, 0);
        }
      }
      w_get (w, insn->ops[1], 0);
      if (!w->table64)
        wb_putc (b, W_I32_WRAP_I64);
      wb_putc (b, W_CALL_INDIRECT);
      wb_u32 (b, 1); /* type 1: generated (i64 x16) -> i64 */
      wb_u32 (b, 0);
    }
    if (nres)
      w_set (w, insn->ops[2].u.var, 0);
    else
      wb_putc (b, W_DROP);
    break;
  }
  case MIR_AIWN_ATOMIC_BIT: {
    /* AIWN: mirror x86 `lock bts/btr/btc r/m64` -- RMW one bit of the
     * qword at [addr + (bit>>6)*8] (backend pre-adjusts addr/bit), result
     * = old bit.  Threads are live (core-1 worker shares memory), so use
     * real seq_cst i64.atomic.rmw ops.  Atomic ops trap on unaligned
     * addresses, so align the qword address down and shift the bit
     * index by the discarded low bits (wrapping into the next qword when
     * the bit crosses it): always atomic, no plain fallback needed. */
    int aop = (int) (insn->aiwn_imm0 & 0xff);
    uint32_t sh = w->scratch_local[0], ml = w->scratch_local[1],
             wl = w->scratch_local[2];
    uint32_t al = w->eh_code_local;          /* aligned qword address */
    w_get (w, insn->ops[2], 0); /* bit index within qword */
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, 63);
    wb_putc (b, W_I64_AND);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, sh);
    w_get (w, insn->ops[1], 0); /* addr */
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, al);
    /* shift += (al & 7) << 3 */
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, sh);
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, al);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, 7);
    wb_putc (b, W_I64_AND);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, 3);
    wb_putc (b, W_I64_SHL);
    wb_putc (b, W_I64_ADD);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, sh);
    /* al &= ~7 */
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, al);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, -8);
    wb_putc (b, W_I64_AND);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, al);
    /* if (shift >= 64) { al += 8; shift -= 64; } */
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, sh);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, 64);
    wb_putc (b, W_I64_GEU);
    wb_putc (b, W_IF);
    wb_putc (b, 0x40);
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, al);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, 8);
    wb_putc (b, W_I64_ADD);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, al);
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, sh);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, 64);
    wb_putc (b, W_I64_SUB);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, sh);
    wb_putc (b, W_END);
    /* mask = 1 << shift */
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, 1);
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, sh);
    wb_putc (b, W_I64_SHL);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, ml);
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, al);
    if (aop == 0) {
      wb_putc (b, W_ATOMIC_PREFIX);
      wb_putc (b, W_I64_ATOMIC_LOAD);
      wb_u32 (b, 3);
      wb_u32 (b, 0);
    } else {
      wb_putc (b, W_LOCAL_GET);
      wb_u32 (b, ml);
      if (aop == 1) {
        wb_putc (b, W_ATOMIC_PREFIX);
        wb_putc (b, W_I64_ATOMIC_RMW_OR);
      } else if (aop == 2) {
        /* operand = ~mask */
        wb_putc (b, W_I64_CONST);
        wb_i64 (b, -1);
        wb_putc (b, W_I64_XOR);
        wb_putc (b, W_ATOMIC_PREFIX);
        wb_putc (b, W_I64_ATOMIC_RMW_AND);
      } else {
        wb_putc (b, W_ATOMIC_PREFIX);
        wb_putc (b, W_I64_ATOMIC_RMW_XOR);
      }
      wb_u32 (b, 3);
      wb_u32 (b, 0);
    }
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, wl); /* old word */
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, wl);
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, sh);
    wb_putc (b, W_I64_SHRU);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, 1);
    wb_putc (b, W_I64_AND);
    w_set (w, insn->ops[0].u.var, 0);
    break;
  }
  case MIR_AIWN_ATOMIC_RMW: {
    /* AIWN: atomic RMW returning the old value (op: 0=ADD, 1=SUB, 2=AND, 3=OR,
     * 4=XOR; width: 1, 2, 4, or 8 bytes; 0 defaults to 8).  Maps directly to
     * WebAssembly threads i64.atomic.rmw{,8,16,32}.<op> instructions. */
    int op = (int) (insn->aiwn_imm0 & 0xff);
    int width = (int) insn->aiwn_imm1;
    uint32_t base_opc, opc, align;
    if (width == 0) width = 8;
    if (op < 0 || op > 4) {
      wfail (w, "unsupported atomic RMW op in wasm emitter");
      wb_putc (b, W_UNREACHABLE);
      break;
    }
    base_opc = 0x1fu + (uint32_t) op * 7u; /* 0x1f ADD, 0x26 SUB, 0x2d AND, 0x34 OR, 0x3b XOR */
    if (width == 1) {
      opc = base_opc + 3u;
      align = 0;
    } else if (width == 2) {
      opc = base_opc + 4u;
      align = 1;
    } else if (width == 4) {
      opc = base_opc + 5u;
      align = 2;
    } else {
      opc = base_opc;
      align = 3;
    }
    w_get (w, insn->ops[1], 0); /* addr */
    w_get (w, insn->ops[2], 0); /* val */
    wb_putc (b, W_ATOMIC_PREFIX);
    wb_putc (b, (uint8_t) opc);
    wb_u32 (b, align);
    wb_u32 (b, 0);
    w_set (w, insn->ops[0].u.var, 0);
    break;
  }
  default:
    fprintf (stderr, "MIR-wasm: unsupported MIR opcode %d (%s) in wasm emitter\n",
             (int) c, MIR_insn_name (w->ctx, c));
    wfail (w, "unsupported MIR opcode in wasm emitter");
    wb_putc (b, W_UNREACHABLE);
    break;
  }
  return terminates;
}

static MIR_reg_t w_arg_var (wgen_t *w, uint32_t arg) {
  if (w->runtime_stack)
    /* The full level-2 pipeline has rebuilt SSA argument pseudos.  Native
       target_machinize uses this same post-SSA register-number contract. */
    return arg + MAX_HARD_REG + 1;
  return MIR_reg (w->ctx, VARR_ADDR (MIR_var_t, w->func->u.func->vars)[arg].name,
                  w->func->u.func);
}

/* Only block boundaries need a PC dispatch test.  With JSPI a yielded task
 * keeps its real wasm stack, so re-entry is only needed at call sites (a
 * callee's longjmp resumes at the pending call) and at SETJMP itself.  Testing
 * every MIR instruction made the emitted code an interpreter loop: 3-6 extra
 * wasm ops per HolyC operation. */
static int w_needs_pc_check (wgen_t *w, size_t k) {
  MIR_insn_code_t c = w->insns[k]->code;
  if (k == 0 || c == MIR_LABEL || MIR_call_code_p (c) ||
      c == MIR_AIWN_SETJMP || c == MIR_AIWN_YIELD ||
      c == MIR_AIWN_CONTEXT_SET_RIP)
    return 1;
  if (k > 0) {
    MIR_insn_code_t p = w->insns[k - 1]->code;
    if (MIR_any_branch_code_p (p) || p == MIR_RET || p == MIR_JRET ||
        p == MIR_AIWN_YIELD || p == MIR_AIWN_LONGJMP ||
        p == MIR_AIWN_THROW)
      return 1;
  }
  return 0;
}

/* Use a bounded jump table for control-flow-heavy JIT bodies. Keep MIR PCs
   as instruction ordinals: setjmp, task resumes, and the debugger already use
   them. Closing a nested block enters its case; straight-line code then falls
   through until a real MIR transfer. Very large functions retain the old
   dispatch to avoid deep Wasm nesting and sparse jump table overhead. */
static int w_emit_table_dispatch (wgen_t *w) {
  if (!w->runtime_stack || w->self_index || w->ninsns > 2048)
    return 0;
  unsigned cases = 0;
  for (size_t k = 0; k < w->ninsns; k++) {
    /* Computed jumps retain the legacy path and its diagnostics. */
    if (w->insns[k]->code == MIR_JMPI)
      return 0;
    cases += w_needs_pc_check (w, k);
  }
  if (cases < 8 || cases > 192)
    return 0;

  wasm_buf_t *b = &w->body;
  for (unsigned i = 0; i < cases; i++) {
    wb_putc (b, W_BLOCK);
    wb_putc (b, 0x40);
  }
  wb_putc (b, W_LOCAL_GET);
  wb_u32 (b, w->pc_local);
  wb_putc (b, W_BR_TABLE);
  wb_u32 (b, (uint32_t) w->ninsns);
  unsigned entry = 0;
  for (size_t k = 0; k < w->ninsns; k++)
    wb_u32 (b, w_needs_pc_check (w, k) ? entry++ : cases + 1);
  wb_u32 (b, cases + 1); /* invalid/end PC exits the dispatch loop */

  unsigned open = cases;
  for (size_t k = 0; k < w->ninsns && !w->failed; k++) {
    if (w_needs_pc_check (w, k)) {
      wb_putc (b, W_END);
      open--;
    }
    MIR_insn_t insn = w->insns[k];
    if (w_emit_insn (w, insn, k)) {
      wb_putc (b, W_BR);
      /* RET has already populated the return local. No need to redispatch. */
      wb_u32 (b, open + (insn->code == MIR_RET));
    }
  }
  return 1;
}

static void w_emit_func (wgen_t *w) {
  wasm_buf_t *b = &w->body;
  MIR_func_t f = w->func->u.func;
  MIR_insn_t insn;
  size_t i = 0;

  w->ninsns = DLIST_LENGTH (MIR_insn_t, f->insns);
  w->insns = (MIR_insn_t *) malloc (w->ninsns * sizeof *w->insns);
  if (!w->insns) {
    wfail (w, "out of memory");
    return;
  }
  for (insn = DLIST_HEAD (MIR_insn_t, f->insns); insn != NULL;
       insn = DLIST_NEXT (MIR_insn_t, insn))
    w->insns[i++] = insn;

  /* JIT locals start after the separately declared i32 PC. There is no
     reason to allocate/serialize a fake variable at index last_temp+10001.
     Preserve the old local numbering for AOT and standalone emitters. */
  if (!w->runtime_stack || w->self_index)
    (void) wvar_local (w, f->last_temp_num + 10001);

  /* Pass 1: discover all MIR vars so the local declaration is exact. */
  for (size_t k = 0; k < w->ninsns; k++) {
    insn = w->insns[k];
    for (unsigned o = 0; o < insn->nops; o++) {
      MIR_op_t op = insn->ops[o];
      if (op.mode == MIR_OP_VAR || op.mode == MIR_OP_REG)
        wvar_local (w, op.u.var);
      else if ((op.mode == MIR_OP_MEM || op.mode == MIR_OP_VAR_MEM)) {
        if (op.u.mem.base != MIR_NON_VAR)
          wvar_local (w, op.u.mem.base);
        if (op.u.mem.index != MIR_NON_VAR)
          wvar_local (w, op.u.mem.index);
      }
    }
  }
  for (uint32_t arg = 0; arg < f->nargs; arg++)
    (void) wvar_local (w, w_arg_var (w, arg));
  w->pc_local = WASM_FUNC_NARGS;
  w->retval_local = w->nlocals + WASM_FUNC_NARGS + 1;
  w->eh_state_local = w->nlocals + WASM_FUNC_NARGS + 2;
  w->eh_code_local = w->nlocals + WASM_FUNC_NARGS + 3;
  w->setjmp_resume_local = w->nlocals + WASM_FUNC_NARGS + 4;
  w->setjmp_result_local = w->nlocals + WASM_FUNC_NARGS + 5;
  w->alloca_base_local = w->nlocals + WASM_FUNC_NARGS + 6;
  w->call_callee_local = w->nlocals + WASM_FUNC_NARGS + 7;
  w->scratch_local[0] = w->nlocals + WASM_FUNC_NARGS + 8;
  w->scratch_local[1] = w->nlocals + WASM_FUNC_NARGS + 9;
  w->scratch_local[2] = w->nlocals + WASM_FUNC_NARGS + 10;
  w->frame_cell_local = w->nlocals + WASM_FUNC_NARGS + 11;
  w->exn_local = w->nlocals + WASM_FUNC_NARGS + 13;

  wasm_buf_t locals = {0};
  locals.alloc = w->alloc;
  wb_u32 (&locals, w->nlocals + 12); /* vars + return + EH state/code + setjmp + result + frame + callee + 3 scratch + frame cell */
  wb_putc (&locals, W_I64);
  wb_u32 (b, 3); /* i32 pc, i64 values, exnref */
  wb_u32 (b, 1);
  wb_putc (b, W_I32);
  wb_write (b, locals.data, locals.len);
  b->failed |= locals.failed;
  free (locals.data);
  wb_u32 (b, 1);
  wb_putc (b, W_EXNREF);

  /* Materialize MIR argument registers from the uniform i64-bit-pattern ABI.
     A resumed continuation subsequently overwrites them from WasmState. */
  for (uint32_t arg = 0; arg < f->nargs; arg++) {
    if (arg >= WASM_FUNC_NARGS) {
      wfail (w, "more than 16 generated-function arguments");
      return;
    }
    MIR_reg_t var = w_arg_var (w, arg);
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, arg);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, wvar_local (w, var));
  }
  /* AIWN: frame-cell + resume/completed machinery costs a JS/wasm call
   * and checks on every entry.  Only functions that touch alloc-top or
   * can be continuation targets need it; leaf helpers (the vast majority
   * of hot calls) skip straight to the dispatch loop. */
  int needs_frame = 0;
  for (size_t kk = 0; kk < w->ninsns; kk++) {
    MIR_insn_code_t c2 = w->insns[kk]->code;
    if (c2 == MIR_ALLOCA || c2 == MIR_BSTART || c2 == MIR_AIWN_SETJMP ||
        c2 == MIR_AIWN_YIELD || c2 == MIR_AIWN_LONGJMP ||
        c2 == MIR_AIWN_CONTEXT_SET_RIP) {
      needs_frame = 1;
      break;
    }
  }
  if (w->per_task_frames && needs_frame) {
    /* Frame scratch comes from THIS task's cell (a per-task linear-memory
     * bump pointer maintained by AiwnWasmFrameCell).  The shared Emscripten
     * __stack_pointer must never back a generated frame: all JSPI task
     * stacks share it, so two live tasks would hand out the same addresses
     * and one task's longjmp cookie would match another task's armed
     * SETJMP pad (observed: the untry-without-entry re-entry). */
    wb_putc (b, W_CALL);
    wb_u32 (b, w->frame_cell_import); /* env.__aiwn_frame_cell() */
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, w->frame_cell_local);
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, w->frame_cell_local);
    wb_putc (b, W_I64_LOAD);
    wb_u32 (b, 3);
    wb_u32 (b, 0);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, w->alloca_base_local);
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, w->alloca_base_local);
    wb_putc (b, W_I64_EQZ);
    wb_putc (b, W_IF);
    wb_putc (b, 0x40);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, WASM_ALLOC_HEAP_START);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, w->alloca_base_local);
    w_set_alloc_top (w, w->alloca_base_local);
    wb_putc (b, W_END);
  } else if (needs_frame) {
    w_abs_load (w, WASM_ALLOC_TOP_SLOT);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, w->alloca_base_local);
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, w->alloca_base_local);
    wb_putc (b, W_I64_EQZ);
    wb_putc (b, W_IF);
    wb_putc (b, 0x40);
    wb_putc (b, W_I64_CONST);
    wb_i64 (b, WASM_ALLOC_HEAP_START);
    wb_putc (b, W_LOCAL_SET);
    wb_u32 (b, w->alloca_base_local);
    w_set_alloc_top (w, w->alloca_base_local);
    wb_putc (b, W_END);
  }
  if (needs_frame)
    w_emit_resume (w);

  /* A catch_ref branch targets the outer block, whose result type carries the
     HolyC (state,code) payload plus exnref.  Normal execution returns directly
     from inside try_table; exceptional execution reaches the debugger snapshot
     code after the outer block. */
  /* Outer loop: a LONGJMP whose payload matches this frame's setjmp area
     resumes the dispatch loop at the recorded pc (best-case cost: nothing
     until an exception is thrown).
     Every generated function is its own WebAssembly module, and exception
     tags are matched by identity, not by name.  A module-local tag makes a
     throw() in one function's module invisible to the setjmp frame in another
     function's module (the exception then leaves the outermost module as a JS
     rejection).  The full runtime imports one shared tag object
     (env.__aiwn_exn_tag, created once in runtime_glue.js), so every aux
     instance throws/catches the same tag.  Standalone probe modules (no
     runtime stack) keep their own local tag. */
  wb_putc (b, W_LOOP);
  wb_putc (b, 0x40);
  wb_putc (b, W_BLOCK);
  wb_i32 (b, 4); /* type 4: () -> (i64 state, i64 code, exnref) */
  wb_putc (b, W_TRY_TABLE);
  wb_putc (b, 0x40);
  wb_u32 (b, 1); /* one catch clause */
  wb_putc (b, 0x01); /* catch_ref */
  wb_u32 (b, 0); /* module-local HolyC tag */
  wb_u32 (b, 0); /* outer handler block */

  /* (block $done (loop $dispatch ...)) */
  wb_putc (b, W_BLOCK);
  wb_putc (b, 0x40);
  wb_putc (b, W_LOOP);
  wb_putc (b, 0x40);
  if (!w_emit_table_dispatch (w)) {
    int block_open = 0;
    for (size_t k = 0; k < w->ninsns && !w->failed; k++) {
      insn = w->insns[k];
      if (w_needs_pc_check (w, k)) {
        /* Close the previous basic block; the whole straight-line run belongs
         * inside this guard, not outside it. */
        if (block_open) {
          wb_putc (b, W_END);
          block_open = 0;
        }
        wb_putc (b, W_LOCAL_GET);
        wb_u32 (b, w->pc_local);
        wb_putc (b, W_I32_CONST);
        wb_i32 (b, (int32_t) k);
        wb_putc (b, W_I32_EQ);
        wb_putc (b, W_IF);
        wb_putc (b, 0x40);
        block_open = 1;
        /* Announce the next block boundary so straight-line code needs no pc
         * store until then. */
        size_t next = k + 1;
        while (next < w->ninsns && !w_needs_pc_check (w, next))
          next++;
        wb_putc (b, W_I32_CONST);
        wb_i32 (b, (int32_t) next);
        wb_putc (b, W_LOCAL_SET);
        wb_u32 (b, w->pc_local);
      }
      w_emit_insn (w, insn, k);
    }
    if (block_open)
      wb_putc (b, W_END);
    if (w->failed)
      return;
    /* dispatch loop continues while pc < ninsns */
    wb_putc (b, W_LOCAL_GET);
    wb_u32 (b, w->pc_local);
    wb_putc (b, W_I32_CONST);
    wb_i32 (b, (int32_t) w->ninsns);
    wb_putc (b, W_I32_LTU);
    wb_putc (b, W_IF);
    wb_putc (b, 0x40);
    wb_putc (b, W_BR);
    wb_u32 (b, 1);
    wb_putc (b, W_END);
  }
  if (w->failed)
    return;
  wb_putc (b, W_END); /* loop */
  wb_putc (b, W_END); /* dispatch block */
  if (needs_frame)
    w_emit_completed (w);
  wb_putc (b, W_LOCAL_GET);
  wb_u32 (b, w->retval_local);
  wb_putc (b, W_RETURN);
  wb_putc (b, W_END); /* try_table */
  wb_putc (b, W_UNREACHABLE); /* normal path returned above */
  wb_putc (b, W_END); /* outer catch_ref target */

  /* Linear-memory offsets 8/16 are the generated module's debugger snapshot
     ABI (offset 0 is the late-link table-index slot).  Keeping exnref in a
     typed local makes the engine exception available to a throw_ref/debugger
     path without pretending it is a linear-memory pointer. */
  wb_putc (b, W_LOCAL_SET);
  wb_u32 (b, w->exn_local);
  wb_putc (b, W_LOCAL_SET);
  wb_u32 (b, w->eh_code_local);
  wb_putc (b, W_LOCAL_SET);
  wb_u32 (b, w->eh_state_local);
  wb_putc (b, W_I64_CONST);
  wb_i64 (b, 8);
  wb_putc (b, W_LOCAL_GET);
  wb_u32 (b, w->eh_state_local);
  wb_putc (b, W_I64_STORE);
  wb_u32 (b, 3);
  wb_u32 (b, 0);
  wb_putc (b, W_I64_CONST);
  wb_i64 (b, 16);
  wb_putc (b, W_LOCAL_GET);
  wb_u32 (b, w->eh_code_local);
  wb_putc (b, W_I64_STORE);
  wb_u32 (b, 3);
  wb_u32 (b, 0);
  /* If this frame owns a setjmp whose area equals the payload, resume there
     (setjmp returns 1); otherwise rethrow to the next frame out. */
  wb_putc (b, W_LOCAL_GET);
  wb_u32 (b, w->setjmp_resume_local);
  wb_putc (b, W_I64_CONST);
  wb_i64 (b, 0);
  wb_putc (b, W_I64_NE);
  wb_putc (b, W_IF);
  wb_putc (b, 0x40);
  wb_putc (b, W_LOCAL_GET);
  wb_u32 (b, w->eh_state_local);
  wb_putc (b, W_LOCAL_GET);
  wb_u32 (b, w->setjmp_resume_local);
  wb_putc (b, W_I64_EQ);
  wb_putc (b, W_IF);
  wb_putc (b, 0x40);
  /* Second return: make the re-executed SETJMP yield 1 (the catch branch).
     The dispatch loop resumes at the stamped pc (the SETJMP itself). */
  wb_putc (b, W_I64_CONST);
  wb_i64 (b, 1);
  wb_putc (b, W_LOCAL_SET);
  wb_u32 (b, w->setjmp_result_local);
  /* pc = the exception payload's second slot (LONGJMP threw it with the
   * cookie).  Never the shared scratch: that races across JSPI task
   * stacks. */
  wb_putc (b, W_LOCAL_GET);
  wb_u32 (b, w->eh_code_local);
  wb_putc (b, W_I32_WRAP_I64);
  wb_putc (b, W_LOCAL_SET);
  wb_u32 (b, w->pc_local);
  wb_putc (b, W_I64_CONST);      /* consume the area: single-shot */
  wb_i64 (b, 0);
  wb_putc (b, W_LOCAL_SET);
  wb_u32 (b, w->setjmp_resume_local);
  wb_putc (b, W_BR);
  wb_u32 (b, 2);                 /* if(0), if(1), $reenter loop(2) */
  wb_putc (b, W_END);            /* inner if */
  wb_putc (b, W_END);            /* outer if */
  wb_putc (b, W_LOCAL_GET);      /* not ours: propagate the exnref */
  wb_u32 (b, w->exn_local);
  wb_putc (b, W_THROW_REF);
  wb_putc (b, W_END);            /* $reenter loop */
  wb_putc (b, W_UNREACHABLE);
  wb_putc (b, W_END); /* generated function */
}

/* --------------------------- AOT bundle assembly ------------------------- */

void *MIR_wasm_bundle_gen (MIR_context_t ctx, MIR_item_t func, size_t *out_len) {
  wbundle_t *bu = aiwn_bundle;
  if (bu == NULL || bu->ctx != ctx || func == NULL)
    return NULL;
  int ord = wbundle_ordinal (func);
  if (ord < 0)
    return NULL;
  if (bu->e[ord].ready)
    return (void *) (uintptr_t) (bu->base + (uint64_t) ord);
  wgen_t w = {0};
  w.ctx = ctx;
  w.alloc = NULL;
  w.func = func;
  w.table64 = bu->table64;
  w.runtime_stack = bu->runtime_stack;
  w.imported_funcs = bu->runtime_stack ? 5 : 0;
  w.bundle_end_global = bu->runtime_stack ? 4 : UINT32_MAX;
  w.self_index = bu->base + (uint64_t) ord;
  w.per_task_frames = 1;
  w.frame_cell_import = 3; /* ffi, yield, task switch, frame cell */
  w.task_switch_import = 2;
  w_emit_func (&w);
  if (w.failed || w.body.failed) {
    if (out_len)
      *out_len = 0;
    free (w.body.data);
    free (w.vars);
    free (w.insns);
    return NULL;
  }
  bu->e[ord].body = w.body;
  bu->e[ord].ready = 1;
  if (out_len)
    *out_len = 0; /* no standalone module bytes */
  free (w.vars);
  free (w.insns);
  return (void *) (uintptr_t) (bu->base + (uint64_t) ord);
}

#ifdef __cplusplus
extern "C"
#endif
uint8_t *MIR_wasm_bundle_finish (MIR_context_t ctx, uint64_t data_base,
                                 const void *data, size_t data_len,
                                 size_t *out_len, int *out_nfuncs) {
  wbundle_t *bu = aiwn_bundle;
  if (out_len)
    *out_len = 0;
  if (bu == NULL || bu->ctx != ctx)
    return NULL;
  for (int i = 0; i < bu->n; i++) {
    if (!bu->e[i].ready) {
      fprintf (stderr, "MIR-wasm: bundle function %s has no body\n",
               MIR_item_name (ctx, bu->e[i].func));
      return NULL;
    }
  }
  wasm_buf_t out = {0}, type = {0}, imp = {0}, fns = {0}, tag = {0};
  wasm_buf_t elem = {0}, code = {0}, data_sec = {0};
  int runtime_stack = bu->runtime_stack;
  int table64 = bu->table64;

  /* Types: identical to the per-function module (type 1 is the uniform
     generated-function signature). */
  wb_putc (&type, runtime_stack ? 9 : 5);
  wb_putc (&type, 0x60);
  wb_u32 (&type, 0);
  wb_u32 (&type, 0); /* 0: patch */
  wb_putc (&type, 0x60);
  wb_u32 (&type, WASM_FUNC_NARGS);
  for (int i = 0; i < WASM_FUNC_NARGS; i++)
    wb_putc (&type, W_I64);
  wb_u32 (&type, 1);
  wb_putc (&type, W_I64); /* 1: generated function */
  wb_putc (&type, 0x60);
  wb_u32 (&type, 4);
  for (int i = 0; i < 4; i++)
    wb_putc (&type, W_I64);
  wb_u32 (&type, 1);
  wb_putc (&type, W_I64); /* 2: call */
  wb_putc (&type, 0x60);
  wb_u32 (&type, 2);
  wb_putc (&type, W_I64);
  wb_putc (&type, W_I64);
  wb_u32 (&type, 0); /* 3: tag */
  wb_putc (&type, 0x60);
  wb_u32 (&type, 0);
  wb_u32 (&type, 3);
  wb_putc (&type, W_I64);
  wb_putc (&type, W_I64);
  wb_putc (&type, W_EXNREF); /* 4: catch_ref target */
  if (runtime_stack) {
    wb_putc (&type, 0x60);
    wb_u32 (&type, WASM_FUNC_NARGS + 2);
    for (int i = 0; i < WASM_FUNC_NARGS + 2; i++)
      wb_putc (&type, W_I64);
    wb_u32 (&type, 1);
    wb_putc (&type, W_I64); /* 5: host FFI (callee, argc, i64 x16) */
    wb_putc (&type, 0x60);
    wb_u32 (&type, 2);
    wb_putc (&type, W_I64);
    wb_putc (&type, W_I64);
    wb_u32 (&type, 1);
    wb_putc (&type, W_I64); /* 6: task switch (self, next) -> i64 */
    wb_putc (&type, 0x60);
    wb_u32 (&type, 0);
    wb_u32 (&type, 1);
    wb_putc (&type, W_I64); /* 7: frame cell () -> i64 */
    wb_putc (&type, 0x60);
    wb_u32 (&type, 1);
    wb_putc (&type, W_I64);
    wb_u32 (&type, 1);
    wb_putc (&type, W_I64); /* 8: task switch (i64) -> i64 */
  }

  wb_u32 (&imp, runtime_stack ? 13 : 3);
  if (runtime_stack) {
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_ffi");
    wb_putc (&imp, 0x00);
    wb_u32 (&imp, 5);
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_yield");
    wb_putc (&imp, 0x00);
    wb_u32 (&imp, 6);
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_task_switch");
    wb_putc (&imp, 0x00);
    wb_u32 (&imp, 8);
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_frame_cell");
    wb_putc (&imp, 0x00);
    wb_u32 (&imp, 7);
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_jit_call");
    wb_putc (&imp, 0x00);
    wb_u32 (&imp, 5);
  }
  wb_str (&imp, "env");
  wb_str (&imp, "memory");
  wb_putc (&imp, 0x02);
  if (bu->flags & MIR_WASM_EMIT_SHARED_MEMORY) {
    wb_putc (&imp, 0x07);
    wb_u32 (&imp, 1);
    wb_u32 (&imp, 131072); /* 8 GiB maximum, matching the host memory */
  } else {
    wb_putc (&imp, 0x04);
    wb_u32 (&imp, 1);
  }
  if (runtime_stack) {
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_scratch");
    wb_putc (&imp, 0x02);
    wb_putc (&imp, 0x01);
    wb_u32 (&imp, 1);
    wb_u32 (&imp, 1);
  }
  wb_str (&imp, "env");
  wb_str (&imp, "__indirect_function_table");
  wb_putc (&imp, 0x01);
  wb_putc (&imp, W_FUNCREF);
  wb_putc (&imp, table64 ? 0x04 : 0x00);
  wb_u32 (&imp, 1);
  wb_str (&imp, "env");
  wb_str (&imp, "__aiwn_table_index");
  wb_putc (&imp, 0x03);
  wb_putc (&imp, W_I32);
  wb_putc (&imp, 0x00);
  if (runtime_stack) {
    wb_str (&imp, "env");
    wb_str (&imp, "__stack_pointer");
    wb_putc (&imp, 0x03);
    wb_putc (&imp, W_I64);
    wb_putc (&imp, 0x01);
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_resume_state");
    wb_putc (&imp, 0x03);
    wb_putc (&imp, W_I64);
    wb_putc (&imp, 0x01);
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_exn_tag");
    wb_putc (&imp, 0x04);
    wb_putc (&imp, 0x00);
    wb_u32 (&imp, 3);
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_yield_index");
    wb_putc (&imp, 0x03); /* global */
    wb_putc (&imp, W_I64);
    wb_putc (&imp, 0x00); /* immutable */
  }

  /* Every guest function has the uniform generated signature (type 1).
     For runtime_stack (HCRT) bundles, append __aiwn_init_data (type 0: ()->())
     which initializes the shared data arena via memory.init + data.drop so
     workers can instantiate the same compiled WebAssembly.Module without
     clobbering main-thread symbol fixups. */
  int emit_init = runtime_stack;
  wb_u32 (&fns, (uint32_t) (bu->n + (emit_init ? 1 : 0)));
  for (int i = 0; i < bu->n; i++)
    wb_u32 (&fns, 1);
  if (emit_init)
    wb_u32 (&fns, 0);

  wb_u32 (&tag, runtime_stack ? 0 : 1);
  if (!runtime_stack) {
    wb_putc (&tag, 0);
    wb_u32 (&tag, 3);
  }

  /* Active element segment installs all functions at base+ordinal.  The host
     grows the table to cover it before instantiation. */
  wb_u32 (&elem, 1);
  wb_u32 (&elem, 0); /* active, table 0 */
  wb_putc (&elem, table64 ? W_I64_CONST : W_I32_CONST);
  if (table64)
    wb_i64 (&elem, (int64_t) bu->base);
  else
    wb_i32 (&elem, (int32_t) bu->base);
  wb_putc (&elem, W_END);
  wb_u32 (&elem, (uint32_t) bu->n);
  {
    int nimp = runtime_stack ? 5 : 0; /* ffi, yield, task switch, frame cell, jit_call */
    for (int i = 0; i < bu->n; i++)
      wb_u32 (&elem, (uint32_t) (nimp + i));
  }

  wb_u32 (&code, (uint32_t) (bu->n + (emit_init ? 1 : 0)));
  for (int i = 0; i < bu->n; i++) {
    wb_u32 (&code, (uint32_t) bu->e[i].body.len);
    wb_write (&code, bu->e[i].body.data, bu->e[i].body.len);
  }
  if (emit_init) {
    wasm_buf_t init_body = {0};
    wb_u32 (&init_body, 0); /* 0 local decls */
    if (data_len > 0) {
      wb_putc (&init_body, W_I64_CONST);
      wb_i64 (&init_body, (int64_t) data_base);
      wb_putc (&init_body, W_I32_CONST);
      wb_i32 (&init_body, 0);
      wb_putc (&init_body, W_I32_CONST);
      wb_i32 (&init_body, (int32_t) data_len);
      wb_putc (&init_body, 0xfc);
      wb_u32 (&init_body, 8); /* memory.init */
      wb_u32 (&init_body, 0); /* data segment 0 */
      wb_u32 (&init_body, 0); /* memory 0 */
      wb_putc (&init_body, 0xfc);
      wb_u32 (&init_body, 9); /* data.drop */
      wb_u32 (&init_body, 0); /* data segment 0 */
    }
    wb_putc (&init_body, W_END);
    wb_u32 (&code, (uint32_t) init_body.len);
    wb_write (&code, init_body.data, init_body.len);
    free (init_body.data);
  }

  /* Passive data segment for runtime_stack (initialized once by main thread
     via __aiwn_init_data); active segment for standalone bundles. */
  wasm_buf_t datacnt = {0};
  if (data_len > 0) {
    wb_u32 (&data_sec, 1);
    if (emit_init) {
      wb_u32 (&datacnt, 1);
      wb_u32 (&data_sec, 1); /* passive */
    } else {
      wb_u32 (&data_sec, 0); /* active, memory 0 */
      wb_putc (&data_sec, W_I64_CONST);
      wb_i64 (&data_sec, (int64_t) data_base);
      wb_putc (&data_sec, W_END);
    }
    wb_u32 (&data_sec, (uint32_t) data_len);
    wb_write (&data_sec, data, data_len);
  } else {
    wb_u32 (&data_sec, 0);
  }

  /* Defined mutable global __aiwn_bundle_end (index 4): the host sets it
     to base+nfuncs after instantiation so variable indirect calls can
     split bundle-range (direct) from JIT-range (jit_call trampoline). */
  wasm_buf_t glob = {0}, expb = {0};
  if (runtime_stack) {
    wb_u32 (&glob, 1);
    wb_putc (&glob, W_I64);
    wb_putc (&glob, 0x01); /* mutable */
    wb_putc (&glob, W_I64_CONST);
    wb_i64 (&glob, 0);
    wb_putc (&glob, W_END);
    wb_u32 (&expb, 2);
    wb_str (&expb, "__aiwn_bundle_end");
    wb_putc (&expb, 0x03); /* global */
    wb_u32 (&expb, 4);
    wb_str (&expb, "__aiwn_init_data");
    wb_putc (&expb, 0x00); /* func */
    wb_u32 (&expb, (uint32_t) (5 + bu->n));
  }
  wb_write (&out, "\0asm", 4);
  wb_write (&out, "\1\0\0\0", 4);
  wb_section (&out, 1, &type);
  wb_section (&out, 2, &imp);
  wb_section (&out, 3, &fns);
  wb_section (&out, 13, &tag);
  if (runtime_stack) {
    wb_section (&out, 6, &glob);
    wb_section (&out, 7, &expb);
  }
  wb_section (&out, 9, &elem);
  if (datacnt.len > 0)
    wb_section (&out, 12, &datacnt);
  wb_section (&out, 10, &code);
  wb_section (&out, 11, &data_sec);

  wasm_buf_t names = {0};
  int first = runtime_stack ? 5 : 0;
  wb_u32 (&names, (uint32_t) (bu->n + (emit_init ? 1 : 0)));
  for (int i = 0; i < bu->n; i++) {
    const char *name = MIR_item_name (ctx, bu->e[i].func);
    static const char aot_prefix[] = "aiwn$aot$";
    if (strncmp (name, aot_prefix, sizeof aot_prefix - 1) == 0)
      name += sizeof aot_prefix - 1;
    wb_u32 (&names, (uint32_t) (first + i));
    wb_str (&names, name);
  }
  if (emit_init) {
    wb_u32 (&names, (uint32_t) (first + bu->n));
    wb_str (&names, "__aiwn_init_data");
  }
  wb_debug_names (&out, "AIWNIOS-HCRT", &names);
  free (names.data);

  int failed = out.failed || type.failed || imp.failed || fns.failed ||
               tag.failed || elem.failed || datacnt.failed || code.failed ||
               data_sec.failed || glob.failed || expb.failed;
  int bu_nfuncs = bu->n;
  for (int i = 0; i < bu->n; i++)
    free (bu->e[i].body.data);
  free (bu->e);
  free (bu);
  aiwn_bundle = NULL;
  free (type.data);
  free (imp.data);
  free (fns.data);
  free (tag.data);
  free (glob.data);
  free (expb.data);
  free (elem.data);
  free (datacnt.data);
  free (code.data);
  free (data_sec.data);
  if (failed) {
    free (out.data);
    return NULL;
  }
  if (out_len)
    *out_len = out.len;
  if (out_nfuncs)
    *out_nfuncs = bu_nfuncs;
  return out.data;
}

/* ----------------------------- module assembly --------------------------- */

uint8_t *MIR_wasm_emit_module (MIR_context_t ctx, MIR_item_t func, size_t *out_len);
uint8_t *MIR_wasm_emit_module_ex (MIR_context_t ctx, MIR_item_t func, size_t *out_len,
                                  unsigned flags);

uint8_t *MIR_wasm_emit_module_ex (MIR_context_t ctx, MIR_item_t func, size_t *out_len,
                                  unsigned flags) {
  MIR_alloc_t alloc = NULL; (void) ctx;
  wasm_buf_t out = {0}, type = {0}, imp = {0}, fns = {0}, tag = {0}, elem = {0}, code = {0}, start = {0}, exp = {0}, glob = {0}, patch = {0}, names = {0};
  out.alloc = type.alloc = imp.alloc = fns.alloc = tag.alloc = elem.alloc = code.alloc = start.alloc = exp.alloc = glob.alloc = patch.alloc = names.alloc = alloc;
  wgen_t w = {0};
  w.ctx = ctx;
  w.alloc = alloc;
  w.func = func;
  w.table64 = (flags & MIR_WASM_EMIT_TABLE64) != 0;
  w.runtime_stack = (flags & MIR_WASM_EMIT_RUNTIME_STACK) != 0;

  wb_putc (&type, w.runtime_stack ? 7 : 5); /* plus host FFI on the full runtime */
  wb_putc (&type, 0x60);
  wb_u32 (&type, 0);
  wb_u32 (&type, 0); /* patch: () -> () */
  wb_putc (&type, 0x60);
  wb_u32 (&type, WASM_FUNC_NARGS);
  for (int i = 0; i < WASM_FUNC_NARGS; i++)
    wb_putc (&type, W_I64);
  wb_u32 (&type, 1);
  wb_putc (&type, W_I64); /* jit: uniform i64 bit-pattern arguments/result */
  wb_putc (&type, 0x60);
  wb_u32 (&type, 4);
  for (int i = 0; i < 4; i++)
    wb_putc (&type, W_I64);
  wb_u32 (&type, 1);
  wb_putc (&type, W_I64); /* call: (i64 x4) -> i64 */
  wb_putc (&type, 0x60);
  wb_u32 (&type, 2);
  wb_putc (&type, W_I64);
  wb_putc (&type, W_I64);
  wb_u32 (&type, 0); /* tag: (WasmState*, HolyC code) -> () */
  wb_putc (&type, 0x60);
  wb_u32 (&type, 0);
  wb_u32 (&type, 3);
  wb_putc (&type, W_I64);
  wb_putc (&type, W_I64);
  wb_putc (&type, W_EXNREF); /* catch_ref target block results */
  if (w.runtime_stack) {
    wb_putc (&type, 0x60);
    wb_u32 (&type, WASM_FUNC_NARGS + 2);
    for (int i = 0; i < WASM_FUNC_NARGS + 2; i++)
      wb_putc (&type, W_I64);
    wb_u32 (&type, 1);
    wb_putc (&type, W_I64); /* type 5: host FFI (callee, argc, i64 x16) -> i64 */
    wb_putc (&type, 0x60);
    wb_u32 (&type, 0);
    wb_u32 (&type, 1);
    wb_putc (&type, W_I64); /* type 6: frame cell () -> i64 */
  }

  /* AIWN: give aux (JIT) modules per-task frame cells on the full runtime,
   * matching AOT bundle functions.  Without per-task cells, concurrent tasks
   * running the same JIT function across Yield/Sleep share WASM_ALLOC_TOP_SLOT
   * and overwrite each other's frame locals (caught by t_mp_threads.HC). */
  w.per_task_frames = w.runtime_stack;
  w.frame_cell_import = 2; /* ffi, ffi_suspend, frame_cell */
  w.imported_funcs = w.runtime_stack ? 4 : 0;
  w.bundle_end_global = w.runtime_stack ? 3 : UINT32_MAX;
  /* 8 imports with the runtime stack: ffi, memory(64), table, table index,
     stack pointer, resume state, the scratch memory (32-bit) and the shared
     exception tag.  The scratch memory lives outside the program's heap so aux
     state (the late-link index, debugger snapshots, probes) can never be
     overwritten by generated code or by a NULL store after a failed
     allocation.  The tag must be shared: tags are compared by identity, and a
     per-instance tag would stop a longjmp in one function's module from ever
     being caught by the setjmp frame in another module. */
  wb_u32 (&imp, w.runtime_stack ? 11 : 3);
  if (w.runtime_stack) {
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_ffi");
    wb_putc (&imp, 0x00); /* function import */
    wb_u32 (&imp, 5);
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_ffi_suspend");
    wb_putc (&imp, 0x00); /* Suspending: task switch only */
    wb_u32 (&imp, 5);
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_frame_cell");
    wb_putc (&imp, 0x00); /* per-task frame-top cell */
    wb_u32 (&imp, 6);
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_jit_call");
    wb_putc (&imp, 0x00);
    wb_u32 (&imp, 5);
  }
  wb_str (&imp, "env");
  wb_str (&imp, "memory");
  wb_putc (&imp, 0x02);
  if (flags & MIR_WASM_EMIT_SHARED_MEMORY) {
    wb_putc (&imp, 0x07); /* limits: memory64 + shared + maximum */
    wb_u32 (&imp, 1);
    wb_u32 (&imp, 131072); /* 8 GiB maximum, matching the host memory */
  } else {
    wb_putc (&imp, 0x04); /* limits: memory64, no maximum */
    wb_u32 (&imp, 1);
  }
  if (w.runtime_stack) {
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_scratch");
    wb_putc (&imp, 0x02); /* memory: i32 index, min=max=1 page */
    wb_putc (&imp, 0x01);
    wb_u32 (&imp, 1);
    wb_u32 (&imp, 1);
  }
  wb_str (&imp, "env");
  wb_str (&imp, "__indirect_function_table");
  wb_putc (&imp, 0x01);
  wb_putc (&imp, W_FUNCREF);
  wb_putc (&imp, w.table64 ? 0x04 : 0x00);
  wb_u32 (&imp, 1);
  wb_str (&imp, "env");
  wb_str (&imp, "__aiwn_table_index");
  wb_putc (&imp, 0x03); /* global */
  wb_putc (&imp, W_I32);
  wb_putc (&imp, 0x00); /* immutable, fixed by the late-link host */
  if (w.runtime_stack) {
    wb_str (&imp, "env");
    wb_str (&imp, "__stack_pointer");
    wb_putc (&imp, 0x03);
    wb_putc (&imp, W_I64);
    wb_putc (&imp, 0x01); /* mutable Emscripten stack */
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_resume_state");
    wb_putc (&imp, 0x03);
    wb_putc (&imp, W_I64);
    wb_putc (&imp, 0x01);
    wb_str (&imp, "env");
    wb_str (&imp, "__aiwn_exn_tag");
    wb_putc (&imp, 0x04); /* tag import: shared by every aux instance */
    wb_putc (&imp, 0x00); /* attribute: exception */
    wb_u32 (&imp, 3);     /* type 3: (i64 state, i64 code) -> () */
  }

  wb_u32 (&fns, 2);
  wb_u32 (&fns, 1);
  wb_u32 (&fns, 0);

  /* Tag index 0: the imported shared tag on the full runtime, otherwise one
     module-local tag for standalone probe modules. */
  wb_u32 (&tag, w.runtime_stack ? 0 : 1);
  if (!w.runtime_stack) {
    wb_putc (&tag, 0); /* exception tag attribute */
    wb_u32 (&tag, 3); /* (i64 state, i64 code) */
  }

  wb_u32 (&elem, 1);
  wb_u32 (&elem, 1); /* passive */
  wb_putc (&elem, 0x00);
  wb_u32 (&elem, 1);
  wb_u32 (&elem, w.imported_funcs); /* generated function after host imports */

  w_emit_func (&w);
  if (w.failed || w.body.failed)
    goto fail;

  /* patch function: base = table.grow(null,1); table.init(base,0,1);
   *                i32.store(i64 address 0, base) -- publish the table index.
   * Table indices stay i32 under memory64; only the memory address is i64. */
  if (w.runtime_stack && w.table64) {
    /* Grow the table to __aiwn_table_index+1 (sparse-safe: a worker thread
       link-on-demands modules out of order), init at that index, publish
       it as i32 in scratch memory 1 offset 0.  Locals: 0=idx (i64),
       1=delta (i64). */
    wb_u32 (&patch, 1);
    wb_u32 (&patch, 2);
    wb_putc (&patch, W_I64);
    wb_putc (&patch, W_GLOBAL_GET);
    wb_u32 (&patch, 0); /* __aiwn_table_index (i32 global) */
    wb_putc (&patch, W_I64_EXTEND_I32_U);
    wb_putc (&patch, W_LOCAL_SET);
    wb_u32 (&patch, 0);
    wb_putc (&patch, W_LOCAL_GET);
    wb_u32 (&patch, 0);
    wb_putc (&patch, W_I64_CONST);
    wb_i64 (&patch, 1);
    wb_putc (&patch, W_I64_ADD);
    wb_putc (&patch, W_MISC_PREFIX);
    wb_putc (&patch, W_TABLE_SIZE);
    wb_u32 (&patch, 0);
    wb_putc (&patch, W_I64_SUB);
    wb_putc (&patch, W_LOCAL_SET);
    wb_u32 (&patch, 1);
    wb_putc (&patch, W_LOCAL_GET);
    wb_u32 (&patch, 1);
    wb_putc (&patch, W_I64_CONST);
    wb_i64 (&patch, 0);
    wb_putc (&patch, W_I64_GTS);
    wb_putc (&patch, W_IF);
    wb_putc (&patch, 0x40); /* void block */
    wb_putc (&patch, W_REF_NULL);
    wb_putc (&patch, W_FUNCREF);
    wb_putc (&patch, W_LOCAL_GET);
    wb_u32 (&patch, 1);
    wb_putc (&patch, W_MISC_PREFIX);
    wb_putc (&patch, W_TABLE_GROW);
    wb_u32 (&patch, 0);
    wb_putc (&patch, W_DROP);
    wb_putc (&patch, W_END);
    wb_putc (&patch, W_LOCAL_GET);
    wb_u32 (&patch, 0);
    wb_putc (&patch, W_I32_CONST);
    wb_i32 (&patch, 0);
    wb_putc (&patch, W_I32_CONST);
    wb_i32 (&patch, 1);
    wb_putc (&patch, W_MISC_PREFIX);
    wb_putc (&patch, W_TABLE_INIT);
    wb_u32 (&patch, 0);
    wb_u32 (&patch, 0);
    wb_putc (&patch, W_I32_CONST);
    wb_i32 (&patch, 0);
    wb_putc (&patch, W_LOCAL_GET);
    wb_u32 (&patch, 0);
    wb_putc (&patch, W_I32_WRAP_I64);
    wb_putc (&patch, W_I32_STORE);
    wb_u32 (&patch, 0x40 | 2); /* multi-memory flag + natural align */
    wb_u32 (&patch, 1);        /* memory 1: __aiwn_scratch */
    wb_u32 (&patch, 0);        /* offset */
    wb_putc (&patch, W_END);
    goto patch_done;
  }
  wb_u32 (&patch, 1);
  wb_u32 (&patch, 1);
  wb_putc (&patch, w.table64 ? W_I64 : W_I32);
  wb_putc (&patch, W_REF_NULL);
  wb_putc (&patch, W_FUNCREF);
  wb_putc (&patch, w.table64 ? W_I64_CONST : W_I32_CONST);
  if (w.table64)
    wb_i64 (&patch, 1);
  else
    wb_i32 (&patch, 1);
  wb_putc (&patch, W_MISC_PREFIX);
  wb_putc (&patch, W_TABLE_GROW);
  wb_u32 (&patch, 0);
  wb_putc (&patch, W_LOCAL_SET);
  wb_u32 (&patch, 0);
  wb_putc (&patch, W_LOCAL_GET);
  wb_u32 (&patch, 0);
  wb_putc (&patch, W_I32_CONST);
  wb_i32 (&patch, 0);
  wb_putc (&patch, W_I32_CONST);
  wb_i32 (&patch, 1);
  wb_putc (&patch, W_MISC_PREFIX);
  wb_putc (&patch, W_TABLE_INIT);
  wb_u32 (&patch, 0);
  wb_u32 (&patch, 0);
  wb_putc (&patch, W_I32_CONST);
  wb_i32 (&patch, 0);
  wb_putc (&patch, W_LOCAL_GET);
  wb_u32 (&patch, 0);
  if (w.table64)
    wb_putc (&patch, W_I32_WRAP_I64);
  wb_putc (&patch, W_I32_STORE);
  wb_u32 (&patch, 0x40 | 2); /* multi-memory flag + natural align */
  wb_u32 (&patch, 1);        /* memory 1: __aiwn_scratch */
  wb_u32 (&patch, 0);        /* offset */
  wb_putc (&patch, W_END);
patch_done:

  if (patch.failed)
    goto fail;
  wb_u32 (&code, 2);
  wb_u32 (&code, (uint32_t) w.body.len);
  wb_write (&code, w.body.data, w.body.len);
  wb_u32 (&code, (uint32_t) patch.len);
  wb_write (&code, patch.data, patch.len);

  wb_u32 (&start, w.imported_funcs + 1); /* patch follows the generated function */

  wb_u32 (&exp, w.runtime_stack ? 2 : 1);
  wb_str (&exp, MIR_item_name (ctx, func));
  wb_putc (&exp, 0x00);
  wb_u32 (&exp, w.imported_funcs);
  if (w.runtime_stack) {
    /* Defined __aiwn_bundle_end global (index 3): host sets it after
       instantiation; see the bundle module comment in the finish path. */
    wb_u32 (&glob, 1);
    wb_putc (&glob, W_I64);
    wb_putc (&glob, 0x01); /* mutable */
    wb_putc (&glob, W_I64_CONST);
    wb_i64 (&glob, 0);
    wb_putc (&glob, W_END);
    wb_str (&exp, "__aiwn_bundle_end");
    wb_putc (&exp, 0x03); /* global */
    wb_u32 (&exp, 3);
  }

  wb_write (&out, "\0asm", 4);
  wb_write (&out, "\1\0\0\0", 4);
  wb_section (&out, 1, &type);
  wb_section (&out, 2, &imp);
  wb_section (&out, 3, &fns);
  wb_section (&out, 13, &tag);
  if (w.runtime_stack)
    wb_section (&out, 6, &glob);
  wb_section (&out, 7, &exp);
  wb_section (&out, 8, &start);
  wb_section (&out, 9, &elem);
  wb_section (&out, 10, &code);

  wb_u32 (&names, 1);
  wb_u32 (&names, w.imported_funcs);
  wb_str (&names, MIR_item_name (ctx, func));
  wb_debug_names (&out, "AIWNIOS-JIT", &names);
  if (out.failed)
    goto fail;
  if (out_len)
    *out_len = out.len;
  goto cleanup;
fail:
  free (out.data);
  out.data = NULL;
  if (out_len)
    *out_len = 0;
cleanup:
  free (names.data);
  free (type.data);
  free (imp.data);
  free (fns.data);
  free (tag.data);
  free (elem.data);
  free (code.data);
  free (start.data);
  free (exp.data);
  free (glob.data);
  free (patch.data);
  free (w.body.data);
  free (w.vars);
  free (w.insns);
  return out.data;
}

uint8_t *MIR_wasm_emit_module (MIR_context_t ctx, MIR_item_t func, size_t *out_len) {
  return MIR_wasm_emit_module_ex (ctx, func, out_len, 0);
}
