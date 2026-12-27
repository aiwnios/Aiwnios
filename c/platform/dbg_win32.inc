// Windows debugger backend (Win64 SEH / VectoredExceptionHandler).
#ifndef AIWN_WIN32_PRIMITIVES_ONLY
#include "aiwn_asm.h"
#include "aiwn_except.h"
#include "aiwn_hash.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include "aiwn_que.h"
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <errhandlingapi.h>
#include <handleapi.h>
#include <processthreadsapi.h>
#include <sys/types.h>
#include <winnt.h>

#define DBG_MSG_RESUME   "%p:%d,RESUME,%p\n"
#define DBG_MSG_START    "%p:%d,START,%p\n"
#define DBG_MSG_SET_GREG "%p:%d,SGREG,%p,%p\n"
#define DBG_MSG_OK       "OK"

#ifndef SIGCONT
#  define SIGCONT 0x101
#endif

typedef struct CFuckup {
  struct CQue base;
  int64_t signal;
  int64_t pid; /* Win32 Thread ID */
  void *task;
  CONTEXT *_regs;
} CFuckup;

static CFuckup *GetFuckupByTask(CQue *head, void *t) {
  CFuckup *fu;
  for (fu = (CFuckup *)head->next; &fu->base != head;
       fu = (CFuckup *)fu->base.next) {
    if (fu->task == t)
      return fu;
  }
  return NULL;
}

static CFuckup *GetFuckupByPid(CQue *head, int64_t pid) {
  CFuckup *fu;
  for (fu = (CFuckup *)head->next; &fu->base != head;
       fu = (CFuckup *)fu->base.next) {
    if (fu->pid == pid)
      return fu;
  }
  return NULL;
}

static CQue fuckups;

static int64_t win_gettid(void) {
  return (int64_t)GetCurrentThreadId();
}
#endif /* !AIWN_WIN32_PRIMITIVES_ONLY */

typedef struct _CDbgMsgQue {
  CQue base;
  char msg[0x100];
} _CDbgMsgQue;

static CQue debugger_msgs;
static HANDLE debugger_mtx;
static HANDLE debugger_msg_ev;

static void WriteMsg(char const *fmt, ...) {
  WaitForSingleObject(debugger_mtx, INFINITE);
  va_list l;
  va_start(l, fmt);
  _CDbgMsgQue *msg = (_CDbgMsgQue *)malloc(sizeof(_CDbgMsgQue));
  if (msg) {
    vsnprintf(msg->msg, sizeof(msg->msg), fmt, l);
    QueIns(&msg->base, debugger_msgs.last);
    SetEvent(debugger_msg_ev);
  }
  va_end(l);
  ReleaseMutex(debugger_mtx);
}

static int64_t MsgPoll(void) {
  WaitForSingleObject(debugger_mtx, INFINITE);
  int64_t r = QueCnt(&debugger_msgs) != 0;
  ReleaseMutex(debugger_mtx);
  return r;
}

/* Pop FIFO from the queue head (debugger_msgs.next), never LIFO (.last). */
static void ReadMsg(char *buf, size_t cap) {
  for (;;) {
    WaitForSingleObject(debugger_mtx, INFINITE);
    if (debugger_msgs.next != &debugger_msgs) {
      _CDbgMsgQue *msg = (_CDbgMsgQue *)debugger_msgs.next;
      snprintf(buf, cap, "%s", msg->msg);
      QueRem(&msg->base);
      free(msg);
      ReleaseMutex(debugger_mtx);
      return;
    }
    ReleaseMutex(debugger_mtx);
    WaitForSingleObject(debugger_msg_ev, 5);
  }
}

#ifndef AIWN_WIN32_MAILBOX_ONLY
#define HARD_CORE_CNT 64
static HANDLE active_threads[HARD_CORE_CNT];
static DWORD active_tids[HARD_CORE_CNT];
static HANDLE thread_resume_ev[HARD_CORE_CNT];

