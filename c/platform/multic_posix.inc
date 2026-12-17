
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
  CHashExport *y = HashFind("InteruptRt", glbl_table, HTT_EXPORT_SYS_SYM, 1);
  void (*fp)();
  if (y) {
    fp = y->val;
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
    FFI_CALL_TOS_2(fp, NULL, ctx->mc_gpregs.gp_x[29]);
#      elif defined(__linux__)
    FFI_CALL_TOS_2(fp, NULL, ctx->regs[29]);
#      elif defined(__OpenBSD__)
    FFI_CALL_TOS_2(fp, NULL, NULL);
#      elif defined(__APPLE__)
    int old = SetWriteNP(1);
    FFI_CALL_TOS_2(fp, arm_thread_state64_get_pc(ctx->__ss),
                   arm_thread_state64_get_fp(ctx->__ss));
    SetWriteNP(old);
#      endif
#    elif defined(__riscv)
#      ifdef __linux__
    FFI_CALL_TOS_2(fp, NULL, ctx->__gregs[8]);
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
  // Query this thread's allowed CPUs, not the machine's online count.
  // SpawnCore's pthreads inherit this mask; core IDs in HolyC are logical.
  cpu_set_t mask;
  if (sched_getaffinity(0, sizeof mask, &mask) == 0) {
    count = CPU_COUNT(&mask);
  } else if (errno == EINVAL) {
    // The kernel's mask can be larger than cpu_set_t, even with few CPUs set.
    for (int n = CPU_SETSIZE * 2; n > 0;) {
      cpu_set_t *large = CPU_ALLOC(n);
      if (!large)
        break;
      size_t size = CPU_ALLOC_SIZE(n);
      int rc = sched_getaffinity(0, size, large);
      int err = errno;
      if (rc == 0)
        count = CPU_COUNT_S(size, large);
      CPU_FREE(large);
      if (rc == 0 || err != EINVAL || n > INT_MAX / 2)
        break;
      n *= 2;
    }
  }
#    endif
  if (count <= 0)
    count = sysconf(_SC_NPROCESSORS_ONLN);
  guest_cpu_count = BoundGuestCpuCount(count);
}

int64_t mp_cnt() {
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
void MPSleepHP(int64_t ns) {
  if (LBtr(&cores[core_num].no_sleep, 0))
    return;
  struct timespec ts = {0};
  ts.tv_nsec = (ns % 1000000) * 1000U;
  ts.tv_sec = ns / 1000000;
  LBts(&cores[core_num].wake_futex, 0);
#    if defined(__OpenBSD__)
  futex(&cores[core_num].wake_futex, FUTEX_WAIT, 1, &ts, NULL);
#    elif defined(__linux__)
  syscall(SYS_futex, &cores[core_num].wake_futex, FUTEX_WAIT, 1, &ts, NULL, 0);
#    elif defined(__NetBSD__)
  syscall(SYS___futex, &cores[core_num].wake_futex, FUTEX_WAIT, 1, &ts, NULL, 0,
          0);
#    elif defined(__FreeBSD__)
  _umtx_op(&cores[core_num].wake_futex, UMTX_OP_WAIT, 1, NULL, &ts);
#    endif
  LBtr(&cores[core_num].wake_futex, 0);
}

void MPAwake(int64_t core) {
  if (core < 0 || core >= (int64_t)(sizeof cores / sizeof *cores))
    return;
  LBts(&cores[core].no_sleep, 0);
  if (Bt(&cores[core].wake_futex, 0)) {
#    if defined(__OpenBSD__)
    futex(&cores[core].wake_futex, FUTEX_WAKE, 1, NULL, NULL);
#    elif defined(__linux__)
    syscall(SYS_futex, &cores[core].wake_futex, FUTEX_WAKE, 1, NULL, NULL, 0);
#    elif defined(__NetBSD__)
    syscall(SYS___futex, &cores[core].wake_futex, FUTEX_WAKE, 1, NULL, NULL, 0,
            0);
#    elif defined(__FreeBSD__)
    _umtx_op(&cores[core].wake_futex, UMTX_OP_WAKE, 1, NULL, NULL);
#    endif
  }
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
