/* Host adapter bridging Aiwnios's JIT code heap, relocation/veneer rules,
 * leaf inliner, and telemetry counters to AIR's multi-arch 3-tier JIT
 * subsystem (`include/air/tier.h`).
 *
 * Why this is written this way:
 *   - All target stub/countdown/slowpath emission, IR snapshot cloning, Tier 1/2
 *     optimization, PGO synthesis, scheduling, and atomic publication live in
 *     AIR (`vendor/air/src/tier.c`) across x86-64 SysV, Win64, AArch64, RV64,
 *     and s390x. Keeping Aiwnios to this thin AirTierHost adapter avoids
 *     duplicating machine-code blobs or diverging across architectures.
 *   - `alloc_code` aligns the RW buffer and stores `((int64_t *)base)[-1] = -pad`
 *     so HolyC `A_FREE(entry)` on a Tier-0 stub still recovers the `CL_CodeAlloc`
 *     base, and toggles `SetWriteNP(0)`/`flush_code` across deferred T1/T2
 *     promotions so W^X-enforced hosts (macOS ARM64, Haiku) stay writable only
 *     during publication. */
#include <time.h>
#if defined(_WIN32)
#include <windows.h>
#endif
#include "air/block_cfg.h"
#include "air/slp.h"
#include "air/tier.h"

static _Thread_local int aiwn_tier_wnp_active;
static _Thread_local int aiwn_tier_saved_wnp;
static _Thread_local size_t aiwn_tier_last_flush_bytes;
static _Thread_local int aiwn_tier_in_heap_del;

/* Per-CHeapCtrl ownership table for AirTierEntry objects.
 * Keeps CHeapCtrl's ABI identical to Src/KernelA.HH (adam_hc is embedded by
 * value in HolyC) while freeing every AirTierEntry, cloned IR snapshot, and
 * PGO buffer cleanly when HeapCtrlDel(task->code_heap) tears down a task. */
typedef struct AiwnTierNode {
  struct AiwnTierNode *next;
  struct AiwnTierNode *addr_next;
  CHeapCtrl *heap;
  AirTierEntry *te;
  void *entry_addr;
  void *active_code;
  size_t active_size;
  uint8_t static_tier;
  uint8_t pgo_source;
  uint8_t is_tiered;
  char fn_name[64];
  /* AIR-owned per-entry telemetry (TP-2), allocated only when
   * AIWN_TIER_TELEMETRY is requested. AIR writes it; we render it on release. */
  AirTierTelemetry *telemetry;
  /* Set while AIR's on_promote callback is running. AIR publishes the new tier
   * before invoking the callback, so teardown waits on this and on the
   * pending-callback state below before freeing the entry, code, or stub. */
  uint8_t callback_active;
  uint64_t generation;
  const void *owner_task;
  uintptr_t owner_native;
} AiwnTierNode;

static uint64_t aiwn_tier_next_gen;
static _Thread_local int aiwn_tier_native_slot;
static inline uintptr_t aiwn_tier_native_owner_id(void) {
  return (uintptr_t)&aiwn_tier_native_slot;
}

enum { AIWN_TIER_BUCKETS = 64, AIWN_TIER_ADDR_BUCKETS = 256 };
static atomic_flag aiwn_tier_table_lock = ATOMIC_FLAG_INIT;
static AiwnTierNode *aiwn_tier_buckets[AIWN_TIER_BUCKETS];
static AiwnTierNode *aiwn_tier_addr_buckets[AIWN_TIER_ADDR_BUCKETS];

static inline void aiwn_tier_lock(void) {
  while (atomic_flag_test_and_set_explicit(&aiwn_tier_table_lock,
                                           memory_order_acquire))
    PAUSE;
}
static inline void aiwn_tier_unlock(void) {
  atomic_flag_clear_explicit(&aiwn_tier_table_lock, memory_order_release);
}
static inline void aiwn_tier_wait_compiling(const AirTierEntry *te) {
  uint8_t st = air_tier_entry_state(te);
  while (st == AIR_TIER_STATE_COMPILING_T1 ||
         st == AIR_TIER_STATE_COMPILING_T2 ||
         st == AIR_TIER_STATE_COMPILING_T3) {
    PAUSE;
    st = air_tier_entry_state(te);
  }
}

static size_t aiwn_tier_bucket(const CHeapCtrl *heap) {
  uintptr_t h = (uintptr_t)heap;
  h ^= h >> 12;
  h ^= h >> 24;
  return (size_t)(h & (AIWN_TIER_BUCKETS - 1u));
}

static inline size_t aiwn_tier_addr_bucket(const void *addr) {
  uintptr_t h = (uintptr_t)addr;
  h ^= h >> 7;
  h ^= h >> 15;
  return (size_t)(h & (AIWN_TIER_ADDR_BUCKETS - 1u));
}

static uint64_t aiwn_tier_now_ns(void) {
#if defined(TIME_UTC)
  struct timespec ts;
  P(timespec_get(&ts, TIME_UTC) != TIME_UTC, 0);
  return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
#elif defined(_WIN32)
  LARGE_INTEGER freq, ctr;
  P(!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0, 0);
  QueryPerformanceCounter(&ctr);
  return (uint64_t)((double)ctr.QuadPart * 1e9 / (double)freq.QuadPart);
#else
  struct timespec ts;
  P(clock_gettime(CLOCK_MONOTONIC, &ts) != 0, 0);
  return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
#endif
}

static size_t aiwn_tier_prefix_bytes(uint8_t to_tier);

/* AIR publishes tier state/target before invoking on_promote. A teardown that
 * only waits for AIR_TIER_STATE_COMPILING_* can therefore free the entry and
 * its stub while the callback is about to patch or still using entry data.
 * Check under the table lock so the callback cannot clear callback_active
 * between our observation and removal. */
