#include "aiwn_arch.h"
#include "aiwn_wasm.h"
#include "aiwn_except.h"
#include "aiwn_hash.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include <emscripten.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if AIWN_ARCH_WASM
#  include <stdatomic.h>
extern _Atomic int64_t aiwn_wasm_clock_us;
#endif

extern void *CL_SymValByName(const char *name);
extern int64_t FFI_CALL_TOS_0(void *fptr);
extern int64_t FFI_CALL_TOS_1(void *fptr, int64_t a0);
#include "aiwn_wasm_bundle.h"
#include "wasm_disasm.h"

/* Cross-core task ownership.  Every CTask's context is made on the core that
 * owns it; record that core here so Yield() never hands a task to another
 * worker's JSPI stack map (Emscripten pthreads have separate wasm tables and
 * separate parked-task Maps).  Linear memory is shared, so both workers can
 * read the same table. */
typedef struct {
  int64_t task, core;
} AiwnTaskOwner;
#define AIWN_TASK_OWNER_SLOTS 4096
static AiwnTaskOwner aiwn_task_owners[AIWN_TASK_OWNER_SLOTS];
/* Multiple worker threads insert and query owner slots concurrently; guard the
 * linear-probed table with an acquire/release spinlock so readers never see a
 * partially populated (task without core) slot. */
static int aiwn_task_owners_lock;
static inline void aiwn_owner_lock(void) {
  while (__atomic_exchange_n(&aiwn_task_owners_lock, 1, __ATOMIC_ACQUIRE)) {
    while (__atomic_load_n(&aiwn_task_owners_lock, __ATOMIC_RELAXED))
      __atomic_thread_fence(__ATOMIC_SEQ_CST);
  }
}
static inline void aiwn_owner_unlock(void) {
  __atomic_store_n(&aiwn_task_owners_lock, 0, __ATOMIC_RELEASE);
}
static uint64_t aiwn_owner_hash(int64_t k) {
  uint64_t x = (uint64_t)k;
  x ^= x >> 30;
  x *= 0xbf58476d1ce4e5b9ULL;
  x ^= x >> 27;
  x *= 0x94d049bb133111ebULL;
  return (x ^ x >> 31) & (AIWN_TASK_OWNER_SLOTS - 1);
}
static void aiwn_owner_put(int64_t task, int64_t core) {
  uint64_t i = aiwn_owner_hash(task);
  aiwn_owner_lock();
  for (uint64_t k = 0; k < AIWN_TASK_OWNER_SLOTS; k++) {
    AiwnTaskOwner *o = &aiwn_task_owners[(i + k) & (AIWN_TASK_OWNER_SLOTS - 1)];
    if (!o->task || o->task == task) {
      o->task = task;
      o->core = core;
      break;
    }
  }
  aiwn_owner_unlock();
}
static int64_t aiwn_owner_get2(int64_t task) {
  uint64_t i = aiwn_owner_hash(task);
  int64_t core = -1;
  aiwn_owner_lock();
  for (uint64_t k = 0; k < AIWN_TASK_OWNER_SLOTS; k++) {
    AiwnTaskOwner *o = &aiwn_task_owners[(i + k) & (AIWN_TASK_OWNER_SLOTS - 1)];
    if (!o->task)
      break; /* no entry */
    if (o->task == task) {
      core = o->core;
      break;
    }
  }
  aiwn_owner_unlock();
  return core;
}
static void aiwn_owner_del(int64_t task) {
  if (!task)
    return;
  uint64_t mask = AIWN_TASK_OWNER_SLOTS - 1;
  uint64_t i = aiwn_owner_hash(task);
  aiwn_owner_lock();
  for (uint64_t k = 0; k < AIWN_TASK_OWNER_SLOTS; k++) {
    uint64_t pos = (i + k) & mask;
    if (!aiwn_task_owners[pos].task)
      break;
    if (aiwn_task_owners[pos].task == task) {
      /* Backward-shift deletion keeps linear-probe chains intact with zero
       * tombstones, preventing table exhaustion across >4096 task spawns. */
      uint64_t hole = pos;
      uint64_t cur = (hole + 1) & mask;
      while (aiwn_task_owners[cur].task) {
        uint64_t home = aiwn_owner_hash(aiwn_task_owners[cur].task);
        if (((cur - home) & mask) >= ((cur - hole) & mask)) {
          aiwn_task_owners[hole] = aiwn_task_owners[cur];
          hole = cur;
        }
        cur = (cur + 1) & mask;
      }
      aiwn_task_owners[hole].task = 0;
      aiwn_task_owners[hole].core = 0;
      break;
    }
  }
  aiwn_owner_unlock();
}
static int64_t aiwn_owner_get(int64_t task) {
  int64_t c = aiwn_owner_get2(task);
  return c < 0 ? 0 : c; /* tasks made before multi-core init belong to core 0 */
}
/* Shared-memory copy of the current yield's core ownership.  JS must not
 * call back into wasm from inside the Suspending __aiwn_yield import (that
 * re-enters a stack being suspended), so it reads these two words instead. */
int64_t aiwn_wasm_yield_cores[2];
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmYieldCoresAddress(void) {
  return (int64_t)(uintptr_t)aiwn_wasm_yield_cores;
}
int64_t aiwn_wasm_core_wake[AIWN_WASM_CORE_COUNT];

EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmCoreWakeAddress(void) {
  return (int64_t)(uintptr_t)aiwn_wasm_core_wake;
}
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmTaskCore(int64_t task) {
  return aiwn_owner_get(task);
}
/* Owner core, or -1 when the task has no owner-table entry (JS falls back
 * to the task's Gs->num then, instead of firing that fallback on every
 * core-0 yield). */
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmTaskCore2(int64_t task) {
  return aiwn_owner_get2(task);
}
EMSCRIPTEN_KEEPALIVE void AiwnWasmTaskDel(int64_t task) {
  aiwn_owner_del(task);
}
/* JIT module registry in shared wasm memory (visible to pthread workers,
 * unlike a per-context JS SharedArrayBuffer): [head][pad...][records].
 * Word 0 is the append head offset; records are [base][len][n][bytes].
 * Allocated lazily on first use instead of reserving 64 MiB of static BSS. */
#define AIWN_JIT_REG_SIZE (64 * 1024 * 1024)
static uint8_t *aiwn_jit_reg_ptr = NULL;
static int aiwn_jit_reg_init_lock = 0;
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmJitRegAddress(void) {
  uint8_t *p = __atomic_load_n(&aiwn_jit_reg_ptr, __ATOMIC_ACQUIRE);
  if (p)
    return (int64_t)(uintptr_t)p;
  while (__atomic_exchange_n(&aiwn_jit_reg_init_lock, 1, __ATOMIC_ACQUIRE))
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
  p = __atomic_load_n(&aiwn_jit_reg_ptr, __ATOMIC_RELAXED);
  if (!p) {
    p = (uint8_t *)calloc(1, AIWN_JIT_REG_SIZE);
    __atomic_store_n(&aiwn_jit_reg_ptr, p, __ATOMIC_RELEASE);
  }
  __atomic_store_n(&aiwn_jit_reg_init_lock, 0, __ATOMIC_RELEASE);
  return (int64_t)(uintptr_t)p;
}
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmJitRegSize(void) {
  return AIWN_JIT_REG_SIZE;
}
/* Current core from this thread's Gs (CCPU.num; cores are < 128).  Fs/Gs
 * are TLS, so this is authoritative for the segment calling JS. */
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmCurrentCore(void) {
  void *gs = GetHolyGs();
  int64_t n = gs ? ((int64_t *)gs)[1] : 0;
  return (n >= 0 && n < 128) ? n : 0;
}

