/* Remember the AOT bundle module bytes so the C-side debugger
   (AiwnWasmUfIndex) can disassemble HolyC functions, and assemble the shared
   WASM64 HCRT bundle container for the AIR backend. */
#include "aiwn_wasm_bundle.h"
#include <stdlib.h>
#include <string.h>

static uint8_t *aiwn_wasm_bundle_bytes;
static size_t aiwn_wasm_bundle_len;

void AiwnWasmBundleRemember(uint8_t *bytes, size_t len) {
  aiwn_wasm_bundle_bytes = bytes;
  aiwn_wasm_bundle_len = len;
}

uint8_t *AiwnWasmBundleBytes(size_t *len) {
  if (len)
    *len = aiwn_wasm_bundle_len;
  return aiwn_wasm_bundle_bytes;
}

/* ---- Shared WASM64 AOT bundle container assembler ----------------------- */
typedef struct {
  uint8_t *data;
  size_t len, cap;
  int failed;
} WBuf;

static void wb_reserve(WBuf *b, size_t extra) {
  if (b->failed || b->len + extra <= b->cap)
    return;
  size_t nc = b->cap ? b->cap * 2 : 256;
  while (nc < b->len + extra)
    nc *= 2;
  uint8_t *p = (uint8_t *)realloc(b->data, nc);
  if (!p) {
    b->failed = 1;
    return;
  }
  b->data = p;
  b->cap = nc;
}

static void wb_write(WBuf *b, const void *src, size_t n) {
  if (!n)
    return;
  wb_reserve(b, n);
  if (!b->failed) {
    memcpy(b->data + b->len, src, n);
    b->len += n;
  }
}

static void wb_putc(WBuf *b, uint8_t c) { wb_write(b, &c, 1); }

#define wb_emit(b, ...)                                                        \
  do {                                                                         \
    const uint8_t _wb_bytes[] = {__VA_ARGS__};                                 \
    wb_write((b), _wb_bytes, sizeof _wb_bytes);                                \
  } while (0)

static void wb_u32(WBuf *b, uint32_t v) {
  do {
    uint8_t byte = (uint8_t)(v & 0x7fu);
    v >>= 7;
    if (v)
      byte |= 0x80u;
    wb_putc(b, byte);
  } while (v);
}

static void wb_sleb(WBuf *b, int64_t v) {
  for (;;) {
    uint8_t byte = (uint8_t)(v & 0x7f);
    v >>= 7;
    int done = (v == 0 && (byte & 0x40) == 0) || (v == -1 && (byte & 0x40) != 0);
    if (!done)
      byte |= 0x80u;
    wb_putc(b, byte);
    if (done)
      break;
  }
}

static void wb_str(WBuf *b, const char *s) {
  size_t n = s ? strlen(s) : 0;
  wb_u32(b, (uint32_t)n);
  wb_write(b, s, n);
}

static void wb_section(WBuf *out, uint8_t id, const WBuf *body) {
  wb_putc(out, id);
  wb_u32(out, (uint32_t)body->len);
  wb_write(out, body->data, body->len);
}

static void wb_import_hdr(WBuf *imp, const char *name, uint8_t kind) {
  wb_str(imp, "env");
  wb_str(imp, name);
  wb_putc(imp, kind);
}

static void wb_functype_i64(WBuf *t, uint32_t nparams, uint32_t nresults) {
  wb_putc(t, 0x60);
  wb_u32(t, nparams);
  for (uint32_t i = 0; i < nparams; i++)
    wb_putc(t, 0x7e); /* i64 */
  wb_u32(t, nresults);
  for (uint32_t i = 0; i < nresults; i++)
    wb_putc(t, 0x7e);
}

static void wb_append_code(WBuf *code, const WBuf *body) {
  wb_u32(code, (uint32_t)body->len);
  wb_write(code, body->data, body->len);
  if (body->failed)
    code->failed = 1;
}

