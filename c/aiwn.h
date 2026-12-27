#pragma once
#include "aiwn_arch.h"
#ifndef AIWN_BACKEND_NO_SDL
#  include <SDL2/SDL.h>
#endif

#if AIWN_ARCH_E2K && defined(SDL_VIDEO_DRIVER_X11_DYNAMIC)
/* SDL's X11 symbol probes invoke the MCST loader's context syscalls on
 * ordinary misses. Use direct X11 linking in the target SDL build. */
#error "Elbrus requires SDL2 with SDL_X11_SHARED=OFF; see docs/E2K_PORT.md"
#endif
#include <assert.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct CHash;
struct CHashTable;
struct CHashFun;
struct CTask;

// See -g or --grab-focus
extern int64_t sdl_window_grab_enable;

struct CCmpCtrl;
struct CHashClass;
struct CCodeCtrl;
struct CCodeMisc;
int64_t IsValidPtr(char *chk);
void InteruptCore(int64_t core);
// Sets how many bytes before function start a symbol starts at
// Symbol    <=====RIP-off
// some...code
// Fun Start <==== RIP

void CmpCtrlCacheArgTrees(struct CCmpCtrl *cctrl);

extern void Misc_ForceYield(void);

int64_t DoNothing(void);

/* ==== aiwn_env.h ==== */
/* Once-per-process environment reads (getenv hoisting).
 *
 * getenv() is neither cheap nor async-signal-safe, so runtime code never calls
 * it on a hot path or inside a signal handler. Each knob owns a static slot;
 * the first reader publishes the answer with relaxed atomics. Concurrent first
 * readers may both call getenv(), but they store the same value and readers
 * never observe a torn slot. Backend compile knobs belong in
 * aiwn_env_snapshot() (c/backend/options.inc); these helpers are for the
 * platform/runtime layer and one-off diagnostics. */
#include <stdlib.h>

/* Slot must start at -1. Returns 1 when the variable is set (any value). */
static inline int aiwn_env_once_set(int *slot, const char *name) {
  int v = __atomic_load_n(slot, __ATOMIC_RELAXED);
  if (v < 0) {
    v = getenv(name) != NULL;
    __atomic_store_n(slot, v, __ATOMIC_RELAXED);
  }
  return v;
}

/* Slot must start at AIWN_ENV_UNREAD. Returns the value or NULL if unset. */
#define AIWN_ENV_UNREAD ((const char *)1)
static inline const char *aiwn_env_once_str(const char **slot, const char *name) {
  const char *v = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (v == AIWN_ENV_UNREAD) {
    v = getenv(name);
    __atomic_store_n(slot, v, __ATOMIC_RELEASE);
  }
  return v;
}

/* ==== aiwn_except.h ==== */
#include "aiwn_que.h"
#include <setjmp.h>
#include <stdint.h>
typedef struct CExceptPad {
  int64_t gp[30 - 18 + 1];
  double fp[15 - 8 + 1];
} CExceptPad;
typedef struct CExcept {
  CQue base;
  jmp_buf ctx;
} CExcept;

#define try                                                                    \
  {                                                                            \
    if (AIWNIOS_enter_try()) {
#define catch                                                                  \
  (body)                                                                       \
  }                                                                            \
  else {                                                                       \
    body;                                                                      \
    AIWNIOS_ExitCatch();                                                       \
  }                                                                            \
  }
/* Expose noreturn to the static analyzer only: real codegen keeps standard
   caller frame/LR preservation around AIWNIOS_throw on AArch64/RISC-V. */
#ifdef __clang_analyzer__
#  define AIWN_NORETURN __attribute__((noreturn))
#else
#  define AIWN_NORETURN
#endif

AIWN_NORETURN void AIWNIOS_throw(uint64_t code);
#define throw AIWNIOS_throw

void AIWNIOS_ExitCatch(void);
jmp_buf *__throw(uint64_t code);
int64_t AIWNIOS_enter_try(void);
jmp_buf *__enter_try(void);
