/* Real-code verifier for c/platform/multic_posix.inc (MPSleepHP / MPAwake).
 * Directly #includes the ACTUAL c/platform/multic_posix.inc with syscall()
 * intercepted for deterministic + pthread futex verification — ZERO toy copies. */
#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif
#include "aiwn_arch.h"
#include "aiwn_hash.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

typedef struct {
  pthread_t pt;
  void *profiler_int;
  int64_t profiler_freq;
  struct itimerval profile_timer;
  int wake_futex;
} CCPU;

typedef struct {
  void *fp, *gs;
  int64_t num;
  CHashTable *parent_table;
  char name[32];
} CorePair;

enum { GUEST_CPU_LIMIT = 64 };
#if !defined(__EMSCRIPTEN__) && !AIWN_OS_HAIKU
static int startup_allowed_cpus[GUEST_CPU_LIMIT];
static int startup_allowed_cpu_count = 0;
#endif

static CCPU cores[8];
static _Thread_local int64_t core_num = 0;
extern _Thread_local CTask *Fs;
static CHashTable *glbl_table = NULL;

static int64_t BoundGuestCpuCount(long n) {
  if (n < 1)
    return 1;
  return n > GUEST_CPU_LIMIT ? GUEST_CPU_LIMIT : n;
}
static void *threadrt(void *p) { return p; }
static void throw(uint64_t code) { (void)code; abort(); }
static void FFI_CALL_TOS_2(void *fp, ...) { (void)fp; }
static void FFI_CALL_TOS_CUSTOM_BP(int64_t bp, void *fp, ...) { (void)bp; (void)fp; }

/* Mocked futex backed by a mutex+condvar so we observe EVERY real futex wait
 * and wake issued by the REAL MPSleepHP() and MPAwake() in multic_posix.inc! */
static pthread_mutex_t g_ftx_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_ftx_cv = PTHREAD_COND_INITIALIZER;
static unsigned long long g_ftx_waits = 0;
static unsigned long long g_ftx_eagain = 0;
static unsigned long long g_ftx_wakes = 0;
static unsigned long long g_ftx_timeouts = 0;
static int g_ftx_deterministic_mode = 0;

static long mc_mock_syscall(long num, ...) {
  if (num != SYS_futex)
    return -1;
  va_list ap;
  va_start(ap, num);
  int *uaddr = va_arg(ap, int *);
  int op = va_arg(ap, int);
  int val = va_arg(ap, int);
  const struct timespec *ts = va_arg(ap, const struct timespec *);
  va_end(ap);

  if (g_ftx_deterministic_mode) {
    if (op == FUTEX_WAIT_PRIVATE) {
      if (__atomic_load_n(uaddr, __ATOMIC_SEQ_CST) != val) {
        g_ftx_eagain++;
        return -1;
      }
      g_ftx_waits++;
      return 0;
    } else if (op == FUTEX_WAKE_PRIVATE) {
      g_ftx_wakes++;
      return 1;
    }
    return 0;
  }

  pthread_mutex_lock(&g_ftx_mu);
  if (op == FUTEX_WAIT_PRIVATE) {
    if (__atomic_load_n(uaddr, __ATOMIC_SEQ_CST) != val) {
      g_ftx_eagain++;
      pthread_mutex_unlock(&g_ftx_mu);
      return -1;
    }
    g_ftx_waits++;
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    if (ts) {
      until.tv_sec += ts->tv_sec;
      until.tv_nsec += ts->tv_nsec;
      if (until.tv_nsec >= 1000000000L) {
        until.tv_sec++;
        until.tv_nsec -= 1000000000L;
      }
    } else {
      until.tv_sec += 1;
    }
    while (__atomic_load_n(uaddr, __ATOMIC_SEQ_CST) == val) {
      int rc = pthread_cond_timedwait(&g_ftx_cv, &g_ftx_mu, &until);
      if (rc != 0) {
        g_ftx_timeouts++;
        break;
      }
    }
  } else if (op == FUTEX_WAKE_PRIVATE) {
    g_ftx_wakes++;
    pthread_cond_broadcast(&g_ftx_cv);
  }
  pthread_mutex_unlock(&g_ftx_mu);
  return 0;
}

