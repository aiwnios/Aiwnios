
#include "../aiwn_dsl.h"

/* ==== c/platform/dbg_wasm.inc ==== */
#if AIWN_ARCH_WASM
#  include "aiwn_asm.h"
#  include "aiwn_wasm.h"
#include "aiwn.h"
#  include "aiwn_hash.h"
#  include "aiwn_mem.h"
#  include "aiwn_multic.h"
#  include "aiwn_que.h"
#  include <emscripten.h>
#  include <stdint.h>
#  include <string.h>
void DebuggerClientSetGreg(void *task, int64_t which, int64_t v) {
  AiwnWasmDebuggerSetGreg(task, which, v);
}
void DebuggerClientStart(void *task, void **write_regs_to) {
  AiwnWasmDebuggerStart(task, write_regs_to);
}
void DebuggerClientEnd(void *task, int64_t wants_singlestep) {
  AiwnWasmDebuggerEnd(task, wants_singlestep);
}
void DebuggerClientWatchThisTID() {
}
void DebuggerBegin() {
}
void InstallDbgSignalsForThread() {
}
#elif defined(__HAIKU__)
// Signal-based debugger and fault handler for Haiku OS x86-64.
// Haiku does not provide POSIX ptrace(2); synchronous faults and SIGTRAP are
// handled directly via SA_SIGINFO and forwarded to HolyC's AiwniosDbgCB.
#include "aiwn_asm.h"
#include "aiwn.h"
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
#else /* POSIX */
// POSIX debugger backend (Linux, FreeBSD, OpenBSD, NetBSD, Darwin).
#  ifndef __USE_GNU
#    define __USE_GNU
#  endif
#  if !defined(__FreeBSD__) && !defined(_XOPEN_SOURCE)
#    define _XOPEN_SOURCE 800
#  endif
#  include "aiwn_asm.h"
#include "aiwn.h"
#  include "aiwn_hash.h"
#  include "aiwn_mem.h"
#  include "aiwn_multic.h"
#  include "aiwn_que.h"
#  include <signal.h>
#  include <stdarg.h>
#  include <stdint.h>
#  include <stdio.h>
#  include <stdlib.h>
#  include <string.h>
// Look at your vendor's ucontext.h
#  define DBG_MSG_RESUME   "%p:%d,RESUME,%p\n"   //(task,pid,single_step)
#  define DBG_MSG_START    "%p:%d,START,%p\n"    //(task,pid,dump_regs_to)
#  define DBG_MSG_SET_GREG "%p:%d,SGREG,%p,%p\n" //(task,pid,which_reg,value)
#  define DBG_MSG_WATCH_TID                                                    \
    "0:0,WATCHTID,%d\n" //(tid,aiwnios is a Godsend,it will send you a message
                        // for
                        // the important TIDs(cores))
#  define DBG_MSG_OK "OK"
#  if defined(__OpenBSD__) || defined(__NetBSD__) || defined(__linux__) ||     \
      defined(__FreeBSD__) || defined(__APPLE__)
#    include <poll.h>
#    include <sys/ptrace.h>
#    include <sys/types.h>
#    include <sys/wait.h>
#    include <unistd.h>
#    if defined(__APPLE__) || (defined(__linux__) && defined(__s390x__))
#      include <dlfcn.h>
#    endif
#    ifdef __OpenBSD__
#      include <machine/reg.h>
/* on OpenBSD the sigaction context argument is a struct sigcontext
   (ucontext_t is an alias for it), not the glibc ucontext_t. */
