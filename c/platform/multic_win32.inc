typedef LONG AIWN_NTSTATUS;
#ifndef STATUS_SUCCESS
#  define STATUS_SUCCESS ((AIWN_NTSTATUS)0x00000000L)
#endif
#ifndef STATUS_TIMEOUT
#  define STATUS_TIMEOUT ((AIWN_NTSTATUS)0x00000102L)
#endif
#define AIWN_KEYEDEVENT_WAIT       0x0001u
#define AIWN_KEYEDEVENT_WAKE       0x0002u
#define AIWN_KEYEDEVENT_ALL_ACCESS (STANDARD_RIGHTS_REQUIRED | AIWN_KEYEDEVENT_WAIT | AIWN_KEYEDEVENT_WAKE)

extern AIWN_NTSTATUS NTAPI NtDelayExecution(BOOLEAN, PLARGE_INTEGER);
extern AIWN_NTSTATUS NTAPI NtSetTimerResolution(ULONG, BOOLEAN, PULONG);

typedef AIWN_NTSTATUS(NTAPI *PFN_NtCreateKeyedEvent)(PHANDLE, ACCESS_MASK, void *, ULONG);
typedef AIWN_NTSTATUS(NTAPI *PFN_NtWaitForKeyedEvent)(HANDLE, const void *, BOOLEAN, PLARGE_INTEGER);
typedef AIWN_NTSTATUS(NTAPI *PFN_NtReleaseKeyedEvent)(HANDLE, const void *, BOOLEAN, PLARGE_INTEGER);

static HANDLE win_keyed_event;
static PFN_NtWaitForKeyedEvent pNtWaitForKeyedEvent;
static PFN_NtReleaseKeyedEvent pNtReleaseKeyedEvent;

__attribute__((constructor)) static void init(void) {
  HMODULE ntdll = GetModuleHandleA("ntdll.dll");
  NtSetTimerResolution(
      (ntdll && GetProcAddress(ntdll, "wine_get_version")) ? 10000 : 5000,
      1, &(ULONG){0});
  if (ntdll) {
    PFN_NtCreateKeyedEvent pCreate =
        (PFN_NtCreateKeyedEvent)(void *)GetProcAddress(ntdll, "NtCreateKeyedEvent");
    pNtWaitForKeyedEvent =
        (PFN_NtWaitForKeyedEvent)(void *)GetProcAddress(ntdll, "NtWaitForKeyedEvent");
    pNtReleaseKeyedEvent =
        (PFN_NtReleaseKeyedEvent)(void *)GetProcAddress(ntdll, "NtReleaseKeyedEvent");
    if (pCreate && pNtWaitForKeyedEvent && pNtReleaseKeyedEvent) {
      HANDLE h = NULL;
      if (pCreate(&h, AIWN_KEYEDEVENT_ALL_ACCESS, NULL, 0) == STATUS_SUCCESS)
        win_keyed_event = h;
    }
  }
}
static int64_t inc = 1;
static int64_t pf_prof_active;
static MMRESULT pf_prof_timer;

static void initinc(void) {
  static bool init;
  if (init)
    return;
  TIMECAPS tc;
  timeGetDevCaps(&tc, sizeof tc);
  inc = tc.wPeriodMin;
  init = true;
}

