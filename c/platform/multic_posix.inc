
#    if !AIWN_ARCH_E2K
#    ifdef __OpenBSD__
static _Atomic(pid_t) which_interupt;
#    endif

void InteruptCore(int64_t core) {
  if (core < 0 || core >= (int64_t)(sizeof cores / sizeof *cores))
    return;
#    if defined(__APPLE__)
  // Wake an idle core before interrupting it: the wait holds SIGUSR1
  // blocked until its condition mutex has been released.
  MPAwake(core);
#    endif
#    ifndef POOP_TLS
  pthread_kill(cores[core].pt, SIGUSR1);
#    else
  // we changed the address of the tib so we'll have to pass it ourselves
  CCPU *c = cores + core;
  which_interupt = c->tid;
  thrkill(c->otib->tib_tid, SIGUSR1, c->otib);
#    endif
}
static void InteruptRt(int sig, siginfo_t *info, void *__ctx) {
  (void)sig, (void)info;
  ucontext_t *_ctx = __ctx;
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGUSR1);
  pthread_sigmask(SIG_UNBLOCK, &set, NULL);
#    if defined(__APPLE__)
  mcontext_t ctx = _ctx->uc_mcontext;
#    elif !defined(__OpenBSD__)
  mcontext_t *ctx = &_ctx->uc_mcontext;
#    elif defined(POOP_TLS) && defined(__OpenBSD__)
  if (TCB_TO_TIB(__get_tcb())->tib_tid != which_interupt) {
    fprintf(stderr, "Report to nroot, OpenBSD is acting poopy\n");
    abort();
  }
#    endif
  CHashExport *y = (CHashExport *)HashFind("InteruptRt", glbl_table,
                                           HTT_EXPORT_SYS_SYM, 1);
  if (y) {
    void *fp = y->val;
#    ifdef __x86_64__
#      if defined(__OpenBSD__)
    FFI_CALL_TOS_2(fp, _ctx->sc_rip, _ctx->sc_rbp);
#      elif defined(__FreeBSD__)
    FFI_CALL_TOS_2(fp, ctx->mc_rip, ctx->mc_rbp);
#      elif defined(__linux__)
    FFI_CALL_TOS_2(fp, ctx->gregs[REG_RIP], ctx->gregs[REG_RBP]);
#      elif defined(__NetBSD__)
    FFI_CALL_TOS_2(fp, ctx->__gregs[_REG_RIP], ctx->__gregs[_REG_RBP]);
#      endif
#    elif defined(__aarch64__)
#      ifdef __FreeBSD__
    FFI_CALL_TOS_2(fp, 0, (int64_t)ctx->mc_gpregs.gp_x[29]);
#      elif defined(__linux__)
    FFI_CALL_TOS_2(fp, 0, (int64_t)ctx->regs[29]);
#      elif defined(__OpenBSD__)
    FFI_CALL_TOS_2(fp, 0, 0);
#      elif defined(__APPLE__)
    int old = SetWriteNP(1);
    FFI_CALL_TOS_2(fp, (int64_t)arm_thread_state64_get_pc(ctx->__ss),
                   (int64_t)arm_thread_state64_get_fp(ctx->__ss));
    SetWriteNP(old);
#      endif
#    elif defined(__riscv)
#      ifdef __linux__
    FFI_CALL_TOS_2(fp, 0, (int64_t)ctx->__gregs[8]);
#      endif
#    elif defined(__s390x__)
#      ifdef __linux__
    FFI_CALL_TOS_2(fp, (int64_t)ctx->psw.addr, (int64_t)ctx->gregs[11]);
#      endif
#    endif
  }
}

static void Div0Rt(int sig) {
  (void)sig;
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGFPE);
  pthread_sigmask(SIG_UNBLOCK, &set, 0);
  throw(*(uint64_t *)"Div0\0\0\0");
}

static void ExitCoreRt(int sig) {
  (void)sig;
  pthread_exit(0);
}

