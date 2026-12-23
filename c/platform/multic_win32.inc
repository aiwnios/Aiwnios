#include "multic_win32_timer_types.inc"

#include "multic_win32_timer_probe.inc"

static void WinBoostThreadPriority(HANDLE thread) {
  if (!thread)
    return;
  if (!SetThreadPriority(thread, THREAD_PRIORITY_HIGHEST))
    SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL);
}

#include "multic_win32_timer.inc"

/* One bit per core; cores[] has 128 entries, so one int64_t was too small.
 * Written under pf_prof_lock, read lock-free by the sampler thread. */
#define PF_PROF_WORDS ((sizeof cores / sizeof *cores + 63) / 64)
static uint64_t pf_prof_active[PF_PROF_WORDS];
static inline int pf_prof_is_active(int64_t c) {
  return (int)((__atomic_load_n(&pf_prof_active[c >> 6], __ATOMIC_ACQUIRE) >>
                (c & 63)) & 1u);
}
static inline void pf_prof_set(int64_t c, int on) {
  uint64_t bit = 1ull << (c & 63);
  if (on)
    __atomic_fetch_or(&pf_prof_active[c >> 6], bit, __ATOMIC_RELEASE);
  else
    __atomic_fetch_and(&pf_prof_active[c >> 6], ~bit, __ATOMIC_RELEASE);
}
static inline int pf_prof_any(void) {
  for (size_t w = 0; w < PF_PROF_WORDS; w++)
    if (__atomic_load_n(&pf_prof_active[w], __ATOMIC_ACQUIRE))
      return 1;
  return 0;
}
static WinTimer pf_prof_timer;
static HANDLE pf_prof_thread;
static int pf_prof_run;
static SRWLOCK pf_prof_lock = SRWLOCK_INIT;

static INIT_ONCE win_qpc_once = INIT_ONCE_STATIC_INIT;
static LARGE_INTEGER win_qpc_freq, win_qpc_start;

static BOOL CALLBACK WinInitQpc(PINIT_ONCE once, PVOID param, PVOID *ctx) {
  (void)once;
  (void)param;
  (void)ctx;
  QueryPerformanceFrequency(&win_qpc_freq);
  QueryPerformanceCounter(&win_qpc_start);
  return TRUE;
}

int64_t GetTicksHP(void) {
  /* InitOnceExecuteOnce prevents concurrent threads from observing a partial
   * start/freq snapshot on cold start without taking a lock per sample. */
  InitOnceExecuteOnce(&win_qpc_once, WinInitQpc, NULL, NULL);
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  if (win_qpc_freq.QuadPart <= 0) /* QPC is documented never to fail on XP+. */
    return 0;
  return (t.QuadPart - win_qpc_start.QuadPart) * 1e6 / win_qpc_freq.QuadPart;
}

static DWORD WINAPI WinCoreEntry(LPVOID arg) {
  (void)threadrt(arg);
  return 0;
}

