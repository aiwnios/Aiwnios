
#    ifdef __OpenBSD__
static _Atomic(pid_t) which_interupt;
#    endif

void InteruptCore(int64_t core) {
  if (core < 0 || core >= (int64_t)(sizeof cores / sizeof *cores))
    return;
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
#    ifndef __OpenBSD__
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
#    ifndef __OpenBSD__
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
  CCPU *c = &cores[core];
  pthread_create(&c->pt, 0, threadrt, ptr);
#    ifdef __APPLE__
  pthread_cond_init(&c->wake_cond, NULL);
#    endif
}

int64_t mp_cnt() {
  static int64_t ret = 0;
  if (!ret)
    ret = sysconf(_SC_NPROCESSORS_ONLN);
  return ret;
}

#    include <errno.h>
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
#    elif defined(__APPLE__)
  if (__ulock_wait) {
    __ulock_wait(UL_COMPARE_AND_WAIT_SHARED, &cores[core_num].wake_futex, 1,
                 ns);
  } else {
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += (ns % 1000000) * 1000U;
    ts.tv_sec += ts.tv_nsec / 1000000000U;
    ts.tv_nsec %= 1000000000U;
    ts.tv_sec += ns / 1000000;
    pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mtx);
    pthread_cond_timedwait(&cores[core_num].wake_cond, &mtx, &ts);
  }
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
#    elif defined(__APPLE__)
    if (__ulock_wake) {
      __ulock_wake(UL_COMPARE_AND_WAIT_SHARED | ULF_WAKE_ALL,
                   &cores[core].wake_futex, 1);
    } else {
      pthread_cond_signal(&cores[core].wake_cond);
    }
#    endif
  }
}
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