static int aiwn_tier_callback_pending(const AiwnTierNode *n) {
  P(!n->te, 0);
  P(__atomic_load_n(&n->callback_active, __ATOMIC_RELAXED), 1);
  uint8_t st = air_tier_entry_state(n->te);
  P(AIWN_IN(st, AIR_TIER_STATE_COMPILING_T1, AIR_TIER_STATE_COMPILING_T2,
            AIR_TIER_STATE_COMPILING_T3), 1);
  uint8_t lvl = air_tier_entry_level(n->te);
  /* active_tier reaches 2/3 before state/target, so level alone decides this:
   * entry_code is the published final body (or the stub until published). */
  P(lvl == 3, air_tier_entry_code(n->te) != n->active_code);
  if (lvl == 2) {
    void *target = air_tier_entry_target(n->te);
    void *code = air_tier_entry_code(n->te);
    /* When T3 is enabled, entry_code stays on the stub while T2 counts down;
     * compare against target + T2 prefix in that case. */
    if (code == air_tier_entry_stub(n->te) && target) {
      size_t pfx = aiwn_tier_prefix_bytes(2);
      return (void *)((uint8_t *)target + pfx) != n->active_code;
    }
    return code != n->active_code;
  }
  if (st == AIR_TIER_STATE_T1 && lvl == 1) {
    void *target = air_tier_entry_target(n->te);
    size_t pfx = aiwn_tier_prefix_bytes(1);
    return target && (void *)((uint8_t *)target + pfx) != n->active_code;
  }
  return 0;
}

static void aiwn_tier_release_heap(CHeapCtrl *heap) {
  PV(!heap);
  CL_InvalidateNearJumpStubs(heap);
  size_t b = aiwn_tier_bucket(heap);
  AiwnTierNode *owned = NULL;
  for (;;) {
    aiwn_tier_lock();
    int pending = 0;
    LIST_WALK(const AiwnTierNode, n, aiwn_tier_buckets[b],
              if (n->heap == heap && aiwn_tier_callback_pending(n)) {
                pending = 1;
                break;
              });
    if (pending) {
      aiwn_tier_unlock();
      PAUSE;
      continue;
    }
    for (AiwnTierNode **pp = &aiwn_tier_buckets[b]; *pp;) {
      AiwnTierNode *cur = *pp;
      if (cur->heap != heap) { pp = &cur->next; continue; }
      size_t ab = aiwn_tier_addr_bucket(cur->entry_addr);
      for (AiwnTierNode **ap = &aiwn_tier_addr_buckets[ab]; *ap; ap = &(*ap)->addr_next)
        if (*ap == cur) { *ap = cur->addr_next; break; }
      *pp = cur->next;
      cur->next = owned;
      owned = cur;
    }
    aiwn_tier_unlock();
    break;
  }
  PV(!owned);
  /* HeapCtrlDel is already reclaiming every CMemBlk in this code heap; skip
   * per-handle A_FREE inside air_tier_entry_free to avoid double-freeing a
   * stub that HolyC HashDel() already freed. */
  aiwn_tier_in_heap_del = 1;
  while (owned) {
    AiwnTierNode *next = owned->next;
    if (owned->te) {
      aiwn_tier_wait_compiling(owned->te);
      air_tier_entry_free(owned->te);
    }
    if (owned->telemetry) {
      if (aiwn_env_snapshot().tier_telemetry || aiwn_env_snapshot().tier_trace) {
        char csv[512];
        air_tier_telemetry_csv(owned->telemetry,
                               owned->fn_name[0] ? owned->fn_name : "tier",
                               csv, sizeof csv);
        fputs(csv, stderr);
      }
      free(owned->telemetry);
    }
    free(owned);
    owned = next;
  }
  aiwn_tier_in_heap_del = 0;
}

static void aiwn_tier_insert_node(CHeapCtrl *heap, AiwnTierNode *node) {
  __atomic_store_n(&aiwn_tier_release_heap_hook, aiwn_tier_release_heap,
                   __ATOMIC_RELEASE);
  size_t b = aiwn_tier_bucket(heap);
  aiwn_tier_lock();
  size_t ab = aiwn_tier_addr_bucket(node->entry_addr);
  node->generation = __atomic_fetch_add(&aiwn_tier_next_gen, 1, __ATOMIC_RELAXED) + 1;
  node->owner_task = GetHolyFs();
  node->owner_native = aiwn_tier_native_owner_id();
  node->next = aiwn_tier_buckets[b];
  aiwn_tier_buckets[b] = node;
  node->addr_next = aiwn_tier_addr_buckets[ab];
  aiwn_tier_addr_buckets[ab] = node;
  aiwn_tier_unlock();
}

int64_t CL_TierOwnerGeneration(const void *entry, const void *heap) {
  const void *task = GetHolyFs();
  uintptr_t native = aiwn_tier_native_owner_id();
  P(!entry || !heap || !task, 0);
  /* Spin like every other table-lock site: a contended lock is not "no owner". */
  aiwn_tier_lock();
  uint64_t result = 0;
  size_t b = aiwn_tier_addr_bucket(entry);
  LIST_WALK_BY(const AiwnTierNode, node, aiwn_tier_addr_buckets[b], addr_next,
               if (node->entry_addr == entry && node->heap == heap) {
                 if (node->owner_task == task && node->owner_native == native)
                   result = node->generation;
                 break;
               });
  aiwn_tier_unlock();
  return (int64_t)result;
}

static void aiwn_tier_track_entry(CHeapCtrl *heap, AirTierEntry *te,
                                  AirTierTelemetry *telemetry,
                                  const char *fn_name) {
  PV(!heap || !te);
  AiwnTierNode *node = (AiwnTierNode *)calloc(1, sizeof(*node));
  PV(!node);
  node->heap = heap;
  node->te = te;
  node->telemetry = telemetry;
  node->entry_addr = air_tier_entry_code(te);
  node->is_tiered = 1;
  if (fn_name && *fn_name)
    snprintf(node->fn_name, sizeof node->fn_name, "%s", fn_name);
  aiwn_tier_insert_node(heap, node);
}

static void aiwn_tier_track_direct(CHeapCtrl *heap, void *entry_addr,
                                   uint8_t tier_level) {
  PV(!heap || !entry_addr);
  AiwnTierNode *node = (AiwnTierNode *)calloc(1, sizeof(*node));
  PV(!node);
  node->heap = heap;
  node->entry_addr = entry_addr;
  node->static_tier = tier_level;
  aiwn_tier_insert_node(heap, node);
}