uint8_t *AiwnWasmAssembleBundle(const AiwnWasmBundleFunc *funcs, size_t nfuncs,
                                int64_t base, int shared_memory,
                                uint64_t data_base, const uint8_t *data,
                                size_t data_len, size_t *out_len) {
  enum {
    W_I32 = 0x7f, W_I64 = 0x7e, W_FUNCREF = 0x70, W_EXNREF = 0x69,
    W_I32_CONST = 0x41, W_I64_CONST = 0x42, W_END = 0x0b, W_MISC_PREFIX = 0xfc,
    GUEST_ARGS = 16,
    CALL_TRAMPOLINES = 6, /* indices 5..10: __aiwn_call0..4 + __aiwn_calln */
    FIRST_GUEST_FUNC = 11 /* 5 imports + 6 call trampolines */
  };
  enum {
    S_TYPE, S_IMP, S_FNS, S_TAG, S_GLOB, S_EXP, S_ELEM, S_DATACNT, S_BHINT,
    S_CODE, S_DATA, S_NAME, S_MODSUB, S_FNSUB, S_COUNT
  };
  WBuf out = {0}, s[S_COUNT] = {0};

  /* Section 1: 11 types (0..8 original + 9..10 for __aiwn_call2/__aiwn_call4) */
  static const struct { uint8_t np, nr; } i64_types[11] = {
      [0] = {0, 0}, [1] = {GUEST_ARGS, 1}, [2] = {4, 1}, [3] = {2, 0},
      [5] = {GUEST_ARGS + 2, 1}, [6] = {2, 1}, [7] = {0, 1}, [8] = {1, 1},
      [9] = {3, 1}, [10] = {5, 1},
  };
  wb_u32(&s[S_TYPE], 11);
  for (uint32_t i = 0; i < 11; i++) {
    if (i == 4) {
      /* 4: () -> (i64, i64, exnref) [catch_ref target] */
      wb_emit(&s[S_TYPE], 0x60, 0, 3, W_I64, W_I64, W_EXNREF);
    } else {
      wb_functype_i64(&s[S_TYPE], i64_types[i].np, i64_types[i].nr);
    }
  }

  /* Section 2: 13 imports */
  static const struct { const char *name; uint8_t type; } fn_imps[5] = {
      {"__aiwn_ffi", 5}, {"__aiwn_yield", 6}, {"__aiwn_task_switch", 8},
      {"__aiwn_frame_cell", 7}, {"__aiwn_jit_call", 5},
  };
  wb_u32(&s[S_IMP], 13);
  for (size_t i = 0; i < 5; i++) {
    wb_import_hdr(&s[S_IMP], fn_imps[i].name, 0x00);
    wb_u32(&s[S_IMP], fn_imps[i].type);
  }
  wb_import_hdr(&s[S_IMP], "memory", 0x02);
  if (shared_memory) {
    wb_putc(&s[S_IMP], 0x07); /* memory64, shared, has max */
    wb_u32(&s[S_IMP], 1);
    wb_u32(&s[S_IMP], 131072); /* 8 GiB max */
  } else {
    wb_emit(&s[S_IMP], 0x04, 1); /* memory64 */
  }
  wb_import_hdr(&s[S_IMP], "__aiwn_scratch", 0x02);
  wb_emit(&s[S_IMP], 0x01, 1, 1);
  wb_import_hdr(&s[S_IMP], "__indirect_function_table", 0x01);
  wb_emit(&s[S_IMP], W_FUNCREF, 0x04, 1); /* table64 */
  static const struct { const char *name; uint8_t kind, a, b; } tail_imps[5] = {
      {"__aiwn_table_index", 0x03, W_I32, 0x00},
      {"__stack_pointer", 0x03, W_I64, 0x01},
      {"__aiwn_resume_state", 0x03, W_I64, 0x01},
      {"__aiwn_exn_tag", 0x04, 0x00, 3},
      {"__aiwn_yield_index", 0x03, W_I64, 0x00},
  };
  for (size_t i = 0; i < 5; i++) {
    wb_import_hdr(&s[S_IMP], tail_imps[i].name, tail_imps[i].kind);
    wb_emit(&s[S_IMP], tail_imps[i].a, tail_imps[i].b);
  }

  /* Section 3: Functions (6 call trampolines + nfuncs guest funcs + __aiwn_init_data) */
  static const uint32_t tramp_types[CALL_TRAMPOLINES] = {8, 6, 9, 2, 10, 5};
  wb_u32(&s[S_FNS], (uint32_t)(CALL_TRAMPOLINES + nfuncs + 1));
  for (int i = 0; i < CALL_TRAMPOLINES; i++)
    wb_u32(&s[S_FNS], tramp_types[i]);
  for (size_t i = 0; i < nfuncs; i++)
    wb_u32(&s[S_FNS], 1);
  wb_u32(&s[S_FNS], 0);

  wb_u32(&s[S_TAG], 0); /* Section 13: Tag 0 is imported */

  /* Section 6: Global 4 (__aiwn_bundle_end = 0) */
  wb_emit(&s[S_GLOB], 1, W_I64, 0x01, W_I64_CONST, 0, W_END);

  /* Section 7: Exports */
  wb_u32(&s[S_EXP], 2);
  wb_str(&s[S_EXP], "__aiwn_bundle_end");
  wb_emit(&s[S_EXP], 0x03, 4);
  wb_str(&s[S_EXP], "__aiwn_init_data");
  wb_putc(&s[S_EXP], 0x00);
  wb_u32(&s[S_EXP], (uint32_t)(FIRST_GUEST_FUNC + nfuncs));

  /* Section 9: Active element segment installing guest functions at `base` */
  wb_emit(&s[S_ELEM], 1, 0, W_I64_CONST);
  wb_sleb(&s[S_ELEM], base);
  wb_putc(&s[S_ELEM], W_END);
  wb_u32(&s[S_ELEM], (uint32_t)nfuncs);
  for (size_t i = 0; i < nfuncs; i++)
    wb_u32(&s[S_ELEM], (uint32_t)(FIRST_GUEST_FUNC + i));

  /* Section 12: DataCount + Section 11: Passive Data */
  if (data_len > 0) {
    wb_u32(&s[S_DATACNT], 1);
    wb_emit(&s[S_DATA], 1, 1); /* 1 passive segment */
    wb_u32(&s[S_DATA], (uint32_t)data_len);
    wb_write(&s[S_DATA], data, data_len);
  } else {
    wb_u32(&s[S_DATA], 0);
  }

  /* Section 10: Code (6 call trampolines + nfuncs guest funcs + __aiwn_init_data) */
  wb_u32(&s[S_CODE], (uint32_t)(CALL_TRAMPOLINES + nfuncs + 1));
  /* __aiwn_call0..4 (indices 5..9): zero-pad trailing args and forward to __aiwn_calln (10). */
  for (int k = 0; k <= 4; k++) {
    WBuf tb = {0};
    wb_emit(&tb, 0, 0x20, 0, W_I64_CONST);
    wb_sleb(&tb, k);
    for (int j = 0; j < k; j++)
      wb_emit(&tb, 0x20, (uint8_t)(1 + j));
    for (int j = k; j < GUEST_ARGS; j++)
      wb_emit(&tb, W_I64_CONST, 0);
    wb_emit(&tb, 0x10, 10, W_END);
    wb_append_code(&s[S_CODE], &tb);
    free(tb.data);
  }
  /* __aiwn_calln (index 10): 3-way dynamic dispatcher (table / jit_call / ffi). */
  {
    WBuf tb = {0};
    wb_emit(&tb, 0, 0x20, 0, W_I64_CONST);
    wb_sleb(&tb, base);
    wb_emit(&tb, 0x5a, 0x04, W_I64,                 /* i64.ge_u; if (result i64) */
            0x20, 0, W_MISC_PREFIX, 16, 0, 0x54,    /* target < table.size 0 */
            0x04, W_I32, 0x20, 0, 0x25, 0, 0xd1, 0x45, /* table.get 0 != null */
            0x05, W_I32_CONST, 0, W_END,
            0x04, W_I64);
    for (int j = 0; j < GUEST_ARGS; j++)
      wb_emit(&tb, 0x20, (uint8_t)(2 + j));
    wb_emit(&tb, 0x20, 0, 0x11, 1, 0, 0x05); /* call_indirect type 1; else */
    for (int j = 0; j < GUEST_ARGS + 2; j++)
      wb_emit(&tb, 0x20, (uint8_t)j);
    wb_emit(&tb, 0x10, 4, W_END, 0x05); /* call __aiwn_jit_call; else */
    for (int j = 0; j < GUEST_ARGS + 2; j++)
      wb_emit(&tb, 0x20, (uint8_t)j);
    wb_emit(&tb, 0x10, 0, W_END, W_END); /* call __aiwn_ffi */
    wb_append_code(&s[S_CODE], &tb);
    free(tb.data);
  }
  for (size_t i = 0; i < nfuncs; i++) {
    wb_u32(&s[S_CODE], (uint32_t)funcs[i].body_len);
    wb_write(&s[S_CODE], funcs[i].body, funcs[i].body_len);
  }
  {
    WBuf ib = {0};
    wb_putc(&ib, 0);
    if (data_len > 0) {
      wb_putc(&ib, W_I64_CONST);
      wb_sleb(&ib, (int64_t)data_base);
      wb_emit(&ib, W_I32_CONST, 0, W_I32_CONST);
      wb_sleb(&ib, (int64_t)(int32_t)data_len);
      wb_emit(&ib, W_MISC_PREFIX, 8, 0, 0, W_MISC_PREFIX, 9, 0); /* memory.init; data.drop */
    }
    wb_putc(&ib, W_END);
    wb_append_code(&s[S_CODE], &ib);
    free(ib.data);
  }

  /* Section 0: Custom "name" section */
  wb_str(&s[S_NAME], "name");
  wb_str(&s[S_MODSUB], "AIWNIOS-HCRT");
  wb_putc(&s[S_NAME], 0);
  wb_u32(&s[S_NAME], (uint32_t)s[S_MODSUB].len);
  wb_write(&s[S_NAME], s[S_MODSUB].data, s[S_MODSUB].len);
  static const char *const tramp_names[CALL_TRAMPOLINES] = {
      "__aiwn_call0", "__aiwn_call1", "__aiwn_call2",
      "__aiwn_call3", "__aiwn_call4", "__aiwn_calln"};
  wb_u32(&s[S_FNSUB], (uint32_t)(CALL_TRAMPOLINES + nfuncs + 1));
  for (int i = 0; i < CALL_TRAMPOLINES; i++) {
    wb_u32(&s[S_FNSUB], (uint32_t)(5 + i));
    wb_str(&s[S_FNSUB], tramp_names[i]);
  }
  for (size_t i = 0; i < nfuncs; i++) {
    wb_u32(&s[S_FNSUB], (uint32_t)(FIRST_GUEST_FUNC + i));
    wb_str(&s[S_FNSUB], funcs[i].name ? funcs[i].name : "");
  }
  wb_u32(&s[S_FNSUB], (uint32_t)(FIRST_GUEST_FUNC + nfuncs));
  wb_str(&s[S_FNSUB], "__aiwn_init_data");
  wb_putc(&s[S_NAME], 1);
  wb_u32(&s[S_NAME], (uint32_t)s[S_FNSUB].len);
  wb_write(&s[S_NAME], s[S_FNSUB].data, s[S_FNSUB].len);

  /* Optional custom "metadata.code.branch_hint" section (must appear before Code). */
  size_t bh_funcs = 0;
  for (size_t i = 0; i < nfuncs; i++)
    if (funcs[i].hints && funcs[i].nhints > 0)
      bh_funcs++;
  if (bh_funcs > 0) {
    wb_str(&s[S_BHINT], "metadata.code.branch_hint");
    wb_u32(&s[S_BHINT], (uint32_t)bh_funcs);
    for (size_t i = 0; i < nfuncs; i++) {
      if (!funcs[i].hints || funcs[i].nhints == 0)
        continue;
      wb_u32(&s[S_BHINT], (uint32_t)(FIRST_GUEST_FUNC + i));
      wb_u32(&s[S_BHINT], (uint32_t)funcs[i].nhints);
      for (size_t j = 0; j < funcs[i].nhints; j++) {
        wb_u32(&s[S_BHINT], funcs[i].hints[j].offset);
        wb_emit(&s[S_BHINT], 1, funcs[i].hints[j].taken ? 1 : 0);
      }
    }
  }

  /* Final assembly */
  static const struct { uint8_t id, idx, optional; } layout[] = {
      {1, S_TYPE, 0}, {2, S_IMP, 0}, {3, S_FNS, 0}, {13, S_TAG, 0},
      {6, S_GLOB, 0}, {7, S_EXP, 0}, {9, S_ELEM, 0}, {12, S_DATACNT, 1},
      {0, S_BHINT, 1}, {10, S_CODE, 0}, {11, S_DATA, 0}, {0, S_NAME, 0},
  };
  wb_write(&out, "\0asm\1\0\0\0", 8);
  for (size_t i = 0; i < sizeof layout / sizeof layout[0]; i++) {
    const WBuf *sec = &s[layout[i].idx];
    if (!layout[i].optional || sec->len > 0)
      wb_section(&out, layout[i].id, sec);
  }

  int failed = out.failed;
  for (int i = 0; i < S_COUNT; i++) {
    failed |= s[i].failed;
    free(s[i].data);
  }
  if (failed) {
    free(out.data);
    return NULL;
  }
  if (out_len)
    *out_len = out.len;
  return out.data;
}

