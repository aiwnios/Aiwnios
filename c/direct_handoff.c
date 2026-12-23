// Stage 3 direct IR handoff.  No conversion, no builder calls: HolyC's
// CIRArray and CCodeMisc graph already use the C contract (Stage 1+2+3).
#include "hc_ir_mirror.h"
#include "cir.h"
#include "aiwn_lexparser.h"
#include "aiwn_arch.h"
#include "aiwn_sort.h"
#include "backend/aot_inline_bridge.h"
#include "backend/jvm_bridge.h"
#include "air/abi_profile.h"
#include "air/block_inline.h"
#include <stdio.h>
#include <stdatomic.h>

static _Thread_local AiwnJvmScopeFn jvm_scope;
static _Thread_local AiwnJvmGlobalFn jvm_global;
void AiwnJvmRegisterBridge(AiwnJvmScopeFn scope, AiwnJvmGlobalFn global) {
  jvm_scope = scope;
  jvm_global = global;
}

int64_t AiwnJvmModuleScope(int64_t *args) {
  return jvm_scope ? jvm_scope((void *)(uintptr_t)args[0], args[1]) : 0;
}

int64_t AiwnJvmModuleGlobal(int64_t *args) {
  if (jvm_global)
    jvm_global((void *)(uintptr_t)args[0], (void *)(uintptr_t)args[1],
               args[2], (uint64_t)args[3]);
  return 0;
}

/* The initial -b compile and its AOT pass run on this thread. Normal
 * startup and later compilations do not install this callback. */
static _Thread_local int (*bootstrap_import)(const char *);
void AiwnSetBootstrapCompiler(int (*read_only_import)(const char *)) {
  bootstrap_import = read_only_import;
}

int AiwnIsBootstrapBuild(void) {
  return bootstrap_import != NULL;
}

int AiwnBootstrapReadOnlyImport(const char *name) {
  return bootstrap_import && bootstrap_import(name);
}

/* Each root AOT hash table owns one bounded leaf registry. Nothing is
 * keyed by a native code address, and nothing survives module teardown. */
enum { AIR_AOT_LEAVES = 256, AIR_AOT_NAME = 96, AIR_AOT_DEPTH = 4 };
typedef struct {
  HcCHashFun *symbol;
  uintptr_t rip;
  AirInlineLeaf leaf;
  char name[AIR_AOT_NAME];
  unsigned used, code_size;
  uint64_t code_fingerprint;
} AirAotLeaf;
typedef struct AirAotModule {
  struct AirAotModule *next;
  HcCHashTable *table;
  unsigned count;
  AirAotLeaf leaves[AIR_AOT_LEAVES];
} AirAotModule;
static _Thread_local AirAotModule *air_aot_modules;

/* Optional HCRT trailer, outside the existing loader's terminated patch
 * table. Only bootstrap code records templates, and only the boot HCRT
 * loader binds them. Never use a symbol name as the JIT lookup key.
 * In this opt-in mode loaded HCRT functions must not be hot-patched. */
typedef struct {
  uint64_t rip, fingerprint;
  unsigned code_size;
  AirInlineLeaf leaf;
} AirJitLeaf;
typedef struct {
  uint64_t magic, count, record_size;
} AirJitFooter;
#define AIR_JIT_FOOTER UINT64_C(0x31464c544a524941) /* AIRJTLF1 */
static _Thread_local AirJitLeaf jit_save[AIR_AOT_LEAVES];
static _Thread_local unsigned jit_save_n;
static AirJitLeaf jit_load[AIR_AOT_LEAVES];
static uintptr_t jit_base;
static size_t jit_size;
static atomic_uint jit_load_n;

#ifdef __e2k__
#include "e2kconfig.h"
#endif

int AiwnJitInlineEnabled(void) {
#if defined(__EMSCRIPTEN__) || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
  return 0;
#else
  /* Read once per process (getenv hoisting): Boot and the CLI set the
   * environment before the first compile, and the answer must not depend on
   * an old HCRT image. -1 = not read yet. */
  static int enabled = -1;
  int e = __atomic_load_n(&enabled, __ATOMIC_RELAXED);
  if (e < 0) {
    const char *opt = getenv("AIWN_BLOCK_JIT_INLINE");
#if defined(__e2k__) && AIWN_E2K_DEFAULT_JIT_INLINE
    if (!opt || !*opt) e = 1;
    else
#endif
    e = opt && !strcmp(opt, "1");
    __atomic_store_n(&enabled, e, __ATOMIC_RELAXED);
  }
  return e;
#endif
}