static size_t aiwn_tier_prefix_bytes(uint8_t to_tier) {
  if (to_tier != 1 && !(to_tier == 2 && aiwn_env_snapshot().tier3)) return 0;
#if AIWN_ARCH_X86_64
  return 32u;
#elif AIWN_ARCH_AARCH64 || AIWN_ARCH_S390X
  return 48u;
#elif AIWN_ARCH_RISCV64
  return 64u;
#else
  return 0;
#endif
}

static int64_t aiwn_tier_fill_lookup(const AiwnTierNode *n, void **code_out,
                                     int64_t *size_out, int64_t *pgo_out) {
  if (n->is_tiered && n->te) {
    uint8_t lvl = air_tier_entry_level(n->te);
    if (lvl >= 1 && n->active_code && n->active_size > 0) {
      if (code_out) *code_out = n->active_code;
      if (size_out) *size_out = (int64_t)n->active_size;
    }
    if (pgo_out) *pgo_out = (lvl >= 2) ? (int64_t)n->pgo_source : 3;
    return (int64_t)lvl;
  }
  return (int64_t)n->static_tier;
}

int64_t CL_TierLookup(const void *addr, void **code_out, int64_t *size_out,
                      int64_t *pgo_out) {
  if (code_out) *code_out = NULL;
  if (size_out) *size_out = 0;
  if (pgo_out) *pgo_out = -1;
  P(!addr, -1);
  int64_t tier = -1;
  size_t ab = aiwn_tier_addr_bucket(addr);
  aiwn_tier_lock();
  if (!pgo_out) {
    /* Interior-PC-to-entry resolution for FunSegFind/CallerRep: map any PC
     * inside a promoted Tier 1/2/3 body back to its canonical entry_addr
     * (CHashFun.exe_addr) and byte offset within the active tier body. */
    uintptr_t pc = (uintptr_t)addr;
    DOi(b, AIWN_TIER_BUCKETS, if (tier >= 0) break;
        LIST_WALK(const AiwnTierNode, n, aiwn_tier_buckets[b],
                  if (!n->is_tiered || !n->te || !n->active_code || !n->active_size)
                    continue;
                  uintptr_t lo = (uintptr_t)n->active_code;
                  if (pc >= lo && pc < lo + n->active_size) {
                    tier = (int64_t)air_tier_entry_level(n->te);
                    if (code_out) *code_out = n->entry_addr;
                    if (size_out) *size_out = (int64_t)(pc - lo);
                    break;
                  }));
    aiwn_tier_unlock();
    return tier;
  }
  /* O(1) fast path: most lookups pass fh->exe_addr (entry_addr). */
  LIST_WALK_BY(const AiwnTierNode, n, aiwn_tier_addr_buckets[ab], addr_next,
               if (n->entry_addr == addr) {
                 tier = aiwn_tier_fill_lookup(n, code_out, size_out, pgo_out);
                 break;
               });
  if (tier < 0) {
    DOi(b, AIWN_TIER_BUCKETS,
        LIST_WALK(const AiwnTierNode, n, aiwn_tier_buckets[b],
                  int match = (n->active_code == addr);
                  if (!match && n->te)
                    match = (air_tier_entry_stub(n->te) == addr ||
                             air_tier_entry_target(n->te) == addr);
                  if (!match) continue;
                  tier = aiwn_tier_fill_lookup(n, code_out, size_out, pgo_out);
                  break);
        if (tier >= 0) break);
  }
  aiwn_tier_unlock();
  P(tier >= 0, tier);
  P(AiwnIsHcrtAddr(addr), 3);
  return -1;
}

static void *aiwn_tier_resolve_t2(const void *addr) {
  P(!addr, NULL);
  void *res = NULL;
  size_t ab = aiwn_tier_addr_bucket(addr);
  aiwn_tier_lock();
  LIST_WALK_BY(const AiwnTierNode, n, aiwn_tier_addr_buckets[ab], addr_next,
               if (n->entry_addr == addr && n->is_tiered && n->te) {
                 uint8_t lvl = air_tier_entry_level(n->te);
                 if (lvl >= 2) {
                   /* AIR publishes active_tier before on_promote updates active_code.
                    * direct_patch makes entry_code return the final T2/T3 body once
                    * stable, or the stub while T2 counts down to T3. */
                   void *c = air_tier_entry_code(n->te);
                   if (c && c != air_tier_entry_stub(n->te)) res = c;
                 }
                 break;
               });
  aiwn_tier_unlock();
  return res;
}

static atomic_flag aiwn_tier_patch_lock = ATOMIC_FLAG_INIT;

/* Atomically overwrite the leading patch slot of AIR's entry stub with a single
 * PC-relative direct branch to `exec` (T2/T3) while leaving the indirect
 * trampoline untouched for any concurrent core already past offset 0:
 *   - x86-64: 8-byte aligned [0..7] `EB 06 66 0F 1F 44 00 00` -> `E9 rel32 90 90 90`
 *   - AArch64: 4-byte aligned [0..3] `NOP` (0xD503201F) -> `b imm26` (ARMv8-A B2.2.5)
 *   - RV64:    4-byte aligned [0..3] `NOP` (0x00000013) -> `jal x0, imm20`
 * Returns 1 if a patch was installed, 0 otherwise. */
