/* HCRT2.BIN LLVM IR capture during -db bootstrap.
 *
 * Activated on native Clang/LLVM targets (x86_64, aarch64, riscv64, s390x;
 * Linux, BSD, Windows/MinGW64) when AIWN_HCRT_LLVM_LTO_DIR=<dir> is set.
 * Accumulates the complete LLVM IR module, external-callee trampolines, and
 * symbol list in memory, then writes them via AiwnHostWriteFile() (io_uring /
 * NT native I/O) with zero stdio FILE* / fopen usage. The build system
 * (CMake / Bazel / scripts/build-native.sh) runs clang -flto=full + ld.lld. */
#if (AIWN_ARCH_X86_64 || AIWN_ARCH_AARCH64 || AIWN_ARCH_RISCV64 || AIWN_ARCH_S390X) && \
    !defined(__APPLE__) && !AIWN_ARCH_WASM && !defined(AIWN_WASM_HCRT)
#include "air/llvm_emit.h"
#include "../aiwn_fs.h"
#include <stdarg.h>

#if defined(__FreeBSD__)
#  define AIWN_HCRT_LLVM_OS "unknown-freebsd"
#elif defined(__OpenBSD__)
#  define AIWN_HCRT_LLVM_OS "unknown-openbsd"
#elif defined(__NetBSD__)
#  define AIWN_HCRT_LLVM_OS "unknown-netbsd"
#else
/* On Windows (_WIN32), target an ELF triple with `win64cc` calling convention
 * so ld.lld -T cmake/hcrt_bin.ld --oformat=binary emits HCRT2.BIN directly. */
#  define AIWN_HCRT_LLVM_OS "unknown-linux-gnu"
#endif

#if AIWN_ARCH_X86_64
#  define AIWN_HCRT_LLVM_TRIPLE "x86_64-" AIWN_HCRT_LLVM_OS
#elif AIWN_ARCH_AARCH64
#  define AIWN_HCRT_LLVM_TRIPLE "aarch64-" AIWN_HCRT_LLVM_OS
#elif AIWN_ARCH_RISCV64
#  define AIWN_HCRT_LLVM_TRIPLE "riscv64-" AIWN_HCRT_LLVM_OS
#elif AIWN_ARCH_S390X
#  define AIWN_HCRT_LLVM_TRIPLE "s390x-" AIWN_HCRT_LLVM_OS
#endif

typedef struct {
  char *data;
  size_t len, cap;
  int oom;
} HcrtStrBuf;

static void hcrt_sb_append(HcrtStrBuf *b, const char *s, size_t n) {
  if (b->oom || !n) return;
  if (b->len + n + 1 > b->cap) {
    size_t nc = b->cap ? b->cap * 2 : 65536;
    while (nc < b->len + n + 1) nc *= 2;
    char *p = (char *)realloc(b->data, nc);
    if (!p) { b->oom = 1; return; }
    b->data = p;
    b->cap = nc;
  }
  memcpy(b->data + b->len, s, n);
  b->len += n;
  b->data[b->len] = '\0';
}

static void hcrt_sb_puts(HcrtStrBuf *b, const char *s) {
  hcrt_sb_append(b, s, strlen(s));
}

static void hcrt_sb_printf(HcrtStrBuf *b, const char *fmt, ...) {
  if (b->oom) return;
  va_list ap, ap2;
  va_start(ap, fmt);
  va_copy(ap2, ap);
  int need = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (need < 0) { va_end(ap2); b->oom = 1; return; }
  if (b->len + (size_t)need + 1 > b->cap) {
    size_t nc = b->cap ? b->cap * 2 : 65536;
    while (nc < b->len + (size_t)need + 1) nc *= 2;
    char *p = (char *)realloc(b->data, nc);
    if (!p) { va_end(ap2); b->oom = 1; return; }
    b->data = p;
    b->cap = nc;
  }
  vsnprintf(b->data + b->len, (size_t)need + 1, fmt, ap2);
  b->len += (size_t)need;
  va_end(ap2);
}

