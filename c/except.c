#include "aiwn_asm.h"
#include "aiwn_except.h"
#include "aiwn_hash.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include "aiwn_que.h"
#if !AIWN_ARCH_E2K
#include <setjmp.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !AIWN_ARCH_E2K
// Host-only historical exception helpers. These have no e2k users;
// the guest's SysTry pads go through air_e2k_guest_setjmp instead.
// Do not pull libc setjmp or a chain-stack unwinder into this target.
// See AIWNIOS_enter_try t in except_*.s
jmp_buf *__enter_try() {
  CExcept *ex = A_MALLOC(sizeof(CExcept), Fs);
  QueIns(ex, Fs->except->last);
  Fs->catch_except = 0;
  return &ex->ctx;
}
jmp_buf *__throw(uint64_t code) {
  Fs->except_ch = code;
  CExcept *ex;
  Fs->catch_except = 0;
  // With no active try, except->last is the sentinel itself: unlinking it
  // corrupts the queue and copies garbage from the CQue prefix as a jmp_buf.
  if (Fs->except->last == Fs->except)
    abort();
  ex = Fs->except->last;
  QueRem(ex);
  memcpy(Fs->throw_pad, ex->ctx, sizeof(ex->ctx));
  A_FREE(ex);
  return &(Fs->throw_pad);
}
void AIWNIOS_ExitCatch() {
  if (Fs->catch_except) {
    Fs->catch_except = 0;
  } else
    throw(Fs->except_ch);
}

int64_t AIWNIOS_enter_try() {
  return !setjmp(*__enter_try());
}
#endif

void AIWNIOS_throw(uint64_t c) {
  static _Thread_local CHashExport *exp;
  if (!exp)
    exp = HashFind("throw", Fs->hash_table, HTT_EXPORT_SYS_SYM, 1);
  if (exp && exp->val)
    FFI_CALL_TOS_1(exp->val, c);
  fprintf(stderr, "AIWNIOS_throw(%.8s) with no throw handler\n", (char *)&c);
  abort();
}