#      include <machine/signal.h>
#    else
#      include <ucontext.h>
#    endif
#    if defined(__FreeBSD__)
#      include <machine/reg.h>
#    endif
#    if defined(__linux__)
#      include <linux/elf.h> //Why do I need this for NT_PRSTATUS
#      include <sys/uio.h>
#      if !defined(__e2k__) && !defined(__e2k)
#        include <sys/user.h>
#      endif
#    endif
#  elif defined(WIN32) || defined(_WIN32) || defined(_WIN64) || defined(WIN64)
#    include <windows.h>
#    include <errhandlingapi.h>
#    include <handleapi.h>
#    include <processthreadsapi.h>
#    include <sys/types.h>
#  endif
#  if defined(__APPLE__)
typedef struct CFuckup {
  struct CQue base;
  int64_t signal;
  pid_t pid;
  void *task;
} CFuckup;
#    define PTRACE_TRACEME PT_TRACE_ME
#    define gettid         getpid
#  endif
#  if defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
typedef struct CFuckup {
  struct CQue base;
  int64_t signal;
  pid_t pid;
  void *task;
  struct reg regs;
  struct fpreg fp;
} CFuckup;
#    define PTRACE_TRACEME   PT_TRACE_ME
#    define PTRACE_ATTACH    PT_ATTACH
#    define PTRACE_SETREGS   PT_SETREGS
#    define PTRACE_GETREGS   PT_GETREGS
#    define PTRACE_SETFPREGS PT_SETFPREGS
#    define PTRACE_GETFPREGS PT_GETFPREGS
#    define gettid           getpid
#  endif
#  if defined(__linux__)
#    if !defined(__e2k__) && !defined(__e2k)
#      include <asm/ptrace.h>
#      include <sys/user.h>
#    else
#      include "e2k_bridge.h"
#    endif
typedef struct CFuckup {
  struct CQue base;
  int64_t signal;
  pid_t pid;
  void *task;
#    if defined(_M_ARM64) || defined(__aarch64__)
  struct user_pt_regs regs;
  struct user_fpsimd_struct fp;
#    elif defined(__x86_64__)
  struct user_fpregs_struct fp;
  struct user_regs_struct regs;
#    elif defined(__riscv__) || defined(__riscv)
  struct user_regs_struct regs;
  union __riscv_fp_state fp;
#    elif defined(__e2k__) || defined(__e2k)
  // Linux E2K exposes hardware procedure/chain/stack descriptors in
  // ucontext_t::uc_mcontext (struct sigcontext) instead of x86-style
  // user_regs_struct. Keep both the raw mcontext_t and unpacked 64-bit fields
  // so signal-based fault capture stays self-contained without ptrace GETREGS.
  mcontext_t regs;
  uint64_t ip;
  uint64_t sp;
  uint64_t fp;
  uint64_t cr0_lo;
  uint64_t cr0_hi;
  uint64_t cr1_lo;
  uint64_t cr1_hi;
  uint64_t sbr;
  uint64_t usd_lo;
  uint64_t usd_hi;
  uint64_t psp_lo;
  uint64_t psp_hi;
  uint64_t pcsp_lo;
  uint64_t pcsp_hi;
#    elif defined(__s390x__)
  s390_regs regs;
  s390_fp_regs fp;
  uint64_t bear; /* NT_S390_LAST_BREAK (Breaking-Event-Address Register) */
#    endif
} CFuckup;
#  elif defined(_WIN64)
#    include <winnt.h>
typedef struct CFuckup {
  struct CQue base;
  int64_t signal;
  int64_t pid; // Yeah GetThreadId
  void *task;
  CONTEXT *_regs; // regs may be alligned
} CFuckup;
#    ifndef SIGCONT
#      define SIGCONT 0x101
#    endif
#  endif
CFuckup *GetFuckupByTask(CQue *head, void *t) {
  for (CFuckup *fu = (CFuckup *)head->next; &fu->base != head;
       fu = (CFuckup *)fu->base.next) {
    if (fu->task == t)
      return fu;
  }
  return NULL;
}
CFuckup *GetFuckupByPid(CQue *head, int64_t pid) {
  for (CFuckup *fu = (CFuckup *)head->next; &fu->base != head;
       fu = (CFuckup *)fu->base.next) {
    if (fu->pid == pid)
      return fu;
  }
  return NULL;
}
// Im making fuckups global on windows because debugging is not event driven on
// windows
static CQue fuckups;
static int debugger_pipe[2];
static void ReadMsg(char *buf, size_t cap) {
  if (!debugger_pipe[0])
    return;
  char ch;
  size_t ptr = 0;
  // Dont read all a once
  while (ptr + 1 < cap && read(debugger_pipe[0], &ch, 1) == 1) {
    buf[ptr++] = ch;
    if (!ch)
      break;
  }
  buf[ptr] = 0;
}
static void WriteMsg(char const *fmt, ...) {
  if (!debugger_pipe[1])
    return;
  va_list l;
  va_start(l, fmt);
  vdprintf(debugger_pipe[1], fmt, l);
  va_end(l);
  ssize_t ignored = write(debugger_pipe[1], "", 1);
  (void)ignored;
}
#    if AIWN_OS_BSD_WX
#      include <poll.h>
#      ifndef POLL_IN
#        define POLL_IN POLLIN
#      endif
#    endif
static int64_t MsgPoll(void) {
  struct pollfd poll_for;
  memset(&poll_for, 0, sizeof(struct pollfd));
  poll_for.fd = debugger_pipe[0];
  poll_for.events = POLL_IN;
  if (poll(&poll_for, 1, 2))
    return 1;
  return 0;
}
static void GrabDebugger(int64_t code) {
#    if AIWN_ARCH_E2K || defined(__e2k__) || defined(__e2k)
  // E2K has no in-process ptrace daemon: DebuggerClient* calls
  // GrabDebugger(SIGCONT) inside AiwniosDbgCB, which must be a no-op when no
  // ptrace pipe exists so the callback does not re-enter itself. Explicit
  // debugger breaks raise SIGTRAP to enter SigHandler -> AiwniosDbgCB or an
  // external gdb-e2k attached under -d.
  if (code == SIGCONT && !debugger_pipe[1])
    return;
  raise(code ? (int)code : SIGTRAP);
#    elif defined(__APPLE__)
// Tee hee
#    else
  raise(code);
#    endif
}

void DebuggerClientWatchThisTID(void) {
  int64_t tid = gettid();
  WriteMsg(DBG_MSG_WATCH_TID, tid);
}
static void PtraceSyncRegs(pid_t tid, CFuckup *fu, int is_set) {
#    if defined(__x86_64__)
  // Linux takes the register buffer in data (arg 4); BSD takes it in addr (arg 3).
#      if defined(__linux__)
  ptrace(is_set ? PTRACE_SETREGS : PTRACE_GETREGS, tid, 0, &fu->regs);
  ptrace(is_set ? PTRACE_SETFPREGS : PTRACE_GETFPREGS, tid, 0, &fu->fp);
#      else
  ptrace(is_set ? PTRACE_SETREGS : PTRACE_GETREGS, tid, (caddr_t)&fu->regs, 0);
  ptrace(is_set ? PTRACE_SETFPREGS : PTRACE_GETFPREGS, tid, (caddr_t)&fu->fp, 0);
#      endif
#    elif defined(PTRACE_GETREGSET) && !AIWN_ARCH_E2K
  int op = is_set ? PTRACE_SETREGSET : PTRACE_GETREGSET;
  struct iovec iov = {.iov_len = sizeof(fu->regs), .iov_base = &fu->regs};
  ptrace(op, tid, NT_PRSTATUS, &iov);
  iov = (struct iovec){.iov_len = sizeof(fu->fp), .iov_base = &fu->fp};
  ptrace(op, tid, NT_PRFPREG, &iov);
#      if defined(__s390x__) && defined(NT_S390_LAST_BREAK)
  if (!is_set) {
    fu->bear = 0;
    iov = (struct iovec){.iov_len = sizeof(fu->bear), .iov_base = &fu->bear};
    ptrace(PTRACE_GETREGSET, tid, NT_S390_LAST_BREAK, &iov);
  }
#      endif
#    else
  (void)tid; (void)fu; (void)is_set;
#    endif
}