static int64_t FindThreadSlotByTid(DWORD tid) {
  for (int64_t tr = 0; tr < HARD_CORE_CNT; tr++) {
    if (!__atomic_load_n(&active_threads[tr], __ATOMIC_ACQUIRE))
      break;
    if (active_tids[tr] == tid)
      return tr;
  }
  return -1;
}

void DebuggerClientWatchThisTID(void) {
  DWORD wait = WaitForSingleObject(debugger_mtx, INFINITE);
  if (wait != WAIT_OBJECT_0) {
    if (wait == WAIT_ABANDONED)
      ReleaseMutex(debugger_mtx);
    return;
  }
  int64_t tr;
  for (tr = 0; tr < HARD_CORE_CNT; tr++)
    if (!__atomic_load_n(&active_threads[tr], __ATOMIC_ACQUIRE))
      break;
  if (tr < HARD_CORE_CNT) {
    HANDLE thread = NULL;
    if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(),
                        GetCurrentProcess(), &thread, 0, FALSE,
                        DUPLICATE_SAME_ACCESS)) {
      HANDLE resume = CreateEventA(NULL, FALSE, FALSE, NULL);
      if (resume) {
        active_tids[tr] = GetCurrentThreadId();
        thread_resume_ev[tr] = resume;
        /* Publish a complete slot record to lock-free lookup readers. */
        __atomic_store_n(&active_threads[tr], thread, __ATOMIC_RELEASE);
      } else {
        CloseHandle(thread);
      }
    }
  }
  ReleaseMutex(debugger_mtx);
}
#endif /* !AIWN_WIN32_MAILBOX_ONLY */

#ifndef AIWN_WIN32_PRIMITIVES_ONLY
static int64_t fault_codes[HARD_CORE_CNT];
static int64_t something_happened = 0;

static void GrabDebugger(int64_t code) {
  DWORD tid = GetCurrentThreadId();
  int64_t tr = FindThreadSlotByTid(tid);
  if (tr < 0)
    abort();
  /* Wait until any previous signal bit for this slot is consumed, then publish
   * our fault code and wait on the slot's Win32 auto-reset resume event (zero
   * SuspendThread/ResumeThread ordering deadlock). */
  while (LBts(&something_happened, tr))
    YieldProcessor();
  __atomic_store_n(&fault_codes[tr], code, __ATOMIC_RELEASE);
  SetEvent(debugger_msg_ev);
  WaitForSingleObject(thread_resume_ev[tr], INFINITE);
}

static void AllowNext(int64_t pid) {
  int64_t tr = FindThreadSlotByTid((DWORD)pid);
  if (tr < 0)
    abort();
  SetEvent(thread_resume_ev[tr]);
}

static int64_t DebuggerWait(CQue *head, int64_t *got) {
  for (int64_t s = 0; s < HARD_CORE_CNT; s++) {
    if (LBtr(&something_happened, s)) {
      int64_t tid = (int64_t)active_tids[s];
      CFuckup *fu = GetFuckupByPid(head, tid);
      if (!fu)
        abort();
      while (__atomic_load_n(&fault_codes[s], __ATOMIC_ACQUIRE) == 0)
        YieldProcessor();
      fu->signal = fault_codes[s];
      __atomic_store_n(&fault_codes[s], 0, __ATOMIC_RELEASE);
      if (got)
        *got = tid;
      return 1;
    }
  }
  return 0;
}

static void PTWriteAPtr(void *to, uint64_t v) {
  *(void **)to = (void *)(uintptr_t)v;
}

void DebuggerBegin(void);
static DWORD WINAPI DebuggerThreadEntry(LPVOID unused) {
  (void)unused;
  DebuggerBegin();
  return 0;
}