static int aiwn_tier_patch_stub_to_t2(void *stub, const void *exec) {
#if AIWN_ARCH_X86_64
  P(!stub || !exec || ((uintptr_t)stub & 7u) != 0, 0);
#  if AIWN_OS_HAIKU
  P(!AiwnCodePatchSafeInPlace(stub), 0);
#  endif
  /* Verify AIR emitted the 32B stub with the 8-byte `jmp +6; nop6` slot before
   * patching so linking an older 16B stub can never tear `mov r11, imm64`. */
  P(__atomic_load_n((const uint64_t *)stub, __ATOMIC_RELAXED) !=
        UINT64_C(0x0000441F0F6606EB), 0);
  int64_t disp = (int64_t)((uintptr_t)exec - ((uintptr_t)stub + 5u));
  P(!AIWN_BETWEEN(disp, INT32_MIN, INT32_MAX), 0);
  uint8_t patch[8] = {0xE9u, 0, 0, 0, 0, 0x90u, 0x90u, 0x90u};
  AIWN_STORE_AS(int32_t, patch + 1, (int32_t)disp);
  uint64_t word = AIWN_LOAD_AS(uint64_t, patch);
#elif AIWN_ARCH_AARCH64 || AIWN_ARCH_RISCV64
  P(!stub || !exec || ((uintptr_t)stub & 3u) != 0, 0);
#  if AIWN_ARCH_AARCH64
  P(__atomic_load_n((const uint32_t *)stub, __ATOMIC_RELAXED) != 0xD503201Fu, 0);
  int64_t disp = (int64_t)((uintptr_t)exec - (uintptr_t)stub);
  P((disp & 3) != 0 || disp < -(1LL << 27) || disp > ((1LL << 27) - 4), 0);
  uint32_t word = 0x14000000u | (((uint32_t)(disp >> 2)) & 0x03FFFFFFu);
#  else
  P(__atomic_load_n((const uint32_t *)stub, __ATOMIC_RELAXED) != 0x00000013u, 0);
  int64_t disp = (int64_t)((uintptr_t)exec - (uintptr_t)stub);
  P((disp & 1) != 0 || disp < -(1LL << 20) || disp > ((1LL << 20) - 2), 0);
  uint32_t u = (uint32_t)disp;
  uint32_t word = 0x6Fu | (((u >> 20) & 1u) << 31) |
                  (((u >> 1) & 0x3FFu) << 21) | (((u >> 11) & 1u) << 20) |
                  (((u >> 12) & 0xFFu) << 12);
#  endif
#else
  (void)stub; (void)exec;
  return 0;
#endif
#if AIWN_ARCH_X86_64 || AIWN_ARCH_AARCH64 || AIWN_ARCH_RISCV64
  while (atomic_flag_test_and_set_explicit(&aiwn_tier_patch_lock,
                                           memory_order_acquire))
    PAUSE;
  int old = SetWriteNP(0);
  __typeof__(word) *rw_stub = (__typeof__(word) *)CL_CodeWritePtr(stub);
  __atomic_store_n(rw_stub, word, __ATOMIC_RELEASE);
  aiwn_flush_code(rw_stub, sizeof word);
#  if !AIWN_ARCH_X86_64
  AIWN_CLEAR_CACHE(stub, (char *)stub + sizeof word);
#  endif
  SetWriteNP(old);
  atomic_flag_clear_explicit(&aiwn_tier_patch_lock, memory_order_release);
  return 1;
#endif
}

static int air_has_backedge(const AirFunction *f) {
  for (unsigned k = 0; k < f->nb; k++) {
    const AirBlock *b = &f->block[k];
    P((b->exit == AIR_JMP || b->exit == AIR_JNZ) && b->target <= k, 1);
  }
  return 0;
}

static int air_tier_eligible(AirTarget target, const AirLower *al, int bootstrap,
                             char **dbg, const char *fn_name) {
  P(!air_tier_supported(target), 0);
  AiwnEnv env = aiwn_env_snapshot();
  P(!env.tier_enable || bootstrap || al->is_aot || CL_GetVerifyCode(), 0);
  /* Reusable HolyC functions have either a C-parser name, a non-NULL debug-info
   * table (passed by HolyC's PrsFun), or explicit parameters. One-shot top-level
   * statements stay stub-free. */
  int is_reusable_fn = (fn_name && *fn_name) || (dbg != NULL) || (al->f.argc > 0);
  if (!is_reusable_fn) {
    AIWN_STAT_ADD(AIWN_STAT_BAIL_ANON, 1);
    return 0;
  }
  if (!air_can_schedule(&al->f) &&
      !(al->f.nasms && !al->f.npins &&
        air_function_asm_memory_transparent(&al->f))) {
    AIWN_STAT_ADD(AIWN_STAT_BAIL_SCHED, 1);
    return 0;
  }
  if (al->f.is_vararg || al->f.bc_fail_fn || al->nasm_relocs) {
    AIWN_STAT_ADD(AIWN_STAT_BAIL_OTHER, 1);
    return 0;
  }
  if (al->f.nv < 4 || al->f.nv > 4096 || al->ndata > 128) {
    AIWN_STAT_ADD(AIWN_STAT_BAIL_OTHER, 1);
    return 0;
  }
  /* Small loop-free, call-free integer leaves (<=4 args, matching
   * x64_leaf_var_homes) compile directly to stub-free Tier-2 code instead of
   * a tiered entry stub + indirect trampoline (permanent double-indirect branch
   * overhead on callback pointers like QSort comparators). */
  if (al->f.nb <= 8 && al->f.nv <= 64 && al->f.argc <= 4 && !al->f.ret_f64 &&
      !air_has_backedge(&al->f) && al->f.ncalls == 0) {
    AIWN_STAT_ADD(AIWN_STAT_BAIL_TINY_LEAF, 1);
    return 0;
  }
  DO(al->ndata,
     int k = al->data[i].kind;
     if (k != DK_BYTES && k != DK_JIT_ENTRY) {
       AIWN_STAT_ADD(AIWN_STAT_BAIL_OTHER, 1);
       return 0;
     });
  return 1;
}

static void aiwn_tier_restore_wnp(void) {
  if (aiwn_tier_wnp_active) {
    SetWriteNP(aiwn_tier_saved_wnp);
    aiwn_tier_wnp_active = 0;
  }
}

static void *aiwn_tier_alloc_code(void *ctx, size_t size, size_t align,
                                  uint8_t **rw_out, void **exec_out) {
  CHeapCtrl *heap = (CHeapCtrl *)ctx;
  int old = SetWriteNP(0);
  if (!aiwn_tier_wnp_active) {
    aiwn_tier_saved_wnp = old;
    aiwn_tier_wnp_active = 1;
  }
  size_t a = align < 16u ? 16u : align;
  void *raw_exec = CL_CodeAlloc(heap, (int64_t)(size + a + 16u));
  if (!raw_exec) {
    aiwn_tier_restore_wnp();
    return NULL;
  }
  uint8_t *raw_rw = (uint8_t *)CL_CodeWritePtr(raw_exec);
  size_t pad = (a - ((uintptr_t)raw_rw & (a - 1u))) & (a - 1u);
  if (pad && pad < sizeof(int64_t)) pad += a;
  uint8_t *base = raw_rw + pad;
  if (pad) ((int64_t *)base)[-1] = -(int64_t)pad;
  *rw_out = base;
  *exec_out = aiwn_publish_code_ptr(base);
  return raw_exec;
}

