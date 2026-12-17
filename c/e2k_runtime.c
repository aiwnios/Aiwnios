/* Native e2k64 entry and import publication. The guest stack is not USD
 * (the C data stack), and a C callback must never reuse a suspended guest
 * stack. Cache a guarded mapping per native nesting depth, per thread. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "e2k_runtime.h"
#include "aiwn_asm.h"
#include "aiwn_code_ptr.h"
#include "aiwn_mem.h"
#include "cl_bridge.h"
#include "vendor/air/src/e2k_bridge.h"
#include "vendor/air/src/e2k_encode.h"
#include "vendor/air/src/e2k_thunk.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef struct GuestStack {
  struct GuestStack *next;
  void *mapping;
  size_t size;
  uintptr_t top, lo;
} GuestStack;

static pthread_key_t stack_key;
static pthread_once_t stack_once = PTHREAD_ONCE_INIT;
static _Thread_local GuestStack *stacks, *active_stack;

static void bridge_error(const char *reason) {
  fprintf(stderr, "Aiwnios: e2k bridge: %s\n", reason);
  abort();
}

#if AIR_E2K_PROFILE
/* The process may exit directly from a C import; that path bypasses both
 * entry_end and the main thread's pthread-key destructors. Report *this*
 * thread only, without looking through another thread's live frames. */
void AiwnE2kReportProfile(void) {
  static _Thread_local uint64_t reported;
  AirE2kThread *t = air_e2k_thread();
  const AirE2kProfile *p = &t->stats;
  if (reported == p->entries)
    return;
  reported = p->entries;
  flockfile(stderr);
  fprintf(stderr, "e2k-bridge owner=%" PRIu64 " entries=%" PRIu64
          " callbacks=%" PRIu64 " active_peak=%" PRIu64 " ffi=%" PRIu64
          " ffi_depth_max=%" PRIu64 " ffi_stack_max=%" PRIu64
          " incomplete=%" PRIu64 " saves=%" PRIu64 " task_saves=%" PRIu64
          " jumps=%" PRIu64 " transfers=%" PRIu64 " polls=%" PRIu64
          " stops=%" PRIu64 " switches=%" PRIu64 " fresh=%" PRIu64
          " rebinds=%" PRIu64 " rejected=%" PRIu64 " propagated=%" PRIu64
          " stale=%" PRIu64 " ffi_depth=",
          t->owner, p->entries, p->callbacks, p->active_peak, p->ffi,
          p->ffi_max_depth, p->ffi_max_stack, p->incomplete_walks, p->saves,
          p->task_saves, p->jumps, p->transfers, p->polls, p->stops,
          p->switches, p->fresh, p->rebinds, p->rejected, p->propagated, p->stale);
  int comma = 0;
  for (unsigned i = 0; i <= AIR_E2K_DEPTH_LAST; ++i)
    if (p->depth[i])
      fprintf(stderr, "%s%u%s:%" PRIu64, comma++ ? "," : "", i,
              i == AIR_E2K_DEPTH_LAST ? "+" : "", p->depth[i]);
  fputc('\n', stderr);
  funlockfile(stderr);
}
#endif

static void free_stacks(void *ptr) {
#if AIR_E2K_PROFILE
  AiwnE2kReportProfile();
#endif
  GuestStack *s = ptr;
  while (s) {
    GuestStack *next = s->next;
    munmap(s->mapping, s->size);
    free(s);
    s = next;
  }
}

static void init_stack_key(void) {
#if AIR_E2K_PROFILE
  if (atexit(AiwnE2kReportProfile))
    bridge_error("cannot register bridge profile output");
#endif
  if (pthread_key_create(&stack_key, free_stacks))
    bridge_error("cannot register thread stack cleanup");
}

