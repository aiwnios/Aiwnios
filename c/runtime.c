/* Core C runtime helpers: task bootstrap, host exception pads, symbol lookup,
 * and cached environment toggles. */
#include "aiwn_arch.h"
#include "aiwn_asm.h"
#include "aiwn_except.h"
#include "aiwn_hash.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include "aiwn_que.h"
#if AIWN_ARCH_E2K
#  include "e2k_runtime.h"
#  include "e2k_bridge.h"
#else
#  include <setjmp.h>
#endif
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Task bootstrap ----------------------------------------------------- */
_Thread_local struct CTask *Fs;

void TaskExit(void) {
  exit(0);
}

void TaskInit(CTask *task, void *addr, int64_t stk_sz) {
  if (!stk_sz)
    stk_sz = 512 * (1 << 9);
  memset(task, 0, sizeof(CTask));
  task->heap = HeapCtrlInit(NULL, task, 0);
  task->code_heap = HeapCtrlInit(NULL, task, 1);
#if AIWN_ARCH_WASM
  /* HolyC code reads CTask through its own class layout: code_heap at +32 and
   * data_heap at +40.  Publish both heaps at those offsets for guest MAlloc(). */
  *(CHeapCtrl **)((char *)task + 32) = task->code_heap;
  *(CHeapCtrl **)((char *)task + 40) = task->heap;
#endif
  task->except = A_MALLOC(sizeof(CQue), task);
  task->stack = A_MALLOC(stk_sz, task);
  QueInit(task->except);
  CExcept *except = A_MALLOC(sizeof(CExcept), task);
#if !AIWN_ARCH_WASM
  AIWNIOS_makecontext(
      &task->ctx, addr,
      (void *)(~(uintptr_t)0xf &
               ((uintptr_t)task->stack + (uintptr_t)MSize(task->stack))));
#endif
  QueIns(&except->base, task->except);
  task->hash_table = HashTableNew();
  if (Fs && Fs != task)
    HashTableChain(task->hash_table, Fs->hash_table);
}

/* ---- Host exception pads ------------------------------------------------ */
#if !AIWN_ARCH_E2K
jmp_buf *__enter_try(void) {
  CExcept *ex = A_MALLOC(sizeof(CExcept), Fs);
  QueIns(&ex->base, Fs->except->last);
  Fs->catch_except = 0;
  return &ex->ctx;
}

jmp_buf *__throw(uint64_t code) {
  Fs->except_ch = code;
  Fs->catch_except = 0;
  /* With no active try, except->last is the sentinel itself: unlinking it
   * would corrupt the queue and read garbage as a jmp_buf. */
  if (Fs->except->last == Fs->except)
    abort();
  CExcept *ex = (CExcept *)Fs->except->last;
  QueRem(&ex->base);
  memcpy(Fs->throw_pad, ex->ctx, sizeof(ex->ctx));
  A_FREE(ex);
  return &Fs->throw_pad;
}

void AIWNIOS_ExitCatch(void) {
  if (Fs->catch_except) {
    Fs->catch_except = 0;
  } else {
    throw(Fs->except_ch);
  }
}

int64_t AIWNIOS_enter_try(void) {
  return !setjmp(*__enter_try());
}
#else
int AiwnE2kTryThrow(uint64_t code) {
  AirE2kThread *t = air_e2k_thread();
  if (!t->active || !Fs || !Fs->hash_table)
    return 0;
  if (t->pending.pc || t->stop)
    return 1;
  CHashExport *handler =
      (CHashExport *)HashFind("throw", Fs->hash_table, HTT_EXPORT_SYS_SYM, 1);
  if (!handler || !handler->val)
    return 0;
  /* HolyC throw() copies its pad before freeing the handler.  The inner
   * gateway retires first; the outer C import returns immediately so its own
   * gateway resumes the saved guest PC. */
  FFI_CALL_TOS_2(handler->val, code, 0);
  if (t->pending.pc || t->stop)
    return 1;
  fprintf(stderr, "Aiwnios: e2k guest throw returned without an exception pad\n");
  abort();
}
#endif