static void aiwn_tier_free_code(void *ctx, void *handle) {
  (void)ctx;
  aiwn_tier_restore_wnp();
  if (!aiwn_tier_in_heap_del)
    A_FREE(handle);
}

static void aiwn_tier_flush_code(void *ctx, uint8_t *rw, void *exec,
                                 size_t size) {
  (void)ctx;
  aiwn_tier_last_flush_bytes = size;
  aiwn_flush_code(rw, size);
  AIWN_CLEAR_CACHE(exec, (char *)exec + size);
  aiwn_tier_restore_wnp();
}

static int aiwn_tier_patch_relocs(void *ctx, uint8_t *base_rw, const void *exec,
                                  size_t code_off, size_t veneer_off,
                                  size_t data_off, const AirReloc *relocs,
                                  size_t nrelocs, AirTierDataBlob *blobs,
                                  size_t nblobs, size_t *extra_veneer_bytes,
                                  int *need_retry_out) {
  (void)ctx;
  *extra_veneer_bytes = 0;
  *need_retry_out = 0;
#if AIWN_ARCH_X86_64 || AIWN_ARCH_AARCH64
  size_t needed = 0, max_veneer = 0;
  DO(nblobs,
     if (blobs[i].kind == DK_JIT_ENTRY) {
       max_veneer += 16u;
       if (blobs[i].user) {
         void *t2 = aiwn_tier_resolve_t2(blobs[i].user);
         if (t2) blobs[i].user = t2;
       }
     });
  DO(nrelocs,
     const AirReloc *r = &relocs[i];
     P(r->id >= nblobs, 0);
     if (AIWN_IN(r->kind, AIR_RELOC_X64_DATA, AIR_RELOC_AARCH64_REL)) {
       if (blobs[r->id].kind != DK_JIT_ENTRY) continue;
     } else if (r->kind != AIR_RELOC_X64_SHORT_CALL ||
                blobs[r->id].kind != DK_JIT_ENTRY) {
       return 0;
     }
     if (!air_jit_entry_in_range(exec, code_off + r->site,
                                 (uintptr_t)blobs[r->id].user) &&
         !blobs[r->id].off) {
       blobs[r->id].off = 1;
       needed += 16u;
     });
  DO(nblobs, if (blobs[i].kind == DK_JIT_ENTRY) blobs[i].off = 0);
  if (needed > data_off - veneer_off) {
    /* Reserve worst-case 16B per DK_JIT_ENTRY blob so retrying at a shifted
     * heap address cannot fail if additional borderline callees fall out of
     * PC-relative range. */
    *extra_veneer_bytes = max_veneer;
    *need_retry_out = 1;
    return 0;
  }
  size_t vcur = veneer_off;
  DO(nrelocs,
     const AirReloc *r = &relocs[i];
     if (blobs[r->id].kind != DK_JIT_ENTRY) continue;
     size_t vbefore = vcur;
     int had_veneer = (blobs[r->id].off != 0);
     P(!air_patch_jit_entry_reloc(base_rw, exec, code_off + r->site,
                                  (uintptr_t)blobs[r->id].user,
                                  &blobs[r->id].off, &vcur, data_off), 0);
     AIWN_STAT_ADD((vcur != vbefore || had_veneer)
                       ? AIWN_STAT_RELOC_VENEER_CALLS
                       : AIWN_STAT_RELOC_DIRECT_CALLS, 1));
#else
  (void)base_rw; (void)exec; (void)code_off; (void)veneer_off; (void)data_off;
  DO(nrelocs,
     const AirReloc *r = &relocs[i];
     P(!(r->id < nblobs && (blobs[r->id].bytes || blobs[r->id].len)), 0));
#endif
  return 1;
}

static unsigned aiwn_tier_inline(void *ctx, AirFunction *f) {
  (void)ctx;
  return air_jit_inline_leaves(f, AiwnJitInlineCount());
}

static const char *aiwn_tier_pgo_name(uint8_t src) {
  switch (src) {
  case AIR_TIER_PGO_LIVE: return "live";
  case AIR_TIER_PGO_PROFILE: return "profile";
  default: return "static";
  }
}