static int64_t DebuggerWait(CQue *head, pid_t *got) {
  int code, sig;
  pid_t pid = waitpid(-1, &code, WNOHANG | WUNTRACED | WCONTINUED);
  CFuckup *fu;
  if (pid <= 0)
    return 0;
  if (WIFEXITED(code)) {
  die:
    close(debugger_pipe[0]);
    close(debugger_pipe[1]);
    ptrace(PT_DETACH, pid, 0, 0);
    if (WIFEXITED(code))
      _exit(WEXITSTATUS(code));
    if (WIFSIGNALED(code))
      _exit(128 + WTERMSIG(code));
    _exit(1);
    return 0;
  } else if (WIFSIGNALED(code) || WIFSTOPPED(code) || WIFCONTINUED(code)) {
    if (WIFSIGNALED(code)) {
      sig = WTERMSIG(code);
      goto die;
    } else if (WIFSTOPPED(code))
      sig = WSTOPSIG(code);
    else if (WIFCONTINUED(code))
      sig = SIGCONT;
    else
      abort();
    if ((fu = GetFuckupByPid(head, pid)) != NULL)
      fu->signal = sig;
    else {
      fu = calloc(sizeof(CFuckup), 1);
      QueIns(&fu->base, head);
      fu->pid = pid;
    }
    switch (sig) {
    case SIGCONT:
    case SIGSTOP:
      break;
    default:
      PtraceSyncRegs(pid, fu, 0);
      break;
    }
    if (got)
      *got = pid;
    return sig;
  }
  __builtin_trap();
}
static void PTWriteAPtr(int64_t tid, void *to, uint64_t v) {
#  if defined(__linux__)
#    if defined(_M_ARM64) || defined(__aarch64__) || defined(__x86_64__) ||    \
        defined(__riscv) || defined(__riscv__) || defined(__s390x__)
  // PTRACE_POKETEXT writes a whole machine word.  The old 2-byte-offset loop
  // clobbered neighbouring slots and faults on non-x86 unaligned addresses.
  ptrace(PTRACE_POKETEXT, tid, to, v);
#    elif defined(__e2k__) || defined(__e2k)
  // E2K executes variable-width 8..64-byte VLIW bundles whose HS header encodes
  // packet length and slot masks; hot-patching 1-byte int3 or raw words in-place
  // would corrupt packet headers and adjacent syllables.
  (void)tid;
  (void)to;
  (void)v;
#    endif
#  elif defined(__FreeBSD__)
  for (int64_t s = 0; s != 8 / 4; s++)
    ptrace(PT_WRITE_D, tid, (char *)to + s * 4,
           (v >> (s * 32ul)) & 0xffffFFFFul);
#  endif
}
static CFuckup *WaitSigCont(pid_t tid) {
  for (;;) {
    DebuggerWait(&fuckups, NULL);
    CFuckup *fu = GetFuckupByPid(&fuckups, tid);
    if (fu && fu->signal == SIGCONT) {
      fu->signal = 0;
      return fu;
    }
  }
}