void AiwnJitInlineSaveHcrt(const char *drive) {
  if (!jit_save_n || !drive) return;
  char *path = malloc(strlen(drive) + sizeof "/HCRT2.BIN");
  if (!path) return;
  sprintf(path, "%s/HCRT2.BIN", drive);
  FILE *fp = fopen(path, "ab");
  free(path);
  if (!fp) return;
  const AirJitFooter footer = { AIR_JIT_FOOTER, jit_save_n, sizeof *jit_save };
  if (fwrite(jit_save, sizeof *jit_save, jit_save_n, fp) == jit_save_n)
    (void)fwrite(&footer, sizeof footer, 1, fp);
  fclose(fp);
}

static uint64_t air_jit_fingerprint(const void *code, unsigned n) {
  const unsigned char *p = code;
  uint64_t h = UINT64_C(14695981039346656037);
  for (unsigned i = 0; i < n; i++) h = (h ^ p[i]) * UINT64_C(1099511628211);
  return h;
}

#define AIR_JIT_LEAF_LESS(a, b) ((a).rip < (b).rip)
AIWN_DEFINE_SORT(air_jit_leaf_sort, AirJitLeaf, AIR_JIT_LEAF_LESS)

static int air_jit_leaf_cmp(const void *a, const void *b) {
  const AirJitLeaf *x = a, *y = b;
  return (x->rip > y->rip) - (x->rip < y->rip);
}

void AiwnJitInlineBindHcrt(const void *image, size_t size, const void *base,
                          size_t code_size) {
  if (!AiwnJitInlineEnabled() || size < sizeof(AirJitFooter)) return;
  const unsigned char *end = (const unsigned char *)image + size;
  AirJitFooter footer;
  memcpy(&footer, end - sizeof footer, sizeof footer);
  if (footer.magic != AIR_JIT_FOOTER || !footer.count || footer.count > AIR_AOT_LEAVES ||
      footer.record_size != sizeof *jit_load) return;
  size_t records = (size_t)footer.count * sizeof *jit_load;
  if (records > size - sizeof footer || code_size > size - sizeof footer - records)
    return;
  if (atomic_load_explicit(&jit_load_n, memory_order_relaxed)) return;
  memcpy(jit_load, end - sizeof footer - records, records);
  unsigned n = 0;
  for (unsigned i = 0; i < footer.count; i++) {
    const AirJitLeaf *e = &jit_load[i];
    if (e->rip >= code_size || !e->code_size || e->code_size > 512 ||
        e->code_size > code_size - (size_t)e->rip ||
        e->leaf.n > AIR_INLINE_VALUES || e->leaf.argc > AIR_INLINE_ARGS ||
        e->leaf.result >= e->leaf.n) continue;
    if (air_jit_fingerprint((const unsigned char *)base + e->rip, e->code_size) !=
        e->fingerprint) continue;
    jit_load[n++] = *e;
  }
  air_jit_leaf_sort(jit_load, n);
  for (unsigned i = 1; i < n; i++)
    if (jit_load[i-1].rip == jit_load[i].rip) return;
  jit_base = (uintptr_t)base;
  jit_size = code_size;
  atomic_store_explicit(&jit_load_n, n, memory_order_release);
}

unsigned AiwnJitInlineCount(void) {
  return atomic_load_explicit(&jit_load_n, memory_order_acquire);
}

int AiwnJitInlineApply(AirFunction *f, unsigned block, unsigned value,
                       uintptr_t addr, unsigned count) {
  if (!count || addr < jit_base || addr - jit_base >= jit_size) return 0;
  AirJitLeaf key = {.rip = addr - jit_base};
  const AirJitLeaf *e = bsearch(&key, jit_load, count, sizeof *jit_load, air_jit_leaf_cmp);
  return e && air_jit_fingerprint((const void *)addr, e->code_size) == e->fingerprint &&
         air_inline_splice_bounded(f, block, value, &e->leaf, AIWN_JIT_INLINE_CALLER_VALUES);
}

int AiwnAotInlineEnabled(void) {
  if (!AiwnIsBootstrapBuild()) return 0;
  /* No cached process-global mutation or repeated getenv per function. */
  static _Thread_local int enabled = -1;
  if (enabled < 0) {
    const char *opt = getenv("AIWN_BLOCK_AOT_INLINE");
#if defined(__e2k__) && AIWN_E2K_DEFAULT_AOT_INLINE
    if (!opt || !*opt) enabled = AIWN_E2K_DEFAULT_AOT_INLINE;
    else
#endif
    enabled = !opt || !*opt || !strcmp(opt, "0") ? 0 : !strcmp(opt, "2") ? 2 : 1;
  }
  return enabled;
}