static void aiwn_tier_on_promote(void *ctx, const char *name, uint8_t from_tier,
                                 uint8_t to_tier, void *exec,
                                 const AirTierPromoteStats *stats) {
  AiwnTierNode *cb_node = NULL;
  if (ctx && exec) {
    void *patch_stub = NULL;
    size_t b = aiwn_tier_bucket((const CHeapCtrl *)ctx);
    size_t pfx = aiwn_tier_prefix_bytes(to_tier);
    aiwn_tier_lock();
    LIST_WALK(AiwnTierNode, n, aiwn_tier_buckets[b],
              if (n->heap == (CHeapCtrl *)ctx && n->te &&
                  air_tier_entry_target(n->te) == exec) {
                __atomic_store_n(&n->callback_active, 1, __ATOMIC_RELAXED);
                cb_node = n;
                n->active_code = (void *)((uint8_t *)exec + pfx);
                n->active_size = stats ? stats->code_bytes : 0;
                n->pgo_source = stats ? stats->pgo_source : 0;
                if ((to_tier == 2 && !aiwn_env_snapshot().tier3) || to_tier == 3)
                  patch_stub = air_tier_entry_stub(n->te);
                break;
              });
    aiwn_tier_unlock();
    if (patch_stub && aiwn_tier_patch_stub_to_t2(patch_stub, exec))
      AIWN_STAT_ADD(AIWN_STAT_STUB_T2_PATCHES, 1);
  }
  if (to_tier >= 1 && to_tier <= 3) {
    static const int up_k[3] = {AIWN_STAT_TIER0_TO_1_UPS,
                                AIWN_STAT_TIER1_TO_2_UPS,
                                AIWN_STAT_TIER2_TO_3_UPS};
    static const int ns_k[3] = {AIWN_STAT_T1_COMPILE_NS,
                                AIWN_STAT_T2_COMPILE_NS,
                                AIWN_STAT_T3_COMPILE_NS};
    AIWN_STAT_ADD(up_k[to_tier - 1], 1);
    if (stats && stats->compile_ns)
      AIWN_STAT_ADD(ns_k[to_tier - 1], stats->compile_ns);
  }
  if (stats) {
    if (to_tier >= 2) {
      int pk = stats->pgo_source == AIR_TIER_PGO_LIVE ? AIWN_STAT_PGO_LIVE_HITS
             : stats->pgo_source == AIR_TIER_PGO_PROFILE ? AIWN_STAT_PGO_PROFILE_HITS
                                                         : AIWN_STAT_PGO_STATIC_FALLBACKS;
      AIWN_STAT_ADD(pk, 1);
      if (stats->pgo_drop_reason == AIR_TIER_PGO_DROP_NB_MISMATCH)
        AIWN_STAT_ADD(AIWN_STAT_PGO_DROPS_NB_MISMATCH, 1);
      else if (stats->pgo_drop_reason == AIR_TIER_PGO_DROP_INLINE)
        AIWN_STAT_ADD(AIWN_STAT_PGO_DROPS_INLINE, 1);
      else if (stats->pgo_drop_reason == AIR_TIER_PGO_DROP_UNROLL)
        AIWN_STAT_ADD(AIWN_STAT_PGO_DROPS_UNROLL, 1);
    }
#define AIWN_ADD_NZ(k, v) do { if (v) AIWN_STAT_ADD((k), (v)); } while (0)
    AIWN_ADD_NZ(AIWN_STAT_VECTORIZED_LOOPS, stats->vectorized_loops);
    AIWN_ADD_NZ(AIWN_STAT_UNROLLED_LOOPS, stats->unrolled_loops);
    AIWN_ADD_NZ(AIWN_STAT_SLP_WIDENINGS, stats->slp_widenings);
    AIWN_ADD_NZ(AIWN_STAT_INLINED_CALLS, stats->inlined_calls);
    AIWN_ADD_NZ(AIWN_STAT_LICM_HOISTS, stats->licm_hoists);
    AIWN_ADD_NZ(AIWN_STAT_SSA_FOLDS, stats->ssa.folds);
    AIWN_ADD_NZ(AIWN_STAT_CFG_THREADS, stats->cfg_threads);
    AIWN_ADD_NZ(AIWN_STAT_VSSA_REWRITES, stats->vssa_rewrites);
    AIWN_ADD_NZ(AIWN_STAT_SCHED_REORDERED, stats->sched.blocks_reordered);
    AIWN_ADD_NZ(AIWN_STAT_EGRAPH_REWRITES, stats->sched.egraph_rewrites);
    AIWN_ADD_NZ(AIWN_STAT_APTER64_REGIONS, stats->sched.apter64_regions);
    AIWN_ADD_NZ(AIWN_STAT_CSR_REGIONS, stats->sched.csr_regions);
#undef AIWN_ADD_NZ
  }
  if (aiwn_env_snapshot().tier_trace) {
    fprintf(stderr,
            "[tier] T%u->T%u '%s' -> %p (pgo=%s vec=%u unr=%u slp=%u eg_rw=%u reord=%u %.2fms)\n",
            (unsigned)from_tier, (unsigned)to_tier, name ? name : "", exec,
            stats ? aiwn_tier_pgo_name(stats->pgo_source) : "static",
            stats ? stats->vectorized_loops : 0u,
            stats ? stats->unrolled_loops : 0u,
            stats ? stats->slp_widenings : 0u,
            stats ? stats->sched.egraph_rewrites : 0u,
            stats ? stats->sched.blocks_reordered : 0u,
            stats ? (double)stats->compile_ns / 1e6 : 0.0);
  }
  if (cb_node) {
    /* Clear only after the patch and trace are done so heap teardown cannot
     * reclaim the entry, stub, or name string while this callback uses them. */
    aiwn_tier_lock();
    __atomic_store_n(&cb_node->callback_active, 0, __ATOMIC_RELEASE);
    aiwn_tier_unlock();
  }
}

/* AIR treats AirSlpCertificate as opaque and client-defined: aiwnios certifies
 * that the AIR came from its typed CIR lowering and records the codegen target
 * the SLP packer must respect. One immutable instance per target outlives every
 * AirTierEntry that references it. */
struct AirSlpCertificate {
  uint32_t magic;
  AirTarget target;
};
#define AIWN_SLP_CERT_MAGIC 0x41534c50u /* "ASLP" */
#define AIWN_SLP_CERT(t) [t] = {AIWN_SLP_CERT_MAGIC, t}
static const AirSlpCertificate aiwn_slp_certs[] = {
    AIWN_SLP_CERT(AIR_TARGET_X64_SYSV),  AIWN_SLP_CERT(AIR_TARGET_X64_WIN64),
    AIWN_SLP_CERT(AIR_TARGET_AARCH64),   AIWN_SLP_CERT(AIR_TARGET_RV64),
    AIWN_SLP_CERT(AIR_TARGET_WASM64),    AIWN_SLP_CERT(AIR_TARGET_WASM32),
    AIWN_SLP_CERT(AIR_TARGET_WASM64_AUX), AIWN_SLP_CERT(AIR_TARGET_E2K),
    AIWN_SLP_CERT(AIR_TARGET_S390X),
};
#undef AIWN_SLP_CERT

static const AirSlpCertificate *aiwn_slp_cert_for(AirTarget target) {
  size_t i = (size_t)target;
  P(i >= ARRAY_LEN(aiwn_slp_certs) ||
        aiwn_slp_certs[i].magic != AIWN_SLP_CERT_MAGIC, NULL);
  return &aiwn_slp_certs[i];
}