void DebuggerBegin(void) {
#  if AIWN_ARCH_E2K
  // E2K does not fork an x86-style ptrace daemon because host ptrace register
  // sets do not describe the software guest frame chain and 64-byte VLIW
  // bundles cannot be hot-patched in-place. Faults and traps are handled via
  // InstallDbgSignalsForThread() -> AiwniosDbgCB, or external gdb-e2k under -d.
  return;
#  endif
  pid_t tid = 0;
#  if AIWN_OS_BSD_WX
  // OpenBSD/NetBSD ptrace is poopy
  return;
#  endif

  if (pipe(debugger_pipe) != 0)
    return;
  tid = fork();
  void *task;
  char buf[4048];
  if (!tid) {
    ptrace(PTRACE_TRACEME, tid, NULL, 0);
    raise(SIGSTOP);
    WriteMsg(DBG_MSG_OK);
    return;
  } else {
    waitpid(tid, NULL, 0);
    ptrace(PT_CONTINUE, tid, (void *)1, 0);
    while (1) {
      ReadMsg(buf, sizeof buf);
      if (strcmp(buf, DBG_MSG_OK))
        exit(1);
      else
        break;
    }

#  if defined(__linux__) && !defined(__x86_64__) && !AIWN_ARCH_E2K
    struct iovec poop;
#  endif
    CFuckup *fu;
    char *ptr, *name;
    int64_t which, value, sig, *write_regs_to;
    QueInit(&fuckups);
    while (1) {
      if (MsgPoll()) {
        memset(buf, 0, sizeof buf);
        ReadMsg(buf, sizeof buf);
        ptr = buf;
        task = NULL;
        while (1) {
          if (!*ptr) { // Empty message?
            continue;
          } else if (*ptr == ':') {
            tid = 0;
            sscanf(buf, "%p:%d", &task, &tid);
          } else if (*ptr == ',') {
            name = ptr + 1;
            if (!strncmp(name, "SGREG", strlen("SGREG"))) {
              void *task, *which_p = NULL, *value_p = NULL;
              int gott;
              sscanf(buf, DBG_MSG_SET_GREG, &task, &gott, &which_p, &value_p);
              which = (int64_t)(uintptr_t)which_p;
              value = (int64_t)(uintptr_t)value_p;

              fu = WaitSigCont(tid);
              // SEE swapctxX86.s
#  if defined(__FreeBSD__) && defined(__x86_64__)
              if (which == 0) fu->regs.r_rip = value;
              else if (which == 1) fu->regs.r_rsp = value;
              else if (which == 2) fu->regs.r_rbp = value;
              ptrace(PT_CONTINUE, tid, (caddr_t)1, 0);
#  elif defined(__linux__) && defined(__s390x__)
              if (which == 0) fu->regs.psw.addr = (unsigned long)value;
              else if (which == 1) fu->regs.gprs[15] = (unsigned long)value;
              else if (which == 2) fu->regs.gprs[11] = (unsigned long)value;
              else if (which >= 3 && which <= 7) fu->regs.gprs[6 + (which - 3)] = (unsigned long)value;
              else if (which == 8 || which == 9) fu->regs.gprs[12 + (which - 8)] = (unsigned long)value;
              poop.iov_len = sizeof(fu->regs);
              poop.iov_base = &fu->regs;
              ptrace(PTRACE_SETREGSET, tid, NT_PRSTATUS, &poop);
              ptrace(PTRACE_CONT, tid, 0, 0);
#  elif defined(__linux__) && defined(__x86_64__)
              if (which == 0) fu->regs.rip = value;
              else if (which == 1) fu->regs.rsp = value;
              else if (which == 2) fu->regs.rbp = value;
              ptrace(PT_CONTINUE, tid, 0, 0);
#  elif defined(__linux__) && (defined(_M_ARM64) || defined(__aarch64__))
              if (which == 22) fu->regs.pc = value;
              else if (which == 21) fu->regs.sp = value;
              else if (which == 11) fu->regs.regs[29] = value;
              ptrace(PT_CONTINUE, tid, 0, 0);
#  elif (defined(__riscv) || defined(__riscv__)) && defined(__linux__)
              static const size_t rv_offs[14] = {
                  offsetof(struct user_regs_struct, pc),  offsetof(struct user_regs_struct, sp),
                  offsetof(struct user_regs_struct, s0),  offsetof(struct user_regs_struct, s1),
                  offsetof(struct user_regs_struct, s2),  offsetof(struct user_regs_struct, s3),
                  offsetof(struct user_regs_struct, s4),  offsetof(struct user_regs_struct, s5),
                  offsetof(struct user_regs_struct, s6),  offsetof(struct user_regs_struct, s7),
                  offsetof(struct user_regs_struct, s8),  offsetof(struct user_regs_struct, s9),
                  offsetof(struct user_regs_struct, s10), offsetof(struct user_regs_struct, s11),
              };
              if (which >= 0 && which < 14)
                *(unsigned long *)((char *)&fu->regs + rv_offs[which]) = value;
              ptrace(PT_CONTINUE, tid, 0, 0);
#  endif
              break;
            } else if (!strncmp(name, "WATCHTID", strlen("WATCHTID"))) {
              ptr = name + strlen("WATCHTID");
              if (*ptr != ',')
                abort();
              ptr++;
// On FreeBSD there is no "TID"s
#  if defined(__linux__)
              ptrace(PTRACE_ATTACH, strtoul(ptr, NULL, 10), NULL, NULL);
#  endif
              break;
            } else if (!strncmp(name, "START", strlen("START"))) {
              void *task;
              int gott;
              sscanf(buf, DBG_MSG_START, &task, &gott, &write_regs_to);
              fu = WaitSigCont(tid);
              fu->task = task;
// See your swapctx for your arch(swapctxAARCH64/swapctxX86)
#  if defined(__x86_64__) && defined(__linux__)
              PTWriteAPtr(tid, &write_regs_to[0], fu->regs.rip);
              PTWriteAPtr(tid, &write_regs_to[1], fu->regs.rsp);
              PTWriteAPtr(tid, &write_regs_to[2], fu->regs.rbp);
#  elif defined(__x86_64__) && defined(__FreeBSD__)
              PTWriteAPtr(tid, &write_regs_to[0], fu->regs.r_rip);
              PTWriteAPtr(tid, &write_regs_to[1], fu->regs.r_rsp);
              PTWriteAPtr(tid, &write_regs_to[2], fu->regs.r_rbp);
#  elif (defined(__riscv) || defined(__riscv__)) && defined(__linux__)
              static const size_t rv_offs[14] = {
                  offsetof(struct user_regs_struct, pc),  offsetof(struct user_regs_struct, sp),
                  offsetof(struct user_regs_struct, s0),  offsetof(struct user_regs_struct, s1),
                  offsetof(struct user_regs_struct, s2),  offsetof(struct user_regs_struct, s3),
                  offsetof(struct user_regs_struct, s4),  offsetof(struct user_regs_struct, s5),
                  offsetof(struct user_regs_struct, s6),  offsetof(struct user_regs_struct, s7),
                  offsetof(struct user_regs_struct, s8),  offsetof(struct user_regs_struct, s9),
                  offsetof(struct user_regs_struct, s10), offsetof(struct user_regs_struct, s11),
              };
              for (int r = 0; r < 14; r++)
                PTWriteAPtr(tid, &write_regs_to[r],
                            *(unsigned long *)((char *)&fu->regs + rv_offs[r]));
#  elif defined(__s390x__) && defined(__linux__)
              PTWriteAPtr(tid, &write_regs_to[0], fu->regs.psw.addr);
              PTWriteAPtr(tid, &write_regs_to[1], fu->regs.gprs[15]);
              PTWriteAPtr(tid, &write_regs_to[2], fu->regs.gprs[11]);
              for (int r = 0; r < 5; r++)
                PTWriteAPtr(tid, &write_regs_to[3 + r], fu->regs.gprs[6 + r]);
              PTWriteAPtr(tid, &write_regs_to[8], fu->regs.gprs[12]);
              PTWriteAPtr(tid, &write_regs_to[9], fu->regs.gprs[13]);
#  endif
              ptrace(PT_CONTINUE, tid, (void *)1, 0);
              break;
            } else if (!strncmp(name, "RESUME", strlen("RESUME"))) {
              void *task, *ss_p = NULL;
              int gott;
              sscanf(buf, DBG_MSG_RESUME, &task, &gott, &ss_p);
              int64_t ss = (int64_t)(uintptr_t)ss_p;
              (void)WaitSigCont(tid);
              fu = GetFuckupByTask(&fuckups, task);
              if (!fu) {
                ptrace(PT_CONTINUE, tid, (void *)1, 0);
                break;
              }
              PtraceSyncRegs(tid, fu, 1);
              if (ss) {
#  if defined(__FreeBSD__)
                ptrace(PT_STEP, tid, (void *)1, 0);
#  elif defined(__linux__)
                ptrace(PTRACE_SINGLESTEP, tid, 0, 0);
#  endif
              } else {
#    if defined(__x86_64__)
                ptrace(PT_CONTINUE, tid, (void *)1, 0);
#    else
                ptrace(PT_CONTINUE, tid, 0, 0);
#    endif
              }
              QueRem(&fu->base);
              free(fu);
            } else
              abort();
            break;
          }
          ptr++;
        }
      } else if ((sig = DebuggerWait(&fuckups, &tid)) != 0) {
        if (sig == SIGCONT)
          ;
        else if (sig == SIGSTOP ||
                 sig == SIGWINCH) // This is used for ptrace events
          ptrace(PT_CONTINUE, tid, (void *)1, 0);
        else
          ptrace(PT_CONTINUE, tid, (void *)1, (int)sig);
      }
    }
  }
}
/* -1 until InstallDbgSignalsForThread() latches AIWN_{OBSD,A64}_FAULT. */
static int dbg_fault_trace = -1;

static void UnblockSignals(void) {
#  if defined(__linux__) || defined(__FreeBSD__) || defined(__APPLE__) ||      \
      defined(__OpenBSD__) || defined(__NetBSD__)
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGILL);
  sigaddset(&set, SIGSEGV);
  sigaddset(&set, SIGBUS);
  sigaddset(&set, SIGTRAP);
  sigaddset(&set, SIGFPE);
  sigprocmask(SIG_UNBLOCK, &set, NULL);
