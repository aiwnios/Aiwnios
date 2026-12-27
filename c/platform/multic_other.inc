
/* ==== c/platform/multic_wasm.inc ==== */
#if AIWN_ARCH_WASM
#  include <emscripten.h>
#  include <pthread.h>
#  include <time.h>
int64_t mp_cnt();
CHashTable *glbl_table;
/* TempleOS core 0 stays on the main UI thread; cores 1..mp_cnt()-1 are real
 * Emscripten pthreads sized to the host PC's logical core count.
 * The clock pthread is detached and invisible to HolyC. */
int64_t mp_cnt() {
  if (!AiwnWasmThreadsEnabled())
    return 1;
  static int64_t cached = 0;
  if (!cached) {
    int64_t n = AiwnWasmHostCores();
    if (n < 1)
      n = 1;
    if (n > AIWN_WASM_MAX_CORES)
      n = AIWN_WASM_MAX_CORES;
    cached = n;
  }
  return cached;
}
void MPSetProfilerInt(void *fp, int c, int64_t feq) {
  (void)fp, (void)c, (void)feq;
}
/* CCPU layout from Src/KernelA.HH: ready is word 32 after CCPU.addr. */
#define AIWN_WASM_CPU_READY_WORD 32
static void aiwn_wasm_cpu_ready(void *gs) {
  if (gs)
    ((int64_t *)gs)[AIWN_WASM_CPU_READY_WORD] |= 1;
}
int aiwn_wasm_core_spawned[AIWN_WASM_CORE_COUNT];
typedef struct {
  void *fp, *gs, *fs;
  int64_t core;
} CThreadPair;
static void *aiwn_core_thread(void *p) {
  CThreadPair *pair = p;
  SetHolyGs(pair->gs);
  /* InitCPUs runs while the main thread links the image bundle.  Wait until
   * the shared-memory pointer is published before installing our copy. */
  for (int i = 0; i < 30000; i++) {
    size_t len = 0;
    if (AiwnWasmBundleBytes(&len) && len)
      break;
    struct timespec nap = {0, 1000000};
    nanosleep(&nap, NULL);
  }
  /* Emscripten pthreads share linear memory but not the wasm table or the
   * JS parked-task map.  Install this worker's copy of the AOT bundle before
   * its HolyC seth task makes its first indirect call. */
  AiwnWasmCoreSetup(pair->fp, pair->core, pair->fs);
  /* C-side helper state is TLS too: Boot() only created the main thread's
     Fs/heap.  Give this worker its own C task so allocator imports (e.g.
     AiwnWasmFrameCell) do not dereference a NULL Fs.  HolyC's Fs remains the
     boot task passed from the main thread. */
  Fs = calloc(1, 16384);
  VFsThrdInit();
  TaskInit(Fs, NULL, 0);
  SetHolyFs(pair->fs);
  FFI_CALL_TOS_0(pair->fp);
  free(pair);
  return NULL;
}
void SpawnCore(void *fp, void *gs, int64_t core) {
  if (core <= 0 || core >= mp_cnt()) {
    /* Core 0: Boot()/UI stays on the main thread, as on native. */
    SetHolyGs(gs);
    FFI_CALL_TOS_0(fp);
    return;
  }
  if (aiwn_wasm_core_spawned[core])
    return;
  aiwn_wasm_core_spawned[core] = 1;
  /* The image's InitCPUs() spins on CCPU.ready after this call.  Publish it
   * here so the main thread keeps booting while the worker starts up. */
  aiwn_wasm_cpu_ready(gs);
  CThreadPair *pair = calloc(1, sizeof *pair);
  if (!pair)
    return;
  pair->fp = fp, pair->gs = gs, pair->core = core;
  /* InitCPUs installs the new core's private HolyC task around SpawnCore.
   * Capture it here; the worker must never use Adam's live continuation. */
  pair->fs = GetHolyFs();
  pthread_t tid;
  /* The seth task will set this too, but publishing it here keeps any
   * caller that waits on CCPU.ready from spinning while the worker starts. */
  aiwn_wasm_cpu_ready(gs);
  AiwnMemEnableMultithreaded();
  if (pthread_create(&tid, NULL, aiwn_core_thread, pair) != 0) {
    free(pair);
    return;
  }
  pthread_detach(tid);
}
void __bootstrap_tls() {
}
void MPSleepHP(int64_t ns) {
  /* Blocking the browser main thread would freeze the GUI; a worker may
   * sleep normally (Emscripten turns nanosleep into Atomics.wait there). */
  if (emscripten_is_main_runtime_thread() || ns <= 0)
    return;
  struct timespec ts = {0};
  ts.tv_nsec = (ns % 1000000) * 1000L;
  ts.tv_sec = ns / 1000000;
  nanosleep(&ts, NULL);
}
void MPAwake(int64_t core) {
  if (core >= 0 && core < AIWN_WASM_CORE_COUNT) {
    __atomic_fetch_add(&aiwn_wasm_core_wake[core], 1, __ATOMIC_SEQ_CST);
    __builtin_wasm_memory_atomic_notify((int *)&aiwn_wasm_core_wake[core], 1);
  }
  AiwnWasmAwake();
}
void InteruptCore(int64_t core) {
  (void)core;
  AiwnWasmInterrupt();
}
#elif AIWN_ARCH_E2K
/* The Linux chain stack belongs to the calling C thread. Never transfer to
 * HolyC from a signal frame, inspect its mcontext, or cancel a native frame
 * out from underneath the guest. Peers only post requests. The AIR gateway
 * observes them on a native return, with the software PC/SP/FP published.
 * No polling thread exists unless the guest explicitly enables profiling. */

