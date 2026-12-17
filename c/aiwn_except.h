#pragma once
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
