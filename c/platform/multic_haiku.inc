// Platform multicore, semaphore sleep/wake, priority, and timing primitives
// for Haiku OS x86-64 using native <OS.h> kernel primitives.
#ifdef __HAIKU__

#  include <OS.h>
#  include <errno.h>
#  include <inttypes.h>
#  include <pthread.h>
#  include <signal.h>
#  include <stdint.h>
#  include <stdio.h>
#  include <stdlib.h>
#  include <sys/time.h>
#  include <unistd.h>

/* 3-state sleep/wake protocol per core:
 *   HAIKU_WAKE_IDLE     (0): running, no pending wakeup.
 *   HAIKU_WAKE_SLEEPING (1): worker committed to acquire_sem_etc().
 *   HAIKU_WAKE_WOKEN    (2): wakeup posted (either early before sleep, or
 *                            matched 1-to-1 with a release_sem_etc() call).
 *
 * A waker releases the semaphore if and only if it wins the CAS from
 * SLEEPING -> WOKEN, and the sleeper always drains that exact token before
 * resetting WOKEN -> IDLE. This guarantees zero lost wakeups and prevents
 * repeated MPAwake() calls from accumulating stray semaphore counts. */
enum {
  HAIKU_WAKE_IDLE = 0,
  HAIKU_WAKE_SLEEPING = 1,
  HAIKU_WAKE_WOKEN = 2,
};

typedef struct CHaikuCoreSync {
  int32_t state;
  int32_t sem_plus1; /* 0 = uninitialized; otherwise (sem_id)(sem_plus1 - 1) */
} CHaikuCoreSync;

static CHaikuCoreSync haiku_core_sync[sizeof cores / sizeof *cores];

static sem_id HaikuEnsureCoreSem(int64_t core) {
  CHaikuCoreSync *ws = &haiku_core_sync[core];
  int32_t sp1 = __atomic_load_n(&ws->sem_plus1, __ATOMIC_ACQUIRE);
  if (sp1 > 0)
    return (sem_id)(sp1 - 1);

  char name[B_OS_NAME_LENGTH];
  snprintf(name, sizeof name, "aiwn_wake_%lld", (long long)core);
  sem_id created = create_sem(0, name);
  if (created < B_OK)
    return created;

  int32_t expected = 0;
  if (!__atomic_compare_exchange_n(&ws->sem_plus1, &expected,
                                   (int32_t)created + 1, 0,
                                   __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
    delete_sem(created);
    return (sem_id)(expected - 1);
  }
  return created;
}

__attribute__((unused)) static int64_t AiwnHaikuSystemTimeUs(void) {
  return (int64_t)system_time();
}

int64_t GetTicksHP(void) {
  static int64_t origin = 0;
  int64_t now = (int64_t)system_time();
  int64_t base = __atomic_load_n(&origin, __ATOMIC_RELAXED);
  if (base == 0) {
    int64_t expected = 0;
    int64_t init_val = now ? now : 1;
    if (__atomic_compare_exchange_n(&origin, &expected, init_val, 0,
                                    __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
      return 0;
    }
    base = expected;
  }
  return now >= base ? (now - base) : 0;
}

static void AiwnHaikuApplyThreadDefaults(const char *name) {
  thread_id self = find_thread(NULL);
  if (self >= B_OK) {
    if (name && name[0])
      rename_thread(self, name);
    set_thread_priority(self, B_URGENT_DISPLAY_PRIORITY);
  }
}

static void *HaikuCoreTrampoline(void *_pair) {
  CorePair *pair = (CorePair *)_pair;
  AiwnHaikuApplyThreadDefaults(pair ? pair->name : NULL);
  return threadrt(_pair);
}

void InteruptCore(int64_t core) {
  if (core < 0 || core >= (int64_t)(sizeof cores / sizeof *cores))
    return;
  pthread_kill(cores[core].pt, SIGUSR1);
}

static void InteruptRt(int sig, siginfo_t *info, void *__ctx) {
  (void)sig, (void)info;
  ucontext_t *_ctx = (ucontext_t *)__ctx;
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGUSR1);
  pthread_sigmask(SIG_UNBLOCK, &set, NULL);
  CHashExport *y = (CHashExport *)HashFind("InteruptRt", glbl_table,
                                           HTT_EXPORT_SYS_SYM, 1);
  if (y) {
    void *fp = y->val;
#  if defined(__x86_64__)
    mcontext_t *ctx = &_ctx->uc_mcontext;
    FFI_CALL_TOS_2(fp, (int64_t)ctx->rip, (int64_t)ctx->rbp);
#  else
    (void)_ctx;
    FFI_CALL_TOS_2(fp, 0, 0);
#  endif
  }
}

static void Div0Rt(int sig) {
  (void)sig;
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGFPE);
  pthread_sigmask(SIG_UNBLOCK, &set, NULL);
  throw(*(uint64_t *)"Div0\0\0\0");
}