#ifdef __linux__
#include "e2k_numa.inc"
#endif

static pthread_mutex_t e2k_cores_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t e2k_timer_changed = PTHREAD_COND_INITIALIZER;
static int e2k_timer_running;

static void e2k_poll(AirE2kEntry *e) {
  AirE2kThread *t = e->thread;
  uint64_t events = air_e2k_take_events(t);
  if (events & AIR_E2K_EVENT_STOP) {
    // All enclosing gateways must return normally to their C callers.
    t->stop = 1;
    return;
  }
  if (events & AIR_E2K_EVENT_PROFILE) {
    pthread_mutex_lock(&e2k_cores_lock);
    void *prof = cores[core_num].profiler_int;
    pthread_mutex_unlock(&e2k_cores_lock);
    if (prof)
      FFI_CALL_TOS_CUSTOM_BP(e->fp, prof, e->pc);
  }
  if ((events & AIR_E2K_EVENT_INTERRUPT) && glbl_table && !t->pending.pc) {
    CHashExport *handler =
        (CHashExport *)HashFind("InteruptRt", glbl_table, HTT_EXPORT_SYS_SYM, 1);
    if (handler && handler->val)
      FFI_CALL_TOS_2(handler->val, e->pc, e->fp);
  }
}

// The peer lock only protects TLS lifetime and cross-thread requests.
// Ordinary FFI calls do not acquire it. Preserve an early STOP/interrupt
// if pthread_create has returned but the child has not published its TLS.
static void *e2k_start(void *data) {
  CorePair args = *(CorePair *)data;
  free(data);
  core_num = args.num;
#ifdef __linux__
  e2k_numa_enter(args.num, args.numa_bound);
#endif
  __bootstrap_tls();
  VFsThrdInit();
  AirE2kThread *t = air_e2k_thread();
  CCPU *c = &cores[core_num];
  t->poll = e2k_poll;
  t->stop = 0;
  pthread_mutex_lock(&e2k_cores_lock);
  c->guest = t;
  if (c->queued)
    air_e2k_request(t, c->queued);
  c->queued = 0;
  pthread_mutex_unlock(&e2k_cores_lock);

  if (args.boot) {
    // Boot is compiled by lcc, not AIR. In particular it must never be
    // called by a guest jump. Boot creates its own host-side CTask.
    args.boot(NULL);
  } else {
    Fs = calloc(1, sizeof *Fs);
    if (!Fs)
      abort();
    TaskInit(Fs, NULL, 0);
    HashTableChain(Fs->hash_table, args.parent_table);
    SetHolyGs(args.gs);
    FFI_CALL_TOS_0(args.fp);
  }

  pthread_mutex_lock(&e2k_cores_lock);
  c->guest = NULL;
  c->profiler_int = NULL;
  if (e2k_timer_running)
    pthread_cond_signal(&e2k_timer_changed);
  pthread_mutex_unlock(&e2k_cores_lock);
  t->poll = NULL;
  return NULL;
}

static void e2k_launch(CorePair args, int background) {
  CorePair *p = malloc(sizeof *p);
  if (!p)
    abort();
  *p = args;
  if (!background) {
#ifdef __linux__
    cpu_set_t *restore = e2k_numa_bind_here(p);
#endif
    e2k_start(p);
#ifdef __linux__
    e2k_numa_restore_here(restore);
#endif
    return;
  }
  AiwnMemEnableMultithreaded();
  CCPU *c = &cores[args.num];
  pthread_mutex_lock(&e2k_cores_lock);
  if (c->joinable || c->guest ||
#ifdef __linux__
      e2k_numa_create(&c->pt, e2k_start, p)
#else
      pthread_create(&c->pt, NULL, e2k_start, p)
#endif
     ) {
    fputs("Aiwnios: cannot start e2k guest core\n", stderr);
    abort();
  }
  c->joinable = 1;
  pthread_mutex_unlock(&e2k_cores_lock);
}

void AiwnE2kBoot(void (*boot)(int64_t *), int background) {
#ifdef __linux__
  // Snapshot before pinning core zero narrows the launcher's inherited set.
  static pthread_once_t numa_once = PTHREAD_ONCE_INIT;
  pthread_once(&numa_once, e2k_numa_prepare);
  (void)mp_cnt();
#endif
  e2k_launch((CorePair){.boot = boot, .num = 0}, background);
}

void SpawnCore(void *fp, void *gs, int64_t core) {
  if (core < 0 || core >= GUEST_CPU_LIMIT)
    return;
  e2k_launch((CorePair){.fp = fp, .gs = gs, .num = core,
                        .parent_table = Fs ? Fs->hash_table : NULL}, 1);
}

