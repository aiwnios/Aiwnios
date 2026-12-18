// Signal-based debugger and fault handler for Haiku OS x86-64.
// Haiku does not provide POSIX ptrace(2); synchronous faults and SIGTRAP are
// handled directly via SA_SIGINFO and forwarded to HolyC's AiwniosDbgCB.
#include "aiwn_asm.h"
#include "aiwn_except.h"
#include "aiwn_hash.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include "aiwn_que.h"
#include <dlfcn.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void HaikuUnblockSignals(void) {
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGILL);
  sigaddset(&set, SIGSEGV);
  sigaddset(&set, SIGBUS);
  sigaddset(&set, SIGTRAP);
  sigaddset(&set, SIGFPE);
  sigprocmask(SIG_UNBLOCK, &set, NULL);
}

static void SigHandler(int sig, siginfo_t *info, void *__ctx) {
  HaikuUnblockSignals();
  if (sig == SIGFPE) {
    int64_t c = 0;
    memcpy(&c, "DivZero", 7);
    throw(c);
  }
  ucontext_t *uc = (ucontext_t *)__ctx;
  int64_t actx[33] = {0}; /* AiwniosDbgCB copies 33 * 8 bytes */
#if defined(__x86_64__)
  if (uc) {
    mcontext_t *mc = &uc->uc_mcontext;
    actx[0] = (int64_t)mc->rip;
    actx[1] = (int64_t)mc->rsp;
    actx[2] = (int64_t)mc->rbp;
    actx[3] = (int64_t)mc->rbx;
    actx[4] = (int64_t)mc->r10;
    actx[5] = (int64_t)mc->r11;
    actx[6] = (int64_t)mc->r12;
    actx[7] = (int64_t)mc->r13;
    actx[8] = (int64_t)mc->r14;
    actx[9] = (int64_t)mc->r15;
  }
#else
  (void)uc;
#endif
  CHashExport *exp = NULL;
  if (Fs && Fs->hash_table &&
      (exp = (CHashExport *)HashFind("AiwniosDbgCB", Fs->hash_table,
                                     HTT_EXPORT_SYS_SYM, 1))) {
    FFI_CALL_TOS_2(exp->val, sig, (int64_t)(uintptr_t)actx);
    if (sig == SIGTRAP)
      return;
  }
  extern char *WhichFun(char *fptr);
  uintptr_t pc = (uintptr_t)actx[0];
  uintptr_t sp = (uintptr_t)actx[1];
  uintptr_t bp = (uintptr_t)actx[2];
  const char *sym = pc ? WhichFun((char *)pc) : NULL;
  Dl_info dli = {0};
  if (!sym && pc && dladdr((void *)pc, &dli) && dli.dli_sname)
    sym = dli.dli_sname;
  fprintf(stderr,
          "AIWN HAIKU FATAL SIGNAL sig=%d code=%d pc=%p (%s) addr=%p "
          "sp=%p bp=%p Fs=%p Gs=%p\n",
          sig, info ? info->si_code : 0, (void *)pc, sym ? sym : "?",
          (info && (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL ||
                    sig == SIGFPE))
              ? info->si_addr
              : NULL,
          (void *)sp, (void *)bp, (void *)Fs, GetHolyGs());
  void **walk = (void **)bp;
  for (int d = 0;
       d < 8 && walk && (((uintptr_t)walk & 7) == 0) && IsValidPtr((char *)walk);
       d++) {
    void *fpc = walk[1];
    void **next = (void **)walk[0];
    if (!fpc)
      break;
    const char *fsym = WhichFun((char *)fpc);
    Dl_info fdli = {0};
    if (!fsym && dladdr(fpc, &fdli) && fdli.dli_sname)
      fsym = fdli.dli_sname;
    fprintf(stderr, "  frame[%d] pc=%p (%s)\n", d, fpc, fsym ? fsym : "?");
    if (next <= walk || (uintptr_t)next - (uintptr_t)walk > 0x100000)
      break;
    walk = next;
  }
  fflush(stderr);
  if (Fs && Fs->hash_table &&
      (exp = (CHashExport *)HashFind("Exit", Fs->hash_table, HTT_EXPORT_SYS_SYM,
                                     1))) {
    FFI_CALL_TOS_0(exp->val);
  }
  abort();
}

void InstallDbgSignalsForThread(void) {
  struct sigaction sa = {
      .sa_flags = SA_SIGINFO,
      .sa_sigaction = SigHandler,
  };
  int sigs[] = {SIGSEGV, SIGBUS, SIGTRAP, SIGILL, -1};
  for (int *sigp = sigs; *sigp != -1; sigp++)
    sigaction(*sigp, &sa, NULL);
}

void DebuggerBegin(void) {
}

void DebuggerClientWatchThisTID(void) {
}

void DebuggerClientSetGreg(void *task, int64_t which, int64_t v) {
  (void)task;
  (void)which;
  (void)v;
}

void DebuggerClientStart(void *task, void **write_regs_to) {
  (void)task;
  (void)write_regs_to;
}

void DebuggerClientEnd(void *task, int64_t wants_singlestep) {
  (void)task;
  (void)wants_singlestep;
}