typedef struct {
  char *name;
  unsigned nargs;
  int ret_f64;
  uint64_t f64_mask;
} HcrtLlvmCallSig;

typedef struct {
  const char *reason;
  unsigned count;
} HcrtDeclineCount;

typedef struct {
  char *sym;      /* LLVM slot symbol suffix (e.g. "foo" or "foo__off_10") */
  char *name;     /* Target HolyC symbol name */
  int64_t addend; /* Signed byte addend (encoded in IET_IMM_I64 offset) */
} HcrtLlvmSlot;

typedef struct {
  char dir[384];
  int active;
  int trace;
  HcrtStrBuf ll;
  unsigned fn_seq;
  unsigned captured;
  unsigned declined;
  unsigned total;
  HcrtDeclineCount declines[64];
  unsigned n_declines;
  char **seen_fns;
  size_t n_seen, cap_seen;
  HcrtLlvmSlot *slots;
  size_t n_slots, cap_slots;
  HcrtLlvmCallSig *calls;
  size_t n_calls, cap_calls;
} HcrtLlvmState;

static HcrtLlvmState hcrt_llvm_state;
static int hcrt_llvm_inited;
/* The capture state is process-global; AOT compiles may run on any core. */
static atomic_flag hcrt_llvm_lock = ATOMIC_FLAG_INIT;
static void hcrt_llvm_acquire(void) {
  while (atomic_flag_test_and_set_explicit(&hcrt_llvm_lock, memory_order_acquire))
    PAUSE;
}
static void hcrt_llvm_release(void) {
  atomic_flag_clear_explicit(&hcrt_llvm_lock, memory_order_release);
}

/* Names longer than this would be truncated by the fixed llvm_name buffer. */
#define HCRT_LLVM_MAX_NAME 160
static int hcrt_llvm_valid_name(const char *s) {
  if (!s || !*s || strlen(s) > HCRT_LLVM_MAX_NAME) return 0;
  for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
    if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
          (*p >= '0' && *p <= '9') || *p == '_'))
      return 0;
  }
  return 1;
}

static int hcrt_llvm_has_str(char **arr, size_t n, const char *s) {
  for (size_t i = 0; i < n; ++i)
    if (!strcmp(arr[i], s)) return 1;
  return 0;
}

static void hcrt_llvm_push_str(char ***arr, size_t *n, size_t *cap, const char *s) {
  if (hcrt_llvm_has_str(*arr, *n, s)) return;
  if (*n == *cap) {
    size_t nc = *cap ? *cap * 2 : 256;
    char **p = (char **)realloc(*arr, nc * sizeof *p);
    if (!p) return;
    *arr = p;
    *cap = nc;
  }
  (*arr)[(*n)++] = strdup(s);
}

static int hcrt_llvm_valid_sym(const char *s) {
  if (!s || !*s) return 0;
  for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
    if (*p < 0x21 || *p > 0x7e) return 0;
  }
  return 1;
}

/* Mangled slot symbols must be unique per (name, addend). When escaping
 * would overflow `out`, the tail is replaced by a hash of the full key, so
 * two long names sharing a prefix can never collide by truncation. */
static void hcrt_llvm_format_slot_sym(char *out, size_t cap,
                                      const char *name, int64_t addend) {
  enum { HASH_SUFFIX = 20 }; /* "__h" + 16 hex + NUL */
  uint64_t h = 1469598103934665603ull;
  for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
    h = (h ^ *p) * 1099511628211ull;
  h = (h ^ (uint64_t)addend) * 1099511628211ull;
  size_t pos = 0;
  int truncated = 0;
  for (const unsigned char *p = (const unsigned char *)name; *p && pos + 6 < cap; ++p) {
    if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
        (*p >= '0' && *p <= '9') || *p == '_') {
      out[pos++] = (char)*p;
    } else {
      pos += (size_t)snprintf(out + pos, cap - pos, "_x%02x_", (unsigned)*p);
    }
    if (p[1] && pos + 6 >= cap) truncated = 1;
  }
  out[pos] = '\0';
  if (addend > 0 && pos + 24 < cap) {
    snprintf(out + pos, cap - pos, "__off_p%llx", (unsigned long long)addend);
  } else if (addend < 0 && pos + 24 < cap) {
    snprintf(out + pos, cap - pos, "__off_m%llx",
             (unsigned long long)(-(uint64_t)addend));
  } else if (addend) {
    truncated = 1;
  }
  if (truncated && cap > HASH_SUFFIX) {
    pos = strlen(out);
    if (pos > cap - HASH_SUFFIX) pos = cap - HASH_SUFFIX;
    snprintf(out + pos, cap - pos, "__h%016llx", (unsigned long long)h);
  }
}