#define syscall mc_mock_syscall
#include "platform/multic_posix.inc"
#undef syscall

/* Suppress unused warnings for signal handlers in multic_posix.inc not
 * invoked in this unit test. */
static void mc_multic_keep_refs(void) {
  (void)InteruptRt;
  (void)Div0Rt;
  (void)ExitCoreRt;
  (void)ProfRt;
}

/* Concurrent sleeper/waker stress verifying ZERO lost wakeups on real
 * MPSleepHP() + MPAwake() across 4000 rounds. */
static int g_work_seq = 0;
static int g_done_seq = 0;
static int g_stop = 0;

static void *sleeper_thread(void *arg) {
  (void)arg;
  core_num = 1;
  int seen = 0;
  while (!__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) {
    int w = __atomic_load_n(&g_work_seq, __ATOMIC_ACQUIRE);
    if (w > seen) {
      seen = w;
      __atomic_store_n(&g_done_seq, seen, __ATOMIC_RELEASE);
      continue;
    }
    /* Long timeout (2s): any lost wakeup would immediately cause a 2s stall
     * and increment g_ftx_timeouts! */
    MPSleepHP(2000000);
  }
  return NULL;
}

void mc_test_real_multic(void) {
  mc_multic_keep_refs();

  /* Phase 1: Deterministic protocol orderings on REAL MPSleepHP & MPAwake. */
  g_ftx_deterministic_mode = 1;
  core_num = 0;
  cores[0].wake_futex = 0;

  /* Case A: Early MPAwake BEFORE MPSleepHP -> MPSleepHP MUST NOT call futex_wait! */
  unsigned long long waits_before = g_ftx_waits;
  MPAwake(0);
  assert(__atomic_load_n(&cores[0].wake_futex, __ATOMIC_SEQ_CST) == 2);
  MPSleepHP(100000);
  assert(g_ftx_waits == waits_before);
  assert(__atomic_load_n(&cores[0].wake_futex, __ATOMIC_SEQ_CST) == 0);

  /* Case B: MPSleepHP with no prior wake -> enters futex_wait, then resets to 0. */
  MPSleepHP(100000);
  assert(g_ftx_waits == waits_before + 1);
  assert(__atomic_load_n(&cores[0].wake_futex, __ATOMIC_SEQ_CST) == 0);

  /* Case C: Out-of-bounds core IDs are safely ignored. */
  MPAwake(-1);
  MPAwake(999);
  MPSleepHP(0);
  MPSleepHP(-5);

  /* Phase 2: Concurrent pthread stress (4000 rounds, 0 lost wakeups). */
  g_ftx_deterministic_mode = 0;
  g_ftx_timeouts = 0;
  cores[1].wake_futex = 0;
  __atomic_store_n(&g_work_seq, 0, __ATOMIC_RELAXED);
  __atomic_store_n(&g_done_seq, 0, __ATOMIC_RELAXED);
  __atomic_store_n(&g_stop, 0, __ATOMIC_RELAXED);

  pthread_t th;
  assert(pthread_create(&th, NULL, sleeper_thread, NULL) == 0);
  const int ROUNDS = 4000;
  for (int r = 1; r <= ROUNDS; r++) {
    __atomic_store_n(&g_work_seq, r, __ATOMIC_RELEASE);
    MPAwake(1);
    while (__atomic_load_n(&g_done_seq, __ATOMIC_ACQUIRE) < r)
      sched_yield();
  }
  __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
  MPAwake(1);
  assert(pthread_join(th, NULL) == 0);
  assert(g_ftx_timeouts == 0); /* ZERO lost wakeups! */

  printf("[C-REAL] c/platform/multic_posix.inc (MPSleepHP/MPAwake): "
         "deterministic early-wake + %d concurrent rounds verified "
         "(waits=%llu, wakes=%llu, eagain=%llu, lost_wakeups=0).\n",
         ROUNDS, g_ftx_waits, g_ftx_wakes, g_ftx_eagain);
}