static void ExitCoreRt(int sig) {
  (void)sig;
  pthread_exit(0);
}

static void ProfRt(int sig, siginfo_t *info, void *__ctx) {
  (void)sig, (void)info;
  ucontext_t *_ctx = (ucontext_t *)__ctx;
  int64_t c = (int64_t)core_num;
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGPROF);
  if (!pthread_equal(pthread_self(), cores[c].pt)) {
    pthread_sigmask(SIG_UNBLOCK, &set, NULL);
    return;
  }
  if (cores[c].profiler_int) {
#  if defined(__x86_64__)
    mcontext_t *ctx = &_ctx->uc_mcontext;
    FFI_CALL_TOS_CUSTOM_BP((uint64_t)ctx->rbp, cores[c].profiler_int,
                           (uint64_t)ctx->rip);
#  else
    (void)_ctx;
#  endif
    cores[c].profile_timer.it_value.tv_usec = cores[c].profiler_freq;
    cores[c].profile_timer.it_interval.tv_usec = cores[c].profiler_freq;
  }
  pthread_sigmask(SIG_UNBLOCK, &set, NULL);
}

void SpawnCore(void *fp, void *gs, int64_t core) {
  CHashTable *parent_table = 0;
  if (Fs)
    parent_table = Fs->hash_table;
  if (core < 0 || core >= (int64_t)(sizeof cores / sizeof *cores))
    return;
  CorePair *ptr = (CorePair *)calloc(1, sizeof *ptr);
  if (!ptr)
    return;
  ptr->fp = fp;
  ptr->gs = gs;
  ptr->num = core;
  ptr->parent_table = parent_table;
  snprintf(ptr->name, sizeof ptr->name, "Seth(Core%" PRIu64 ")",
           (uint64_t)core);
  (void)HaikuEnsureCoreSem(core);
  (void)mp_cnt();
  AiwnMemEnableMultithreaded();
  CCPU *c = &cores[core];
  pthread_create(&c->pt, NULL, HaikuCoreTrampoline, ptr);
}

static pthread_once_t haiku_cpu_count_once = PTHREAD_ONCE_INIT;
static int64_t haiku_guest_cpu_count = 1;

static void HaikuInitGuestCpuCount(void) {
  int64_t count = 0;
  system_info sys_info;
  if (get_system_info(&sys_info) == B_OK && sys_info.cpu_count > 0)
    count = (int64_t)sys_info.cpu_count;
  if (count <= 0)
    count = (int64_t)sysconf(_SC_NPROCESSORS_ONLN);
  haiku_guest_cpu_count = BoundGuestCpuCount(count);
}

int64_t mp_cnt(void) {
  pthread_once(&haiku_cpu_count_once, HaikuInitGuestCpuCount);
  return haiku_guest_cpu_count;
}