static void hcrt_llvm_push_slot(const char *name, int64_t addend) {
  char sym[224];
  hcrt_llvm_format_slot_sym(sym, sizeof sym, name, addend);
  for (size_t i = 0; i < hcrt_llvm_state.n_slots; ++i)
    if (!strcmp(hcrt_llvm_state.slots[i].sym, sym)) return;
  if (hcrt_llvm_state.n_slots == hcrt_llvm_state.cap_slots) {
    size_t nc = hcrt_llvm_state.cap_slots ? hcrt_llvm_state.cap_slots * 2 : 256;
    HcrtLlvmSlot *p =
        (HcrtLlvmSlot *)realloc(hcrt_llvm_state.slots, nc * sizeof *p);
    if (!p) return;
    hcrt_llvm_state.slots = p;
    hcrt_llvm_state.cap_slots = nc;
  }
  HcrtLlvmSlot *e = &hcrt_llvm_state.slots[hcrt_llvm_state.n_slots++];
  e->sym = strdup(sym);
  e->name = strdup(name);
  e->addend = addend;
}

static void hcrt_llvm_push_call(const char *name, unsigned nargs, int ret_f64,
                                uint64_t f64_mask) {
  for (size_t i = 0; i < hcrt_llvm_state.n_calls; ++i)
    if (!strcmp(hcrt_llvm_state.calls[i].name, name)) return;
  if (hcrt_llvm_state.n_calls == hcrt_llvm_state.cap_calls) {
    size_t nc = hcrt_llvm_state.cap_calls ? hcrt_llvm_state.cap_calls * 2 : 256;
    HcrtLlvmCallSig *p =
        (HcrtLlvmCallSig *)realloc(hcrt_llvm_state.calls, nc * sizeof *p);
    if (!p) return;
    hcrt_llvm_state.calls = p;
    hcrt_llvm_state.cap_calls = nc;
  }
  HcrtLlvmCallSig *e = &hcrt_llvm_state.calls[hcrt_llvm_state.n_calls++];
  e->name = strdup(name);
  e->nargs = nargs;
  e->ret_f64 = ret_f64;
  e->f64_mask = f64_mask;
}

static void hcrt_llvm_note_decline(const char *why) {
  if (!hcrt_llvm_state.trace || !why) return;
  for (unsigned i = 0; i < hcrt_llvm_state.n_declines; ++i) {
    if (!strcmp(hcrt_llvm_state.declines[i].reason, why)) {
      hcrt_llvm_state.declines[i].count++;
      return;
    }
  }
  if (hcrt_llvm_state.n_declines < 64) {
    hcrt_llvm_state.declines[hcrt_llvm_state.n_declines].reason = why;
    hcrt_llvm_state.declines[hcrt_llvm_state.n_declines].count = 1;
    hcrt_llvm_state.n_declines++;
  }
}

static int hcrt_llvm_ensure_init(void) {
  if (hcrt_llvm_inited) return hcrt_llvm_state.active && !hcrt_llvm_state.ll.oom;
  hcrt_llvm_inited = 1;
  const char *dir = getenv("AIWN_HCRT_LLVM_LTO_DIR");
  if (!dir || !*dir) return 0;
  snprintf(hcrt_llvm_state.dir, sizeof hcrt_llvm_state.dir, "%s", dir);
  const char *tr = getenv("AIWN_HCRT_LLVM_LTO_TRACE");
  hcrt_llvm_state.trace = (tr && *tr && strcmp(tr, "0") != 0);
  hcrt_llvm_state.active = 1;
  hcrt_sb_puts(&hcrt_llvm_state.ll,
               "source_filename = \"HCRT2.HC\"\n"
               "target triple = \"" AIWN_HCRT_LLVM_TRIPLE "\"\n\n");
  hcrt_sb_puts(&hcrt_llvm_state.ll, air_llvm_intrinsics_str());
  return !hcrt_llvm_state.ll.oom;
}