void DebuggerBegin(void) {
  static int64_t init = 0;
  int64_t is_worker = init;
  if (!init) {
    memset(active_threads, 0, sizeof(active_threads));
    memset(active_tids, 0, sizeof(active_tids));
    memset(thread_resume_ev, 0, sizeof(thread_resume_ev));
    memset(fault_codes, 0, sizeof(fault_codes));
    debugger_mtx = CreateMutexA(NULL, FALSE, NULL);
    debugger_msg_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    QueInit(&debugger_msgs);
    init = 1;
  }
  if (!is_worker) {
    CreateThread(NULL, 0, DebuggerThreadEntry, NULL, 0, NULL);
    WriteMsg(DBG_MSG_OK);
    return;
  }
  char buf[4048];
  ReadMsg(buf, sizeof(buf));
  if (strcmp(buf, DBG_MSG_OK) != 0)
    exit(1);

  QueInit(&fuckups);
  for (;;) {
    if (MsgPoll()) {
      memset(buf, 0, sizeof(buf));
      ReadMsg(buf, sizeof(buf));
      void *task = NULL;
      int tid_i = 0;
      char *colon = strchr(buf, ':');
      char *comma = colon ? strchr(colon + 1, ',') : NULL;
      if (!colon || !comma)
        continue;
      sscanf(buf, "%p:%d", &task, &tid_i);
      int64_t tid = tid_i;
      char *name = comma + 1;
      if (!strncmp(name, "SGREG", 5)) {
        void *t2 = NULL;
        int gott = 0;
        void *which_p = NULL, *val_p = NULL;
        sscanf(buf, DBG_MSG_SET_GREG, &t2, &gott, &which_p, &val_p);
        int64_t which = (int64_t)(uintptr_t)which_p;
        int64_t value = (int64_t)(uintptr_t)val_p;
        CFuckup *fu = NULL;
        for (;;) {
          DebuggerWait(&fuckups, NULL);
          if ((fu = GetFuckupByPid(&fuckups, tid)) && fu->signal == SIGCONT) {
            fu->signal = 0;
            break;
          }
          YieldProcessor();
        }
        switch (which) {
        case 0:
          fu->_regs->Rip = (DWORD64)value;
          break;
        case 1:
          fu->_regs->Rsp = (DWORD64)value;
          break;
        case 2:
          fu->_regs->Rbp = (DWORD64)value;
          break;
        }
        AllowNext(tid);
      } else if (!strncmp(name, "START", 5)) {
        void *t2 = NULL;
        int gott = 0;
        int64_t *write_regs_to = NULL;
        sscanf(buf, DBG_MSG_START, &t2, &gott, &write_regs_to);
        CFuckup *fu = NULL;
        for (;;) {
          DebuggerWait(&fuckups, NULL);
          if ((fu = GetFuckupByPid(&fuckups, tid)) && fu->signal == SIGCONT) {
            fu->signal = 0;
            fu->task = t2;
            break;
          }
          YieldProcessor();
        }
        if (fu && write_regs_to) {
          PTWriteAPtr(&write_regs_to[0], fu->_regs->Rip);
          PTWriteAPtr(&write_regs_to[1], fu->_regs->Rsp);
          PTWriteAPtr(&write_regs_to[2], fu->_regs->Rbp);
        }
        AllowNext(tid);
      } else if (!strncmp(name, "RESUME", 6)) {
        void *t2 = NULL;
        int gott = 0;
        void *ss_p = NULL;
        sscanf(buf, DBG_MSG_RESUME, &t2, &gott, &ss_p);
        int64_t ss = (int64_t)(uintptr_t)ss_p;
        CFuckup *fu = NULL;
        for (;;) {
          DebuggerWait(&fuckups, NULL);
          if ((fu = GetFuckupByPid(&fuckups, tid)) && fu->signal == SIGCONT) {
            fu->signal = 0;
            break;
          }
          YieldProcessor();
        }
        fu = GetFuckupByTask(&fuckups, t2);
        if (!fu) {
          AllowNext(tid);
          continue;
        }
        if (ss)
          fu->_regs->EFlags |= 1u << 8; /* Trap flag */
        QueRem(&fu->base);
        free(fu);
        AllowNext(tid);
      }
    } else {
      int64_t dummy_tid = 0;
      if (!DebuggerWait(&fuckups, &dummy_tid))
        WaitForSingleObject(debugger_msg_ev, 5);
    }
  }
}