#  endif
}
#  if defined(__OpenBSD__)
#    include <dlfcn.h>
static void SigHandler(int sig, siginfo_t *info, void *__ctx) {
  UnblockSignals();
  if (sig == SIGFPE) {
    int64_t c;
    memcpy(&c, "DivZero", 8);
    throw(c);
  }
  CHashExport *exp;
  void *fp;
  /* OpenBSD's sigaction context is a `struct sigcontext *`: the same
     register array the debugger/sigreturn path consumes.  Leaving it
     uninitialized made the HolyC handler restore a bogus RIP and fault again
     inside sigreturn. */
  struct sigcontext *sc = __ctx;
  if (dbg_fault_trace > 0) {
    extern char *WhichFun(char *fptr);
    uintptr_t pc = (uintptr_t)sc->sc_rip;
    uintptr_t sp = (uintptr_t)sc->sc_rsp;
    uintptr_t bp = (uintptr_t)sc->sc_rbp;
    char *fn_pc = pc ? WhichFun((char *)pc) : NULL;
    Dl_info dli_pc = {0};
    const char *sym_pc = fn_pc;
    if (!sym_pc && pc && dladdr((void *)pc, &dli_pc) && dli_pc.dli_sname)
      sym_pc = dli_pc.dli_sname;
    fprintf(stderr,
            "AIWN_OBSD_FAULT sig=%d code=%d pc=%p (%s) addr=%p "
            "sp=%p bp=%p rax=%llx rdi=%llx rsi=%llx rdx=%llx r15=%llx "
            "Fs=%p Gs=%p\n",
            sig, info ? info->si_code : 0, (void *)pc, sym_pc ? sym_pc : "?",
            (info && (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL ||
                      sig == SIGFPE))
                ? info->si_addr
                : NULL,
            (void *)sp, (void *)bp, (unsigned long long)sc->sc_rax,
            (unsigned long long)sc->sc_rdi, (unsigned long long)sc->sc_rsi,
            (unsigned long long)sc->sc_rdx, (unsigned long long)sc->sc_r15,
            (void *)Fs, GetHolyGs());
    void **walk = (void **)bp;
    for (int d = 0; d < 8 && walk && (((uintptr_t)walk & 7) == 0) &&
                    IsValidPtr((char *)walk);
         d++) {
      void *fpc = walk[1];
      void **next = (void **)walk[0];
      if (!fpc)
        break;
      char *ffn = WhichFun((char *)fpc);
      Dl_info fdli = {0};
      const char *fsym = ffn;
      if (!fsym && dladdr(fpc, &fdli) && fdli.dli_sname)
        fsym = fdli.dli_sname;
      fprintf(stderr, "  frame[%d] pc=%p (%s)\n", d, fpc, fsym ? fsym : "?");
      if (next <= walk || (uintptr_t)next - (uintptr_t)walk > 0x100000)
        break;
      walk = next;
    }
    fflush(stderr);
  }
  int64_t actx[33] = {0}; /* AiwniosDbgCB copies 33 * 8 bytes */
  actx[0] = sc->sc_rip;
  actx[1] = sc->sc_rsp;
  actx[2] = sc->sc_rbp;
  actx[3] = sc->sc_rbx;
  actx[4] = sc->sc_r10;
  actx[5] = sc->sc_r11;
  actx[6] = sc->sc_r12;
  actx[7] = sc->sc_r13;
  actx[8] = sc->sc_r14;
  actx[9] = sc->sc_r15;
  // AiwniosDbgCB will return 1 for singlestep
  if (Fs && Fs->hash_table &&
      (exp = (CHashExport *)HashFind("AiwniosDbgCB", Fs->hash_table,
                                     HTT_EXPORT_SYS_SYM, 1))) {
    fp = exp->val;
    FFI_CALL_TOS_2(fp, sig, (int64_t)(uintptr_t)actx);
  } else if (Fs && Fs->hash_table &&
             (exp = (CHashExport *)HashFind("Exit", Fs->hash_table,
                                            HTT_EXPORT_SYS_SYM, 1))) {
    fp = exp->val;
    FFI_CALL_TOS_0(fp);
  } else
    abort();
}
#  endif
#  if defined(__linux__) || defined(__FreeBSD__) || defined(__APPLE__) ||      \
      defined(__NetBSD__)
#    if defined(__APPLE__)
#      include <arm/_mcontext.h>
#      include <mach/arm/thread_status.h>
#    endif
static int DbgCallGuestCB(int sig, int64_t *actx, int call_exit_direct,
                          void **redirect_pc_out) {
  CHashExport *exp;
  if (Fs && Fs->hash_table &&
      (exp = (CHashExport *)HashFind("AiwniosDbgCB", Fs->hash_table,
                                     HTT_EXPORT_SYS_SYM, 1))) {
    FFI_CALL_TOS_2(exp->val, sig, (int64_t)(uintptr_t)actx);
    return 1;
  }
  if (Fs && Fs->hash_table &&
      (exp = (CHashExport *)HashFind("Exit", Fs->hash_table,
                                     HTT_EXPORT_SYS_SYM, 1))) {
    if (call_exit_direct)
      FFI_CALL_TOS_0(exp->val);
    else if (redirect_pc_out)
      *redirect_pc_out = exp->val;
    return 1;
  }
  return 0;
}

#  if defined(__APPLE__) || defined(__OpenBSD__)
static void DbgTraceFrames(uintptr_t bp, const char *(*sym_fn)(uintptr_t)) {
  void **walk = (void **)bp;
  for (int d = 0; d < 8 && walk && (((uintptr_t)walk & 7) == 0) &&
                  IsValidPtr((char *)walk);
       d++) {
    void *fpc = walk[1];
    void **next = (void **)walk[0];
    if (!fpc)
      break;
    fprintf(stderr, "  frame[%d] pc=%p (%s)\n", d, fpc, sym_fn((uintptr_t)fpc));
    if (next <= walk || (uintptr_t)next - (uintptr_t)walk > 0x100000)
      break;
    walk = next;
  }
}

static const char *DbgLookupSym(uintptr_t pc) {
  extern char *WhichFun(char *fptr);
  char *fn = pc ? WhichFun((char *)pc) : NULL;
  P(fn, fn);
  Dl_info dli = {0};
  return (pc && dladdr((void *)pc, &dli) && dli.dli_sname) ? dli.dli_sname : "?";
}
#  endif