void InteruptCore(int64_t core) {
  if (core < 0 || core >= GUEST_CPU_LIMIT)
    return;
  CCPU *c = &cores[core];
  pthread_mutex_lock(&e2k_cores_lock);
  if (!c->joining && (c->guest || c->joinable)) {
    if (c->guest)
      air_e2k_request(c->guest, AIR_E2K_EVENT_INTERRUPT);
    else
      c->queued |= AIR_E2K_EVENT_INTERRUPT;
    // Keep the wake paired with this owner: after unlock a peer could
    // retire it and assign the slot to an unrelated guest thread.
    MPAwake(core);
  }
  pthread_mutex_unlock(&e2k_cores_lock);
}

void __ShutdownCore(int core) {
  if (core < 0 || core >= GUEST_CPU_LIMIT)
    return;
  CCPU *c = &cores[core];
  pthread_mutex_lock(&e2k_cores_lock);
  if (!c->joinable || c->joining) {
    pthread_mutex_unlock(&e2k_cores_lock);
    return;
  }
  if (c->guest)
    air_e2k_request(c->guest, AIR_E2K_EVENT_STOP);
  else
    c->queued |= AIR_E2K_EVENT_STOP;
  const int join = !pthread_equal(pthread_self(), c->pt);
  c->joining = join;
  pthread_mutex_unlock(&e2k_cores_lock);
  MPAwake(core);
  if (join) {
    if (pthread_join(c->pt, NULL))
      abort();
    pthread_mutex_lock(&e2k_cores_lock);
    c->joining = c->joinable = 0;
    __atomic_store_n(&c->wake_futex, 0, __ATOMIC_RELEASE);
    c->queued = 0;
    pthread_mutex_unlock(&e2k_cores_lock);
  }
}

// One word avoids losing a wake between testing a flag and entering futex.
// 0 = idle; 1 = waiting; 2 = a pending wake. These are scheduling waits,
// never context or hardware stack operations.
void MPSleepHP(int64_t us) {
  if (us <= 0)
    return;
  int *state = &cores[core_num].wake_futex;
  if (__atomic_exchange_n(state, 1, __ATOMIC_ACQ_REL) != 2) {
    struct timespec ts = {us / 1000000, us % 1000000 * 1000};
    syscall(SYS_futex, state, FUTEX_WAIT_PRIVATE, 1, &ts, NULL, 0);
  }
  __atomic_store_n(state, 0, __ATOMIC_RELEASE);
}

void MPAwake(int64_t core) {
  if (core < 0 || core >= GUEST_CPU_LIMIT)
    return;
  int *state = &cores[core].wake_futex;
  if (__atomic_exchange_n(state, 2, __ATOMIC_ACQ_REL) == 1)
    syscall(SYS_futex, state, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
}

static int64_t e2k_now_us(void) {
  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);
  return now.tv_sec * INT64_C(1000000) + now.tv_nsec / 1000;
}

// Sampling is cooperative: one coalesced request per core, attributed to
// the last guest PC, not an interrupted host PC or a hardware chain frame.
static void *e2k_profile_timer(void *unused) {
  (void)unused;
  pthread_mutex_lock(&e2k_cores_lock);
  for (;;) {
    int64_t now = e2k_now_us(), next = INT64_MAX;
    for (int i = 0; i < GUEST_CPU_LIMIT; ++i) {
      CCPU *c = &cores[i];
      if (!c->profiler_int || !c->guest)
        continue;
      if (c->next_sample <= now) {
        air_e2k_request(c->guest, AIR_E2K_EVENT_PROFILE);
        c->next_sample = now + c->profiler_freq;
      }
      if (c->next_sample < next)
        next = c->next_sample;
    }
    if (next == INT64_MAX)
      break;
    struct timespec until = {next / 1000000, next % 1000000 * 1000};
    pthread_cond_timedwait(&e2k_timer_changed, &e2k_cores_lock, &until);
  }
  e2k_timer_running = 0;
  pthread_mutex_unlock(&e2k_cores_lock);
  return NULL;
}

void MPSetProfilerInt(void *fp, int core, int64_t us) {
  if (core < 0 || core >= GUEST_CPU_LIMIT)
    return;
  CCPU *c = &cores[core];
  pthread_mutex_lock(&e2k_cores_lock);
  c->profiler_int = us > 0 && us <= INT32_MAX && c->guest ? fp : NULL;
  if (c->profiler_int) {
    c->profiler_freq = us;
    c->next_sample = e2k_now_us() + us;
    if (!e2k_timer_running) {
      pthread_t timer;
      if (pthread_create(&timer, NULL, e2k_profile_timer, NULL))
        abort();
      pthread_detach(timer);
      e2k_timer_running = 1;
    }
  }
  if (e2k_timer_running)
    pthread_cond_signal(&e2k_timer_changed);
  pthread_mutex_unlock(&e2k_cores_lock);
}
#elif defined(__HAIKU__)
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
#endif /* __HAIKU__ */
