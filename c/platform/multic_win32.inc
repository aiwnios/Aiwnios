extern void NtDelayExecution(BOOLEAN, LARGE_INTEGER *),
    NtSetTimerResolution(ULONG, BOOLEAN, PULONG),
    NtCreateKeyedEvent(HANDLE, void const *, BOOLEAN, int64_t *),
    NtWaitForKeyedEvent(HANDLE, void const *, BOOLEAN, int64_t *),
    NtReleaseKeyedEvent(HANDLE, void const *, BOOLEAN, int64_t *);
uint64_t NtAlertThreadByThreadId(HANDLE);
__attribute__((constructor)) static void init(void) {
  NtSetTimerResolution(
      GetProcAddress(GetModuleHandle("ntdll.dll"), "wine_get_version") ? 10000
                                                                       : 5000,
      1, &(ULONG){0});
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
  cores[core].thread = CreateThread(0, 0, (void *)threadrt, ptr, 0, 0);
  cores[core].alt_stack = VirtualAlloc(
      0, 65536, MEM_TOP_DOWN | MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  SetThreadPriority(cores[core].thread, THREAD_PRIORITY_HIGHEST);
  nproc++;
}
void MPSleepHP(int64_t us) {
  if (LBtr(&cores[core_num].no_sleep, 0))
    return;
  LBts(&cores[core_num].sleep, 0);
  LARGE_INTEGER delay = {.QuadPart = -us * 10};
  NtDelayExecution(TRUE, &delay);
  LBtr(&cores[core_num].sleep, 0);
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
    n = info.dwNumberOfProcessors;
    init = true;
  }
  return n;
}

static void nopf(uint64_t i) {
  (void)i;
}

// here's the deal, this is how it works:
// NtDelayExecution pauses the thread til
// the time expires or an APC is raise.
// (if the first arg is true) so we raise
// an APC that does nothing to wake it up
// http://undocumented.ntinternals.net/UserMode/Undocumented%20Functions/NT%20Objects/Thread/NtDelayExecution.html
// https://learn.microsoft.com/en-us/windows/win32/fileio/alertable-i-o
void MPAwake(int64_t c) {
  LBts(&cores[c].no_sleep, 0);
  if (!LBtr(&cores[c].sleep, 0))
    return;
  QueueUserAPC(nopf, cores[c].thread, 0);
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
  static MMRESULT pf_prof_timer;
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