static void SigHandler(int sig, siginfo_t *info, void *__ctx) {
  ucontext_t *_ctx = __ctx;
  UnblockSignals();
  PV(sig == SIGWINCH);
  if (sig == SIGFPE) {
#    if !AIWN_ARCH_E2K && !defined(__e2k__) && !defined(__e2k)
    int64_t c;
    memcpy(&c, "DivZero", 8);
    throw(c);
#    endif
  }
#    if defined(__x86_64__)
#      if defined(__linux__)
  // See /usr/include/x86_64-linux-gnu/sys/ucontext.h
  enum {
    REG_R8 = 0, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15,
    REG_RDI, REG_RSI, REG_RBP, REG_RBX, REG_RDX, REG_RAX, REG_RCX, REG_RSP, REG_RIP,
  };
  mcontext_t *ctx = &_ctx->uc_mcontext;
  int64_t actx[33] = {
      ctx->gregs[REG_RIP], ctx->gregs[REG_RSP], ctx->gregs[REG_RBP],
      ctx->gregs[REG_RBX], ctx->gregs[REG_R10], ctx->gregs[REG_R11],
      ctx->gregs[REG_R12], ctx->gregs[REG_R13], ctx->gregs[REG_R14],
      ctx->gregs[REG_R15],
  }; /* AiwniosDbgCB copies 33 * 8 bytes */
  void *exit_pc = NULL;
  if (!DbgCallGuestCB(sig, actx, 0, &exit_pc))
    abort();
  if (exit_pc) // redirect RIP or the fault repeats forever.
    ctx->gregs[REG_RIP] = (unsigned long)(uintptr_t)exit_pc;
  return; // returning calls setcontext
#      elif defined(__NetBSD__)
  mcontext_t *ctx = &_ctx->uc_mcontext;
  int64_t actx[33] = {
      ctx->__gregs[_REG_RIP], ctx->__gregs[_REG_RSP], ctx->__gregs[_REG_RBP],
      ctx->__gregs[_REG_RBX], ctx->__gregs[_REG_R10], ctx->__gregs[_REG_R11],
      ctx->__gregs[_REG_R12], ctx->__gregs[_REG_R13], ctx->__gregs[_REG_R14],
      ctx->__gregs[_REG_R15],
  };
  void *exit_pc = NULL;
  if (!DbgCallGuestCB(sig, actx, 0, &exit_pc))
    abort();
  if (exit_pc)
    ctx->__gregs[_REG_RIP] = (__greg_t)(uintptr_t)exit_pc;
  return;
#      elif defined(__FreeBSD__)
  mcontext_t *ctx = &_ctx->uc_mcontext;
  int64_t actx[33] = {
      ctx->mc_rip, ctx->mc_rsp, ctx->mc_rbp, ctx->mc_rbx, ctx->mc_r10,
      ctx->mc_r11, ctx->mc_r12, ctx->mc_r13, ctx->mc_r14, ctx->mc_r15,
  };
  void *exit_pc = NULL;
  if (!DbgCallGuestCB(sig, actx, 0, &exit_pc))
    abort();
  if (exit_pc)
    ctx->mc_rip = (__register_t)(uintptr_t)exit_pc;
  return;
#      endif
#    elif defined(__aarch64__) || defined(_M_ARM64)
#      if defined(__APPLE__)
  mcontext_t ctx = _ctx->uc_mcontext;
#      else
  mcontext_t *ctx = &_ctx->uc_mcontext;
#      endif
  // bounded Linux aarch64 fault trace for port debugging.
#      if defined(__linux__)
  if (dbg_fault_trace > 0) {
    uint32_t word = ctx->pc ? AIWN_LOAD_AS(uint32_t, (void *)(uintptr_t)ctx->pc) : 0;
    fprintf(stderr,
            "AIWN_A64_FAULT sig=%d pc=%p word=%08x addr=%p x28=%p sp=%p\n",
            sig, (void *)(uintptr_t)ctx->pc, word,
            sig == SIGSEGV || sig == SIGBUS ? info->si_addr : NULL,
            (void *)(uintptr_t)ctx->regs[28], (void *)(uintptr_t)ctx->sp);
  }
#      elif defined(__APPLE__)
  if (dbg_fault_trace > 0) {
    uintptr_t pc = (uintptr_t)arm_thread_state64_get_pc(ctx->__ss);
    uintptr_t lr = (uintptr_t)arm_thread_state64_get_lr(ctx->__ss);
    uintptr_t sp = (uintptr_t)arm_thread_state64_get_sp(ctx->__ss);
    uintptr_t fpreg = (uintptr_t)arm_thread_state64_get_fp(ctx->__ss);
    uint64_t x28 = ctx->__ss.__x[28], far = ctx->__es.__far;
    uint32_t esr = ctx->__es.__esr, word = 0;
    if (pc && ((pc & 3) == 0) && IsValidPtr((char *)pc))
      word = AIWN_LOAD_AS(uint32_t, (void *)pc);
    fprintf(stderr,
            "AIWN_A64_FAULT sig=%d code=%d pc=%p (%s) word=%08x lr=%p (%s) "
            "addr=%p far=%p esr=%08x (ec=%02x) x28=%p sp=%p fp=%p Fs=%p Gs=%p "
            "x0=%llx x1=%llx x2=%llx x3=%llx\n",
            sig, info ? info->si_code : 0, (void *)pc, DbgLookupSym(pc),
            word, (void *)lr, DbgLookupSym(lr),
            (info && (sig == SIGSEGV || sig == SIGBUS)) ? info->si_addr : NULL,
            (void *)(uintptr_t)far, esr, (esr >> 26) & 0x3fu,
            (void *)(uintptr_t)x28, (void *)sp, (void *)fpreg, (void *)Fs,
            GetHolyGs(), (unsigned long long)ctx->__ss.__x[0],
            (unsigned long long)ctx->__ss.__x[1],
            (unsigned long long)ctx->__ss.__x[2],
            (unsigned long long)ctx->__ss.__x[3]);
    DbgTraceFrames(fpreg, DbgLookupSym);
    fflush(stderr);
  }
  SetWriteNP(1);
#      endif
  // Match the saved-register layout in swapctxAARCH64.s.
  /* AiwniosDbgCB copies 33 * 8 bytes; keep >=33 slots on every arch. */
  int64_t actx[33] = {0};
  for (int i = 18; i <= 29; i++) {
#      if defined(__linux__)
    actx[i - 18] = ctx->regs[i];
#      elif defined(__FreeBSD__)
    actx[i - 18] = ctx->mc_gpregs.gp_x[i];
#      elif defined(__APPLE__)
    if (i < 29)
      actx[i - 18] = ctx->__ss.__x[i];
#      endif
  }
#      if defined(__linux__)
  actx[21] = ctx->sp;
  actx[22] = ctx->pc;
#      elif defined(__FreeBSD__)
  actx[21] = ctx->mc_gpregs.gp_sp;
  actx[22] = ctx->mc_gpregs.gp_elr;
#      elif defined(__APPLE__)
  // x29 is separate from the x0..x28 array in Darwin's thread state.
  actx[11] = arm_thread_state64_get_fp(ctx->__ss);
  actx[21] = arm_thread_state64_get_sp(ctx->__ss);
  actx[22] = arm_thread_state64_get_pc(ctx->__ss);
#      endif
  if (!DbgCallGuestCB(sig, actx, 1, NULL)) {
    extern char *WhichFun(char *fptr);
    void *pc = (void *)(uintptr_t)actx[22], *sp = (void *)(uintptr_t)actx[21];
    char *fn = pc ? WhichFun((char *)pc) : NULL;
    fprintf(stderr, "AIWN FATAL SIGNAL sig=%d pc=%p (%s) addr=%p sp=%p\n",
            sig, pc, fn ? fn : "?",
            (sig == SIGSEGV || sig == SIGBUS) ? info->si_addr : NULL, sp);
    fflush(stderr);
    abort();
  }
#    endif
#    if (defined(__riscv__) || defined(__riscv)) && defined(__linux__)
  int64_t actx[64] = {0};
  ucontext_t *uc = (ucontext_t *)_ctx;
  if (uc) {
    unsigned long *g = uc->uc_mcontext.__gregs;
    actx[0] = (int64_t)g[0]; /* pc */
    actx[1] = (int64_t)g[2]; /* sp */
    actx[2] = (int64_t)g[8]; /* s0 */
    actx[3] = (int64_t)g[9]; /* s1 */
    DO(10, actx[4 + i] = (int64_t)g[18 + i]); /* s2..s11 */
  }
  if (!DbgCallGuestCB(sig, actx, 1, NULL))
    abort();
#    endif
#    if (defined(__e2k__) || defined(__e2k)) && defined(__linux__)
  ucontext_t *uc = _ctx;
  AirE2kThread *eth = air_e2k_thread();
  AirE2kEntry *ent = eth ? eth->active : NULL;
  uint64_t cr0_lo = uc ? (uint64_t)uc->uc_mcontext.cr0_lo : 0;
  uint64_t cr0_hi = uc ? (uint64_t)uc->uc_mcontext.cr0_hi : 0;
  uint64_t cr1_lo = uc ? (uint64_t)uc->uc_mcontext.cr1_lo : 0;
  uint64_t cr1_hi = uc ? (uint64_t)uc->uc_mcontext.cr1_hi : 0;
  uint64_t sbr = uc ? (uint64_t)uc->uc_mcontext.sbr : 0;
  uint64_t usd_lo = uc ? (uint64_t)uc->uc_mcontext.usd_lo : 0;
  uint64_t usd_hi = uc ? (uint64_t)uc->uc_mcontext.usd_hi : 0;
  uint64_t psp_lo = uc ? (uint64_t)uc->uc_mcontext.psp_lo : 0;
  uint64_t psp_hi = uc ? (uint64_t)uc->uc_mcontext.psp_hi : 0;
  uint64_t pcsp_lo = uc ? (uint64_t)uc->uc_mcontext.pcsp_lo : 0;
  uint64_t pcsp_hi = uc ? (uint64_t)uc->uc_mcontext.pcsp_hi : 0;
  // cr0_hi carries the 8-byte aligned faulting/trapping VLIW bundle IP.
  // When inside an AIR guest activation, ent->sp and ent->fp point into the
  // guest software stack on Fs->stk; fall back to usd_lo for host-only faults.
  uint64_t ip = (cr0_hi & ~(uint64_t)7) ? (cr0_hi & ~(uint64_t)7) : (ent ? ent->pc : 0);
  uint64_t sp = ent ? ent->sp : usd_lo, fp = ent ? ent->fp : 0;
  // Slot layout [0..22] copied by AiwniosDbgCB into Fs->context_save_area:
  // [0..2] = (ip, sp, fp) matching AirE2kContext / TaskContextGet*,
  // [3..13] = Linux E2K sigcontext descriptors, [14..19] = saved %g26..%g31,
  // [20] = 'E2KS' tag so Dr() distinguishes signal snapshots from TaskSave.
  int64_t actx[33] = {
      (int64_t)ip, (int64_t)sp, (int64_t)fp,
      (int64_t)cr0_lo, (int64_t)cr0_hi, (int64_t)cr1_lo, (int64_t)cr1_hi,
      (int64_t)sbr, (int64_t)usd_lo, (int64_t)usd_hi,
      (int64_t)psp_lo, (int64_t)psp_hi, (int64_t)pcsp_lo, (int64_t)pcsp_hi,
  };
  if (ent) {
    DO(6, actx[14 + i] = (int64_t)ent->saved_g[i]);
  }
  actx[20] = 0x45324B53LL;
  CHashExport *exp = NULL;
  if (Fs && Fs->hash_table &&
      (exp = (CHashExport *)HashFind("AiwniosDbgCB", Fs->hash_table,
                                     HTT_EXPORT_SYS_SYM, 1))) {
    FFI_CALL_TOS_2(exp->val, sig, (int64_t)(uintptr_t)actx);
    if (sig == SIGTRAP)
      return;
  }
  extern char *WhichFun(char *fptr);
  char *fn = ip ? WhichFun((char *)(uintptr_t)ip) : NULL;
  fprintf(stderr,
          "AIWN FATAL SIGNAL sig=%d ip=%p (%s) addr=%p sp=%p fp=%p "
          "cr0_hi=%llx cr1_lo=%llx usd_lo=%llx pcsp_lo=%llx\n",
          sig, (void *)(uintptr_t)ip, fn ? fn : "?",
          (info && (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL ||
                    sig == SIGFPE))
              ? info->si_addr
              : NULL,
          (void *)(uintptr_t)sp, (void *)(uintptr_t)fp,
          (unsigned long long)cr0_hi, (unsigned long long)cr1_lo,
          (unsigned long long)usd_lo, (unsigned long long)pcsp_lo);
  fflush(stderr);
  abort();
#    endif
#    if defined(__s390x__) && defined(__linux__)
  int64_t actx[64] = {0};
  ucontext_t *uc = (ucontext_t *)_ctx;
  if (uc) {
    actx[0] = (int64_t)uc->uc_mcontext.psw.addr;
    actx[1] = (int64_t)uc->uc_mcontext.gregs[15];
    actx[2] = (int64_t)uc->uc_mcontext.gregs[11];
    DO(5, actx[3 + i] = (int64_t)uc->uc_mcontext.gregs[6 + i]);
    actx[8] = (int64_t)uc->uc_mcontext.gregs[12];
    actx[9] = (int64_t)uc->uc_mcontext.gregs[13];
  }
  if (!DbgCallGuestCB(sig, actx, 1, NULL)) {
    extern char *WhichFun(char *fptr);
    uintptr_t ip = (uintptr_t)actx[0];
    Dl_info dli = {0};
    const char *sym = ip ? WhichFun((char *)ip) : NULL;
    uintptr_t base = 0;
    if (!sym && ip && dladdr((void *)ip, &dli)) {
      sym = dli.dli_sname ? dli.dli_sname : dli.dli_fname;
      base = (uintptr_t)dli.dli_fbase;
    }
    fprintf(stderr,
            "AIWN FATAL SIGNAL (s390x) sig=%d ip=%p (off=0x%llx %s) addr=%p sp=%p fp=%p r14=%p\n",
            sig, (void *)ip, (unsigned long long)(base ? ip - base : 0),
            sym ? sym : "?", info ? info->si_addr : NULL,
            (void *)(uintptr_t)actx[1], (void *)(uintptr_t)actx[2],
            uc ? (void *)(uintptr_t)uc->uc_mcontext.gregs[14] : NULL);
    if (uc) {
      uint64_t ar_fs = ((uint64_t)uc->uc_mcontext.aregs[2] << 32) | uc->uc_mcontext.aregs[3];
      uint64_t ar_gs = ((uint64_t)uc->uc_mcontext.aregs[4] << 32) | uc->uc_mcontext.aregs[5];
      fprintf(stderr, "  ar_fs(a2:a3)=%016llx ar_gs(a4:a5)=%016llx\n",
              (unsigned long long)ar_fs, (unsigned long long)ar_gs);
      for (int r = 0; r < 16; r += 4)
        fprintf(stderr, "  r%02d=%016llx r%02d=%016llx r%02d=%016llx r%02d=%016llx\n",
                r, (unsigned long long)uc->uc_mcontext.gregs[r],
                r + 1, (unsigned long long)uc->uc_mcontext.gregs[r + 1],
                r + 2, (unsigned long long)uc->uc_mcontext.gregs[r + 2],
                r + 3, (unsigned long long)uc->uc_mcontext.gregs[r + 3]);
    }
    if (ip > 32 && IsValidPtr((char *)(ip - 32)) && IsValidPtr((char *)(ip + 31))) {
      fprintf(stderr, "  code[ip-32..ip+32]:");
      for (int o = -32; o < 32; o++)
        fprintf(stderr, " %02x", ((const unsigned char *)ip)[o]);
      fprintf(stderr, "\n");
    }
    uintptr_t sp = (uintptr_t)actx[1];
    for (int d = 0; d < 16 && sp && !(sp & 7) && IsValidPtr((char *)sp); d++) {
      uintptr_t next_sp = *(uintptr_t *)sp;
      if (next_sp <= sp || next_sp - sp > 0x100000 ||
          !IsValidPtr((char *)next_sp) || !IsValidPtr((char *)(next_sp + 112)))
        break;
      uintptr_t ret = *(uintptr_t *)(next_sp + 112);
      Dl_info fdli = {0};
      const char *fsym = ret ? WhichFun((char *)ret) : NULL;
      uintptr_t fbase = 0;
      if (!fsym && ret && dladdr((void *)ret, &fdli)) {
        fsym = fdli.dli_sname ? fdli.dli_sname : fdli.dli_fname;
        fbase = (uintptr_t)fdli.dli_fbase;
      }
      fprintf(stderr, "  frame[%d] pc=%p (off=0x%llx %s)\n", d, (void *)ret,
              (unsigned long long)(fbase ? ret - fbase : 0), fsym ? fsym : "?");
      sp = next_sp;
    }
    fflush(stderr);
    abort();
  }
#    endif
}
#  endif
void InstallDbgSignalsForThread(void) {
  /* SigHandler must not call getenv() (not async-signal-safe): latch the
   * platform's fault-trace knob before any handler can run. */
  if (__atomic_load_n(&dbg_fault_trace, __ATOMIC_RELAXED) < 0)
#if defined(__OpenBSD__)
    __atomic_store_n(&dbg_fault_trace, getenv("AIWN_OBSD_FAULT") != NULL,
                     __ATOMIC_RELAXED);
#else
    __atomic_store_n(&dbg_fault_trace, getenv("AIWN_A64_FAULT") != NULL,
                     __ATOMIC_RELAXED);
#endif
  struct sigaction sa = {
      .sa_flags = SA_SIGINFO,
      .sa_sigaction = SigHandler,
  };
#  if AIWN_ARCH_E2K || defined(__e2k__) || defined(__e2k)
  // Forward synchronous faults and SIGTRAP to SigHandler -> AiwniosDbgCB.
  // E2K has no separate Div0Rt SIGFPE handler, so include SIGFPE here as well.
  // Under -d, an attached external gdb-e2k intercepts signals first.
  int sigs[] = {SIGSEGV, SIGBUS, SIGTRAP, SIGILL, SIGFPE, -1};
#  else
  int sigs[] = {SIGSEGV, SIGBUS, SIGTRAP, SIGILL, -1};
#  endif
  for (int *sigp = sigs; *sigp != -1; sigp++)
    sigaction(*sigp, &sa, 0);
}
// This happens when after we call DebuggerClientEnd
void DebuggerClientSetGreg(void *task, int64_t which, int64_t v) {
  WriteMsg(DBG_MSG_SET_GREG, task, gettid(), which, v);
  GrabDebugger(SIGCONT);
}
void DebuggerClientStart(void *task, void **write_regs_to) {
  WriteMsg(DBG_MSG_START, task, gettid(), write_regs_to);
  GrabDebugger(SIGCONT);
}
void DebuggerClientEnd(void *task, int64_t wants_singlestep) {
  WriteMsg(DBG_MSG_RESUME, task, gettid(), wants_singlestep);
  GrabDebugger(SIGCONT);
}
#endif /* POSIX */