static GuestStack *entry_stack(void) {
  GuestStack **p = active_stack ? &active_stack->next : &stacks;
  if (!*p) {
    long page = sysconf(_SC_PAGESIZE);
    const size_t usable = 8u << 20;
    if (page <= 0 || usable % (size_t)page)
      bridge_error("unexpected native page size");
    size_t size = usable + 2 * (size_t)page;
    char *mapping = mmap(NULL, size, PROT_NONE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED ||
        mprotect(mapping + page, usable, PROT_READ | PROT_WRITE))
      bridge_error("cannot reserve guest stack");
    GuestStack *s = malloc(sizeof(*s));
    if (!s)
      bridge_error("cannot allocate guest stack descriptor");
    *s = (GuestStack){NULL, mapping, size, (uintptr_t)(mapping + page + usable),
                      (uintptr_t)(mapping + page)};
    *p = s;
    if (p == &stacks) {
      pthread_once(&stack_once, init_stack_key);
      if (pthread_setspecific(stack_key, stacks))
        bridge_error("cannot attach guest stack to thread");
    }
  }
  return *p;
}

static int64_t enter_guest(void *pc, uint64_t fp, size_t n, const int64_t *args) {
  AirE2kThread *t = air_e2k_thread();
  /* A previous callback requested an unwind through this native call.
   * Finish returning to the owning gateway before doing any more work. */
  if (t->pending.pc || t->stop)
    return 0;
  AirE2kEntry e;
  GuestStack *parent = active_stack;
  active_stack = entry_stack();
  if (!air_e2k_entry_begin(&e, t, (uintptr_t)pc, active_stack->top, fp,
                           (uintptr_t)air_e2k_guest_leave, n, args))
    bridge_error("invalid entry point, argument vector or frame");
  e.native_lo = active_stack->lo;
  int64_t result = air_e2k_gateway(&e);
  int status = air_e2k_entry_end(&e);
  active_stack = parent;
  if (status == AIR_E2K_ENTRY_INVALID)
    bridge_error("restore target outside the active native call chain");
  return status == AIR_E2K_ENTRY_DONE ? result : 0;
}

int64_t FFI_CALL_TOS_0(void *pc) {
  return enter_guest(pc, 0, 0, NULL);
}
int64_t FFI_CALL_TOS_1(void *pc, int64_t a) {
  return enter_guest(pc, 0, 1, &a);
}
int64_t FFI_CALL_TOS_2(void *pc, int64_t a, int64_t b) {
  return enter_guest(pc, 0, 2, (int64_t[]){a, b});
}
int64_t FFI_CALL_TOS_3(void *pc, int64_t a, int64_t b, int64_t c) {
  return enter_guest(pc, 0, 3, (int64_t[]){a, b, c});
}
int64_t FFI_CALL_TOS_4(void *pc, int64_t a, int64_t b, int64_t c, int64_t d) {
  return enter_guest(pc, 0, 4, (int64_t[]){a, b, c, d});
}
int64_t FFI_CALL_TOS_CUSTOM_BP(uint64_t bp, void *pc, uint64_t ip) {
  int64_t word = (int64_t)ip;
  return enter_guest(pc, bp, 1, &word);
}

int64_t TempleOS_Call(void (*pc)(void)) {
  return FFI_CALL_TOS_0((void *)pc);
}
int64_t TempleOS_CallN(void (*pc)(void), int64_t argc, int64_t *argv) {
  if (argc < 0)
    bridge_error("negative argument count");
  return enter_guest((void *)pc, 0, (size_t)argc, argv);
}
int64_t TempleOS_CallVaArgs(void (*pc)(void), int64_t argc, int64_t *argv) {
  /* HolyC passes the explicit (argc, argv) pair, not native C varargs. */
  return FFI_CALL_TOS_2((void *)pc, argc, (intptr_t)argv);
}

void *Misc_BP(void) {
  AirE2kEntry *e = air_e2k_thread()->active;
  return e ? (void *)(uintptr_t)e->fp : NULL;
}
void *Misc_Caller(int64_t depth) {
  AirE2kEntry *e = air_e2k_thread()->active;
  if (!e || depth < 0)
    return NULL;
  return (void *)(uintptr_t)air_e2k_caller(e, (size_t)depth, e->sp, e->stack_hi);
}

/* Give this naked import a real C identity distinct from its guest entry.
 * The CIR bridge treats an unbound C address as requiring a native thunk. */
int64_t AiwnE2kTaskSave(void *dest) {
  AirE2kThread *t = air_e2k_thread();
  AirE2kTaskContext pad;
  AIWNIOS_getcontext(&pad.guest);
  pad.owner = t->owner;
  pad.task = t->fs;
  memcpy(dest, &pad, sizeof(pad));
  return 0;
}

