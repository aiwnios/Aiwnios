/* Same production Win32 state machines as the Linux sanitizer harness, with
 * real Windows ABI/OS calls instead of a waitable-object shim. Under Wine
 * these are still Wine's API implementations, not a native Windows result. */
#ifdef NDEBUG
#  error This verifier requires active assertions
#endif
#ifndef _WIN64
#  error Build this verifier for Windows x86-64
#endif

#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "aiwn_asm.h"
#include "aiwn_que.h"

/* cque.c also exports QueDel for guest-heap lists. The debugger mailbox
 * uses its CRT allocation/free path and must never call that routine. */
void __AIWNIOS_Free(void *unused) {
  (void)unused;
  abort();
}

enum { WORKERS = 4, ROUNDS = 6, WAIT_MS = 5000, BUFFER_BYTES = 8192 };
typedef struct {
  HANDLE wake_event, sleep_timer;
  bool sleep_timer_is_t2;
  int64_t sleep, no_sleep;
} CCPU;
static CCPU cores[WORKERS];
static _Thread_local int64_t core_num;

#include "platform/multic_win32_timer_types.inc"
#include "platform/multic_win32_timer_probe.inc"
#include "platform/multic_win32_timer.inc"
#include "platform/multic_win32_sleep.inc"
#include "platform/multic_win32_wake.inc"
#include "platform/dbg_win32_mailbox_types.inc"
#include "platform/dbg_win32_mailbox.inc"
#include "platform/dbg_win32_slot_types.inc"
#include "platform/dbg_win32_slot_find.inc"
#include "platform/dbg_win32_slot_watch.inc"
#include "platform/mem_win32.inc"

typedef struct {
  unsigned id;
  DWORD tid;
  HANDLE thread, start, step;
  unsigned char *mem;
} Worker;

static void join_object(HANDLE object) {
  assert(WaitForSingleObject(object, WAIT_MS) == WAIT_OBJECT_0);
}

static void check_allocation(unsigned char *mem) {
  MEMORY_BASIC_INFORMATION mbi;
  assert(mem && VirtualQuery(mem, &mbi, sizeof mbi) == sizeof mbi);
  assert(mbi.AllocationBase == mem && mbi.State == MEM_COMMIT);
  assert(mbi.Protect == PAGE_READWRITE && mbi.RegionSize >= BUFFER_BYTES);
  assert(IsValidPtr((char *)mem) && IsValidPtr((char *)mem + BUFFER_BYTES - 1));
  assert(mem[0] == 0 && mem[BUFFER_BYTES - 1] == 0);
}

static char expected_prefix(unsigned round) { return round % 2 == 0 ? 'T' : 'W'; }

static DWORD WINAPI worker(LPVOID arg) {
  Worker *w = arg;
  core_num = w->id;
  // This is the ordinary registration API. No exception handler is installed.
  DebuggerClientWatchThisTID();
  w->mem = NewVirtualChunk(BUFFER_BYTES, false, false);
  check_allocation(w->mem);
  w->mem[0] = (unsigned char)(13 + w->id);
  w->mem[BUFFER_BYTES - 1] = (unsigned char)(42 + w->id);
  WriteMsg("ready:%u", w->id);

  for (unsigned round = 1; round <= ROUNDS; ++round) {
    join_object(w->start);
    const bool deadline = expected_prefix(round) == 'T';
    MPSleepHP(deadline ? 10000 : 10000000);
    assert(__atomic_load_n(&cores[w->id].sleep, __ATOMIC_SEQ_CST) == WIN_SLEEP_IDLE);
    if (!deadline)
      MPSleepHP(0); // Consume the wake's no_sleep credit.
    WriteMsg("%c:%u:%u", expected_prefix(round), w->id, round);
    assert(SetEvent(w->step));
  }

  // This is fixture-owned cooperative stop, not the product's __ShutdownCore.
  join_object(w->start);
  assert(w->mem[0] == (unsigned char)(13 + w->id));
  assert(w->mem[BUFFER_BYTES - 1] == (unsigned char)(42 + w->id));
  assert(VirtualFree(w->mem, 0, MEM_RELEASE));
  WriteMsg("done:%u", w->id);
  return 0;
}

/* Once positive, the actual FIFO stays nonempty until this sole consumer
 * reads. Bounding the outer wait catches a lost message without hanging. */
static void read_message(char *out, size_t cap) {
  ULONGLONG until = GetTickCount64() + WAIT_MS;
  while (!MsgPoll()) {
    ULONGLONG now = GetTickCount64();
    assert(now < until);
    assert(WaitForSingleObject(debugger_msg_ev, (DWORD)(until - now)) != WAIT_FAILED);
  }
  ReadMsg(out, cap);
}

static void check_message_set(const char *label) {
  bool seen[WORKERS] = {0};
  for (unsigned i = 0; i < WORKERS; ++i) {
    char text[sizeof(((_CDbgMsgQue *)0)->msg)], label_read[16], extra;
    unsigned id;
    read_message(text, sizeof text);
    assert(sscanf(text, "%15[^:]:%u%c", label_read, &id, &extra) == 2);
    assert(strcmp(label_read, label) == 0 && id < WORKERS && !seen[id]);
    seen[id] = true;
  }
}

static void wake_when_waiting(unsigned core) {
  const ULONGLONG until = GetTickCount64() + WAIT_MS;
  while (__atomic_load_n(&cores[core].sleep, __ATOMIC_SEQ_CST) != WIN_SLEEP_WAITING) {
    assert(GetTickCount64() < until);
    Sleep(1);
  }
  MPAwake(core);
}