typedef struct {
  const AirLower *al;
  unsigned fn_id;
  uint8_t blob_used[2048];
  struct {
    const char *name;
    int64_t addend;
  } slots[2048];
  unsigned nslots;
  struct {
    const char *name;
    unsigned nargs;
    int ret_f64;
    uint64_t f64_mask;
  } calls[2048];
  unsigned ncalls;
} HcrtLlvmFnCtx;

static AirLlvmSymKind hcrt_llvm_resolve_data(void *vctx, int data_idx, int is_short,
                                             char *name_out, size_t cap) {
  HcrtLlvmFnCtx *c = (HcrtLlvmFnCtx *)vctx;
  const AirLower *al = c->al;
  if (data_idx < 0 || data_idx >= al->ndata) return AIR_LLVM_SYM_NONE;
  const DataItem *d = &al->data[data_idx];
  if (d->kind == DK_BYTES && !is_short && d->bytes && d->len > 0 && data_idx < 2048) {
    c->blob_used[data_idx] = 1;
    snprintf(name_out, cap, "__hcrt_blob_%u_%d", c->fn_id, data_idx);
    return AIR_LLVM_SYM_BLOB;
  }
  if (d->kind == DK_AOT_SYM && d->sym_name && hcrt_llvm_valid_sym(d->sym_name)) {
    if (c->nslots < 2048) {
      c->slots[c->nslots].name = d->sym_name;
      c->slots[c->nslots].addend = 0;
      c->nslots++;
    }
    char sym[224];
    hcrt_llvm_format_slot_sym(sym, sizeof sym, d->sym_name, 0);
    snprintf(name_out, cap, "__hcrt_slot_%s", sym);
    return is_short ? AIR_LLVM_SYM_SLOT : AIR_LLVM_SYM_DIRECT;
  }
  if ((d->kind == DK_RELOC || d->kind == DK_SHORT) && d->misc) {
    int64_t addend = CL_RelocAddend(d->misc);
    if (addend < INT32_MIN || addend > INT32_MAX) return AIR_LLVM_SYM_NONE;
    const char *name = CL_RelocName(d->misc);
    if (!hcrt_llvm_valid_sym(name)) return AIR_LLVM_SYM_NONE;
    if (c->nslots < 2048) {
      c->slots[c->nslots].name = name;
      c->slots[c->nslots].addend = addend;
      c->nslots++;
    }
    char sym[224];
    hcrt_llvm_format_slot_sym(sym, sizeof sym, name, addend);
    snprintf(name_out, cap, "__hcrt_slot_%s", sym);
    /* AIR_DATA_ADDR (is_short==0) yields the address of the 8-byte reloc slot;
     * AIR_SHORT_ADDR (is_short==1) yields the target symbol address directly. */
    return is_short ? AIR_LLVM_SYM_SLOT : AIR_LLVM_SYM_DIRECT;
  }
  if (hcrt_llvm_state.trace) {
    fprintf(stderr, "  resolve_data fail: idx=%d kind=%d is_short=%d bytes=%p len=%zu misc=%p name=%s addend=%lld\n",
            data_idx, (int)d->kind, is_short, (const void *)d->bytes, d->len,
            (const void *)d->misc,
            d->misc ? (CL_RelocName(d->misc) ? CL_RelocName(d->misc) : "<null>") : "<none>",
            d->misc ? (long long)CL_RelocAddend(d->misc) : 0LL);
  }
  return AIR_LLVM_SYM_NONE;
}