void AiwnE2kTaskRestore(int64_t *words) {
  if (!air_e2k_task_restore(air_e2k_thread()->active, (void *)(uintptr_t)words[0],
                            (uint64_t)words[1], (uint64_t)words[2]))
    bridge_error("task restore: wrong owner, native activation or guest stack");
}

int64_t AIWNIOS_makecontext(void *dest, void *pc, void *stack) {
  air_e2k_make_context(dest, (uintptr_t)pc, (uintptr_t)stack);
  return (intptr_t)dest;
}

/* C helpers capture/request a transfer at the guest's last FFI boundary.
 * The HolyC naked imports use guest labels instead, never these C bodies. */
int64_t AIWNIOS_getcontext(void *dest) {
  AirE2kEntry *e = air_e2k_thread()->active;
  if (!e)
    bridge_error("no active guest context to save");
  AirE2kContext ctx = {e->pc, e->sp, e->fp, e->scope, e->stack_hi, {0}};
  memcpy(ctx.g, e->saved_g, sizeof(ctx.g));
  memcpy(dest, &ctx, sizeof(ctx));
  return 0;
}
void AIWNIOS_setcontext(void *src) {
  AirE2kThread *t = air_e2k_thread();
  if (!t->active || t->pending.pc)
    bridge_error("cannot request a second or host-only guest transfer");
  memcpy(&t->pending, src, sizeof(t->pending));
  if (!t->pending.pc || !t->pending.sp)
    bridge_error("invalid saved guest context");
  if (!t->pending.scope)
    t->pending.scope = t->active->scope;
}

/* PrsAddSymbolImpl synchronously registers the return shape before binding
 * this symbol's declarations and export. No per-call map lookup or dynamic
 * dispatch is needed, and other threads have their own binding state. */
static _Thread_local void *void_import;
void AiwnE2kRegisterCImport(void *ptr, int64_t ret_void) {
  void_import = ret_void ? ptr : NULL;
}

void *AiwnE2kMakeThunk(CHeapCtrl *heap, void *ptr, int64_t arity,
                       int native, uint32_t *text_bytes) {
  if (text_bytes)
    *text_bytes = 0;
  if (!ptr)
    return NULL;
  if (arity < 0 || arity > AIR_E2K_ARG_WORDS)
    bridge_error("native imports support zero through eight scalar words");
  unsigned flags = native ? 0 : AIR_E2K_THUNK_STK;
  if (!native && ptr == void_import)
    flags |= AIR_E2K_THUNK_VOID;
  uint8_t bytes[AIR_E2K_THUNK_MAX];
  size_t n = air_e2k_thunk(bytes, sizeof(bytes),
                           (uintptr_t)air_e2k_native_thunk,
                           (uintptr_t)aiwn_publish_code_ptr(ptr),
                           (unsigned)arity, flags);
  if (!n)
    bridge_error("cannot encode native import thunk");
  /* The code heap skips forbidden end-of-page addresses when carving
   * slots. Keep the allocation base intact: A_FREE expects its header
   * immediately below it. Never retry by recycling the same bad slot. */
  void *exec = CL_CodeAlloc(heap, (int64_t)n);
  if (!exec || ((uintptr_t)exec & 7) || air_e2k_target_padding((uintptr_t)exec))
    bridge_error("cannot allocate a safe thunk entry");
  memcpy(CL_CodeWritePtr(exec), bytes, n);
  AIWN_CLEAR_CACHE((char *)exec, (char *)exec + n);
  if (text_bytes)
    *text_bytes = (uint32_t)n; // bounded by AIR_E2K_THUNK_MAX
  return exec;
}

void *AiwnE2kNativeThunk(CHeapCtrl *heap, void *ptr, int64_t arity) {
  return AiwnE2kMakeThunk(heap, ptr, arity, 1, NULL);
}
void *AiwnE2kStackThunk(CHeapCtrl *heap, void *ptr, int64_t arity) {
  return AiwnE2kMakeThunk(heap, ptr, arity, 0, NULL);
}