static void check_registry(const Worker *workers) {
  join_object(debugger_mtx);
  for (unsigned i = 0; i < WORKERS; ++i) {
    const int64_t slot = FindThreadSlotByTid(workers[i].tid);
    assert(slot >= 0);
    assert(GetThreadId(active_threads[slot]) == workers[i].tid);
    assert(WaitForSingleObject(thread_resume_ev[slot], 0) == WAIT_TIMEOUT);
    // Each live worker owns a different unaliased ordinary RW allocation.
    for (unsigned j = 0; j < i; ++j)
      assert(workers[j].mem != workers[i].mem);
  }
  assert(ReleaseMutex(debugger_mtx));
}

static void exercise(bool force_fallback) {
  Worker workers[WORKERS] = {0};
  PFN_NtCreateTimer2 real_create_timer2 = pNtCreateTimer2;
  if (force_fallback)
    pNtCreateTimer2 = NULL; // Exercise the product's missing-Timer2 fallback.
  // Independently observe one actual timer signal through the OS wait API.
  WinTimer timer;
  assert(WinTimerCreate(&timer));
  assert(!force_fallback || !timer.is_timer2);
  assert(WinTimerSet(&timer, -100000, 0));
  join_object(timer.handle);
  WinTimerCancel(&timer);
  assert(CloseHandle(timer.handle));
  debugger_mtx = CreateMutexW(NULL, FALSE, NULL);
  debugger_msg_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
  assert(debugger_mtx && debugger_msg_ev);
  QueInit(&debugger_msgs);
  WriteMsg("first");
  WriteMsg("second");
  char text[sizeof(((_CDbgMsgQue *)0)->msg)];
  read_message(text, sizeof text);
  assert(strcmp(text, "first") == 0);
  read_message(text, sizeof text);
  assert(strcmp(text, "second") == 0 && !MsgPoll());
  for (unsigned i = 0; i < WORKERS; ++i) {
    Worker *w = &workers[i];
    w->id = i;
    w->start = CreateEventW(NULL, FALSE, FALSE, NULL);
    w->step = CreateEventW(NULL, FALSE, FALSE, NULL);
    assert(w->start && w->step);
    w->thread = CreateThread(NULL, 0, worker, w, 0, &w->tid);
    assert(w->thread && w->tid);
  }
  check_message_set("ready");
  check_registry(workers);
  for (unsigned round = 1; round <= ROUNDS; ++round) {
    bool seen[WORKERS] = {0};
    for (unsigned i = 0; i < WORKERS; ++i)
      assert(SetEvent(workers[i].start));
    if (expected_prefix(round) == 'W')
      for (unsigned i = 0; i < WORKERS; ++i)
        wake_when_waiting(i);
    for (unsigned i = 0; i < WORKERS; ++i) {
      char got, extra;
      unsigned id, message_round;
      read_message(text, sizeof text);
      assert(sscanf(text, "%c:%u:%u%c", &got, &id, &message_round, &extra) == 3);
      assert(got == expected_prefix(round) && message_round == round);
      assert(id < WORKERS && !seen[id]);
      seen[id] = true;
    }
    for (unsigned i = 0; i < WORKERS; ++i)
      join_object(workers[i].step);
  }
  for (unsigned i = 0; i < WORKERS; ++i)
    assert(SetEvent(workers[i].start));
  check_message_set("done");

  unsigned used_timer2 = 0;
  for (unsigned i = 0; i < WORKERS; ++i) {
    Worker *w = &workers[i];
    join_object(w->thread);
    DWORD code;
    assert(GetExitCodeThread(w->thread, &code) && code == 0);
    assert(cores[i].sleep == WIN_SLEEP_IDLE && cores[i].no_sleep == 0);
    assert(WaitForSingleObject(cores[i].wake_event, 0) == WAIT_TIMEOUT);
    used_timer2 += cores[i].sleep_timer_is_t2;
    assert(CloseHandle(cores[i].wake_event));
    assert(CloseHandle(cores[i].sleep_timer));
    cores[i] = (CCPU){0};
    assert(CloseHandle(w->start) && CloseHandle(w->step) && CloseHandle(w->thread));
  }
  assert(!force_fallback || used_timer2 == 0);
  assert(!MsgPoll());
  // Fixture-owned slot retirement after every registrant has joined. This
  // is deliberately not a claim that the product has a slot retirement API.
  for (unsigned i = 0; i < WORKERS; ++i) {
    assert(active_threads[i] && thread_resume_ev[i]);
    assert(CloseHandle(active_threads[i]) && CloseHandle(thread_resume_ev[i]));
    active_threads[i] = thread_resume_ev[i] = NULL;
    active_tids[i] = 0;
  }
  assert(!active_threads[WORKERS]);
  assert(CloseHandle(debugger_msg_ev) && CloseHandle(debugger_mtx));
  pNtCreateTimer2 = real_create_timer2;
  printf("%s: %u registered workers, %u FIFO handoffs, %u timer-only sleep requests, "
         "%u Timer2 workers, all joined and owned handles closed\n",
         force_fallback ? "forced WaitableTimer" : "default API selection",
         WORKERS, WORKERS * ROUNDS, WORKERS * ROUNDS / 2, used_timer2);
}

int main(void) {
  /* Do not alter process mitigation policy. Initialize the ordinary chunk
   * path serially before launching workers. */
  (void)win_mem_init;
  unsigned char *control = NewVirtualChunk(BUFFER_BYTES, false, false);
  check_allocation(control);
  assert(VirtualFree(control, 0, MEM_RELEASE));
  MEMORY_BASIC_INFORMATION mbi;
  assert(VirtualQuery(control, &mbi, sizeof mbi) == sizeof mbi && mbi.State == MEM_FREE);

  exercise(false);
  exercise(true);
  puts("WIN32_NATIVE_API_PASS");
  return 0;
}