static AirLlvmSymKind hcrt_llvm_resolve_call(void *vctx, const AirCall *call,
                                             char *name_out, size_t cap) {
  HcrtLlvmFnCtx *c = (HcrtLlvmFnCtx *)vctx;
  const AirLower *al = c->al;
  int idx = call->short_data_idx;
  if (idx < 0 || idx >= al->ndata) return AIR_LLVM_SYM_NONE;
  const DataItem *d = &al->data[idx];
  if ((d->kind != DK_SHORT && d->kind != DK_RELOC) || !d->misc)
    return AIR_LLVM_SYM_NONE;
  if (CL_RelocAddend(d->misc) != 0) return AIR_LLVM_SYM_NONE;
  const char *name = CL_RelocName(d->misc);
  if (!hcrt_llvm_valid_name(name)) return AIR_LLVM_SYM_NONE;
  uint64_t f64_mask = 0;
  for (unsigned j = 0; j < call->nargs && j < 64; ++j)
    if (al->f.call_args[call->arg_start + j].is_f64)
      f64_mask |= UINT64_C(1) << j;
  if (c->ncalls < 2048) {
    c->calls[c->ncalls].name = name;
    c->calls[c->ncalls].nargs = call->nargs;
    c->calls[c->ncalls].ret_f64 = call->ret_f64;
    c->calls[c->ncalls].f64_mask = f64_mask;
    c->ncalls++;
  }
  snprintf(name_out, cap, "__hcrt_fn_%s", name);
  return AIR_LLVM_SYM_DIRECT;
}

static void hcrt_llvm_emit_blob(HcrtStrBuf *out, unsigned fn_id, int idx,
                                const uint8_t *bytes, size_t len, size_t align) {
  hcrt_sb_printf(out, "@__hcrt_blob_%u_%d = private unnamed_addr constant [%zu x i8] c\"",
                 fn_id, idx, len);
  for (size_t i = 0; i < len; ++i)
    hcrt_sb_printf(out, "\\%02X", (unsigned)bytes[i]);
  hcrt_sb_printf(out, "\", align %zu\n", align ? align : 1);
}

static void hcrt_llvm_capture_aot_locked(const AirLower *al, CCmpCtrl *cc);
static void hcrt_llvm_capture_aot(const AirLower *al, CCmpCtrl *cc) {
  hcrt_llvm_acquire();
  hcrt_llvm_capture_aot_locked(al, cc);
  hcrt_llvm_release();
}

static void hcrt_llvm_capture_aot_locked(const AirLower *al, CCmpCtrl *cc) {
  if (!hcrt_llvm_ensure_init()) return;
  const char *fname = CL_AotFunName(cc);
  if (!fname || !*fname || !hcrt_llvm_valid_name(fname)) return;
  hcrt_llvm_state.total++;
  if (hcrt_llvm_has_str(hcrt_llvm_state.seen_fns, hcrt_llvm_state.n_seen, fname))
    return;

  HcrtLlvmFnCtx ctx;
  memset(&ctx, 0, sizeof ctx);
  ctx.al = al;
  ctx.fn_id = hcrt_llvm_state.fn_seq++;

  char llvm_name[192];
  snprintf(llvm_name, sizeof llvm_name, "__hcrt_fn_%s", fname);
  AirLlvmOptions opts = {
      .fn_name = llvm_name,
      .is_internal = 0,
      .no_red_zone = AIWN_ARCH_X86_64 ? 1 : 0,
#if AIWN_CAP_TLS_FS_SEGMENT
      .tls_fs_segment = 1,
#else
      .tls_fs_segment = 0,
#endif
#if defined(_WIN32) && AIWN_ARCH_X86_64
      .win64_cc = 1,
#else
      .win64_cc = 0,
#endif
#if AIWN_ARCH_AARCH64
      .tls_aarch64_x28 = 1,
#else
      .tls_aarch64_x28 = 0,
#endif
  };
  AirLlvmCallbacks cb = {
      .ctx = &ctx,
      .resolve_data = hcrt_llvm_resolve_data,
      .resolve_call = hcrt_llvm_resolve_call,
  };

  char *fn_ir = NULL;
  size_t fn_ir_len = 0;
  const char *why = air_emit_llvm_fn_str(&fn_ir, &fn_ir_len, &al->f, &opts, &cb);
  if (why || !fn_ir) {
    hcrt_llvm_state.declined++;
    hcrt_llvm_note_decline(why ? why : "oom");
    if (hcrt_llvm_state.trace)
      fprintf(stderr, "  decline fn=%s reason=%s\n", fname, why ? why : "oom");
    free(fn_ir);
    return;
  }

  for (int i = 0; i < al->ndata && i < 2048; ++i) {
    if (ctx.blob_used[i])
      hcrt_llvm_emit_blob(&hcrt_llvm_state.ll, ctx.fn_id, i,
                          al->data[i].bytes, al->data[i].len, al->data[i].align);
  }
  hcrt_sb_append(&hcrt_llvm_state.ll, fn_ir, fn_ir_len);
  free(fn_ir);

  hcrt_llvm_push_str(&hcrt_llvm_state.seen_fns, &hcrt_llvm_state.n_seen,
                     &hcrt_llvm_state.cap_seen, fname);
  for (unsigned i = 0; i < ctx.nslots; ++i)
    hcrt_llvm_push_slot(ctx.slots[i].name, ctx.slots[i].addend);
  for (unsigned i = 0; i < ctx.ncalls; ++i)
    hcrt_llvm_push_call(ctx.calls[i].name, ctx.calls[i].nargs,
                        ctx.calls[i].ret_f64, ctx.calls[i].f64_mask);
  hcrt_llvm_state.captured++;
}

