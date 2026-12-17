#include "aiwn_asm.h"
#include "aiwn_except.h"
#include "aiwn_hash.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include "aiwn_que.h"
#if !AIWN_ARCH_E2K
#include <setjmp.h>
#else
#include "e2k_runtime.h"
#include "vendor/air/src/e2k_bridge.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !AIWN_ARCH_E2K
// Host-only historical exception helpers. These have no e2k users;
// the guest's SysTry pads go through air_e2k_guest_setjmp instead.
// Do not pull libc setjmp or a chain-stack unwinder into this target.
// See AIWNIOS_enter_try t in except_*.s
jmp_buf *__enter_try(void) {
  CExcept *ex = A_MALLOC(sizeof(CExcept), Fs);
  QueIns(&ex->base, Fs->except->last);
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
  ex = (CExcept *)Fs->except->last;
  QueRem(&ex->base);
  memcpy(Fs->throw_pad, ex->ctx, sizeof(ex->ctx));
  A_FREE(ex);
  return &(Fs->throw_pad);
}
void AIWNIOS_ExitCatch(void) {
  if (Fs->catch_except) {
    Fs->catch_except = 0;
  } else
    throw(Fs->except_ch);
}

int64_t AIWNIOS_enter_try(void) {
  return !setjmp(*__enter_try());
}
#endif

#if AIWN_ARCH_E2K
int AiwnE2kTryThrow(uint64_t code) {
  AirE2kThread *t = air_e2k_thread();
  if (!t->active || !Fs || !Fs->hash_table)
    return 0;
  if (t->pending.pc || t->stop)
    return 1;
  CHashExport *handler = HashFind("throw", Fs->hash_table, HTT_EXPORT_SYS_SYM, 1);
  if (!handler || !handler->val)
    return 0;
  /* HolyC throw(ch, no_log) copies its pad before it frees the handler.
   * The inner gateway retires first; the outer C import must now return
   * immediately, so that its own gateway can resume the saved guest PC. */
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