typedef struct AiwnWasmBundleEntry {
  char *name;
  uint8_t *body;
  size_t len;
} AiwnWasmBundleEntry;

typedef struct AiwnWasmBundleState {
  uint64_t base;
  int shared_memory;
  AiwnWasmBundleEntry *entries;
  int n, cap;
} AiwnWasmBundleState;

static AiwnWasmBundleState *aiwn_wasm_bundle_state;

static void aiwn_wasm_bundle_free(AiwnWasmBundleState *bu) {
  if (!bu)
    return;
  for (int i = 0; i < bu->n; i++) {
    free(bu->entries[i].name);
    free(bu->entries[i].body);
  }
  free(bu->entries);
  free(bu);
}

void AiwnWasmAotBundleBegin(uint64_t base, int shared_memory) {
  aiwn_wasm_bundle_free(aiwn_wasm_bundle_state);
  aiwn_wasm_bundle_state = NULL;
  AiwnWasmBundleState *bu = (AiwnWasmBundleState *)calloc(1, sizeof *bu);
  if (!bu)
    return;
  bu->base = base;
  bu->shared_memory = shared_memory != 0;
  aiwn_wasm_bundle_state = bu;
}

uint64_t AiwnWasmAotBundleAppend(const char *name, uint8_t *body, size_t len) {
  AiwnWasmBundleState *bu = aiwn_wasm_bundle_state;
  if (!bu || !body || !len || !name || !*name)
    return 0;
  char *copy = strdup(name);
  if (!copy)
    return 0;
  if (bu->n == bu->cap) {
    int nc = bu->cap ? bu->cap * 2 : 64;
    AiwnWasmBundleEntry *ne =
        (AiwnWasmBundleEntry *)realloc(bu->entries, (size_t)nc * sizeof *ne);
    if (!ne) {
      free(copy);
      return 0;
    }
    bu->entries = ne;
    bu->cap = nc;
  }
  int i = bu->n++;
  bu->entries[i] = (AiwnWasmBundleEntry){copy, body, len};
  return bu->base + (uint64_t)i;
}

