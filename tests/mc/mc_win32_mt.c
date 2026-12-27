/* Exercise the production Win32 sleep/wake and debugger FIFO code on Linux.
 * Only waitable-object APIs are shimmed. This is a functional harness, not
 * evidence about Windows scheduler timing or native thread contexts. */
#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#  error This verifier requires active assertions
#endif
#include "aiwn_que.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define NTAPI
typedef int32_t LONG;
typedef uint32_t DWORD, ULONG;
typedef int64_t LONGLONG;
typedef int BOOL, BOOLEAN;
typedef struct {
  int64_t QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER;
enum { FALSE, TRUE, WAIT_OBJECT_0 = 0, WAIT_TIMEOUT = 258 };
#define WAIT_FAILED      UINT32_MAX
#define INFINITE         UINT32_MAX
#define TIMER_ALL_ACCESS 0x001f0003
enum object_kind { EVENT, TIMER, MUTEX };
typedef struct Object {
  enum object_kind kind;
  bool signaled, armed;
  struct timespec deadline;
  pthread_mutex_t mutex;
} *HANDLE;
typedef HANDLE *PHANDLE;
typedef void *PVOID;
typedef ULONG ACCESS_MASK;

static pthread_mutex_t wait_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wait_change;
static unsigned signals, event_consumptions, timer_consumptions;
static atomic_uint timer2_arms, fallback_arms, single_calls;

static struct timespec now(void) {
  struct timespec ts;
  assert(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
  return ts;
}

static struct timespec after_ns(uint64_t ns) {
  struct timespec ts = now();
  ts.tv_sec += (time_t)(ns / 1000000000);
  ts.tv_nsec += (long)(ns % 1000000000);
  if (ts.tv_nsec >= 1000000000) {
    ++ts.tv_sec;
    ts.tv_nsec -= 1000000000;
  }
  return ts;
}

static bool earlier(struct timespec a, struct timespec b) {
  return a.tv_sec < b.tv_sec || (a.tv_sec == b.tv_sec && a.tv_nsec < b.tv_nsec);
}

static HANDLE object(enum object_kind kind) {
  HANDLE h = calloc(1, sizeof *h);
  assert(h);
  h->kind = kind;
  if (kind == MUTEX)
    assert(pthread_mutex_init(&h->mutex, NULL) == 0);
  return h;
}

static void close_object(HANDLE h) {
  if (h && h->kind == MUTEX)
    assert(pthread_mutex_destroy(&h->mutex) == 0);
  free(h);
}

static HANDLE CreateEventW(void *security, BOOL manual, BOOL init,
                           const void *name) {
  assert(!security && !manual && !name);
  HANDLE h = object(EVENT);
  h->signaled = init;
  return h;
}
static BOOL SetEvent(HANDLE h) {
  assert(h && h->kind == EVENT);
  assert(!pthread_mutex_lock(&wait_lock));
  h->signaled = true; /* Multiple SetEvent calls coalesce. */
  ++signals;
  assert(!pthread_cond_broadcast(&wait_change));
  assert(!pthread_mutex_unlock(&wait_lock));
  return TRUE;
}
static BOOL ReleaseMutex(HANDLE h) {
  assert(h->kind == MUTEX && !pthread_mutex_unlock(&h->mutex));
  return TRUE;
}

static HANDLE CreateWaitableTimerExW(void *security, const void *name,
                                     DWORD flags, DWORD access) {
  (void)flags;
  (void)access;
  assert(!security && !name);
  return object(TIMER);
}

static BOOL arm_relative(HANDLE h, LARGE_INTEGER *due) {
  assert(h && h->kind == TIMER && due->QuadPart < 0);
  assert(!pthread_mutex_lock(&wait_lock));
  h->deadline = after_ns((uint64_t)(-due->QuadPart) * 100);
  h->signaled = false; /* Setting resets an already-signaled timer. */
  h->armed = true;
  assert(!pthread_cond_broadcast(&wait_change));
  assert(!pthread_mutex_unlock(&wait_lock));
  return TRUE;
}
static BOOL SetWaitableTimer(HANDLE h, LARGE_INTEGER *due, LONG period,
                             void *callback, void *argument, BOOL resume) {
  assert(!period && !callback && !argument && !resume);
  atomic_fetch_add(&fallback_arms, 1);
  return arm_relative(h, due);
}

static BOOL CancelWaitableTimer(HANDLE h) {
  assert(h && h->kind == TIMER);
  assert(!pthread_mutex_lock(&wait_lock));
  if (h->armed && !earlier(now(), h->deadline))
    h->signaled = true; /* Cancel prevents a future signal; it doesn't reset. */
  h->armed = false;
  assert(!pthread_cond_broadcast(&wait_change));
  assert(!pthread_mutex_unlock(&wait_lock));
  return TRUE;
}

static DWORD WaitForMultipleObjects(DWORD n, HANDLE *handles, BOOL all,
                                    DWORD ms) {
  assert(n && !all);
  struct timespec end =
      ms == INFINITE ? (struct timespec){0} : after_ns((uint64_t)ms * 1000000);
  assert(!pthread_mutex_lock(&wait_lock));
  for (;;) {
    struct timespec at = now(), earliest = end;
    bool timed = ms != INFINITE;
    for (DWORD i = 0; i < n; ++i) {
      HANDLE h = handles[i];
      assert(h && h->kind != MUTEX);
      if (h->armed && !earlier(at, h->deadline))
        h->armed = false, h->signaled = true;
      if (h->signaled) {
        h->signaled = false;
        if (h->kind == TIMER)
          ++timer_consumptions;
        else
          ++event_consumptions;
        assert(!pthread_mutex_unlock(&wait_lock));
        return WAIT_OBJECT_0 + i; /* Wait-any returns the lowest ready index. */
      }
      if (h->armed && (!timed || earlier(h->deadline, earliest)))
        earliest = h->deadline, timed = true;
    }
    if (ms != INFINITE && !earlier(at, end)) {
      assert(!pthread_mutex_unlock(&wait_lock));
      return WAIT_TIMEOUT;
    }
    int rc = timed ? pthread_cond_timedwait(&wait_change, &wait_lock, &earliest)
                   : pthread_cond_wait(&wait_change, &wait_lock);
    assert(rc == 0 || rc == ETIMEDOUT);
  }
}
static DWORD WaitForSingleObject(HANDLE h, DWORD ms) {
  if (h->kind == MUTEX) {
    assert(ms == INFINITE && !pthread_mutex_lock(&h->mutex));
    return WAIT_OBJECT_0;
  }
  atomic_fetch_add(&single_calls, 1);
  return WaitForMultipleObjects(1, &h, FALSE, ms);
}

LONG NtDelayExecution(BOOLEAN alertable, PLARGE_INTEGER due) {
  assert(!alertable && due->QuadPart < 0);
  struct timespec until = after_ns((uint64_t)-due->QuadPart * 100);
  int rc;
  do {
    rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL);
  } while (rc == EINTR);
  assert(!rc);
  return 0;
}

/* Actual x86-64 LBts/LBtr are equivalent sequentially consistent RMWs.
 * Model these operations with visible atomics so TSan can check the order. */
static bool Bt(int64_t *p, unsigned bit) {
  return ((uint64_t)__atomic_load_n(p, __ATOMIC_RELAXED) >> bit & 1) != 0;
}
static bool LBts(int64_t *p, unsigned bit) {
  int64_t mask = (int64_t)(UINT64_C(1) << bit);
  return (__atomic_fetch_or(p, mask, __ATOMIC_SEQ_CST) & mask) != 0;
}
static bool LBtr(int64_t *p, unsigned bit) {
  int64_t mask = (int64_t)(UINT64_C(1) << bit);
  return (__atomic_fetch_and(p, ~mask, __ATOMIC_SEQ_CST) & mask) != 0;
}

#define AIWN_WIN32_TIMER_TYPES_ONLY 1
#include "platform/multic_win32.inc"
#undef AIWN_WIN32_TIMER_TYPES_ONLY

static AIWN_NTSTATUS create_timer2(HANDLE *h, void *unused, void *attr,
                                   ULONG flags, ULONG access) {
  assert(!unused && !attr && flags == 4 && access == TIMER_ALL_ACCESS);
  *h = object(TIMER);
  return STATUS_SUCCESS;
}
static AIWN_NTSTATUS set_timer2(HANDLE h, PLARGE_INTEGER due,
                                PLARGE_INTEGER period,
                                AIWN_T2_SET_PARAMETERS *p) {
  assert(!period && !p->Version && !p->Reserved && !p->NoWakeTolerance);
  atomic_fetch_add(&timer2_arms, 1);
  assert(arm_relative(h, due));
  return STATUS_SUCCESS;
}
static AIWN_NTSTATUS cancel_timer2(HANDLE h, AIWN_T2_CANCEL_PARAMETERS *p) {
  assert(!p->Version && !p->Reserved && CancelWaitableTimer(h));
  return STATUS_SUCCESS;
}
static AIWN_NTSTATUS wait_single_nt(HANDLE h, BOOLEAN alertable,
                                    PLARGE_INTEGER to) {
  assert(!alertable && !to &&
         WaitForSingleObject(h, INFINITE) == WAIT_OBJECT_0);
  return STATUS_SUCCESS;
}

/* Ordinary read/write virtual allocation, with one portable allocation
 * failure injected at the OS boundary. No executable memory is allocated. */
#define MEM_RESERVE            0x2000u
#define MEM_COMMIT             0x1000u
#define MEM_TOP_DOWN           0x100000u
#define MEM_FREE               0x10000u
#define PAGE_READWRITE         0x04u
#define PAGE_EXECUTE_READWRITE 0x40u
typedef const void *LPCVOID;
typedef struct {
  DWORD dwAllocationGranularity;
} SYSTEM_INFO;
typedef struct {
  bool EnableBottomUpRandomization;
} PROCESS_MITIGATION_ASLR_POLICY;
typedef struct {
  void *BaseAddress;
  size_t RegionSize;
  DWORD State;
} MEMORY_BASIC_INFORMATION;
typedef BOOL (*fp_GetProcessMitigationPolicy_t)(HANDLE, int, void *, size_t);
enum { ProcessASLRPolicy };
static bool fail_next_alloc;
static unsigned alloc_attempts;

static void GetSystemInfo(SYSTEM_INFO *info) {
  info->dwAllocationGranularity = 65536;
}
static HANDLE GetCurrentProcess(void) {
  /* No process query is needed when policy discovery is not available. */
  return NULL;
}
static fp_GetProcessMitigationPolicy_t
DynamicFptr_GetProcessMitigationPolicy(void) {
  return NULL;
}
static size_t VirtualQuery(LPCVOID ptr, MEMORY_BASIC_INFORMATION *info,
                           size_t n) {
  (void)ptr;
  (void)info;
  (void)n;
  /* This test uses no low-32 allocations; never emulate an address map. */
  abort();
}
static void *VirtualAlloc(void *address, size_t bytes, DWORD flags,
                          DWORD prot) {
  assert(!address && bytes && prot == PAGE_READWRITE);
  assert(flags == (MEM_RESERVE | MEM_COMMIT | MEM_TOP_DOWN));
  ++alloc_attempts;
  if (fail_next_alloc) {
    fail_next_alloc = false;
    return NULL;
  }
  return calloc(1, bytes);
}

/* Model Win32 InitOnce for the production serialized chunk config path. */
#define CALLBACK
typedef struct {
  int state;
} INIT_ONCE;
typedef INIT_ONCE *PINIT_ONCE;
#define INIT_ONCE_STATIC_INIT {0}
static BOOL InitOnceExecuteOnce(PINIT_ONCE once,
                                BOOL (*fn)(PINIT_ONCE, PVOID, PVOID *),
                                PVOID param, PVOID *ctx) {
  int expected = 0;
  if (__atomic_compare_exchange_n(&once->state, &expected, 1, 0,
                                  __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    BOOL ok = fn(once, param, ctx);
    __atomic_store_n(&once->state, ok ? 2 : 0, __ATOMIC_RELEASE);
    return ok;
  }
  while (__atomic_load_n(&once->state, __ATOMIC_ACQUIRE) != 2)
    sched_yield();
  return TRUE;
}

#define AIWN_WIN32_CHUNK_ONLY 1
#include "platform/mem_win32.inc"
#undef AIWN_WIN32_CHUNK_ONLY

static void allocation_control(void) {
  fail_next_alloc = true;
  assert(!NewVirtualChunk(4096, false, false));
  void *allocation = NewVirtualChunk(4096, false, false);
  assert(allocation && alloc_attempts == 2);
  assert(((unsigned char *)allocation)[4095] == 0);
  free(allocation);
  puts("virtual chunk: ordinary allocation succeeds after one reported OOM");
}

enum {
  WORKERS = 4,
  ROUNDS = 2520
}; /* 20,160 ordinary sends/receives in two API modes. */
typedef struct {
  HANDLE wake_event, sleep_timer;
  bool sleep_timer_is_t2;
  int64_t sleep, no_sleep;
} CCPU;
static CCPU cores[WORKERS];
static _Thread_local int64_t core_num;

/* Include the real implementations in their dependency order. */
#define AIWN_WIN32_SKIP_TIMER_TYPES 1
#define AIWN_WIN32_SKIP_TIMER_PROBE 1
#define AIWN_WIN32_PRIMITIVES_ONLY  1
#include "platform/multic_win32.inc"
#define AIWN_WIN32_MAILBOX_ONLY     1
#include "platform/dbg_win32.inc"
#undef AIWN_WIN32_MAILBOX_ONLY
#undef AIWN_WIN32_PRIMITIVES_ONLY
#undef AIWN_WIN32_SKIP_TIMER_PROBE
#undef AIWN_WIN32_SKIP_TIMER_TYPES

static atomic_uint completed[WORKERS], wake_ack[WORKERS];

static void *sleeper(void *arg) {
  unsigned worker = (unsigned)(uintptr_t)arg;
  core_num = worker;
  for (unsigned i = 1; i <= ROUNDS; ++i) {
    const bool deadline = i % 8 == 0;
    while (atomic_load(&wake_ack[worker]) + 1 < i)
      sched_yield();
    if (deadline)
      /* A wake leaves a no_sleep token. Consume it before the timer test. */
      MPSleepHP(0);
    MPSleepHP(deadline ? 100 : 2000000);
    assert(__atomic_load_n(&cores[worker].sleep, __ATOMIC_SEQ_CST) ==
           WIN_SLEEP_IDLE);
    if (!deadline)
      MPSleepHP(0);
    WriteMsg("%u:%u", worker, i);
    atomic_store(&completed[worker], i);
  }
  return NULL;
}
static void *waker(void *unused) {
  (void)unused;
  for (unsigned i = 1; i <= ROUNDS; ++i) {
    bool done[WORKERS] = {0};
    for (unsigned count = 0; count < WORKERS;) {
      for (unsigned w = 0; w < WORKERS; ++w) {
        if (done[w] || atomic_load(&completed[w]) + 1 < i)
          continue;
        if (i % 8 == 0) {
          if (atomic_load(&completed[w]) < i)
            continue;
        } else {
          if (__atomic_load_n(&cores[w].sleep, __ATOMIC_SEQ_CST) !=
              WIN_SLEEP_WAITING)
            continue;
          MPAwake(w);
        }
        atomic_store(&wake_ack[w], i);
        done[w] = true;
        ++count;
      }
      sched_yield();
    }
  }
  return NULL;
}

static void exercise(bool timer2) {
  if (timer2) {
    pNtCreateTimer2 = create_timer2;
    pNtSetTimer2 = set_timer2;
    pNtCancelTimer2 = cancel_timer2;
    pNtWaitForSingleObject = wait_single_nt;
  }
  pthread_t workers[WORKERS], awaker;
  unsigned before_timers = timer_consumptions;
  unsigned received[WORKERS] = {0};
  for (unsigned i = 0; i < WORKERS; ++i) {
    atomic_store(&completed[i], 0);
    atomic_store(&wake_ack[i], 0);
    assert(!pthread_create(&workers[i], NULL, sleeper, (void *)(uintptr_t)i));
  }
  assert(!pthread_create(&awaker, NULL, waker, NULL));
  for (unsigned i = 0; i < WORKERS * ROUNDS; ++i) {
    char text[32], trailing;
    unsigned worker, seq;
    ReadMsg(text, sizeof text);
    assert(sscanf(text, "%u:%u%c", &worker, &seq, &trailing) == 2);
    assert(worker < WORKERS && seq == ++received[worker]);
  }
  assert(!pthread_join(awaker, NULL));
  for (unsigned i = 0; i < WORKERS; ++i) {
    assert(!pthread_join(workers[i], NULL));
    assert(completed[i] == ROUNDS && received[i] == ROUNDS);
    assert(!cores[i].sleep && !cores[i].no_sleep);
    assert(cores[i].sleep_timer_is_t2 == timer2);
    assert(WaitForSingleObject(cores[i].wake_event, 0) == WAIT_TIMEOUT);
    close_object(cores[i].wake_event);
    close_object(cores[i].sleep_timer);
    cores[i] = (CCPU){0};
  }
  assert(timer_consumptions - before_timers == WORKERS * (ROUNDS / 8));
  assert(!MsgPoll());
  printf("%s: %u sleeps and FIFO handoffs, %u timer expiries\n",
         timer2 ? "Timer2" : "WaitableTimer", WORKERS * ROUNDS,
         timer_consumptions - before_timers);
}

int main(void) {
  alarm(45);
  allocation_control();
  pthread_condattr_t attr;
  assert(!pthread_condattr_init(&attr));
  assert(!pthread_condattr_setclock(&attr, CLOCK_MONOTONIC));
  assert(!pthread_cond_init(&wait_change, &attr));
  assert(!pthread_condattr_destroy(&attr));
  debugger_mtx = object(MUTEX);
  debugger_msg_ev = object(EVENT);
  QueInit(&debugger_msgs);
  WriteMsg("first");
  WriteMsg("second");
  char actual[16];
  assert(MsgPoll());
  ReadMsg(actual, sizeof actual);
  assert(actual[0] == 'f');
  ReadMsg(actual, sizeof actual);
  assert(actual[0] == 's' && !MsgPoll());
  exercise(false);
  exercise(true);
  assert(timer2_arms >= WORKERS * (ROUNDS / 8));
  assert(fallback_arms >= WORKERS * (ROUNDS / 8));
  printf("%u signaled events, %u event consumes, %u single-event waits\n",
         signals, event_consumptions, (unsigned)single_calls);
  close_object(debugger_msg_ev);
  close_object(debugger_mtx);
  assert(!pthread_cond_destroy(&wait_change));
  return 0;
}