void AIWNIOS_throw(uint64_t c) {
  static _Thread_local CHashExport *exp;
  if (!exp)
    exp = (CHashExport *)HashFind("throw", Fs->hash_table, HTT_EXPORT_SYS_SYM, 1);
  if (exp && exp->val)
    FFI_CALL_TOS_1(exp->val, c);
  fprintf(stderr, "AIWNIOS_throw(%.8s) with no throw handler\n", (char *)&c);
  abort();
}

/* ---- Nearest-symbol lookup ---------------------------------------------- */
typedef struct WhichFunState {
  char *fptr;
  int64_t best_dist;
  CHash *best;
} WhichFunState;

static void which_fun_cb(CHash *h, void *ud) {
  WhichFunState *st = ud;
  int64_t dist;
  if (h->type & HTT_FUN) {
    CHashFun *fun = (CHashFun *)h;
    if ((char *)fun->fun_ptr <= st->fptr) {
      dist = st->fptr - (char *)fun->fun_ptr;
      if (dist < st->best_dist) {
        st->best = h;
        st->best_dist = dist;
      }
    }
  }
  if (h->type & HTT_EXPORT_SYS_SYM) {
    CHashExport *exp = (CHashExport *)h;
    if ((char *)exp->val <= st->fptr) {
      dist = st->fptr - (char *)exp->val;
      if (dist < st->best_dist) {
        st->best = h;
        st->best_dist = dist;
      }
    }
  }
}

__attribute__((visibility("default"), used)) char *WhichFun(char *fptr) {
  WhichFunState st = {fptr, 0x1000000, NULL};
  HashTableForEach(Fs->hash_table, which_fun_cb, &st);
  return st.best ? st.best->str : NULL;
}

/* ---- Cached environment knobs (no getenv() on hot compile paths) -------- */
static int64_t g_cl_debug = -1, g_dump_ir = -1;

/* Each knob is published with relaxed atomics: concurrent first readers may
 * both call getenv(), but they store the same value and never tear. */
#define AIWN_CACHED_FLAG(var, name)                                          \
  do {                                                                       \
    int64_t v_ = __atomic_load_n(&(var), __ATOMIC_RELAXED);                  \
    if (v_ < 0) {                                                            \
      v_ = !!getenv(name);                                                   \
      __atomic_store_n(&(var), v_, __ATOMIC_RELAXED);                        \
    }                                                                        \
    return v_;                                                               \
  } while (0)

int64_t AiwnClDebugCached(void) { AIWN_CACHED_FLAG(g_cl_debug, "AIWN_CL_DEBUG"); }

int64_t AiwnCirLegacyOpt(void) {
#if AIWN_ARCH_E2K
  return 0;
#else
  static _Thread_local int cached;
  if (!cached) {
    const char *v = getenv("AIWN_CIR_LEGACY_OPT");
    cached = v && *v && strcmp(v, "0") ? 1 : -1;
  }
  return cached > 0;
#endif
}

int64_t AiwnDumpIRCached(void) { AIWN_CACHED_FLAG(g_dump_ir, "AIWN_DUMP_IR"); }

const char *AiwnDumpIRFnCached(void) {
  /* (const char *)1 = not read yet; NULL is a valid cached answer. */
  static const char *cached = (const char *)1;
  const char *v = __atomic_load_n(&cached, __ATOMIC_ACQUIRE);
  if (v == (const char *)1) {
    v = getenv("AIWN_DUMP_IR_FN");
    __atomic_store_n(&cached, v, __ATOMIC_RELEASE);
  }
  return v;
}

int64_t AiwnNoImportCached(void) {
  static int64_t cached = -1;
  AIWN_CACHED_FLAG(cached, "AIWN_NO_IMPORT");
}

int64_t DoNothing(void) {
  return 0;
}