/* Diagnostic switch: ?threads=0 restores the old single-core runtime so a
 * browser crash can be bisected without rebuilding. */
EM_JS(int, AiwnWasmThreadsEnabled, (void), {
  return !/(?:^|[?&])threads=0(?:[&#]|$)/.test(
      typeof location !== 'undefined' && location && location.search ? location.search : "") ? 1 : 0;
});

EM_JS(int, AiwnWasmHostCores, (void), {
  if (typeof navigator !== 'undefined' && navigator && navigator.hardwareConcurrency)
    return Math.max(1, Math.min(128, navigator.hardwareConcurrency | 0));
  return 2;
});

EM_JS(void, AiwnWasmSetClipboard, (const char *text), {
  const s = text ? UTF8ToString(Number(text)) : "";
  Module.aiwnClipboardText = s;
  if (typeof navigator !== 'undefined' && navigator && navigator.clipboard &&
      typeof navigator.clipboard.writeText === 'function') {
    try { navigator.clipboard.writeText(s).catch(() => {}); } catch (e) {}
  }
});

EM_JS(int64_t, AiwnWasmGetClipboard, (char *dst, int64_t cap), {
  if (typeof Module.aiwnClipboardText !== 'string')
    return -1n;
  const bytes = new TextEncoder().encode(Module.aiwnClipboardText);
  if (!dst || cap <= 0n)
    return BigInt(bytes.length);
  const maxCopy = Math.min(bytes.length, Number(cap) - 1);
  const out = Number(dst);
  Module.HEAPU8.set(bytes.subarray(0, maxCopy), out);
  Module.HEAPU8[out + maxCopy] = 0;
  return BigInt(maxCopy);
});

EM_JS(int, AiwnWasmAirJitEnabled, (void), {
  return 2;
});

EM_JS(int, AiwnWasmAirLateLink, (const void *ptr, size_t len), {
  try {
    return Module.aiwnLateLink(ptr, len, -1);
  } catch (e) {
    console.error("AIR Wasm module link rejected:", String(e));
    return -1;
  }
});

EM_JS(int, AiwnWasmIsCodePtr, (void *ptr), {
  return Module.aiwnIsCodePtr(ptr);
});

/* worker cores may be asked to call a JIT function compiled after worker
   startup; link it into the worker's table on demand (cached per-thread in
   AiwnWasmFfiTrampoline's `linked_jit` bitset) instead of returning 0. */
EM_JS(int, AiwnWasmLinkWorkerJit, (int64_t idx), {
  const p = Number(idx);
  if (Module.aiwnCodeIndices && Module.aiwnCodeIndices.has(p)) return 1;
  if (Module.aiwnLinkJitAt && Module.aiwnLinkJitAt(p)) {
    if (Module.aiwnCodeIndices) Module.aiwnCodeIndices.add(p);
    return 1;
  }
  return 0;
});

/* AIWN profiler: bridge to Chromium's JS Self-Profiling API (see
 * wasm/runtime_glue.js).  Both wrappers copy a NUL-terminated string into the
 * caller's linear-memory buffer and return its byte length; a negative return
 * means the string is an error message.  Start writes nothing on success.
 * Stop suspends the calling HolyC task through JSPI while the trace settles. */
EM_JS(int64_t, AiwnWasmProfStart, (int64_t dst, int64_t cap), {
  const r = Module.aiwnProfStart();
  const n = Module.aiwnProfCopy(Number(dst), Number(cap), r.text);
  return BigInt(r.ok ? n : -n);
});

EM_ASYNC_JS(int64_t, AiwnWasmProfStop, (int64_t dst, int64_t cap,
                                      int64_t min_hits), {
  const segOwner0 = Module.aiwnSegOwner || 0;
  const r = await Module.aiwnProfStop(Number(min_hits));
  Module.aiwnSegOwner = segOwner0;
  const n = Module.aiwnProfCopy(Number(dst), Number(cap), r.text);
  return BigInt(r.ok ? n : -n);
});

/* Synchronous (non-promising) host call: V8's Error().stack at this boundary
 * still contains the whole generated wasm call chain, which JS maps back to
 * the function names registered for the AOT bundle and JIT modules. */
EM_JS(int64_t, AiwnWasmCallStackJs, (int64_t dst, int64_t cap), {
  const text = Module.aiwnCallStack(32);
  return BigInt(Module.aiwnProfCopy(Number(dst), Number(cap), text));
});

EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmCallStack(int64_t dst, int64_t cap) {
  return AiwnWasmCallStackJs(dst, cap);
}

/* Resolve an image symbol by name through the C table (the HolyC task's
 * hash chain does not contain image functions in RUN mode). */
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmSymVal(const char *name) {
  return (int64_t)(uintptr_t)CL_SymValByName(name);
}

/* The browser and the keyboard task feed the scheduler the same flags.
 * JIT loop latches use this slow path after allowing DOM events to run. */
static uint64_t *aiwn_ctrl_alt_flags_addr(void) {
  static uint64_t *cached;
  if (!cached) {
    void *v = CL_SymValByName("SYS_CTRL_ALT_FLAGS");
    if (v)
      cached = (uint64_t *)v;
  }
  return cached;
}
/* Address of SYS_CTRL_ALT_FLAGS for the JS host: a DOM keydown handler sets
 * the Ctrl-Alt bits directly in shared memory, because a task spinning in
 * `while(1);` never lets the WinMgr/keyboard tasks run to set them. */
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmCtrlAltAddr(void) {
  return (int64_t)(uintptr_t)aiwn_ctrl_alt_flags_addr();
}
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmBreakCheck(void) {
  /* Reset the timer-driven poll flag and epoch timestamp. */
  AiwnWasmTouchYield();
  /* Only the scheduler on the keyboard's core consumes these flags. */
  if (!Fs || AiwnWasmCurrentCore() != 0)
    return 0;
  uint64_t *addr = aiwn_ctrl_alt_flags_addr();
  return addr && (__atomic_load_n(addr, __ATOMIC_RELAXED) & 6);
}

/* Return the immutable module bytes already published in shared memory. */
EM_JS(const uint8_t *, AiwnWasmJitBytes,
      (int64_t index, size_t *len, int64_t *base), {
  const rec = Module.aiwnJitRegFind(Number(index));
  if (!rec) return 0n;
  HEAPU64[Number(len) / 8] = BigInt(rec.bytes.length);
  HEAP64[Number(base) / 8] = BigInt(rec.base);
  return BigInt(rec.bytes.byteOffset);
});

uint8_t *AiwnWasmUfIndex(int64_t index) {
  if (index <= 0 || index > UINT32_MAX)
    return NULL;
  size_t len;
  int64_t base = AiwnWasmBundleBase();
  const uint8_t *mod = AiwnWasmBundleBytes(&len);
  int64_t end = base + AiwnWasmBundleCount();
  if (!mod || index < base || index >= end)
    mod = AiwnWasmJitBytes(index, &len, &base);
  if (!mod)
    return NULL;
  unsigned lead = 0;
  if (mod == AiwnWasmBundleBytes(NULL)) {
    int total_defs = AiwnWasmFuncCount(mod, len);
    int64_t cnt = AiwnWasmBundleCount();
    /* Skip leading in-bundle helpers (e.g. __aiwn_call0..4, __aiwn_calln)
     * placed before guest ordinal 0; trailing __aiwn_init_data accounts for 1. */
    if (total_defs > cnt + 1)
      lead = (unsigned)(total_defs - cnt - 1);
  }
  char *text = AiwnWasmDisasOrdinal(mod, len, lead + (unsigned)(index - base));
  if (!text)
    return NULL;
  size_t out = strlen(text) + 1;
  uint8_t *result = A_MALLOC((int64_t)out, NULL);
  if (result)
    memcpy(result, text, out);
  free(text);
  return result;
}

static void *resolve_generated(void *fptr) {
  return fptr;
}

/* Unresolved extern slots stay 0 until the definition arrives.  Native turns
 * the resulting wild call into a SIGSEGV->throw; WASM has no host signals, so
 * a null callee is the DoNothing no-op (parser.c binds unresolved externs to
 * DoNothing). */
static int aiwn_is_null_callee(void *fptr) {
  return fptr == NULL || fptr == (void *)(uintptr_t)0;
}

static inline int64_t *state_for_task(void *task) {
  return (int64_t *)((char *)task + AIWN_WASM_TASK_CONTEXT_OFFSET);
}

static _Thread_local int64_t aiwn_wasm_single_step;
static _Thread_local int64_t aiwn_wasm_interrupt;

void AiwnWasmSnapshot(void *task, AiwnWasmDebugFrame *out) {
  const int64_t *st = state_for_task(task);
  /* Keep the debugger buffer byte-compatible with WasmState.  KDbg passes it
     directly to TaskContextGetRIP/GetRBP and later restores its first 24 words
     through DebuggerClientSetGreg. */
  memcpy(out, st, sizeof *out);
}

void AiwnWasmDebuggerSetGreg(void *task, int64_t which, int64_t value) {
  int64_t *st = state_for_task(task);
  if (which >= 0 && which < 24)
    st[which] = value;
}

void AiwnWasmDebuggerStart(void *task, void **write_regs_to) {
  AiwnWasmSnapshot(task, (AiwnWasmDebugFrame *)write_regs_to);
  aiwn_wasm_single_step = 0;
}

void AiwnWasmDebuggerEnd(void *task, int64_t wants_singlestep) {
  int64_t *st = state_for_task(task);
  st[AIWN_WASM_STATE_RESUME / 8] = 1;
  aiwn_wasm_single_step = wants_singlestep != 0;
}

int64_t AiwnWasmTaskContextGetRIP(const int64_t *state) {
  return state[AIWN_WASM_STATE_FUNC / 8];
}

int64_t AiwnWasmTaskContextGetRBP(const int64_t *state) {
  return state[AIWN_WASM_STATE_RBP / 8];
}

void AiwnWasmTaskContextSetRIP(int64_t *state, void *function) {
  state[0] = (int64_t)AIWN_WASM_STATE_MAGIC;
  state[AIWN_WASM_STATE_PC / 8] = 0;
  state[AIWN_WASM_STATE_FUNC / 8] = (int64_t)function;
  state[AIWN_WASM_STATE_RESUME / 8] = 1;
}

/* JSPI task stacks.  Every HolyC CTask owns an independent WebAssembly stack:
 * the task is started by calling its entry through WebAssembly.promising, and
 * Yield() suspends that whole stack by awaiting a promise the scheduler
 * resolves when the task is run again.  This is the native per-task-stack
 * model (TempleOS gives each task its own stack), not a continuation
 * polyfill. */
EM_JS(void, AiwnWasmRecordTask, (void *task, void *entry), {
  Module.aiwnTaskEntry.set(Number(task), Number(entry));
});

/* Plain EM_JS, NOT EM_ASYNC_JS: with -sJSPI=1 Emscripten wraps JS imports in
 * WebAssembly.Suspending, so returning this Promise suspends the whole wasm
 * stack natively.  Asyncify (EM_ASYNC_JS / Asyncify.handleAsync) is never used
 * on the task-switch path. */
EM_JS(int64_t, AiwnWasmParkAndWake, (int64_t self, int64_t next), {
  return Module.aiwnWasmYield(self, next);
});

/* Called from generated HolyC: park `self`, hand the CPU to `next`.  Fs is
 * switched before the current stack suspends so the resumed task sees itself;
 * the task that later wakes us does the same for us. */
/* PAUSE for HolyC spin loops (`while (LBts(&lock)) PAUSE`).  WASM has no
 * `pause` instruction; the accepted spinlock hint is a compiler/memory barrier
 * (and, once threads are enabled, `memory.atomic.wait32` becomes usable).  This
 * keeps the loop from being an empty statement without inventing a busy body
 * that the engine would optimise away. */
#include <emscripten/threading.h>
void AiwnWasmPause(void) {
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  /* On the browser main thread, spinning on a C/HolyC lock held by a worker
   * that is blocked on a main-thread-proxied Emscripten syscall (e.g. mmap /
   * sbrk / stdio) deadlocks unless we drain the proxy queue here. */
  if (emscripten_is_main_runtime_thread())
    emscripten_main_thread_process_queued_calls();
}

/* The generated code reads the current continuation-state pointer from a
 * fixed, 16-byte-aligned linear-memory slot (mir-gen-wasm.c WASM_CONTEXT_SLOT).
 * Writing it here keeps task switching entirely inside wasm: no JS promise,
 * no microtask, no WebAssembly.Global shim. */
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmTaskSwitch(int64_t next) {
  int64_t *st = state_for_task((void *)(uintptr_t)next);
  int64_t fn = st[AIWN_WASM_STATE_FUNC / 8];
  if (!fn)
    /* A setjmp-armed continuation has no function stamp: native longjmp
     * resumes inside the same Yield/TaskContextRestore frame, so use the
     * currently executing function as the resume target. */
    fn = state_for_task(Fs)[AIWN_WASM_STATE_FUNC / 8];
  SetHolyFs((void *)(uintptr_t)next);
  return fn;
}

/* Called from JS once when a task first starts; the returned state pointer
 * must be installed into the bundle's resume global before calling its entry. */
/* The bundle's resume global is created during instantiation, so JS publishes
 * this boot-task state pointer immediately afterwards (one-time setup, never
 * in the switch path). */
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmBootContext(void) {
  return (int64_t)(uintptr_t)state_for_task(Fs);
}

EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmCurrentTask(void) {
  return (int64_t)(uintptr_t)GetHolyFs();
}

EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmSetFsTask(int64_t task) {
  SetHolyFs((void *)(uintptr_t)task);
  return (int64_t)(uintptr_t)state_for_task((void *)(uintptr_t)task);
}

/* Keep the existing frame-top cell ABI for MIR and shipped HCRT. The
 * preceding reserved word records the allocated arena's lower bound for AIR. */
#define AIWN_TASK_FRAME_CELL_OFF 2040
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmStkAlloc(int64_t bytes) {
  return (int64_t)(uintptr_t)malloc((size_t)bytes);
}

EMSCRIPTEN_KEEPALIVE void AiwnWasmStkFree(int64_t p) {
  free((void *)(uintptr_t)p);
}

EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmFrameCell(void) {
  int64_t *cell =
      (int64_t *)((char *)state_for_task(GetHolyFs()) + AIWN_TASK_FRAME_CELL_OFF);
  if (!*cell) {
    char *arena = A_MALLOC(0x100000, NULL);
    if (!arena)
      return 0;
    memset(arena + 0x100000 - 8, 0, 8);
    cell[-1] = (int64_t)(uintptr_t)arena;
    *cell = (int64_t)(uintptr_t)arena + 0x100000;
  }
  return (int64_t)(uintptr_t)cell;
}

void AiwnWasmYield(int64_t self, int64_t next) {
  int64_t self_core = AiwnWasmTaskCore(self);
  if (self_core == 0)
    AiwnWasmTouchYield();
  aiwn_wasm_yield_cores[0] = self_core;
  aiwn_wasm_yield_cores[1] = next ? AiwnWasmTaskCore(next) : -1;
  if (next && next != self) {
    int64_t next_core = aiwn_wasm_yield_cores[1];
    if (next_core != self_core) {
      /* Emscripten gives each pthread its own wasm table and its own JS
       * parked-task Map.  Starting a foreign task here would create a second
       * JSPI stack for it (and call a table slot this worker does not have).
       * Bump the owner's shared wake word and keep running instead. */
      if (next_core >= 0 && next_core < AIWN_WASM_CORE_COUNT) {
        __atomic_fetch_add(&aiwn_wasm_core_wake[next_core], 1,
                           __ATOMIC_SEQ_CST);
#ifdef __wasm_atomics__
        __builtin_wasm_memory_atomic_notify(
            (int *)&aiwn_wasm_core_wake[next_core], 1);
#endif
      }
      return;
    }
    SetHolyFs((void *)(uintptr_t)next);
  }
  (void)AiwnWasmParkAndWake(self, next);
}

/* Drive EMMainLoop from JS so the entry point is promise-capable (JSPI).
 * emscripten_set_main_loop would call it through a plain dynCall, which
 * cannot suspend. */
EM_JS(void, AiwnWasmStartMainLoop, (void), {
  Module.aiwnKeepRunning = true;
  const pump = async () => {
    for (;;) {
      /* Each iteration is a fresh pump segment (the Adam boot task's). */
      try { Module.aiwnSegOwner = Number(wasmExports['AiwnWasmAdamTask']()); }
      catch (e) {}
      let quit = 0;
      try {
        quit = await Module._EMMainLoop();
      } catch (e) {
        console.error('AIWN main loop frame error: ' + (e && e.stack ? e.stack : e));
        if (Module.aiwnParked && Module.aiwnParked.size > 0 && Module.aiwnWakeOneOnCore)
          Module.aiwnWakeOneOnCore(0);
        await new Promise(resolve => setTimeout(resolve, 16));
        continue;
      }
      if (quit || !Module.aiwnKeepRunning)
        break;
      await new Promise(resolve => setTimeout(resolve, 0));
    }
  };
  pump().catch(e => {
    console.error('AIWN main loop: ' + (e && e.stack ? e.stack : e));
  });
});

void *AiwnWasmMakeContext(int64_t *state, void *function, void *stack) {
  memset(state, 0, 2048);
  state[0] = (int64_t)AIWN_WASM_STATE_MAGIC;
  state[AIWN_WASM_STATE_FUNC / 8] = (int64_t)function;
  state[AIWN_WASM_STATE_RBP / 8] = (int64_t)stack;
  /* A context is made on the core that owns the task.  CCPU.addr is followed
   * by I64 num, so Gs->num is the TempleOS core number; that decides which
   * worker's JSPI map may start this task later. */
  void *gs = GetHolyGs();
  int64_t core = gs ? ((int64_t *)gs)[1] : 0;
  if (core < 0 || core >= AIWN_WASM_CORE_COUNT)
    core = 0;
  aiwn_owner_put((int64_t)(uintptr_t)((char *)state -
                                      AIWN_WASM_TASK_CONTEXT_OFFSET),
                 core);
  /* Do not start the stack yet: Spawn() still has to publish task->user_data.
     The first switch to this task starts it (Module.aiwnStartTask). */
  AiwnWasmRecordTask((void *)((char *)state - AIWN_WASM_TASK_CONTEXT_OFFSET),
                     function);
  return state;
}

int64_t AiwnWasmTaskContextGetFP(void) {
  return AiwnWasmTaskContextGetRBP(state_for_task(Fs));
}

int64_t AiwnWasmCall(void *function) {
  function = resolve_generated(function);
  if (aiwn_is_null_callee(function))
    return 0;
  if ((uintptr_t)function >= 0x100000ULL || AiwnWasmIsCodePtr(function))
    return ((int64_t (*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,
                         int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,
                         int64_t, int64_t, int64_t, int64_t))function)(
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
  return ((int64_t (*)(void))function)();
}

/* Naked C imports have arbitrary declared signatures (f64 math, pointers,
 * void).  They are leaf calls that never re-enter the bundle, so the JS
 * bridge's typed conversion stays correct and its frames are harmless. */
EM_JS(int64_t, AiwnWasmFfiJs, (int64_t callee, int64_t argc, int64_t a0, int64_t a1,
                              int64_t a2, int64_t a3, int64_t a4, int64_t a5,
                              int64_t a6, int64_t a7, int64_t a8, int64_t a9,
                              int64_t a10, int64_t a11, int64_t a12, int64_t a13,
                              int64_t a14, int64_t a15), {
  return BigInt(Module.aiwnFfiCall(callee, argc, a0, a1, a2, a3, a4, a5, a6,
                                   a7, a8, a9, a10, a11, a12, a13, a14, a15));
});

int64_t AiwnWasmCallArgs(void *function, int64_t argc, int64_t *argv) {
  function = resolve_generated(function);
  if (aiwn_is_null_callee(function))
    return 0;
  /* Function pointers are table indices in Emscripten, including late-linked
     MIR entries.  Keep HolyC's argument array ABI instead of inventing a host
     varargs conversion. */
  int iscode = (AiwnWasmCurrentCore() == 0 &&
                (uintptr_t)function >= 0x100000ULL) ||
               AiwnWasmIsCodePtr(function);
  if (iscode) {
    int64_t a[16] = {0};
    if (argc < 0 || argc > 16)
      throw(*(const uint64_t *)"CallArg");
    for (int64_t i = 0; i < argc; i++)
      a[i] = argv[i];
    return ((int64_t (*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,
                         int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,
                         int64_t, int64_t, int64_t, int64_t))function)(
        a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7],
        a[8], a[9], a[10], a[11], a[12], a[13], a[14], a[15]);
  }
  /* Host callee (C function or JS-library function): real wasm signatures
   * vary (i32/f64 params, void results), so declaring (i64 x argc)->i64
   * at the call site traps with "function signature mismatch" for most of
   * them (emscripten_glUniform2iv is (i64,i32,i64)->i64).  Route through
   * the JS bridge, which reads the slot's declared type and converts;
   * it also dispatches registered STK/naked imports correctly. */
  if (argc < 0 || argc > 16)
    throw(*(const uint64_t *)"CallArg");
  {
    int64_t ha[16] = {0};
    for (int64_t i = 0; i < argc; i++)
      ha[i] = argv[i];
    return AiwnWasmFfiJs((int64_t)(uintptr_t)function, argc, ha[0], ha[1],
                         ha[2], ha[3], ha[4], ha[5], ha[6], ha[7], ha[8],
                         ha[9], ha[10], ha[11], ha[12], ha[13], ha[14],
                         ha[15]);
  }
}

int64_t AiwnWasmAwake(void) {
  return __atomic_exchange_n(&aiwn_wasm_interrupt, 0, __ATOMIC_SEQ_CST) != 0;
}

void AiwnWasmInterrupt(void) {
  __atomic_store_n(&aiwn_wasm_interrupt, 1, __ATOMIC_SEQ_CST);
}

/* Address used by the generated statement-boundary debug poll. */
int64_t *AiwnWasmSingleStepFlag(void) {
  return &aiwn_wasm_single_step;
}

int64_t FFI_CALL_TOS_0(void *fptr) {
  return AiwnWasmCall(fptr);
}
int64_t FFI_CALL_TOS_1(void *fptr, int64_t a0) {
  return AiwnWasmCallArgs(fptr, 1, &a0);
}
int64_t FFI_CALL_TOS_2(void *fptr, int64_t a0, int64_t a1) {
  int64_t argv[] = {a0, a1};
  return AiwnWasmCallArgs(fptr, 2, argv);
}
int64_t FFI_CALL_TOS_3(void *fptr, int64_t a0, int64_t a1, int64_t a2) {
  int64_t argv[] = {a0, a1, a2};
  return AiwnWasmCallArgs(fptr, 3, argv);
}
int64_t FFI_CALL_TOS_4(void *fptr, int64_t a0, int64_t a1, int64_t a2, int64_t a3) {
  int64_t argv[] = {a0, a1, a2, a3};
  return AiwnWasmCallArgs(fptr, 4, argv);
}


/* Late-link a module blob taken from an AOT HCRT image (the shipped-HCRT
   path).  The JS host already links arbitrary bytes for the JIT path. */
EM_JS(int64_t, AiwnWasmLinkImageModuleJs, (void *ptr, int64_t len, int64_t want), {
  return BigInt(Module.aiwnLateLink(Number(ptr), Number(len), Number(want)));
});
int64_t AiwnWasmLinkImageModule(void *ptr, int64_t len) {
  return AiwnWasmLinkImageModuleJs(ptr, len, -1);
}
int64_t AiwnWasmLinkImageModuleAt(void *ptr, int64_t len, int64_t want) {
  return AiwnWasmLinkImageModuleJs(ptr, len, want);
}

/* Instantiate the image's single AOT bundle module.  The module installs its
   functions at `base` and restores its data segment at `data_base`; the host
   grows the table/memory first so instantiation cannot trap. */
EM_ASYNC_JS(int, AiwnWasmLinkBundleJs, (int64_t ptr, int64_t len,
                                         int64_t data_base, int64_t data_len,
                                         int64_t base, int64_t nfuncs), {
  const segOwner0 = Module.aiwnSegOwner || 0;
  const r = await Module.aiwnLinkBundleAsync(Number(ptr), Number(len),
                                             Number(data_base), Number(data_len),
                                             Number(base), Number(nfuncs));
  Module.aiwnSegOwner = segOwner0;
  return r;
});
EM_JS(void, AiwnWasmRegisterCImportJs, (void *fp, const char *name,
                                        int64_t arity, int64_t naked), {
  Module.aiwnCImports = Module.aiwnCImports || new Map();
  const k = Number(fp);
  Module.aiwnCImports.set(k, {arity: Number(arity), naked: !!naked});
  Module.aiwnCImportNames = Module.aiwnCImportNames || new Map();
  Module.aiwnCImportNames.set(k, name ? UTF8ToString(Number(name)) : '?');
});
/* The shipped image's bundle calls C imports through a single imported wasm
 * function (AiwnWasmFfiTrampoline), not through JS.  Keeping the entire
 * bundle -> C -> bundle call chain inside wasm lets V8 suspend it at the
 * task-switch / Emscripten-async boundary without a JS frame in between
 * ("trying to suspend JS frames"), and avoids a stack switch per call.  The
 * registry below records which callees use the STK_* array ABI (arity slots
 * behind one pointer) and which are naked (raw declared parameters). */
#define AIWN_CIMPORT_SLOTS 4096
typedef struct {
  int64_t key; /* Emscripten function pointer == table index; 0 = empty */
  int32_t arity;
  int32_t naked;
  int32_t ret_void;
} AiwnCImportEnt;
static AiwnCImportEnt aiwn_cimport_tab[AIWN_CIMPORT_SLOTS];
static uint64_t aiwn_cimport_mix(uint64_t x) {
  x ^= x >> 30;
  x *= 0xbf58476d1ce4e5b9ULL;
  x ^= x >> 27;
  x *= 0x94d049bb133111ebULL;
  return x ^ x >> 31;
}
static void aiwn_cimport_put(int64_t key, int32_t arity, int32_t naked,
                             int32_t ret_void) {
  uint64_t i = aiwn_cimport_mix((uint64_t)(uintptr_t)key) & (AIWN_CIMPORT_SLOTS - 1);
  for (uint64_t k = 0; k < AIWN_CIMPORT_SLOTS; k++) {
    AiwnCImportEnt *e = &aiwn_cimport_tab[(i + k) & (AIWN_CIMPORT_SLOTS - 1)];
    if (!e->key) {
      e->key = key;
      e->arity = arity;
      e->naked = naked;
      e->ret_void = ret_void;
      return;
    }
    if (e->key == key) {
      e->arity = arity;
      e->naked = naked;
      e->ret_void = ret_void;
      return;
    }
  }
}
static int aiwn_cimport_get(int64_t key, int32_t *arity, int32_t *naked,
                            int32_t *ret_void) {
  uint64_t i = aiwn_cimport_mix((uint64_t)(uintptr_t)key) & (AIWN_CIMPORT_SLOTS - 1);
  for (uint64_t k = 0; k < AIWN_CIMPORT_SLOTS; k++) {
    AiwnCImportEnt *e = &aiwn_cimport_tab[(i + k) & (AIWN_CIMPORT_SLOTS - 1)];
    if (!e->key)
      return 0;
    if (e->key == key) {
      *arity = e->arity;
      *naked = e->naked;
      *ret_void = e->ret_void;
      return 1;
    }
  }
  return 0;
}

/* Fast direct-indexed dispatch table for host C imports (Emscripten function
 * table indices are small, < 4096).  Packed uint16_t:
 *   bit 0:      found
 *   bit 1:      ret_void (for STK_* wrappers)
 *   bits 2..4:  naked signature tag (0=STK, 1=f64(f64), 2=f64(f64,f64),
 *               3=i64(void), 4=i64(void*), 5=i64(void*,i64,i64*), 7=JS fallback)
 *   bits 5..9:  fast_op (inline hot STK_* dispatch bypassing stk[16] + call_indirect)
 *   bits 10..14: clamped_arity (0..16, only populate needed stk[] slots) */
enum {
  AIWN_NAKED_STK = 0,
  AIWN_NAKED_F64_1 = 1,
  AIWN_NAKED_F64_2 = 2,
  AIWN_NAKED_I64_0 = 3,
  AIWN_NAKED_I64_1 = 4,
  AIWN_NAKED_I64_3 = 5,
  AIWN_NAKED_JS = 7
};
enum {
  AIWN_FAST_NONE = 0,
  AIWN_FAST_FS,
  AIWN_FAST_GS,
  AIWN_FAST_SET_FS,
  AIWN_FAST_PAUSE,
  AIWN_FAST_MP_AWAKE,
  AIWN_FAST_GET_TICKS,
  AIWN_FAST_GET_TICKS_HP,
  AIWN_FAST_MALLOC,
  AIWN_FAST_CALLOC,
  AIWN_FAST_FREE,
  AIWN_FAST_MSIZE,
  AIWN_FAST_STRNEW,
  AIWN_FAST_MEMCPY,
  AIWN_FAST_MEMSET,
  AIWN_FAST_MEMSET_U32,
  AIWN_FAST_STRLEN,
  AIWN_FAST_STRCMP
};
#define AIWN_CIMPORT_FAST_CAP 4096
static uint16_t aiwn_cimport_fast[AIWN_CIMPORT_FAST_CAP];

static uint8_t aiwn_classify_stk_op(const char *name) {
  if (!name)
    return AIWN_FAST_NONE;
  if (!strcmp(name, "Fs"))
    return AIWN_FAST_FS;
  if (!strcmp(name, "Gs"))
    return AIWN_FAST_GS;
  if (!strcmp(name, "SetFs"))
    return AIWN_FAST_SET_FS;
  if (!strcmp(name, "AiwnWasmPause"))
    return AIWN_FAST_PAUSE;
#if AIWN_ARCH_WASM
  if (!strcmp(name, "MPAwake"))
    return AIWN_FAST_MP_AWAKE;
  if (!strcmp(name, "__GetTicks"))
    return AIWN_FAST_GET_TICKS;
  if (!strcmp(name, "__GetTicksHP"))
    return AIWN_FAST_GET_TICKS_HP;
  if (!strcmp(name, "__MAlloc"))
    return AIWN_FAST_MALLOC;
  if (!strcmp(name, "__CAlloc"))
    return AIWN_FAST_CALLOC;
  if (!strcmp(name, "Free"))
    return AIWN_FAST_FREE;
  if (!strcmp(name, "MSize"))
    return AIWN_FAST_MSIZE;
  if (!strcmp(name, "__StrNew"))
    return AIWN_FAST_STRNEW;
  if (!strcmp(name, "MemCpy"))
    return AIWN_FAST_MEMCPY;
  if (!strcmp(name, "MemSet"))
    return AIWN_FAST_MEMSET;
  if (!strcmp(name, "MemSetU32"))
    return AIWN_FAST_MEMSET_U32;
  if (!strcmp(name, "StrLen"))
    return AIWN_FAST_STRLEN;
  if (!strcmp(name, "StrCmp"))
    return AIWN_FAST_STRCMP;
#endif
  return AIWN_FAST_NONE;
}

static uint8_t aiwn_classify_naked(const char *name) {
  if (!name)
    return AIWN_NAKED_JS;
  if (!strcmp(name, "CL_Sin") || !strcmp(name, "CL_Cos") ||
      !strcmp(name, "CL_Tan") || !strcmp(name, "CL_Atan") ||
      !strcmp(name, "Sin") || !strcmp(name, "Cos") || !strcmp(name, "Tan") ||
      !strcmp(name, "ASin") || !strcmp(name, "ACos") || !strcmp(name, "ATan") ||
      !strcmp(name, "Exp") || !strcmp(name, "Ln") || !strcmp(name, "Log2") ||
      !strcmp(name, "Log10") || !strcmp(name, "Pow10") ||
      !strcmp(name, "Sqrt") || !strcmp(name, "Round") ||
      !strcmp(name, "Floor") || !strcmp(name, "Ceil"))
    return AIWN_NAKED_F64_1;
  if (!strcmp(name, "CL_Pow") || !strcmp(name, "Pow") || !strcmp(name, "Arg"))
    return AIWN_NAKED_F64_2;
  if (!strcmp(name, "GetRBP"))
    return AIWN_NAKED_I64_0;
  if (!strcmp(name, "Call"))
    return AIWN_NAKED_I64_1;
  if (!strcmp(name, "CallArgs"))
    return AIWN_NAKED_I64_3;
  return AIWN_NAKED_JS;
}

__attribute__((noinline))
void AiwnWasmRegisterCImport(void *fun_ptr, const char *name, int64_t arity,
                             int64_t naked, int64_t ret_void) {
  if (fun_ptr) {
    volatile uintptr_t vidx = (uintptr_t)fun_ptr;
    uint64_t idx = (uint64_t)vidx;
    aiwn_cimport_put((int64_t)idx, (int32_t)arity, (int32_t)naked,
                     (int32_t)ret_void);
    if (idx < AIWN_CIMPORT_FAST_CAP) {
      uint8_t nsig = naked ? aiwn_classify_naked(name) : AIWN_NAKED_STK;
      uint8_t fop = (!naked) ? aiwn_classify_stk_op(name) : AIWN_FAST_NONE;
      uint16_t carity = (arity >= 0 && arity <= 16) ? (uint16_t)arity : 16u;
      aiwn_cimport_fast[idx] =
          (uint16_t)(1u | (ret_void ? 2u : 0u) | ((uint16_t)(nsig & 7u) << 2) |
                     ((uint16_t)(fop & 31u) << 5) | ((carity & 31u) << 10));
    }
  }
  AiwnWasmRegisterCImportJs(fun_ptr, name, arity, naked);
}

/* Uniform-ABI entry point imported by the AOT bundle.  The signature matches
 * the emitter's __aiwn_ffi call exactly. */
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmFfiTrampoline(
    int64_t callee, int64_t argc, int64_t a0, int64_t a1, int64_t a2, int64_t a3,
    int64_t a4, int64_t a5, int64_t a6, int64_t a7, int64_t a8, int64_t a9,
    int64_t a10, int64_t a11, int64_t a12, int64_t a13, int64_t a14, int64_t a15) {
  if (!callee)
    return 0; /* unresolved extern: native DoNothing */
  uint64_t ucallee = (uint64_t)callee;
  /* Fast path 1: generated bundle/JIT code (>= 0x100000) uses the uniform
   * 16xi64->i64 ABI directly — no hash lookup, no argv copy, no JS bridge.
   * On Core 1 (pthread worker), JIT slots (>= bundle_base + bundle_count)
   * may not yet be late-linked into this worker's wasmTable, so ask
   * AiwnWasmIsCodePtr to late-link them first. */
  if (ucallee >= 0x100000ULL) {
    if (AiwnWasmCurrentCore() != 0) {
      uint64_t bend = (uint64_t)(AiwnWasmBundleBase() + AiwnWasmBundleCount());
      if (ucallee >= bend) {
        static _Thread_local uint64_t linked_jit[256]; /* 16384 JIT slots */
        uint64_t rel = ucallee - bend;
        int cached = rel < 16384 && (linked_jit[rel >> 6] & (1ULL << (rel & 63)));
        if (!cached) {
          if (!AiwnWasmLinkWorkerJit((int64_t)ucallee))
            return 0;
          if (rel < 16384)
            linked_jit[rel >> 6] |= 1ULL << (rel & 63);
        }
      }
    }
    return ((int64_t (*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,
                         int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,
                         int64_t, int64_t, int64_t, int64_t))(uintptr_t)ucallee)(
        a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15);
  }
  /* Fast path 2: direct-indexed table lookup for registered C imports. */
  if (ucallee < AIWN_CIMPORT_FAST_CAP) {
    uint16_t tag = aiwn_cimport_fast[ucallee];
    if (tag & 1u) {
      uint8_t nsig = (uint8_t)((tag >> 2) & 7u);
      if (nsig == AIWN_NAKED_STK) {
        uint8_t fop = (uint8_t)((tag >> 5) & 31u);
        switch (fop) {
        case AIWN_FAST_FS:
          return (int64_t)(uintptr_t)GetHolyFs();
        case AIWN_FAST_GS:
          return (int64_t)(uintptr_t)GetHolyGs();
        case AIWN_FAST_SET_FS:
          SetHolyFs((void *)(uintptr_t)a0);
          return 0;
        case AIWN_FAST_PAUSE:
          AiwnWasmPause();
          return 0;
#if AIWN_ARCH_WASM
        case AIWN_FAST_MP_AWAKE:
          MPAwake(a0);
          return 0;
        case AIWN_FAST_GET_TICKS:
          return atomic_load_explicit(&aiwn_wasm_clock_us,
                                      memory_order_relaxed) /
                 1000;
        case AIWN_FAST_GET_TICKS_HP:
          return atomic_load_explicit(&aiwn_wasm_clock_us,
                                      memory_order_relaxed);
        case AIWN_FAST_MALLOC:
          return (int64_t)(uintptr_t)__AIWNIOS_MAlloc(a0,
                                                      (void *)(uintptr_t)a1);
        case AIWN_FAST_CALLOC:
          return (int64_t)(uintptr_t)__AIWNIOS_CAlloc(a0,
                                                      (void *)(uintptr_t)a1);
        case AIWN_FAST_FREE:
          __AIWNIOS_Free((void *)(uintptr_t)a0);
          return 0;
        case AIWN_FAST_MSIZE:
          return MSize((void *)(uintptr_t)a0);
        case AIWN_FAST_STRNEW:
          return (int64_t)(uintptr_t)__AIWNIOS_StrDup(
              (char *)(uintptr_t)a0, (void *)(uintptr_t)a1);
        case AIWN_FAST_MEMCPY:
          return (int64_t)(uintptr_t)memmove((void *)(uintptr_t)a0,
                                             (const void *)(uintptr_t)a1,
                                             (size_t)a2);
        case AIWN_FAST_MEMSET:
          return (int64_t)(uintptr_t)memset((void *)(uintptr_t)a0, (int)a1,
                                            (size_t)a2);
        case AIWN_FAST_MEMSET_U32: {
          int32_t *dst = (int32_t *)(uintptr_t)a0;
          int32_t val = (int32_t)a1;
          for (int64_t i = 0; i < a2; i++)
            dst[i] = val;
          return a0;
        }
        case AIWN_FAST_STRLEN:
          return (int64_t)strlen((const char *)(uintptr_t)a0);
        case AIWN_FAST_STRCMP:
          return (int64_t)strcmp((const char *)(uintptr_t)a0,
                                 (const char *)(uintptr_t)a1);
#endif
        default:
          break;
        }
        /* Only materialize the declared arity slots onto the shadow stack
         * (e.g. 4 words for UpdateScreen instead of all 16 words). */
        int64_t stk[16];
        uint8_t n = (uint8_t)((tag >> 10) & 31u);
        switch (n) {
        case 16: stk[15] = a15; /* fall through */
        case 15: stk[14] = a14; /* fall through */
        case 14: stk[13] = a13; /* fall through */
        case 13: stk[12] = a12; /* fall through */
        case 12: stk[11] = a11; /* fall through */
        case 11: stk[10] = a10; /* fall through */
        case 10: stk[9] = a9;   /* fall through */
        case 9: stk[8] = a8;    /* fall through */
        case 8: stk[7] = a7;    /* fall through */
        case 7: stk[6] = a6;    /* fall through */
        case 6: stk[5] = a5;    /* fall through */
        case 5: stk[4] = a4;    /* fall through */
        case 4: stk[3] = a3;    /* fall through */
        case 3: stk[2] = a2;    /* fall through */
        case 2: stk[1] = a1;    /* fall through */
        case 1: stk[0] = a0;    /* fall through */
        case 0: break;
        }
        int64_t p = (int64_t)(uintptr_t)stk;
        if (tag & 2u) {
          ((void (*)(int64_t))(uintptr_t)ucallee)(p);
          return 0;
        }
        return ((int64_t (*)(int64_t))(uintptr_t)ucallee)(p);
      }
      if (nsig == AIWN_NAKED_F64_1) {
        double d0;
        memcpy(&d0, &a0, sizeof d0);
        double r = ((double (*)(double))(uintptr_t)ucallee)(d0);
        int64_t rv;
        memcpy(&rv, &r, sizeof rv);
        return rv;
      }
      if (nsig == AIWN_NAKED_F64_2) {
        double d0, d1;
        memcpy(&d0, &a0, sizeof d0);
        memcpy(&d1, &a1, sizeof d1);
        double r = ((double (*)(double, double))(uintptr_t)ucallee)(d0, d1);
        int64_t rv;
        memcpy(&rv, &r, sizeof rv);
        return rv;
      }
      if (nsig == AIWN_NAKED_I64_0)
        return ((int64_t (*)(void))(uintptr_t)ucallee)();
      if (nsig == AIWN_NAKED_I64_1)
        return ((int64_t (*)(void *))(uintptr_t)ucallee)((void *)(uintptr_t)a0);
      if (nsig == AIWN_NAKED_I64_3)
        return ((int64_t (*)(void *, int64_t, int64_t *))(uintptr_t)ucallee)(
            (void *)(uintptr_t)a0, a1, (int64_t *)(uintptr_t)a2);
      return AiwnWasmFfiJs(callee, argc, a0, a1, a2, a3, a4, a5, a6, a7,
                           a8, a9, a10, a11, a12, a13, a14, a15);
    }
  }
  int64_t argv[16] = {a0, a1, a2, a3, a4, a5, a6, a7,
                      a8, a9, a10, a11, a12, a13, a14, a15};
  int32_t arity = 0, naked = 0, ret_void = 0;
  int found = aiwn_cimport_get(callee, &arity, &naked, &ret_void);
  if (!found)
    return AiwnWasmCallArgs((void *)(uintptr_t)callee, argc, argv);
  if (naked)
    return AiwnWasmFfiJs(callee, argc, a0, a1, a2, a3, a4, a5, a6, a7,
                         a8, a9, a10, a11, a12, a13, a14, a15);
  int64_t p = (int64_t)(uintptr_t)argv;
  if (ret_void) {
    ((void (*)(int64_t))(uintptr_t)ucallee)(p);
    return 0;
  }
  return ((int64_t (*)(int64_t))(uintptr_t)ucallee)(p);
}

EM_JS(void, AiwnWasmFuncNameJs, (int64_t idx, const char *name), {
  Module.aiwnBundleNames = Module.aiwnBundleNames || new Map();
  Module.aiwnBundleNames.set(Number(idx), name ? UTF8ToString(Number(name)) : '?');
});
void AiwnWasmRegisterFuncName(int64_t idx, const char *name) {
  AiwnWasmFuncNameJs(idx, name);
}

EM_JS(void, AiwnWasmDoldocSlotJs, (int64_t addr), {
  Module.aiwnDoldocSlot = Number(addr);
});
void AiwnWasmDoldocSlot(int64_t addr) {
  AiwnWasmDoldocSlotJs(addr);
}
int AiwnWasmLinkBundle(void *ptr, int64_t len, int64_t data_base,
                       int64_t data_len, int64_t base, int64_t nfuncs) {
  return AiwnWasmLinkBundleJs((int64_t)(uintptr_t)ptr, len, data_base, data_len,
                              base, nfuncs);
}

/* AOT absolute data lives in this BSS array.  Its address is fixed by the main
   module's layout, so the build process and the image-loading process agree on
   every address the generated code has baked in. */
#define AIWN_WASM_DATA_ARENA_SIZE (64u << 20)
unsigned char aiwn_wasm_data_arena[AIWN_WASM_DATA_ARENA_SIZE]
    __attribute__((aligned(16)));
static size_t aiwn_wasm_data_used;

void *AiwnWasmDataBase(void) { return aiwn_wasm_data_arena; }
size_t AiwnWasmDataUsed(void) { return aiwn_wasm_data_used; }
/* Start of the image currently being written.  The arena is bump-only: an
   earlier AOT compile in the same process may still be executing, so a later
   image must never rewind over its data. */
static size_t aiwn_wasm_data_start;
void AiwnWasmDataMark(void) { aiwn_wasm_data_start = aiwn_wasm_data_used; }
size_t AiwnWasmDataStart(void) { return aiwn_wasm_data_start; }

void *AiwnWasmDataAlloc(size_t n) {
  size_t off = (aiwn_wasm_data_used + 15u) & ~(size_t)15u;
  if (off + n > sizeof aiwn_wasm_data_arena) {
    fprintf(stderr, "AIWN FATAL: AOT data arena exhausted (%zu + %zu > %zu)\n",
            off, n, sizeof aiwn_wasm_data_arena);
    abort();
  }
  memset(aiwn_wasm_data_arena + off, 0, n);
  aiwn_wasm_data_used = off + n;
  return aiwn_wasm_data_arena + off;
}

void AiwnWasmDataLoad(size_t start, const void *src, size_t n) {
  if (start + n > sizeof aiwn_wasm_data_arena) {
    fprintf(stderr, "AIWN FATAL: image data arena out of range (%zu+%zu)\n",
            start, n);
    abort();
  }
  memcpy(aiwn_wasm_data_arena + start, src, n);
  if (start + n > aiwn_wasm_data_used)
    aiwn_wasm_data_used = start + n;
}

int64_t FFI_CALL_TOS_0_FEW_INSTS(void *fptr, int64_t iterations) {
  /* JSPI resumes a suspended generated activation in place, so there is no
     saved continuation to re-enter here; `iterations` only bounds native
     interpreters.  A yielded/longjmped function still reports its magic
     result so callers that loop can tell "unfinished" from "done". */
  (void)iterations;
  int64_t result = AiwnWasmCall(resolve_generated(fptr));
  return result == AIWN_WASM_YIELD_RESULT || result == AIWN_WASM_LONGJMP_RESULT;
}

void *Misc_Caller(int64_t c) {
  const int64_t *st = state_for_task(Fs);
  /* The generated debugger snapshot has an exact continuation and optional
     native frame pointer.  Do not invent C return addresses as HolyC frames. */
  if (c <= 0)
    return (void *)(uintptr_t)st[AIWN_WASM_STATE_FUNC / 8];
  if (st[AIWN_WASM_STATE_RBP / 8])
    return (void *)(uintptr_t)st[AIWN_WASM_STATE_RBP / 8];
  return NULL;
}

/* ------------------------------------------------------------------ */
/* Core pthreads.  Emscripten shares linear memory (and the AOT image in
 * it) with pthread workers, but each worker instantiates the main wasm
 * module separately and therefore has its own function table and its own
 * copy of the pre-js JS Maps.  The worker re-instantiates the image's AOT
 * bundle into its own table and rebuilds the small JS registries from
 * snapshots in shared memory. */
typedef struct {
  int64_t ptr, len, base, nfuncs;
} AiwnWasmBundleDesc;
static AiwnWasmBundleDesc aiwn_wasm_bundle_desc;
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmBundleDescAddress(void) {
  size_t len = 0;
  uint8_t *p = AiwnWasmBundleBytes(&len);
  aiwn_wasm_bundle_desc.ptr = (int64_t)(uintptr_t)p;
  aiwn_wasm_bundle_desc.len = (int64_t)len;
  aiwn_wasm_bundle_desc.base = AiwnWasmBundleBase();
  aiwn_wasm_bundle_desc.nfuncs = AiwnWasmBundleCount();
  return (int64_t)(uintptr_t)&aiwn_wasm_bundle_desc;
}

#define AIWN_CIMPORT_DUMP_WORDS 4096
static int64_t aiwn_cimport_dump[AIWN_CIMPORT_DUMP_WORDS];
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmCImportBufAddress(void) {
  return (int64_t)(uintptr_t)aiwn_cimport_dump;
}
/* Four words per entry: table index, arity, naked, returns-void. */
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmCImportDump(int64_t dst, int64_t cap) {
  int64_t *out = (int64_t *)(uintptr_t)dst;
  int64_t n = 0;
  if (!out || cap < 4)
    return 0;
  for (int i = 0; i < AIWN_CIMPORT_SLOTS; i++) {
    AiwnCImportEnt *e = &aiwn_cimport_tab[i];
    if (!e->key || n + 4 > cap)
      continue;
    out[n++] = e->key;
    out[n++] = e->arity;
    out[n++] = e->naked;
    out[n++] = e->ret_void;
  }
  return n / 4;
}

EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmAdamTask(void) {
  void *v = CL_SymValByName("adam_task");
  return v ? *(int64_t *)v : 0;
}

/* Called at the top of a core pthread.  Emscripten already enters pthread
 * functions through WebAssembly.promising (Asyncify.makeAsyncFunction), so
 * the HolyC seth task can suspend in AiwnWasmYield on this worker too. */
EM_JS(void, AiwnWasmCoreSetup, (void *fp, int64_t core, void *fs), {
  if (!ENVIRONMENT_IS_PTHREAD)
    return;
  Module.aiwnSetupCoreWorker(Number(core), BigInt(fs));
});

/* ---- WebAssembly bit-string operations (Bt/Btc/Btr/Bts & atomic LB*) ---- */
static inline uint32_t *wasm_bit_addr(void *_ptr, int64_t bit,
                                      uint32_t *mask_out) {
  uintptr_t addr = (uintptr_t)_ptr;
  uintptr_t aligned = addr & ~(uintptr_t)3u;
  int64_t b = bit + (int64_t)((addr - aligned) * 8u);
  int64_t word_off = b >> 5;
  *mask_out = 1u << (uint32_t)(b & 31);
  return (uint32_t *)aligned + word_off;
}

int64_t Bt(void *_ptr, int64_t bit) {
  uint32_t mask;
  uint32_t *ptr = wasm_bit_addr(_ptr, bit, &mask);
  return !!(__atomic_load_n(ptr, __ATOMIC_SEQ_CST) & mask);
}
int64_t Btc(void *_ptr, int64_t bit) {
  uint32_t mask;
  uint32_t *ptr = wasm_bit_addr(_ptr, bit, &mask);
  int64_t ret = !!(*ptr & mask);
  *ptr ^= mask;
  return ret;
}
int64_t Btr(void *_ptr, int64_t bit) {
  uint32_t mask;
  uint32_t *ptr = wasm_bit_addr(_ptr, bit, &mask);
  int64_t ret = !!(*ptr & mask);
  *ptr &= ~mask;
  return ret;
}
int64_t Bts(void *_ptr, int64_t bit) {
  uint32_t mask;
  uint32_t *ptr = wasm_bit_addr(_ptr, bit, &mask);
  int64_t ret = !!(*ptr & mask);
  *ptr |= mask;
  return ret;
}
int64_t LBt(void *_ptr, int64_t bit) {
  uint32_t mask;
  uint32_t *ptr = wasm_bit_addr(_ptr, bit, &mask);
  return !!(__atomic_load_n(ptr, __ATOMIC_SEQ_CST) & mask);
}
int64_t LBtc(void *_ptr, int64_t bit) {
  uint32_t mask;
  uint32_t *ptr = wasm_bit_addr(_ptr, bit, &mask);
  return !!(__atomic_fetch_xor(ptr, mask, __ATOMIC_SEQ_CST) & mask);
}
int64_t LBtr(void *_ptr, int64_t bit) {
  uint32_t mask;
  uint32_t *ptr = wasm_bit_addr(_ptr, bit, &mask);
  return !!(__atomic_fetch_and(ptr, ~mask, __ATOMIC_SEQ_CST) & mask);
}
int64_t LBts(void *_ptr, int64_t bit) {
  uint32_t mask;
  uint32_t *ptr = wasm_bit_addr(_ptr, bit, &mask);
  return !!(__atomic_fetch_or(ptr, mask, __ATOMIC_SEQ_CST) & mask);
}