static void ProfRt(int sig, siginfo_t *info, void *__ctx) {
  (void)sig, (void)info;
  ucontext_t *_ctx = __ctx;
#    if !defined(__OpenBSD__)
  mcontext_t *ctx = &_ctx->uc_mcontext;
#    endif
  int64_t c = core_num;
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGPROF);
  if (!pthread_equal(pthread_self(), cores[c].pt)) {
    pthread_sigmask(SIG_UNBLOCK, &set, NULL);
    return;
  }
  if (cores[c].profiler_int) {
#    ifdef __x86_64__
#      ifdef __FreeBSD__
    FFI_CALL_TOS_CUSTOM_BP(ctx->mc_rbp, cores[c].profiler_int, ctx->mc_rip);
#      elif defined(__linux__)
    FFI_CALL_TOS_CUSTOM_BP(ctx->gregs[REG_RBP], cores[c].profiler_int,
                           ctx->gregs[REG_RIP]);
#      elif defined(__NetBSD__)
    FFI_CALL_TOS_CUSTOM_BP(ctx->__gregs[_REG_RBP], cores[c].profiler_int,
                           ctx->__gregs[_REG_RIP]);
#      endif
#    elif defined(__riscv)
#      ifdef __linux__
    FFI_CALL_TOS_CUSTOM_BP(ctx->__gregs[8], cores[c].profiler_int,
                           ctx->__gregs[1]);
#      endif
#    elif defined(__s390x__)
#      ifdef __linux__
    FFI_CALL_TOS_CUSTOM_BP(ctx->gregs[11], cores[c].profiler_int,
                           ctx->psw.addr);
#      endif
#    endif
    // TODO ARM
    cores[c].profile_timer.it_value.tv_usec = cores[c].profiler_freq;
    cores[c].profile_timer.it_interval.tv_usec = cores[c].profiler_freq;
  }
  pthread_sigmask(SIG_UNBLOCK, &set, NULL);
}

void SpawnCore(void *fp, void *gs, int64_t core) {
  CHashTable *parent_table = 0;
  if (Fs)
    parent_table = Fs->hash_table;
  CorePair *ptr = calloc(1, sizeof *ptr);
  ptr->fp = fp, ptr->gs = gs, ptr->num = core, ptr->parent_table = parent_table;
  if (core < 0 || core >= (int64_t)(sizeof cores / sizeof *cores)) {
    free(ptr);
    return;
  }
  snprintf(ptr->name, sizeof ptr->name, "Seth(Core%" PRIu64 ")", core);
  /* Capture the initial process-wide CPU affinity mask on the spawning thread
   * before any guest core calls aiwn_pin_thread_affinity() and narrows its
   * thread mask (which child threads would otherwise inherit). */
  (void)mp_cnt();
  AiwnMemEnableMultithreaded();
  CCPU *c = &cores[core];
  pthread_create(&c->pt, 0, threadrt, ptr);
}

#    endif // !AIWN_ARCH_E2K

static pthread_once_t cpu_count_once = PTHREAD_ONCE_INIT;
static int64_t guest_cpu_count;