static unsigned aiwn_tier_slp(void *ctx, AirFunction *f, const AirSlpCaps *caps,
                              const AirSlpCertificate *cert) {
  (void)ctx;
  (void)caps;
  P(!f || !cert || cert->magic != AIWN_SLP_CERT_MAGIC, 0);
  /* Tier-1 (warm): keep x64 codegen lean and fast.
   * Tier-2+ (hot, identified by use_cfg_analysis set before T2/T3 opts):
   * enable full whole-function x64 passes including global linear-scan
   * regalloc, rematerialization, vector SSA, var-home reuse, CFG threading,
   * and PGO-guided i-cache layout — even when PGO fell back to static weights
   * or SLP itself is skipped due to pins/asm. */
  AiwnEnv tenv = aiwn_env_snapshot();
  f->x64_opt_flags |= AIR_X64_OPT_CMOV_COST | AIR_X64_OPT_SHARED_EPILOGUE |
                      AIR_X64_OPT_CALL_AFFINITY | AIR_X64_OPT_STRICT_ALIAS |
                      AIR_X64_OPT_REMAT | AIR_X64_OPT_VAR_HOME_REUSE;
  if (tenv.air_vector_aa)
    f->x64_opt_flags |= AIR_X64_OPT_VECTOR_AA;
  if (f->use_cfg_analysis || f->block_counts || f->branch_prob || f->enable_unroll) {
    f->x64_opt_flags |= AIR_X64_OPT_CFG_THREAD | AIR_X64_OPT_VECTOR_SSA |
                        AIR_X64_OPT_ICACHE_LAYOUT;
    /* Auto-enable switch-aware i-cache layout on non-E2K small-icache ISAs
     * whenever real measured PGO counts are attached to a switched function. */
    if (f->block_counts && f->nswitches > 0 && cert->target != AIR_TARGET_E2K &&
        !f->x64_cfi && !f->x64_debug) {
      f->x64_icache_entry_align = 16;
      f->x64_opt_flags |= AIR_X64_OPT_ICACHE_ELF_ENTRY | AIR_X64_OPT_ICACHE_SWITCH;
    }
    if (tenv.air_icache_exact && f->nb >= 2 && !f->nasms &&
        cert->target != AIR_TARGET_E2K && !f->x64_cfi && !f->x64_debug) {
      f->x64_icache_entry_align = 16;
      f->x64_opt_flags |= AIR_X64_OPT_ICACHE_LAYOUT |
                          AIR_X64_OPT_ICACHE_ELF_ENTRY |
                          AIR_X64_OPT_ICACHE_SWITCH |
                          AIR_X64_OPT_ICACHE_SELECTIVE16 |
                          AIR_X64_OPT_ICACHE_COLD16;
    }
    if (tenv.air_global_regalloc && !f->npins)
      f->x64_opt_flags |= AIR_X64_OPT_GLOBAL_REGALLOC;
  }
  P(f->nasms || f->npins, 0);
  /* Scale SLP packing budget by tier: Tier 1 gets cheap zero-growth packing
   * (4 packs, 64-op window), Tier 2 gets full 16 packs + FMA, Tier 3 gets 32. */
  int is_t2_plus = (f->use_cfg_analysis || f->block_counts || f->branch_prob || f->enable_unroll);
  int is_t3 = (f->loop_vectorize_max_loops >= 8);
#if AIWN_ARCH_X86_64
  {
    int cur_tier = is_t3 ? 3 : (is_t2_plus ? 2 : 1);
    uint64_t fmask = tenv.air_features_set ? tenv.air_features_mask : 0;
    if (fmask && cur_tier >= tenv.air_features_tier) {
      f->x64_opt_flags |= AIR_OPT_FEATURES;
      if (f->x64_opt_flags & AIR_X64_OPT_VECTOR_SSA)
        air_features_set(&f->features, AIR_OPT_FEATURE_VECTOR_SSA, 1);
      DOi(id, AIWN_MIN(AIR_OPT_FEATURE_COUNT, 64u),
          if (fmask & (UINT64_C(1) << id))
            air_features_set(&f->features, (AirOptFeatureId)id, 1));
    }
  }
#endif
  AirSlpFrameCaps fcaps = is_t3
      ? (AirSlpFrameCaps){.max_packs = 32, .window = 512, .max_values = 4096}
      : is_t2_plus
          ? (AirSlpFrameCaps){.max_packs = 16, .window = 512, .max_values = 4096}
          : (AirSlpFrameCaps){.max_packs = 4, .window = 64, .max_values = 1024};
  unsigned cert_bits = AIR_SLP_PLAIN_FRAME | AIR_SLP_LANE_ARITH |
                       (is_t2_plus ? AIR_SLP_FMA_NONTRAPPING : 0u);
  return air_slp_pack_frame_ex(cert->target, f, cert_bits, &fcaps);
}

/* Tier-3-only host hooks. Both are always installed so AIR can report their
 * effect in AirTierPromoteStats, but they are strict no-ops unless the owner
 * asks for them: the Tier-3 bucket must not change default output. */
static unsigned aiwn_tier_jump_thread(void *ctx, AirFunction *f) {
  (void)ctx;
  AiwnEnv env = aiwn_env_snapshot();
  P(!env.air_t3_thread || !f, 0);
  unsigned pruned = 0;
  unsigned rewrites = air_cfg_thread_jumps(f, 64, &pruned);
  return rewrites;
}

static unsigned aiwn_tier_remat(void *ctx, AirFunction *f) {
  (void)ctx;
  AiwnEnv env = aiwn_env_snapshot();
  P(!f, 0);
  /* AIR's rematerialization lives in the x64 allocator, not in a standalone IR
   * pass: request it here (Tier 3 is the JIT's -O3 equivalent) and let the
   * allocator drop spills whose uses can be recomputed. The graph allocator is
   * likewise the -O3 policy in aircc, so it is selected from the same hook. */
  /* Tier-3 is the JIT's aggressive tier: enable rematerialization and
   * AIR_X64_OPT_AGGRESSIVE_AOT by default, with optional graph regalloc. */
  f->heavy_opt = 1;
  f->x64_opt_flags |= AIR_X64_OPT_AGGRESSIVE_AOT;
  if (env.air_t3_remat) f->x64_opt_flags |= AIR_X64_OPT_REMAT;
  if (env.air_graph_regalloc) f->x64_opt_flags |= AIR_X64_OPT_GRAPH_REGALLOC;
  return 0;
}

