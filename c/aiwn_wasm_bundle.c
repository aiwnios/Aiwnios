/* remember the AOT bundle module bytes so the C-side debugger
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
  if (b->failed)
    return;
  if (b->len + extra <= b->cap)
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

static void wb_putc(WBuf *b, uint8_t c) {
  wb_reserve(b, 1);
  if (!b->failed)
    b->data[b->len++] = c;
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

static void wb_u32(WBuf *b, uint32_t v) {
  do {
    uint8_t byte = (uint8_t)(v & 0x7fu);
    v >>= 7;
    if (v)
      byte |= 0x80u;
    wb_putc(b, byte);
  } while (v);
}

static void wb_i32(WBuf *b, int32_t v) {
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

static void wb_i64(WBuf *b, int64_t v) {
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

static void wb_import_hdr(WBuf *imp, const char *name) {
  wb_str(imp, "env");
  wb_str(imp, name);
}

uint8_t *AiwnWasmAssembleBundle(const AiwnWasmBundleFunc *funcs, size_t nfuncs,
                                int64_t base, int shared_memory,
                                uint64_t data_base, const uint8_t *data,
                                size_t data_len, size_t *out_len) {
  enum {
    W_I32 = 0x7f,
    W_I64 = 0x7e,
    W_FUNCREF = 0x70,
    W_EXNREF = 0x69,
    W_I32_CONST = 0x41,
    W_I64_CONST = 0x42,
    W_END = 0x0b,
    W_MISC_PREFIX = 0xfc,
    GUEST_ARGS = 16,
    CALL_TRAMPOLINES = 6,   /* indices 5..10: __aiwn_call0..4 + __aiwn_calln */
    FIRST_GUEST_FUNC = 11   /* 5 imports + 6 call trampolines */
  };

  WBuf out = {0}, type = {0}, imp = {0}, fns = {0}, tag = {0}, glob = {0};
  WBuf expb = {0}, elem = {0}, datacnt = {0}, bhint = {0}, code = {0}, data_sec = {0};
  WBuf name_sec = {0}, mod_sub = {0}, fn_sub = {0};

  /* Section 1: 11 types (0..8 original + 9..10 for __aiwn_call2/__aiwn_call4) */
  wb_u32(&type, 11);
  /* 0: () -> () [__aiwn_init_data] */
  wb_putc(&type, 0x60);
  wb_u32(&type, 0);
  wb_u32(&type, 0);
  /* 1: (i64 x 16) -> i64 [generated guest function] */
  wb_putc(&type, 0x60);
  wb_u32(&type, GUEST_ARGS);
  for (int i = 0; i < GUEST_ARGS; i++)
    wb_putc(&type, W_I64);
  wb_u32(&type, 1);
  wb_putc(&type, W_I64);
  /* 2: (i64 x 4) -> i64 */
  wb_putc(&type, 0x60);
  wb_u32(&type, 4);
  for (int i = 0; i < 4; i++)
    wb_putc(&type, W_I64);
  wb_u32(&type, 1);
  wb_putc(&type, W_I64);
  /* 3: (i64, i64) -> () [exception tag] */
  wb_putc(&type, 0x60);
  wb_u32(&type, 2);
  wb_putc(&type, W_I64);
  wb_putc(&type, W_I64);
  wb_u32(&type, 0);
  /* 4: () -> (i64, i64, exnref) [catch_ref target] */
  wb_putc(&type, 0x60);
  wb_u32(&type, 0);
  wb_u32(&type, 3);
  wb_putc(&type, W_I64);
  wb_putc(&type, W_I64);
  wb_putc(&type, W_EXNREF);
  /* 5: (i64 x 18) -> i64 [__aiwn_ffi, __aiwn_jit_call] */
  wb_putc(&type, 0x60);
  wb_u32(&type, GUEST_ARGS + 2);
  for (int i = 0; i < GUEST_ARGS + 2; i++)
    wb_putc(&type, W_I64);
  wb_u32(&type, 1);
  wb_putc(&type, W_I64);
  /* 6: (i64, i64) -> i64 [__aiwn_yield] */
  wb_putc(&type, 0x60);
  wb_u32(&type, 2);
  wb_putc(&type, W_I64);
  wb_putc(&type, W_I64);
  wb_u32(&type, 1);
  wb_putc(&type, W_I64);
  /* 7: () -> i64 [__aiwn_frame_cell] */
  wb_putc(&type, 0x60);
  wb_u32(&type, 0);
  wb_u32(&type, 1);
  wb_putc(&type, W_I64);
  /* 8: (i64) -> i64 [__aiwn_task_switch, __aiwn_call0] */
  wb_putc(&type, 0x60);
  wb_u32(&type, 1);
  wb_putc(&type, W_I64);
  wb_u32(&type, 1);
  wb_putc(&type, W_I64);
  /* 9: (i64 x 3) -> i64 [__aiwn_call2] */
  wb_putc(&type, 0x60);
  wb_u32(&type, 3);
  for (int i = 0; i < 3; i++)
    wb_putc(&type, W_I64);
  wb_u32(&type, 1);
  wb_putc(&type, W_I64);
  /* 10: (i64 x 5) -> i64 [__aiwn_call4] */
  wb_putc(&type, 0x60);
  wb_u32(&type, 5);
  for (int i = 0; i < 5; i++)
    wb_putc(&type, W_I64);
  wb_u32(&type, 1);
  wb_putc(&type, W_I64);

  /* Section 2: 13 imports */
  wb_u32(&imp, 13);
  wb_import_hdr(&imp, "__aiwn_ffi");
  wb_putc(&imp, 0x00);
  wb_u32(&imp, 5);
  wb_import_hdr(&imp, "__aiwn_yield");
  wb_putc(&imp, 0x00);
  wb_u32(&imp, 6);
  wb_import_hdr(&imp, "__aiwn_task_switch");
  wb_putc(&imp, 0x00);
  wb_u32(&imp, 8);
  wb_import_hdr(&imp, "__aiwn_frame_cell");
  wb_putc(&imp, 0x00);
  wb_u32(&imp, 7);
  wb_import_hdr(&imp, "__aiwn_jit_call");
  wb_putc(&imp, 0x00);
  wb_u32(&imp, 5);
  wb_import_hdr(&imp, "memory");
  wb_putc(&imp, 0x02);
  if (shared_memory) {
    wb_putc(&imp, 0x07); /* memory64, shared, has max */
    wb_u32(&imp, 1);
    wb_u32(&imp, 131072); /* 8 GiB max */
  } else {
    wb_putc(&imp, 0x04); /* memory64 */
    wb_u32(&imp, 1);
  }
  wb_import_hdr(&imp, "__aiwn_scratch");
  wb_putc(&imp, 0x02);
  wb_putc(&imp, 0x01);
  wb_u32(&imp, 1);
  wb_u32(&imp, 1);
  wb_import_hdr(&imp, "__indirect_function_table");
  wb_putc(&imp, 0x01);
  wb_putc(&imp, W_FUNCREF);
  wb_putc(&imp, 0x04); /* table64 */
  wb_u32(&imp, 1);
  wb_import_hdr(&imp, "__aiwn_table_index");
  wb_putc(&imp, 0x03);
  wb_putc(&imp, W_I32);
  wb_putc(&imp, 0x00);
  wb_import_hdr(&imp, "__stack_pointer");
  wb_putc(&imp, 0x03);
  wb_putc(&imp, W_I64);
  wb_putc(&imp, 0x01);
  wb_import_hdr(&imp, "__aiwn_resume_state");
  wb_putc(&imp, 0x03);
  wb_putc(&imp, W_I64);
  wb_putc(&imp, 0x01);
  wb_import_hdr(&imp, "__aiwn_exn_tag");
  wb_putc(&imp, 0x04);
  wb_putc(&imp, 0x00);
  wb_u32(&imp, 3);
  wb_import_hdr(&imp, "__aiwn_yield_index");
  wb_putc(&imp, 0x03);
  wb_putc(&imp, W_I64);
  wb_putc(&imp, 0x00);

  /* Section 3: Functions (6 call trampolines + nfuncs guest funcs + __aiwn_init_data) */
  static const uint32_t tramp_types[CALL_TRAMPOLINES] = {8, 6, 9, 2, 10, 5};
  wb_u32(&fns, (uint32_t)(CALL_TRAMPOLINES + nfuncs + 1));
  for (int i = 0; i < CALL_TRAMPOLINES; i++)
    wb_u32(&fns, tramp_types[i]);
  for (size_t i = 0; i < nfuncs; i++)
    wb_u32(&fns, 1);
  wb_u32(&fns, 0);

  /* Section 13: Tag (0 defined; tag 0 is imported) */
  wb_u32(&tag, 0);

  /* Section 6: Global 4 (__aiwn_bundle_end = 0) */
  wb_u32(&glob, 1);
  wb_putc(&glob, W_I64);
  wb_putc(&glob, 0x01);
  wb_putc(&glob, W_I64_CONST);
  wb_i64(&glob, 0);
  wb_putc(&glob, W_END);

  /* Section 7: Exports */
  wb_u32(&expb, 2);
  wb_str(&expb, "__aiwn_bundle_end");
  wb_putc(&expb, 0x03);
  wb_u32(&expb, 4);
  wb_str(&expb, "__aiwn_init_data");
  wb_putc(&expb, 0x00);
  wb_u32(&expb, (uint32_t)(FIRST_GUEST_FUNC + nfuncs));

  /* Section 9: Active element segment installing guest functions at `base` */
  wb_u32(&elem, 1);
  wb_u32(&elem, 0);
  wb_putc(&elem, W_I64_CONST);
  wb_i64(&elem, base);
  wb_putc(&elem, W_END);
  wb_u32(&elem, (uint32_t)nfuncs);
  for (size_t i = 0; i < nfuncs; i++)
    wb_u32(&elem, (uint32_t)(FIRST_GUEST_FUNC + i));

  /* Section 12: DataCount + Section 11: Passive Data */
  if (data_len > 0) {
    wb_u32(&datacnt, 1);
    wb_u32(&data_sec, 1);
    wb_u32(&data_sec, 1); /* passive */
    wb_u32(&data_sec, (uint32_t)data_len);
    wb_write(&data_sec, data, data_len);
  } else {
    wb_u32(&data_sec, 0);
  }

  /* Section 10: Code (6 call trampolines + nfuncs guest funcs + __aiwn_init_data) */
  wb_u32(&code, (uint32_t)(CALL_TRAMPOLINES + nfuncs + 1));
  /* Emit __aiwn_call0..4 (indices 5..9): forward to __aiwn_calln (index 10)
   * with zero-padded trailing arguments so callers omit 12..16 i64.const 0s. */
  for (int k = 0; k <= 4; k++) {
    WBuf tb = {0};
    wb_u32(&tb, 0); /* 0 local decls */
    wb_putc(&tb, 0x20); wb_u32(&tb, 0); /* local.get target */
    wb_putc(&tb, W_I64_CONST); wb_i64(&tb, k); /* nargs */
    for (int j = 0; j < k; j++) {
      wb_putc(&tb, 0x20); wb_u32(&tb, (uint32_t)(1 + j));
    }
    for (int j = k; j < GUEST_ARGS; j++) {
      wb_putc(&tb, W_I64_CONST); wb_i64(&tb, 0);
    }
    wb_putc(&tb, 0x10); wb_u32(&tb, 10); /* call __aiwn_calln */
    wb_putc(&tb, W_END);
    wb_u32(&code, (uint32_t)tb.len);
    wb_write(&code, tb.data, tb.len);
    if (tb.failed) code.failed = 1;
    free(tb.data);
  }
  /* Emit __aiwn_calln (index 10): single copy of the 3-way dynamic dispatcher
   * (table call_indirect vs __aiwn_jit_call vs __aiwn_ffi) for the whole bundle. */
  {
    WBuf tb = {0};
    wb_u32(&tb, 0); /* 0 local decls */
    wb_putc(&tb, 0x20); wb_u32(&tb, 0); /* local.get target */
    wb_putc(&tb, W_I64_CONST); wb_i64(&tb, base);
    wb_putc(&tb, 0x5a); /* i64.ge_u */
    wb_putc(&tb, 0x04); wb_putc(&tb, W_I64); /* if (result i64) */
    wb_putc(&tb, 0x20); wb_u32(&tb, 0);
    wb_putc(&tb, W_MISC_PREFIX); wb_u32(&tb, 16); wb_u32(&tb, 0); /* table.size 0 */
    wb_putc(&tb, 0x54); /* i64.lt_u */
    wb_putc(&tb, 0x04); wb_putc(&tb, W_I32); /* if (result i32) */
    wb_putc(&tb, 0x20); wb_u32(&tb, 0);
    wb_putc(&tb, 0x25); wb_u32(&tb, 0); /* table.get 0 */
    wb_putc(&tb, 0xd1); /* ref.is_null */
    wb_putc(&tb, 0x45); /* i32.eqz */
    wb_putc(&tb, 0x05); /* else */
    wb_putc(&tb, W_I32_CONST); wb_i32(&tb, 0);
    wb_putc(&tb, W_END);
    wb_putc(&tb, 0x04); wb_putc(&tb, W_I64); /* if (result i64) */
    for (int j = 0; j < GUEST_ARGS; j++) {
      wb_putc(&tb, 0x20); wb_u32(&tb, (uint32_t)(2 + j));
    }
    wb_putc(&tb, 0x20); wb_u32(&tb, 0); /* target */
    wb_putc(&tb, 0x11); wb_u32(&tb, 1); wb_u32(&tb, 0); /* call_indirect type 1 */
    wb_putc(&tb, 0x05); /* else */
    for (int j = 0; j < GUEST_ARGS + 2; j++) {
      wb_putc(&tb, 0x20); wb_u32(&tb, (uint32_t)j);
    }
    wb_putc(&tb, 0x10); wb_u32(&tb, 4); /* call __aiwn_jit_call */
    wb_putc(&tb, W_END);
    wb_putc(&tb, 0x05); /* else */
    for (int j = 0; j < GUEST_ARGS + 2; j++) {
      wb_putc(&tb, 0x20); wb_u32(&tb, (uint32_t)j);
    }
    wb_putc(&tb, 0x10); wb_u32(&tb, 0); /* call __aiwn_ffi */
    wb_putc(&tb, W_END);
    wb_putc(&tb, W_END);
    wb_u32(&code, (uint32_t)tb.len);
    wb_write(&code, tb.data, tb.len);
    if (tb.failed) code.failed = 1;
    free(tb.data);
  }
  for (size_t i = 0; i < nfuncs; i++) {
    wb_u32(&code, (uint32_t)funcs[i].body_len);
    wb_write(&code, funcs[i].body, funcs[i].body_len);
  }
  {
    WBuf init_body = {0};
    wb_u32(&init_body, 0); /* 0 local decls */
    if (data_len > 0) {
      wb_putc(&init_body, W_I64_CONST);
      wb_i64(&init_body, (int64_t)data_base);
      wb_putc(&init_body, W_I32_CONST);
      wb_i32(&init_body, 0);
      wb_putc(&init_body, W_I32_CONST);
      wb_i32(&init_body, (int32_t)data_len);
      wb_putc(&init_body, W_MISC_PREFIX);
      wb_u32(&init_body, 8); /* memory.init */
      wb_u32(&init_body, 0); /* data segment 0 */
      wb_u32(&init_body, 0); /* memory 0 */
      wb_putc(&init_body, W_MISC_PREFIX);
      wb_u32(&init_body, 9); /* data.drop */
      wb_u32(&init_body, 0); /* data segment 0 */
    }
    wb_putc(&init_body, W_END);
    wb_u32(&code, (uint32_t)init_body.len);
    wb_write(&code, init_body.data, init_body.len);
    if (init_body.failed)
      code.failed = 1;
    free(init_body.data);
  }

  /* Section 0: Custom "name" section */
  wb_str(&name_sec, "name");
  wb_str(&mod_sub, "AIWNIOS-HCRT");
  wb_putc(&name_sec, 0);
  wb_u32(&name_sec, (uint32_t)mod_sub.len);
  wb_write(&name_sec, mod_sub.data, mod_sub.len);
  static const char *const tramp_names[CALL_TRAMPOLINES] = {
      "__aiwn_call0", "__aiwn_call1", "__aiwn_call2",
      "__aiwn_call3", "__aiwn_call4", "__aiwn_calln"};
  wb_u32(&fn_sub, (uint32_t)(CALL_TRAMPOLINES + nfuncs + 1));
  for (int i = 0; i < CALL_TRAMPOLINES; i++) {
    wb_u32(&fn_sub, (uint32_t)(5 + i));
    wb_str(&fn_sub, tramp_names[i]);
  }
  for (size_t i = 0; i < nfuncs; i++) {
    wb_u32(&fn_sub, (uint32_t)(FIRST_GUEST_FUNC + i));
    wb_str(&fn_sub, funcs[i].name ? funcs[i].name : "");
  }
  wb_u32(&fn_sub, (uint32_t)(FIRST_GUEST_FUNC + nfuncs));
  wb_str(&fn_sub, "__aiwn_init_data");
  wb_putc(&name_sec, 1);
  wb_u32(&name_sec, (uint32_t)fn_sub.len);
  wb_write(&name_sec, fn_sub.data, fn_sub.len);

  /* Optional custom "metadata.code.branch_hint" section (must appear before Code). */
  size_t bh_funcs = 0;
  for (size_t i = 0; i < nfuncs; i++)
    if (funcs[i].hints && funcs[i].nhints > 0)
      bh_funcs++;
  if (bh_funcs > 0) {
    wb_str(&bhint, "metadata.code.branch_hint");
    wb_u32(&bhint, (uint32_t)bh_funcs);
    for (size_t i = 0; i < nfuncs; i++) {
      if (!funcs[i].hints || funcs[i].nhints == 0)
        continue;
      wb_u32(&bhint, (uint32_t)(FIRST_GUEST_FUNC + i));
      wb_u32(&bhint, (uint32_t)funcs[i].nhints);
      for (size_t j = 0; j < funcs[i].nhints; j++) {
        wb_u32(&bhint, funcs[i].hints[j].offset);
        wb_u32(&bhint, 1); /* reserved payload length = 1 */
        wb_putc(&bhint, funcs[i].hints[j].taken ? 1 : 0);
      }
    }
  }

  /* Final assembly */
  wb_write(&out, "\0asm\1\0\0\0", 8);
  wb_section(&out, 1, &type);
  wb_section(&out, 2, &imp);
  wb_section(&out, 3, &fns);
  wb_section(&out, 13, &tag);
  wb_section(&out, 6, &glob);
  wb_section(&out, 7, &expb);
  wb_section(&out, 9, &elem);
  if (datacnt.len > 0)
    wb_section(&out, 12, &datacnt);
  if (bhint.len > 0)
    wb_section(&out, 0, &bhint);
  wb_section(&out, 10, &code);
  wb_section(&out, 11, &data_sec);
  wb_section(&out, 0, &name_sec);

  int failed = out.failed || type.failed || imp.failed || fns.failed ||
               tag.failed || glob.failed || expb.failed || elem.failed ||
               datacnt.failed || bhint.failed || code.failed || data_sec.failed ||
               name_sec.failed || mod_sub.failed || fn_sub.failed;
  free(type.data);
  free(imp.data);
  free(fns.data);
  free(tag.data);
  free(glob.data);
  free(expb.data);
  free(elem.data);
  free(datacnt.data);
  free(bhint.data);
  free(code.data);
  free(data_sec.data);
  free(name_sec.data);
  free(mod_sub.data);
  free(fn_sub.data);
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
  bu->entries[i].name = copy;
  bu->entries[i].body = body;
  bu->entries[i].len = len;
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
      funcs[i].body = bu->entries[i].body;
      funcs[i].body_len = bu->entries[i].len;
      funcs[i].name = name;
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