int AiwnWasmAotBundleActive(void) { return aiwn_wasm_bundle_state != NULL; }
int AiwnWasmAotBundleCount(void) {
  return aiwn_wasm_bundle_state ? aiwn_wasm_bundle_state->n : 0;
}

uint8_t *AiwnWasmAotBundleFinish(uint64_t data_base, const void *data,
                                 size_t data_len, size_t *out_len,
                                 int *out_nfuncs) {
  AiwnWasmBundleState *bu = aiwn_wasm_bundle_state;
  if (out_len)
    *out_len = 0;
  if (!bu)
    return NULL;
  int nfuncs = bu->n;
  AiwnWasmBundleFunc *funcs = (AiwnWasmBundleFunc *)calloc(
      (size_t)(nfuncs ? nfuncs : 1), sizeof *funcs);
  uint8_t *result = NULL;
  if (funcs) {
    static const char aot_prefix[] = "aiwn$aot$";
    for (int i = 0; i < nfuncs; i++) {
      const char *name = bu->entries[i].name;
      if (strncmp(name, aot_prefix, sizeof aot_prefix - 1) == 0)
        name += sizeof aot_prefix - 1;
      funcs[i] = (AiwnWasmBundleFunc){
          .body = bu->entries[i].body, .body_len = bu->entries[i].len,
          .name = name};
    }
    result = AiwnWasmAssembleBundle(funcs, (size_t)nfuncs, (int64_t)bu->base,
                                    bu->shared_memory, data_base,
                                    (const uint8_t *)data, data_len, out_len);
    free(funcs);
  }
  aiwn_wasm_bundle_free(bu);
  aiwn_wasm_bundle_state = NULL;
  if (result && out_nfuncs)
    *out_nfuncs = nfuncs;
  return result;
}