static HcCHashFun *air_aot_local_fun(HcCHashTable *table, const char *name) {
  if (!table || !name || !*name) return NULL;
  uint64_t idx = HcHashMix(HcHashStr((const uint8_t *)name)) & (uint64_t)table->mask;
  for (HcCHash *h = table->body[idx]; h; h = h->next) {
    if (!(h->type & (HC_HTT_FUN | HC_HTT_GLBL_VAR)) ||
        strcmp((const char *)h->str, name)) continue;
    if ((h->type & (HC_HTT_FUN | HC_HTF_RESOLVE | HC_HTF_IMPORT)) !=
        (HC_HTT_FUN | HC_HTF_RESOLVE)) return NULL;
    return (HcCHashFun *)h;
  }
  return NULL;
}

static AirAotModule *air_aot_find(HcCHashTable *table) {
  for (AirAotModule *m = air_aot_modules; m; m = m->next)
    if (m->table == table) return m;
  return NULL;
}

/* Begin (0), validate and dispose (1), or cancel (-1). At finish, repeat
 * the short linker's local lookup before writing the module. Both symbol
 * identity and final code offset must still match each inlined call. */
int64_t AiwnAotInlineScope(int64_t *args) {
  if (!AiwnAotInlineEnabled() &&
      !(AiwnIsBootstrapBuild() && AiwnJitInlineEnabled())) return 1;
  HcCHashTable *table = (HcCHashTable *)(uintptr_t)args[0];
  if (!table) return 1;
  if (args[1] == 0) {
    unsigned depth = 0;
    for (AirAotModule *m = air_aot_modules; m; m = m->next) {
      if (m->table == table) return 1;
      depth++;
    }
    if (depth >= AIR_AOT_DEPTH) return 1;
    AirAotModule *m = calloc(1, sizeof *m);
    if (!m) return 1; /* No registry means no inlining. */
    m->table = table;
    m->next = air_aot_modules;
    air_aot_modules = m;
    return 1;
  }
  AirAotModule **link = &air_aot_modules;
  while (*link && (*link)->table != table) link = &(*link)->next;
  if (!*link) return 1;
  AirAotModule *m = *link;
  *link = m->next;
  int okay = 1;
  if (args[1] == 1) {
    for (unsigned i = 0; i < m->count; i++) {
      const AirAotLeaf *e = &m->leaves[i];
      if (!e->used) continue;
      HcCHashFun *final = air_aot_local_fun(table, e->name);
      if (final && final == e->symbol && (uintptr_t)final->exe_addr == e->rip)
        continue;
      /* Some headers emit a definition again in the same module. Only
       * accept a rebound symbol if its actual final body has the identical
       * typed, pure AIR template. Keep the existing guard otherwise. */
      int equivalent = 0;
      if (final) {
        uintptr_t rip = (uintptr_t)final->exe_addr;
        for (unsigned j = m->count; j;) {
          const AirAotLeaf *replacement = &m->leaves[--j];
          if (replacement->symbol != final || replacement->rip != rip ||
              strcmp(replacement->name, e->name)) continue;
          equivalent = air_inline_same_template(&e->leaf, &replacement->leaf);
          break;
        }
      }
      if (!equivalent) {
        okay = 0;
        break;
      }
    }
  }
  if (okay && args[1] == 1 && AiwnIsBootstrapBuild() && AiwnJitInlineEnabled()) {
    jit_save_n = 0;
    for (unsigned i = 0; i < m->count; i++) {
      const AirAotLeaf *e = &m->leaves[i];
      HcCHashFun *fn = air_aot_local_fun(table, e->name);
      if (fn != e->symbol || (uintptr_t)fn->exe_addr != e->rip || !e->code_size) continue;
      jit_save[jit_save_n++] = (AirJitLeaf){e->rip, e->code_fingerprint, e->code_size, e->leaf};
    }
  }
  free(m);
  return okay;
}

void AiwnAotInlineRemember(CCmpCtrl *cc, const AirFunction *f,
                           const void *code, size_t code_size) {
  HcCHashTable *table = (HcCHashTable *)(uintptr_t)cc->backend_user_data1;
  HcCHashFun *fun = (HcCHashFun *)(uintptr_t)cc->backend_user_data2;
  uintptr_t rip = (uintptr_t)cc->backend_user_data3;
  AirAotModule *m = air_aot_find(table);
  if (!m || !fun || m->count == AIR_AOT_LEAVES ||
      (uintptr_t)fun->exe_addr != rip) return;
  const char *name = (const char *)fun->base.base.base.str;
  if (!name || strlen(name) >= AIR_AOT_NAME ||
      air_aot_local_fun(table, name) != fun) return;
  AirInlineLeaf leaf;
  if (!air_inline_extract(f, &leaf)) return;
  AirAotLeaf *e = &m->leaves[m->count++];
  e->symbol = fun;
  e->rip = rip;
  e->leaf = leaf;
  if (code_size && code_size <= 512 && AiwnJitInlineEnabled()) {
    e->code_size = (unsigned)code_size;
    e->code_fingerprint = air_jit_fingerprint(code, e->code_size);
  }
  strcpy(e->name, name);
}