static void InitGuestCpuCount(void) {
  long count = 0;
#    if defined(__linux__) && AIWN_ARCH_E2K
  if (e2k_numa.count) {
    guest_cpu_count = e2k_numa.count;
    return;
  }
#    endif
#    if defined(__linux__)
  // Snapshot both the count and exact allowed CPU IDs once at startup.
  // Querying sched_getaffinity(0, ...) after Core 0 pins itself would return 1
  // and cause worker threads spawned from Core 0 to inherit Core 0's 1-CPU mask.
  cpu_set_t mask;
  if (sched_getaffinity(0, sizeof mask, &mask) == 0) {
    count = CPU_COUNT(&mask);
    for (int cpu = 0;
         cpu < CPU_SETSIZE && startup_allowed_cpu_count < GUEST_CPU_LIMIT;
         cpu++) {
      if (CPU_ISSET(cpu, &mask))
        startup_allowed_cpus[startup_allowed_cpu_count++] = cpu;
    }
  } else if (errno == EINVAL) {
    // The kernel's mask can be larger than cpu_set_t, even with few CPUs set.
    for (int n = CPU_SETSIZE * 2; n > 0;) {
      cpu_set_t *large = CPU_ALLOC(n);
      if (!large)
        break;
      size_t size = CPU_ALLOC_SIZE(n);
      int rc = sched_getaffinity(0, size, large);
      int err = errno;
      if (rc == 0) {
        count = CPU_COUNT_S(size, large);
        for (int cpu = 0;
             cpu < n && startup_allowed_cpu_count < GUEST_CPU_LIMIT; cpu++) {
          if (CPU_ISSET_S(cpu, size, large))
            startup_allowed_cpus[startup_allowed_cpu_count++] = cpu;
        }
      }
      CPU_FREE(large);
      if (rc == 0 || err != EINVAL || n > INT_MAX / 2)
        break;
      n *= 2;
    }
  }
#    elif defined(__FreeBSD__)
  cpuset_t mask;
  if (pthread_getaffinity_np(pthread_self(), sizeof mask, &mask) == 0) {
    for (int cpu = 0; cpu < CPU_SETSIZE; cpu++) {
      if (CPU_ISSET(cpu, &mask)) {
        if (startup_allowed_cpu_count < GUEST_CPU_LIMIT)
          startup_allowed_cpus[startup_allowed_cpu_count++] = cpu;
        count++;
      }
    }
  }
#    elif defined(__NetBSD__) && !defined(__linux__)
  long onln = sysconf(_SC_NPROCESSORS_ONLN);
  cpuset_t *mask = cpuset_create();
  if (mask) {
    if (onln > 0 &&
        pthread_getaffinity_np(pthread_self(), cpuset_size(mask), mask) == 0) {
      size_t limit = cpuset_size(mask) * 8;
      if ((size_t)onln < limit)
        limit = (size_t)onln;
      for (size_t cpu = 0; cpu < limit; cpu++) {
        if (cpuset_isset((cpuid_t)cpu, mask) > 0) {
          if (startup_allowed_cpu_count < GUEST_CPU_LIMIT)
            startup_allowed_cpus[startup_allowed_cpu_count++] = (int)cpu;
          count++;
        }
      }
    }
    cpuset_destroy(mask);
  }
#    endif
  if (count <= 0) {
    count = sysconf(_SC_NPROCESSORS_ONLN);
    startup_allowed_cpu_count = 0;
    for (int cpu = 0; cpu < count && startup_allowed_cpu_count < GUEST_CPU_LIMIT;
         cpu++) {
      startup_allowed_cpus[startup_allowed_cpu_count++] = cpu;
    }
  }
  guest_cpu_count = BoundGuestCpuCount(count);
}

int64_t mp_cnt(void) {
  // InitCPUs allocates workers once. Keep the guest topology fixed thereafter.
  pthread_once(&cpu_count_once, InitGuestCpuCount);
  return guest_cpu_count;
}

#    if !AIWN_ARCH_E2K
#    include <errno.h>
#    if defined(__APPLE__)
/* The old weak ulock fallback signalled with a different mutex from the
   waiter, and initialized the condition after spawning the thread. Keep the
   pending wake and wait predicate under one mutex; wakes before sleep count. */
static pthread_once_t apple_wake_once = PTHREAD_ONCE_INIT;

static void AppleWakeInit(void) {
  for (size_t i = 0; i < sizeof cores / sizeof *cores; i++) {
    pthread_mutex_init(&cores[i].wake_mutex, NULL);
    pthread_cond_init(&cores[i].wake_cond, NULL);
  }
}

static void AppleBlockBreak(sigset_t *old) {
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGUSR1);
  pthread_sigmask(SIG_BLOCK, &set, old);
}

void MPSleepHP(int64_t us) {
  sigset_t old;
  AppleBlockBreak(&old);
  pthread_once(&apple_wake_once, AppleWakeInit);
  CCPU *c = &cores[core_num];
  pthread_mutex_lock(&c->wake_mutex);
  if (!c->wake_pending && us > 0) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += us / 1000000;
    until.tv_nsec += (us % 1000000) * 1000;
    if (until.tv_nsec >= 1000000000) {
      until.tv_sec++;
      until.tv_nsec -= 1000000000;
    }
    while (!c->wake_pending &&
           pthread_cond_timedwait(&c->wake_cond, &c->wake_mutex, &until) == 0) {
    }
  }
  c->wake_pending = false;
  pthread_mutex_unlock(&c->wake_mutex);
  pthread_sigmask(SIG_SETMASK, &old, NULL);
}