#ifdef AIWN_WASM_HCRT
/* ==== wasm_hcrt_native.c ==== */
/* Native-host support for emitting a WASM-target HCRT2.BIN.  The host runs
 * native code; only the AOT image's format is WebAssembly.  Nothing here is
 * linked into the browser runtime (that uses wasm_state.c instead). */
#include "aiwn_wasm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

static unsigned char *aiwn_wasm_native_arena;
static size_t aiwn_wasm_native_used, aiwn_wasm_native_start;

static void aiwn_wasm_native_init(void) {
  if (aiwn_wasm_native_arena)
    return;
  void *p = mmap((void *)(uintptr_t)AIWN_WASM_DATA_FIXED_BASE,
                 AIWN_WASM_DATA_ARENA_SIZE, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (p == MAP_FAILED) {
    fprintf(stderr, "AIWN FATAL: cannot reserve WASM AOT data arena at 0x%llx\n",
            (unsigned long long)AIWN_WASM_DATA_FIXED_BASE);
    abort();
  }
  aiwn_wasm_native_arena = p;
}

void *AiwnWasmDataBase(void) {
  aiwn_wasm_native_init();
  return aiwn_wasm_native_arena;
}
size_t AiwnWasmDataUsed(void) { return aiwn_wasm_native_used; }
void AiwnWasmDataMark(void) { aiwn_wasm_native_start = aiwn_wasm_native_used; }
size_t AiwnWasmDataStart(void) { return aiwn_wasm_native_start; }

void *AiwnWasmDataAlloc(size_t n) {
  aiwn_wasm_native_init();
  size_t off = (aiwn_wasm_native_used + 15u) & ~(size_t)15u;
  if (off + n > AIWN_WASM_DATA_ARENA_SIZE) {
    fprintf(stderr, "AIWN FATAL: AOT data arena exhausted\n");
    abort();
  }
  memset(aiwn_wasm_native_arena + off, 0, n);
  aiwn_wasm_native_used = off + n;
  return aiwn_wasm_native_arena + off;
}

void AiwnWasmDataLoad(size_t start, const void *src, size_t n) {
  aiwn_wasm_native_init();
  if (start + n > AIWN_WASM_DATA_ARENA_SIZE)
    abort();
  memcpy(aiwn_wasm_native_arena + start, src, n);
  if (start + n > aiwn_wasm_native_used)
    aiwn_wasm_native_used = start + n;
}

/* The native HCRT emitter never runs CallerRep(); keep the image's import
 * resolvable so bootstrap output stays free of unresolved-reference noise. */
int64_t AiwnWasmBreakCheck(void) { return 0; }
int64_t AiwnWasmCallStack(int64_t dst, int64_t cap) {
  (void)dst;
  (void)cap;
  return 0;
}
int64_t AiwnWasmSymVal(const char *name) { (void)name; return 0; }
uint8_t *AiwnWasmUfIndex(int64_t index) {
  (void)index;
  return NULL;
}

void AiwnWasmPause(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

/* HolyC-visible names used by the bootstrap compiler text.  AOT bodies never
 * execute in this process, so these only need to keep the self-hosted
 * compiler's task bookkeeping consistent while it emits the image. */
void AiwnWasmYield(int64_t self, int64_t next) { (void)self; (void)next; }

void *AiwnWasmMakeContext(int64_t *state, void *function, void *stack) {
  memset(state, 0, 2048);
  state[0] = (int64_t)AIWN_WASM_STATE_MAGIC;
  state[AIWN_WASM_STATE_FUNC / 8] = (int64_t)(uintptr_t)function;
  state[AIWN_WASM_STATE_RBP / 8] = (int64_t)(uintptr_t)stack;
  return state;
}

void AiwnWasmTaskContextSetRIP(int64_t *state, void *function) {
  state[0] = (int64_t)AIWN_WASM_STATE_MAGIC;
  state[AIWN_WASM_STATE_PC / 8] = 0;
  state[AIWN_WASM_STATE_FUNC / 8] = (int64_t)(uintptr_t)function;
  state[AIWN_WASM_STATE_RESUME / 8] = 1;
}

int64_t AiwnWasmTaskContextGetRIP(const int64_t *state) {
  return state[AIWN_WASM_STATE_FUNC / 8];
}
int64_t AiwnWasmTaskContextGetRBP(const int64_t *state) {
  return state[AIWN_WASM_STATE_RBP / 8];
}

#endif /* AIWN_WASM_HCRT */