void SpawnCore(void *fp, void *gs, int64_t core) {
  if (core < 0 || core >= (int64_t)(sizeof cores / sizeof *cores))
    return;
  CHashTable *parent_table = 0;
  if (Fs)
    parent_table = Fs->hash_table;
  CorePair *ptr = calloc(1, sizeof *ptr);
  if (!ptr) {
    fprintf(stderr, "AIWN: could not allocate startup state for core %" PRId64
                    "\n",
            core);
    exit(EXIT_FAILURE);
  }
  ptr->fp = fp, ptr->gs = gs, ptr->num = core, ptr->parent_table = parent_table;
  /* Capture the initial process-wide CPU affinity mask before any guest core
   * pins itself in threadrt(). */
  (void)mp_cnt();
  AiwnMemEnableMultithreaded();
  void *alt_stack = VirtualAlloc(
      0, 65536, MEM_TOP_DOWN | MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  cores[core].alt_stack = alt_stack; /* Published before the thread can run. */
  HANDLE thread = CreateThread(NULL, 0, WinCoreEntry, ptr, 0, NULL);
  if (!thread) {
    DWORD err = GetLastError();
    cores[core].alt_stack = NULL;
    if (alt_stack)
      VirtualFree(alt_stack, 0, MEM_RELEASE);
    free(ptr); /* Only the newly started thread owns it on success. */
    /* The void guest API waits for ready; returning would strand the caller. */
    fprintf(stderr, "AIWN: could not start core %" PRId64 " (Win32 %lu)\n",
            core, (unsigned long)err);
    exit(EXIT_FAILURE);
  }
  cores[core].thread = thread;
  WinBoostThreadPriority(thread);
  __atomic_fetch_add(&nproc, 1, __ATOMIC_RELEASE);
}

#include "multic_win32_sleep.inc"

// Dont make this static,used for miscWIN.s
void ForceYield0(void) {
  CHashExport *y =
      (CHashExport *)HashFind("Yield", glbl_table, HTT_EXPORT_SYS_SYM, 1);
  if (y)
    FFI_CALL_TOS_0(y->val);
}

void InteruptCore(int64_t core) {
  if (core < 0 || core >= (int64_t)(sizeof cores / sizeof *cores))
    return;
  HANDLE thread = cores[core].thread;
  if (!thread || SuspendThread(thread) == (DWORD)-1)
    return;

  CONTEXT ctx = {.ContextFlags = CONTEXT_FULL};
  /* The saved stack and instruction pointers are valid only after retrieval
   * succeeds; otherwise leave the suspended thread's execution unchanged. */
  if (GetThreadContext(thread, &ctx)) {
    *(uint64_t *)(ctx.Rsp -= 8) = ctx.Rip;
    ctx.Rip = (DWORD64)(uintptr_t)&Misc_ForceYield; // Saves all registers.
    SetThreadContext(thread, &ctx);
  }
  /* A successful suspension must be balanced even if context retrieval fails. */
  ResumeThread(thread);
}

static BOOL CALLBACK WinInitGuestCpuCount(PINIT_ONCE once, PVOID param,
                                            PVOID *ctx) {
  (void)once;
  (void)param;
  (void)ctx;
  /* Snapshot the initial process affinity mask once before any guest thread
   * pins itself via SetThreadAffinityMask. */
  int64_t count = 0;
  DWORD total = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
  DWORD_PTR proc_mask = 0, sys_mask = 0;
  if (total <= 64 &&
      GetProcessAffinityMask(GetCurrentProcess(), &proc_mask, &sys_mask) &&
      proc_mask != 0) {
    for (int cpu = 0; cpu < (int)(sizeof(DWORD_PTR) * 8); cpu++) {
      if (proc_mask & (((DWORD_PTR)1) << cpu)) {
        if (win_allowed_cpu_count < GUEST_CPU_LIMIT)
          win_allowed_cpus[win_allowed_cpu_count++] = cpu;
        count++;
      }
    }
  }
  if (count <= 0)
    count = (int64_t)total;
  if (count <= 0) {
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    count = (int64_t)info.dwNumberOfProcessors;
  }
  win_guest_cpu_count = BoundGuestCpuCount(count);
  return TRUE;
}

int64_t mp_cnt(void) {
  InitOnceExecuteOnce(&win_cpu_count_once, WinInitGuestCpuCount, NULL, NULL);
  return win_guest_cpu_count;
}

#include "multic_win32_wake.inc"

void __ShutdownCore(int core) {
  if (core < 0 || core >= (int)(sizeof cores / sizeof *cores))
    return;
  TerminateThread(cores[core].thread, 0);
}

static void WinProfTramp(void) {
  CCPU *c = cores + core_num;
  uint64_t bp = c->ctx.Rbp;
  /* Guard against frameless Windows DLLs (e.g., ntdll.dll) where RBP is a
   * scratch register rather than a HolyC frame chain for Misc_Caller(). */
  if (bp < 0x10000ULL || bp >= 0x0000800000000000ULL || (bp & 7u) ||
      !IsValidPtr((char *)(uintptr_t)bp))
    bp = 0;
  FFI_CALL_TOS_CUSTOM_BP(bp, c->profiler_int, c->ctx.Rip);
  RtlRestoreContext(&c->ctx, 0);
  __builtin_trap();
}

static void WinProfSampleAll(void) {
  int64_t n = __atomic_load_n(&nproc, __ATOMIC_ACQUIRE);
  if (n > (int64_t)(sizeof cores / sizeof *cores))
    n = (int64_t)(sizeof cores / sizeof *cores);
  for (int i = 0; i < n; ++i) {
    if (!pf_prof_is_active(i))
      continue;
    CCPU *c = cores + i;
    if (!c->thread || !c->alt_stack || !c->profiler_int)
      continue;
    if (GetTicksHP() < c->next_prof_int)
      continue;
    if (SuspendThread(c->thread) == (DWORD)-1)
      continue;
    CONTEXT ctx = {.ContextFlags = CONTEXT_FULL};
    if (!GetThreadContext(c->thread, &ctx))
      goto secular;
    /* Win11 ASLR places executables and fallback heaps above 2 GiB
     * (INT32_MAX); accept all canonical Win64 user-mode addresses and skip
     * only null/kernel/re-entrant trampoline samples. */
    if (!ctx.Rip || ctx.Rip >= 0x0000800000000000ULL)
      goto secular;
    if (ctx.Rsp >= (uint64_t)(uintptr_t)c->alt_stack &&
        ctx.Rsp < (uint64_t)(uintptr_t)c->alt_stack + 65536ULL)
      goto secular;
    c->ctx = ctx;
    ctx.Rsp = (uint64_t)c->alt_stack + 65536;
    *(uint64_t *)(ctx.Rsp -= 8) = ctx.Rip;
    ctx.Rip = (DWORD64)(uintptr_t)WinProfTramp;
    SetThreadContext(c->thread, &ctx);
  secular:
    ResumeThread(c->thread);
    c->next_prof_int = c->profiler_freq + GetTicksHP();
  }
}

static DWORD WINAPI WinProfThread(LPVOID arg) {
  (void)arg;
  WinBoostThreadPriority(GetCurrentThread());
  while (__atomic_load_n(&pf_prof_run, __ATOMIC_ACQUIRE)) {
    if (WinWaitSingle(pf_prof_timer.handle) != WAIT_OBJECT_0)
      break;
    if (!__atomic_load_n(&pf_prof_run, __ATOMIC_ACQUIRE))
      break;
    WinProfSampleAll();
  }
  return 0;
}

void MPSetProfilerInt(void *fp, int c, int64_t f) {
  if (c < 0 || c >= GUEST_CPU_LIMIT)
    return;
  CCPU *core = cores + c;
  AcquireSRWLockExclusive(&pf_prof_lock);
  if (fp) {
    /* CLI mode (-c) runs Core 0 directly on the main thread without calling
     * SpawnCore(..., 0); lazily capture a real thread handle and alt_stack so
     * WinProfSampleAll() works in both CLI and GUI modes. */
    if (!core->thread && c == (int)core_num) {
      HANDLE real_thread = NULL;
      if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(),
                          GetCurrentProcess(), &real_thread, 0, FALSE,
                          DUPLICATE_SAME_ACCESS))
        core->thread = real_thread;
    }
    if (!core->alt_stack) {
      core->alt_stack = VirtualAlloc(
          0, 65536, MEM_TOP_DOWN | MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    }
    if (__atomic_load_n(&nproc, __ATOMIC_RELAXED) <= c)
      __atomic_store_n(&nproc, c + 1, __ATOMIC_RELEASE);
    core->profiler_freq = f;
    core->profiler_int = fp;
    core->next_prof_int = 0;
    pf_prof_set(c, 1);
    if (!pf_prof_thread && WinTimerCreate(&pf_prof_timer)) {
      int64_t tick_us = (f > 0 && f < 1000) ? f : 1000;
      int64_t tick_100ns = tick_us * 10;
      if (WinTimerSet(&pf_prof_timer, -tick_100ns, tick_100ns)) {
        __atomic_store_n(&pf_prof_run, 1, __ATOMIC_RELEASE);
        pf_prof_thread = CreateThread(NULL, 0, WinProfThread, NULL, 0, NULL);
        if (pf_prof_thread) {
          WinBoostThreadPriority(pf_prof_thread);
        } else {
          __atomic_store_n(&pf_prof_run, 0, __ATOMIC_RELEASE);
          WinTimerCancel(&pf_prof_timer);
          CloseHandle(pf_prof_timer.handle);
          pf_prof_timer.handle = NULL;
        }
      } else {
        CloseHandle(pf_prof_timer.handle);
        pf_prof_timer.handle = NULL;
      }
    }
  } else {
    pf_prof_set(c, 0);
    core->profiler_int = NULL;
    if (!pf_prof_any() && pf_prof_thread) {
      __atomic_store_n(&pf_prof_run, 0, __ATOMIC_RELEASE);
      /* Trigger an immediate expiration to unblock WinWaitSingle cleanly. */
      WinTimerSet(&pf_prof_timer, -1, 0);
      WaitForSingleObject(pf_prof_thread, INFINITE);
      CloseHandle(pf_prof_thread);
      pf_prof_thread = NULL;
      WinTimerCancel(&pf_prof_timer);
      CloseHandle(pf_prof_timer.handle);
      pf_prof_timer.handle = NULL;
    }
  }
  ReleaseSRWLockExclusive(&pf_prof_lock);
}