static void *aiwn_tier_compile_entry(AirTarget target, const AirLower *al,
                                     CHeapCtrl *heap, const char *fn_name,
                                     int has_loop, size_t *total_bytes_out) {
  AirTierDataBlob blobs[128];
  DO(al->ndata,
     const DataItem *d = &al->data[i];
     blobs[i] = (AirTierDataBlob){
         .kind = d->kind,
         .len = d->kind == DK_BYTES ? d->len : 0,
         .align = d->kind == DK_BYTES ? d->align : 1,
         .bytes = d->kind == DK_BYTES ? d->bytes : NULL,
         .user = d->kind == DK_JIT_ENTRY ? (void *)d->misc : NULL,
     });
  AiwnEnv env = aiwn_env_snapshot();
  uint32_t t0 = (uint32_t)env.tier_threshold;
  /* Cross-arch non-LTO profiling (x64 + GUI Talons, arm64, rv64) showed
   * AIR_SCHED_MODE_FAST beats EGRAPH at T2 on both compile latency (-9..-43%)
   * and steady-state runtime (-5..-15%), while E2K uses its own post-RA VLIW
   * scheduler. Keep EGRAPH for explicit Tier-3 (-O3) promotion. */
  int sched_override = env.sched_mode < 0 ? 0
                                          : (env.sched_mode == 0 ? -1 : env.sched_mode);
  int t1_sched = sched_override ? sched_override
               : (target == AIR_TARGET_E2K ? -1 : (int)AIR_SCHED_MODE_FAST);
  int t2_sched = sched_override ? sched_override
               : (target == AIR_TARGET_E2K ? -1 : (int)AIR_SCHED_MODE_FAST);
  int t3_sched = sched_override ? sched_override
               : (target == AIR_TARGET_E2K ? -1 : (int)AIR_SCHED_MODE_EGRAPH);
  /* Growing-record discipline: start from air_tier_config_init() and set every
   * field through the documented accessors (AirTierAbi descriptors included),
   * never by naming a struct member or hand-building the record. */
  AirTierConfig cfg;
  air_tier_config_init(&cfg);
  air_tier_config_set_t0_threshold(&cfg, has_loop ? (t0 >= 8u ? t0 / 4u : 2u) : t0);
  /* Loop functions collect thousands of block-counter samples per call in T1;
   * promoting to T2 after t0/2 (8 calls) cuts T1 live-PGO warmup overhead ~4x
   * while preserving identical T2 PGO branch weights. */
  air_tier_config_set_t1_threshold(&cfg, has_loop ? (t0 >= 8u ? t0 / 2u : 4u) : t0 * 8u);
  if (env.tier_t2_threshold)
    air_tier_config_set_t2_threshold(&cfg, (uint32_t)env.tier_t2_threshold);
  air_tier_config_set_t1_sched_mode(&cfg, t1_sched);
  air_tier_config_set_t2_sched_mode(&cfg, t2_sched);
  air_tier_config_set_t3_sched_mode(&cfg, t3_sched);
  air_tier_config_set_enable_t3(&cfg, (uint8_t)(env.tier3 ? 1 : 0));
  air_tier_config_set_skip_t0(&cfg, (uint8_t)(env.tier_skip_t0 ? 1 : 0));
  air_tier_config_set_name(&cfg, fn_name);
  air_tier_config_set_direct_patch(&cfg, 1);
  air_tier_config_set_enable_live_pgo(&cfg, env.tier_live_pgo ? 0 : -1);
  air_tier_config_set_pgo_profile(&cfg, AiwnPgoUseProfile());
  /* Counted-loop vectorization: defaults to 2 (Tier-2+ only, keeping Tier 1
   * lean and preserving 100% live-PGO counters into Tier 2); 0/1 enables T1+T2;
   * negative disables it for this process. */
  air_tier_config_set_vectorize_loops(&cfg, env.vectorize_loops);
  if (env.vectorize_unroll > 0)
    air_tier_config_set_vectorize_unroll(&cfg, (uint8_t)env.vectorize_unroll);
  if (env.vectorize_max_values > 0)
    air_tier_config_set_vectorize_max_values(&cfg,
                                             (uint16_t)env.vectorize_max_values);
  if (env.tier_diag)
    aiwn_tier_register_diag_atexit();
  air_tier_config_set_slp_certificate(&cfg, aiwn_slp_cert_for(target));

  AirTierTelemetry *telemetry = NULL;
  if (env.tier_telemetry) {
    telemetry = (AirTierTelemetry *)calloc(1, sizeof *telemetry);
    if (telemetry) air_tier_config_set_telemetry(&cfg, telemetry);
  }

  AirTierHost host;
  air_tier_host_init(&host);
  air_tier_host_set_ctx(&host, heap);
  air_tier_host_set_alloc_code(&host, aiwn_tier_alloc_code);
  air_tier_host_set_free_code(&host, aiwn_tier_free_code);
  air_tier_host_set_flush_code(&host, aiwn_tier_flush_code);
  air_tier_host_set_patch_relocs(&host, aiwn_tier_patch_relocs);
  air_tier_host_set_inline_fn(&host, aiwn_tier_inline);
  air_tier_host_set_slp_fn(&host, aiwn_tier_slp);
  air_tier_host_set_jump_thread_fn(&host, aiwn_tier_jump_thread);
  air_tier_host_set_remat_fn(&host, aiwn_tier_remat);
  air_tier_host_set_on_promote(&host, aiwn_tier_on_promote);
  aiwn_tier_last_flush_bytes = 0;
  uint64_t t0_ns0 = aiwn_tier_now_ns();
  /* Pass the full record sizes: the legacy air_tier_compile() prefix-only view
   * would silently drop fields appended after AirTierConfig.abi (vectorize_*),
   * making AIWN_AIR_VECTORIZE* knobs no-ops. */
  AirTierEntry *te = air_tier_compile_ex(target, &al->f, blobs, (size_t)al->ndata,
                                         &cfg, sizeof cfg, &host, sizeof host,
                                         NULL);
  uint64_t t0_ns1 = aiwn_tier_now_ns();
  if (!te) {
    free(telemetry);
    return NULL;
  }
  if (t0_ns0 && t0_ns1 > t0_ns0)
    AIWN_STAT_ADD(AIWN_STAT_T0_COMPILE_NS, (int64_t)(t0_ns1 - t0_ns0));
  aiwn_tier_track_entry(heap, te, telemetry, fn_name);
  AIWN_STAT_ADD(AIWN_STAT_TIER0_COMPILES, 1);
  if (total_bytes_out) *total_bytes_out = aiwn_tier_last_flush_bytes;
  return air_tier_entry_code(te);
}