static void hcrt_llvm_finish_locked(void);
void AiwnHcrtLlvmLtoFinish(void) {
  hcrt_llvm_acquire();
  hcrt_llvm_finish_locked();
  hcrt_llvm_release();
}

static void hcrt_llvm_finish_locked(void) {
  if (!hcrt_llvm_inited || !hcrt_llvm_state.active) return;
  hcrt_llvm_state.active = 0;

  HcrtStrBuf syms = {0};

  /* External/host callees not defined in HCRT2.BIN become `internal alwaysinline`
   * direct-slot tail-call wrappers so LLVM emits `call *__hcrt_slot_<name>(%rip)`
   * (or tail-jump) directly at every call site with zero trampoline hops and
   * zero per-arch trampoline assembly. */
  for (size_t i = 0; i < hcrt_llvm_state.n_calls; ++i) {
    const HcrtLlvmCallSig *cs = &hcrt_llvm_state.calls[i];
    if (hcrt_llvm_has_str(hcrt_llvm_state.seen_fns, hcrt_llvm_state.n_seen, cs->name))
      continue;
    hcrt_llvm_push_slot(cs->name, 0);
    char sym[224];
    hcrt_llvm_format_slot_sym(sym, sizeof sym, cs->name, 0);
    const char *rt = cs->ret_f64 ? "double" : "i64";
#if defined(_WIN32) && AIWN_ARCH_X86_64
    const char *cc_str = "win64cc ";
#else
    const char *cc_str = "";
#endif
    hcrt_sb_printf(&hcrt_llvm_state.ll, "define internal %s%s @__hcrt_fn_%s(",
                   cc_str, rt, cs->name);
    for (unsigned j = 0; j < cs->nargs; ++j)
      hcrt_sb_printf(&hcrt_llvm_state.ll, "%s%s %%a%u", j ? ", " : "",
                     (cs->f64_mask & (UINT64_C(1) << j)) ? "double" : "i64", j);
    hcrt_sb_printf(&hcrt_llvm_state.ll,
                   ") alwaysinline {\n"
                   "  %%fn = load ptr, ptr @__hcrt_slot_%s, align 8\n"
                   "  %%r = tail call %s%s %%fn(",
                   sym, cc_str, rt);
    for (unsigned j = 0; j < cs->nargs; ++j)
      hcrt_sb_printf(&hcrt_llvm_state.ll, "%s%s %%a%u", j ? ", " : "",
                     (cs->f64_mask & (UINT64_C(1) << j)) ? "double" : "i64", j);
    hcrt_sb_printf(&hcrt_llvm_state.ll, ")\n  ret %s %%r\n}\n", rt);
  }

  /* Forward compiler-generated freestanding libcalls (memmove/memcpy/memset)
   * directly to the host's vectorized MemCpy/MemSet via IET_IMM_I64 slots. */
  hcrt_llvm_push_slot("MemCpy", 0);
  hcrt_llvm_push_slot("MemSet", 0);
  {
#if AIWN_ARCH_AARCH64
    const char *extra_attr = " \"target-features\"=\"+reserve-x28\"";
#else
    const char *extra_attr = "";
#endif
    hcrt_sb_printf(&hcrt_llvm_state.ll,
                   "define dso_local ptr @memmove(ptr %%d, ptr %%s, i64 %%n)%s {\n"
                   "  %%fn = load ptr, ptr @__hcrt_slot_MemCpy, align 8\n"
                   "  %%r = tail call ptr %%fn(ptr %%d, ptr %%s, i64 %%n)\n"
                   "  ret ptr %%r\n"
                   "}\n"
                   "define dso_local ptr @memcpy(ptr %%d, ptr %%s, i64 %%n)%s {\n"
                   "  %%fn = load ptr, ptr @__hcrt_slot_MemCpy, align 8\n"
                   "  %%r = tail call ptr %%fn(ptr %%d, ptr %%s, i64 %%n)\n"
                   "  ret ptr %%r\n"
                   "}\n"
                   "define dso_local ptr @memset(ptr %%d, i32 %%c, i64 %%n)%s {\n"
                   "  %%fn = load ptr, ptr @__hcrt_slot_MemSet, align 8\n"
                   "  %%v = zext i32 %%c to i64\n"
                   "  %%r = tail call ptr %%fn(ptr %%d, i64 %%v, i64 %%n)\n"
                   "  ret ptr %%r\n"
                   "}\n"
                   "@llvm.compiler.used = appending global [3 x ptr] [ptr @memmove, ptr @memcpy, ptr @memset], section \"llvm.metadata\"\n",
                   extra_attr, extra_attr, extra_attr);
  }

  for (size_t i = 0; i < hcrt_llvm_state.n_slots; ++i)
    hcrt_sb_printf(&hcrt_llvm_state.ll,
                   "@__hcrt_slot_%s = dso_local global i64 0, align 8\n",
                   hcrt_llvm_state.slots[i].sym);

  size_t n_used = hcrt_llvm_state.n_seen + hcrt_llvm_state.n_slots;
  if (n_used > 0) {
    hcrt_sb_printf(&hcrt_llvm_state.ll, "@llvm.used = appending global [%zu x ptr] [\n", n_used);
    size_t idx = 0;
    for (size_t i = 0; i < hcrt_llvm_state.n_seen; ++i)
      hcrt_sb_printf(&hcrt_llvm_state.ll, "  ptr @__hcrt_fn_%s%s\n",
                     hcrt_llvm_state.seen_fns[i], (++idx < n_used) ? "," : "");
    for (size_t i = 0; i < hcrt_llvm_state.n_slots; ++i)
      hcrt_sb_printf(&hcrt_llvm_state.ll, "  ptr @__hcrt_slot_%s%s\n",
                     hcrt_llvm_state.slots[i].sym, (++idx < n_used) ? "," : "");
    hcrt_sb_puts(&hcrt_llvm_state.ll, "], section \"llvm.metadata\"\n");
  }
  /* Declare PIC Level = 2 explicitly so any downstream LTO plugin (including
   * mold -Wl,-r / LLVMgold) preserves RIP-relative PIC codegen instead of
   * falling back to static 32-bit jump-table relocations. */
  hcrt_sb_puts(&hcrt_llvm_state.ll,
               "!llvm.module.flags = !{!0}\n"
               "!0 = !{i32 8, !\"PIC Level\", i32 2}\n");

  hcrt_sb_printf(&syms, "meta\t%u\t%u\n",
                 hcrt_llvm_state.captured, hcrt_llvm_state.declined);
  for (size_t i = 0; i < hcrt_llvm_state.n_seen; ++i)
    hcrt_sb_printf(&syms, "fn\t%s\n", hcrt_llvm_state.seen_fns[i]);
  for (size_t i = 0; i < hcrt_llvm_state.n_slots; ++i)
    hcrt_sb_printf(&syms, "slot\t%s\t%s\t%lld\n",
                   hcrt_llvm_state.slots[i].sym,
                   hcrt_llvm_state.slots[i].name,
                   (long long)hcrt_llvm_state.slots[i].addend);

  char ll_path[512], syms_path[512];
  snprintf(ll_path, sizeof ll_path, "%s/hcrt_lto.ll", hcrt_llvm_state.dir);
  snprintf(syms_path, sizeof syms_path, "%s/hcrt_lto_syms.txt", hcrt_llvm_state.dir);

  if (hcrt_llvm_state.ll.oom || syms.oom) {
    fprintf(stderr, "HCRT-LLVM-LTO: out of memory; nothing written to %s\n",
            hcrt_llvm_state.dir);
  } else if (!AiwnHostWriteFile(ll_path, hcrt_llvm_state.ll.data,
                                hcrt_llvm_state.ll.len) ||
             !AiwnHostWriteFile(syms_path, syms.data, syms.len)) {
    /* The link step must not pick up a stale/partial pair. */
    fprintf(stderr, "HCRT-LLVM-LTO: failed to write %s or %s\n", ll_path,
            syms_path);
    remove(ll_path);
    remove(syms_path);
  }
  free(hcrt_llvm_state.ll.data);
  free(syms.data);

  fprintf(stderr, "HCRT-LLVM-LTO: emitted %u/%u unique AOT fns (declined %u, %zu slots) into %s\n",
          hcrt_llvm_state.captured,
          hcrt_llvm_state.captured + hcrt_llvm_state.declined,
          hcrt_llvm_state.declined, hcrt_llvm_state.n_slots, hcrt_llvm_state.dir);
  if (hcrt_llvm_state.trace) {
    for (unsigned i = 0; i < hcrt_llvm_state.n_declines; ++i)
      fprintf(stderr, "  declined[%u]: %s\n",
              hcrt_llvm_state.declines[i].count,
              hcrt_llvm_state.declines[i].reason);
  }

  for (size_t i = 0; i < hcrt_llvm_state.n_seen; ++i)
    free(hcrt_llvm_state.seen_fns[i]);
  free(hcrt_llvm_state.seen_fns);
  for (size_t i = 0; i < hcrt_llvm_state.n_slots; ++i) {
    free(hcrt_llvm_state.slots[i].sym);
    free(hcrt_llvm_state.slots[i].name);
  }
  free(hcrt_llvm_state.slots);
  for (size_t i = 0; i < hcrt_llvm_state.n_calls; ++i)
    free(hcrt_llvm_state.calls[i].name);
  free(hcrt_llvm_state.calls);
  memset(&hcrt_llvm_state, 0, sizeof hcrt_llvm_state);
}
/* Experiment selectors for the Clang .ll HCRT route. They only change which
 * AIR work feeds the captured module; the native path keeps its own copy. */
static inline int hcrt_llvm_route_requested(void) {
  return aiwn_env_snapshot().hcrt_llvm_route;
}
static inline int hcrt_llvm_early_capture(void) {
  return aiwn_env_snapshot().hcrt_llvm_early_capture;
}
static inline int hcrt_llvm_lean(void) {
  return aiwn_env_snapshot().hcrt_llvm_lean;
}
#else
static inline void hcrt_llvm_capture_aot(const AirLower *al, CCmpCtrl *cc) {
  (void)al;
  (void)cc;
}
static inline int hcrt_llvm_route_requested(void) { return 0; }
static inline int hcrt_llvm_early_capture(void) { return 0; }
static inline int hcrt_llvm_lean(void) { return 0; }
void AiwnHcrtLlvmLtoFinish(void) {}
#endif