int64_t GetTicksHP() {
  static int64_t init;
  static LARGE_INTEGER freq, start;
  if (!init) {
    initinc();
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    init = 1;
  }
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return (t.QuadPart - start.QuadPart) * 1e6 / freq.QuadPart;
}
void SpawnCore(void *fp, void *gs, int64_t core) {
  if (core < 0 || core >= (int64_t)(sizeof cores / sizeof *cores))
    return;
  CHashTable *parent_table = 0;
  if (Fs)
    parent_table = Fs->hash_table;
  CorePair *ptr = calloc(1, sizeof *ptr);
  ptr->fp = fp, ptr->gs = gs, ptr->num = core, ptr->parent_table = parent_table;
  AiwnMemEnableMultithreaded();
  cores[core].thread = CreateThread(0, 0, (void *)threadrt, ptr, 0, 0);
  cores[core].alt_stack = VirtualAlloc(
      0, 65536, MEM_TOP_DOWN | MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  SetThreadPriority(cores[core].thread, THREAD_PRIORITY_HIGHEST);
  nproc++;
}
/* Keyed-event sleep/wake state machine on cores[c].sleep:
 *   0 = IDLE    (running)
 *   1 = WAITING (entering or blocked in NtWaitForKeyedEvent)
 *   2 = WOKEN   (a single waker claimed 1->2 and will call NtReleaseKeyedEvent)
 *
 * Every 1->2 CAS pairs 1-to-1 with a single NtWaitForKeyedEvent call on
 * key=&cores[c] (guaranteed even/aligned), so NtReleaseKeyedEvent never blocks
 * waiting for a missing waiter and MPAwake never loses a wakeup. */
enum {
  WIN_SLEEP_IDLE = 0,
  WIN_SLEEP_WAITING = 1,
  WIN_SLEEP_WOKEN = 2,
};

void MPSleepHP(int64_t us) {
  CCPU *c = &cores[core_num];
  if (LBtr(&c->no_sleep, 0))
    return;
  if (!win_keyed_event) {
    LBts(&c->sleep, 0);
    LARGE_INTEGER delay = {.QuadPart = -us * 10};
    NtDelayExecution(TRUE, &delay);
    LBtr(&c->sleep, 0);
    return;
  }
  __atomic_store_n(&c->sleep, WIN_SLEEP_WAITING, __ATOMIC_SEQ_CST);
  if (LBtr(&c->no_sleep, 0)) {
    int64_t expected = WIN_SLEEP_WAITING;
    if (__atomic_compare_exchange_n(&c->sleep, &expected, WIN_SLEEP_IDLE, 0,
                                    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
      return;
    /* A waker already transitioned 1->2 and is releasing our key; pair with it. */
    pNtWaitForKeyedEvent(win_keyed_event, c, FALSE, NULL);
    __atomic_store_n(&c->sleep, WIN_SLEEP_IDLE, __ATOMIC_SEQ_CST);
    return;
  }
  LARGE_INTEGER delay = {.QuadPart = -us * 10};
  AIWN_NTSTATUS st = pNtWaitForKeyedEvent(win_keyed_event, c, FALSE, &delay);
  if (st == STATUS_SUCCESS) {
    /* Paired with a waker's NtReleaseKeyedEvent. */
    __atomic_store_n(&c->sleep, WIN_SLEEP_IDLE, __ATOMIC_SEQ_CST);
    return;
  }
  /* Timed out (or other status): try to transition 1->0.  If a waker beat us
   * and transitioned 1->2, consume its paired NtReleaseKeyedEvent. */
  int64_t expected = WIN_SLEEP_WAITING;
  if (!__atomic_compare_exchange_n(&c->sleep, &expected, WIN_SLEEP_IDLE, 0,
                                   __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
    pNtWaitForKeyedEvent(win_keyed_event, c, FALSE, NULL);
    __atomic_store_n(&c->sleep, WIN_SLEEP_IDLE, __ATOMIC_SEQ_CST);
  }
}
// Dont make this static,used for miscWIN.s
void ForceYield0() {
  CHashExport *y = HashFind("Yield", glbl_table, HTT_EXPORT_SYS_SYM, 1);
  if (y)
    FFI_CALL_TOS_0(y->val);
}

void InteruptCore(int64_t core) {
  CONTEXT ctx = {.ContextFlags = CONTEXT_FULL};
  SuspendThread(cores[core].thread);
  GetThreadContext(cores[core].thread, &ctx);
  *(uint64_t *)(ctx.Rsp -= 8) = ctx.Rip;
  ctx.Rip = &Misc_ForceYield; // THIS ONE SAVES ALL THE REGISTERS
  SetThreadContext(cores[core].thread, &ctx);
  ResumeThread(cores[core].thread);
}

int64_t mp_cnt() {
  static bool init;
  static int64_t n;
  if (!init) {
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    n = BoundGuestCpuCount(info.dwNumberOfProcessors);
    init = true;
  }
  return n;
}

static void nopf(uint64_t i) {
  (void)i;
}

void MPAwake(int64_t c) {
  if (c < 0 || c >= (int64_t)(sizeof cores / sizeof *cores))
    return;
  CCPU *core = &cores[c];
  LBts(&core->no_sleep, 0);
  if (!win_keyed_event) {
    if (!LBtr(&core->sleep, 0))
      return;
    QueueUserAPC(nopf, core->thread, 0);
    return;
  }
  int64_t expected = WIN_SLEEP_WAITING;
  if (!__atomic_compare_exchange_n(&core->sleep, &expected, WIN_SLEEP_WOKEN, 0,
                                   __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
    return;
  pNtReleaseKeyedEvent(win_keyed_event, core, FALSE, NULL);
}

void __ShutdownCore(int core) {
  TerminateThread(cores[core].thread, 0);
}

static void WinProfTramp() {
  CCPU *c = cores + core_num;
  FFI_CALL_TOS_CUSTOM_BP(c->ctx.Rbp, c->profiler_int, c->ctx.Rip);
  RtlRestoreContext(&c->ctx, 0);
  __builtin_trap();
}

typedef unsigned _4b;
typedef uint64_t _8b;
static void WinProf(_4b _0, _4b _1, _8b _2, _8b _3, _8b _4) {
  (void)_0, (void)_1, (void)_2, (void)_3, (void)_4;
  uint64_t *rip;
  for (int i = 0; i < nproc; ++i) {
    if (!Bt(&pf_prof_active, i))
      continue;
    CCPU *c = cores + i;
    if (GetTicksHP() / 1e3 < c->next_prof_int || !c->profiler_int)
      continue;
    CONTEXT ctx = {.ContextFlags = CONTEXT_FULL};
    SuspendThread(c->thread);
    GetThreadContext(c->thread, &ctx);
    if (ctx.Rip > INT32_MAX)
      goto secular;
    c->ctx = ctx;
    ctx.Rsp = (uint64_t)c->alt_stack + 65536;
    *(uint64_t *)(ctx.Rsp -= 8) = ctx.Rip;
    ctx.Rip = WinProfTramp;
    SetThreadContext(c->thread, &ctx);
  secular:
    ResumeThread(c->thread);
    c->next_prof_int = c->profiler_freq + GetTicksHP() / 1e3;
  }
}

// here's the thing about using winmm:
// amongst the win32 APIs, the highest
// precision timer's a MSDOS subsystem
// from 1989 written in 16bit assembly
// for lowend boxes that need accurate
// timer precision for multimedia play
//
// microsoft now wants to deprecate it
// for the sake of it; winmm is barely
// high precision in modern times, but
// its ms precisions still the highest
// in windows and there arent any alts
// to it, NtDelayExecution() loops get
// close but it's dumb compared to the
// stuff POSIX has: sigaction(SIGPROF)
//
// thank god ms never removes anything

void MPSetProfilerInt(void *fp, int c, int64_t f) {
  CCPU *core = cores + c;
  if (fp) {
    core->profiler_freq = f / 1e3;
    core->profiler_int = fp;
    core->next_prof_int = 0;
    if (!pf_prof_active && !pf_prof_timer)
      pf_prof_timer = timeSetEvent(inc, inc, WinProf, 0, TIME_PERIODIC);
    LBts(&pf_prof_active, c);
  } else {
    LBtr(&pf_prof_active, c);
    if (!pf_prof_active && pf_prof_timer) {
      timeKillEvent(pf_prof_timer);
      pf_prof_timer = 0;
    }
  }
}