int AiwnAotInlineApply(CCmpCtrl *cc, AirFunction *f, unsigned block,
                        unsigned value, const char *name, int trace) {
  HcCHashTable *table = (HcCHashTable *)(uintptr_t)cc->backend_user_data1;
  AirAotModule *m = air_aot_find(table);
  if (!m || !cc->backend_user_data2 || !m->count) return 0;
  HcCHashFun *fun = air_aot_local_fun(table, name);
  if (!fun) return 0;
  uintptr_t rip = (uintptr_t)fun->exe_addr;
  if (rip >= (uintptr_t)cc->backend_user_data3) return 0; /* Recursion/forward. */
  for (unsigned i = m->count; i;) {
    AirAotLeaf *e = &m->leaves[--i];
    if (e->symbol != fun || e->rip != rip || strcmp(e->name, name)) continue;
    if (!air_inline_splice(f, block, value, &e->leaf)) return 0;
    e->used = 1;
    if (trace) {
      const HcCHashFun *caller = (const HcCHashFun *)(uintptr_t)cc->backend_user_data2;
      fprintf(stderr, "block-inline caller='%s' callee='%s'\n",
              caller->base.base.base.str, e->name);
    }
    return 1;
  }
  return 0;
}

// Defined in parser.c; takes the relocation array registered by the HolyC
// assembler for a blob's byte buffer.
CAsmRelocArray *asm_reloc_take(char *bytes);

// One crossing: adopt the HolyC array as the C code context's IR for the
// following __HC_Compile().  The array is registered as borrowed: CIR_Del()
// skips it and HolyC's CirFreeAll() remains the single owner, so cc->ir stays
// valid after Compile().
int64_t __HC_DirectHandoff(HcHandoffMeta *m) {
  CCodeCtrl *cc2 = m->cc2;
  CIR_Del(cc2); // discard the empty C IR CodeCtrlPush made
  cc2->ir = (CIRArray *)m->arr;
  CIR_BorrowAdd(cc2->ir);
  cc2->ir_head_idx = m->head ? ((CIRNode *)m->head)->idx : CIR_HEAD;
  cc2->min_ln = m->dbg_min_line;
  CIR_AT(cc2->ir, CIR_HEAD)->op = IC_NOP;
  CCmpCtrl *acc = m->acc;
  // Borrow the declared signature for both JIT return ABI selection and
  // JVM AOT export. Top-level thunks have no function signature.
  acc->backend_user_data4 = (intptr_t)m->fun;
  acc->backend_user_data5 = m->is_aot ? (intptr_t)m->glbl_ht : 0;
  if (m->is_aot) {
    const AirAbiProfile *target = air_abi_target_current_profile();
    if (target) {
      cc2->target_abi = *target;
      cc2->has_target_abi = true;
    }
  }
#if AIWN_ARCH_E2K || defined(AIWN_JVM_HCRT_PROBE)
  // e2k packet placement needs the published entry residue even with AOT
  // inlining disabled. JVM capture uses the same offset for IET_MAIN.
  acc->backend_user_data3 = m->is_aot ? m->aot_rip : 0;
#endif
  if (air_aot_modules) {
    acc->backend_user_data1 = m->is_aot ? (intptr_t)m->glbl_ht : 0;
    acc->backend_user_data2 = m->is_aot ? (intptr_t)m->fun : 0;
    acc->backend_user_data3 = m->is_aot ? m->aot_rip : 0;
  }
  // The old __HC_ICAdd_RawBytesEx consumed the assembler's relocation array
  // when it built the IC_RAW_BYTES node.  Do the same here, still inside the
  // single handoff crossing, so the backend sees misc4 exactly as before.
  for (int32_t e = 1; e < cc2->ir->n_order; e++) {
    CIRNode *nd = CIR_AT(cc2->ir, cc2->ir->order[e]);
    if (nd->op == IC_RAW_BYTES && nd->integer)
      nd->misc4 = asm_reloc_take((char *)(uintptr_t)nd->integer);
  }
  return 0;
}