void MPSleepHP(int64_t us) {
  int64_t c = (int64_t)core_num;
  if (c < 0 || c >= (int64_t)(sizeof cores / sizeof *cores))
    return;
  CHaikuCoreSync *ws = &haiku_core_sync[c];
  sem_id sem = HaikuEnsureCoreSem(c);
  if (sem < B_OK) {
    if (us > 0)
      snooze((bigtime_t)us);
    return;
  }

  /* Consume an already-latched early wakeup without blocking. */
  int32_t expected_woken = HAIKU_WAKE_WOKEN;
  if (__atomic_compare_exchange_n(&ws->state, &expected_woken, HAIKU_WAKE_IDLE,
                                  0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
    return;
  }
  if (us <= 0)
    return;

  for (;;) {
    int32_t expected_idle = HAIKU_WAKE_IDLE;
    if (__atomic_compare_exchange_n(&ws->state, &expected_idle,
                                    HAIKU_WAKE_SLEEPING, 0, __ATOMIC_SEQ_CST,
                                    __ATOMIC_SEQ_CST)) {
      break;
    }
    expected_woken = HAIKU_WAKE_WOKEN;
    if (__atomic_compare_exchange_n(&ws->state, &expected_woken,
                                    HAIKU_WAKE_IDLE, 0, __ATOMIC_SEQ_CST,
                                    __ATOMIC_SEQ_CST)) {
      return;
    }
  }

  bigtime_t deadline = system_time() + (bigtime_t)us;
  status_t rc;
  for (;;) {
    bigtime_t remaining = deadline - system_time();
    if (remaining <= 0) {
      rc = B_TIMED_OUT;
      break;
    }
    rc = acquire_sem_etc(sem, 1, B_RELATIVE_TIMEOUT, remaining);
    if (rc != B_INTERRUPTED)
      break;
  }

  if (rc == B_OK) {
    /* Waker transitioned SLEEPING -> WOKEN and released 1 token we acquired. */
    int32_t exp = HAIKU_WAKE_WOKEN;
    __atomic_compare_exchange_n(&ws->state, &exp, HAIKU_WAKE_IDLE, 0,
                                __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return;
  }

  /* Timed out: revert SLEEPING -> IDLE if no waker claimed SLEEPING -> WOKEN.
     If a waker beat us, drain its paired release_sem_etc() token so the
     semaphore count returns to zero before returning. */
  int32_t expected_sleep = HAIKU_WAKE_SLEEPING;
  if (!__atomic_compare_exchange_n(&ws->state, &expected_sleep, HAIKU_WAKE_IDLE,
                                  0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
    while (acquire_sem(sem) == B_INTERRUPTED) {
    }
    int32_t exp = HAIKU_WAKE_WOKEN;
    __atomic_compare_exchange_n(&ws->state, &exp, HAIKU_WAKE_IDLE, 0,
                                __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
  }
}

void MPAwake(int64_t core) {
  if (core < 0 || core >= (int64_t)(sizeof cores / sizeof *cores))
    return;
  CHaikuCoreSync *ws = &haiku_core_sync[core];
  sem_id sem = HaikuEnsureCoreSem(core);

  for (;;) {
    int32_t cur = __atomic_load_n(&ws->state, __ATOMIC_SEQ_CST);
    if (cur == HAIKU_WAKE_WOKEN)
      return;
    if (cur == HAIKU_WAKE_IDLE) {
      if (__atomic_compare_exchange_n(&ws->state, &cur, HAIKU_WAKE_WOKEN, 0,
                                      __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        return;
      }
      continue;
    }
    /* cur == HAIKU_WAKE_SLEEPING */
    if (__atomic_compare_exchange_n(&ws->state, &cur, HAIKU_WAKE_WOKEN, 0,
                                    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
      if (sem >= B_OK)
        release_sem_etc(sem, 1, B_DO_NOT_RESCHEDULE);
      return;
    }
  }
}

void __ShutdownCore(int core) {
  if (core < 0 || core >= (int)(sizeof cores / sizeof *cores))
    return;
  pthread_kill(cores[core].pt, SIGUSR2);
  pthread_join(cores[core].pt, NULL);
}

/* Freq in microseconds. */
void MPSetProfilerInt(void *fp, int c, int64_t f) {
  if (c < 0 || c >= (int)(sizeof cores / sizeof *cores))
    return;
  if (!fp) {
    struct itimerval none = {0};
    setitimer(ITIMER_PROF, &none, NULL);
  } else {
    cores[c].profiler_int = fp;
    cores[c].profiler_freq = f;
    cores[c].profile_timer.it_value.tv_sec = 0;
    cores[c].profile_timer.it_value.tv_usec = f;
    cores[c].profile_timer.it_interval.tv_sec = 0;
    cores[c].profile_timer.it_interval.tv_usec = f;
    setitimer(ITIMER_PROF, &cores[c].profile_timer, NULL);
  }
}

#endif /* __HAIKU__ */