void MPAwake(int64_t core) {
  if (core < 0 || core >= (int64_t)(sizeof cores / sizeof *cores))
    return;
  sigset_t old;
  AppleBlockBreak(&old);
  pthread_once(&apple_wake_once, AppleWakeInit);
  CCPU *c = &cores[core];
  pthread_mutex_lock(&c->wake_mutex);
  c->wake_pending = true;
  pthread_cond_signal(&c->wake_cond);
  pthread_mutex_unlock(&c->wake_mutex);
  pthread_sigmask(SIG_SETMASK, &old, NULL);
}
#    else
/* Single-word 3-state sleep/wake protocol (0 = idle/running, 1 = waiting in
 * futex, 2 = pending wake).  Replacing the two-flag dance eliminates the
 * lost-wakeup window where a waker saw no waiter right before the sleeper
 * armed the futex and blocked.  Resetting to 0 with ACQ_REL synchronizes any
 * work published alongside a late wake before the caller re-polls its queue. */
static inline void mp_futex_wait(int *state, int expected,
                                 const struct timespec *ts) {
#      if defined(__OpenBSD__)
  futex((volatile uint32_t *)state, FUTEX_WAIT, expected, ts, NULL);
#      elif defined(__linux__)
  syscall(SYS_futex, state, FUTEX_WAIT_PRIVATE, expected, ts, NULL, 0);
#      elif defined(__NetBSD__)
  syscall(SYS___futex, state, FUTEX_WAIT, expected, ts, NULL, 0, 0);
#      elif defined(__FreeBSD__)
  _umtx_op(state, UMTX_OP_WAIT, (unsigned long)expected, NULL, (void *)ts);
#      else
  (void)state;
  (void)expected;
  nanosleep(ts, NULL);
#      endif
}

static inline void mp_futex_wake(int *state) {
#      if defined(__OpenBSD__)
  futex((volatile uint32_t *)state, FUTEX_WAKE, 1, NULL, NULL);
#      elif defined(__linux__)
  syscall(SYS_futex, state, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
#      elif defined(__NetBSD__)
  syscall(SYS___futex, state, FUTEX_WAKE, 1, NULL, NULL, 0, 0);
#      elif defined(__FreeBSD__)
  _umtx_op(state, UMTX_OP_WAKE, 1, NULL, NULL);
#      else
  (void)state;
#      endif
}

void MPSleepHP(int64_t ns) {
  if (ns <= 0)
    return;
  int *state = &cores[core_num].wake_futex;
  if (__atomic_exchange_n(state, 1, __ATOMIC_ACQ_REL) != 2) {
    struct timespec ts = {0};
    ts.tv_nsec = (ns % 1000000) * 1000U;
    ts.tv_sec = ns / 1000000;
    mp_futex_wait(state, 1, &ts);
  }
  __atomic_exchange_n(state, 0, __ATOMIC_ACQ_REL);
}

void MPAwake(int64_t core) {
  if (core < 0 || core >= (int64_t)(sizeof cores / sizeof *cores))
    return;
  int *state = &cores[core].wake_futex;
  if (__atomic_exchange_n(state, 2, __ATOMIC_ACQ_REL) == 1)
    mp_futex_wake(state);
}
#    endif
void __ShutdownCore(int core) {
  if (core < 0 || core >= (int)(sizeof cores / sizeof *cores))
    return;
#    ifndef POOP_TLS
  pthread_kill(cores[core].pt, SIGUSR2);
#    else
  CCPU *c = cores + core;
  thrkill(c->otib->tib_tid, SIGUSR2, c->otib);
#    endif
  pthread_join(cores[core].pt, NULL);
}

// Freq in microseconds
void MPSetProfilerInt(void *fp, int c, int64_t f) {
  if (c < 0 || c >= (int)(sizeof cores / sizeof *cores))
    return;
  if (!fp) {
    /* Clear the hook first so an already-queued SIGPROF cannot call into a
     * profiler the guest just tore down. */
    __atomic_store_n(&cores[c].profiler_int, NULL, __ATOMIC_RELEASE);
    struct itimerval none = {0};
    none.it_value.tv_sec = 0;
    none.it_value.tv_usec = 0;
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
#    endif // !AIWN_ARCH_E2K
