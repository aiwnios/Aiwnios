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