#define E(code) EXCEPTION_##code
static LONG WINAPI VectorHandler(EXCEPTION_POINTERS *einfo) {
  DWORD code = einfo->ExceptionRecord->ExceptionCode;
  /* First-chance VEH sees every RaiseException() in the process, including
   * benign Win32/COM/D3D11/driver SEH exceptions on non-guest threads (e.g.
   * SDL dummy video creating D3D11). Only intercept genuine CPU faults/traps
   * on initialized HolyC guest threads. */
  switch (code) {
  case E(ACCESS_VIOLATION):
  case E(IN_PAGE_ERROR):
  case E(ILLEGAL_INSTRUCTION):
  case E(PRIV_INSTRUCTION):
  case E(STACK_OVERFLOW):
  case E(SINGLE_STEP):
  case E(BREAKPOINT):
    break;
  default:
    return EXCEPTION_CONTINUE_SEARCH;
  }
  if (!Fs || !Fs->hash_table)
    return EXCEPTION_CONTINUE_SEARCH;
  CONTEXT *ctx = einfo->ContextRecord;
  CFuckup *fu = (CFuckup *)calloc(1, sizeof *fu);
  int64_t sig = 0;
  QueIns(&fu->base, &fuckups);
  fu->pid = (int64_t)GetCurrentThreadId();
  fu->_regs = ctx;
  int64_t actx[33] = {0}; /* AiwniosDbgCB copies 33 * 8 bytes */
  memset(actx, 0, sizeof(actx));
  actx[0] = (int64_t)ctx->Rip;
  actx[1] = (int64_t)ctx->Rsp;
  actx[2] = (int64_t)ctx->Rbp;
  CHashExport *exp;
  if ((exp = (CHashExport *)HashFind("AiwniosDbgCB", Fs->hash_table,
                                     HTT_EXPORT_SYS_SYM, 1))) {
    switch (code) {
    case E(SINGLE_STEP):
    case E(BREAKPOINT):
      sig = 5;
      break;
    default:
      break;
    }
    FFI_CALL_TOS_2(exp->val, sig, (int64_t)(uintptr_t)actx);
  } else if ((exp = (CHashExport *)HashFind("Exit", Fs->hash_table,
                                            HTT_EXPORT_SYS_SYM, 1))) {
    FFI_CALL_TOS_0(exp->val);
  } else {
    abort();
  }
  return EXCEPTION_CONTINUE_EXECUTION;
}

static LONG WINAPI Div0Handler(EXCEPTION_POINTERS *info) {
  CONTEXT *ctx = info->ContextRecord;
  switch (info->ExceptionRecord->ExceptionCode) {
  case E(FLT_DIVIDE_BY_ZERO):
  case E(INT_DIVIDE_BY_ZERO):
    ctx->Rip = (DWORD64)(uintptr_t)throw;
    ctx->Rcx = *(uint64_t *)"DivZero";
    RtlRestoreContext(ctx, 0);
  default:
    return EXCEPTION_CONTINUE_SEARCH;
  }
}

void InstallDbgSignalsForThread(void) {
  AddVectoredExceptionHandler(1, VectorHandler);
  AddVectoredExceptionHandler(1, Div0Handler);
}

void DebuggerClientSetGreg(void *task, int64_t which, int64_t v) {
  WriteMsg(DBG_MSG_SET_GREG, task, (int)win_gettid(), (void *)(uintptr_t)which,
           (void *)(uintptr_t)v);
  GrabDebugger(SIGCONT);
}

void DebuggerClientStart(void *task, void **write_regs_to) {
  WriteMsg(DBG_MSG_START, task, (int)win_gettid(), (void *)write_regs_to);
  GrabDebugger(SIGCONT);
}

void DebuggerClientEnd(void *task, int64_t wants_singlestep) {
  WriteMsg(DBG_MSG_RESUME, task, (int)win_gettid(),
           (void *)(uintptr_t)wants_singlestep);
  GrabDebugger(SIGCONT);
}
#endif /* !AIWN_WIN32_PRIMITIVES_ONLY */
