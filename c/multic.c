#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE
#endif

#include "aiwn_arch.h"
#include "aiwn_dsl.h"
#include "aiwn_asm.h"
#include "aiwn.h"
#include "aiwn_fs.h"
#include "aiwn_hash.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#if AIWN_ARCH_WASM
#  include "aiwn_wasm.h"
#  include "aiwn_wasm_bundle.h"
#  include <emscripten/threading.h>
#  include <SDL2/SDL.h>
#endif

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * 1. Platform headers & OS compatibility macros
 * ============================================================================ */
#if defined(_WIN32) || defined(_WIN64)
#  include <windows.h>
#  include <winnt.h>
#  include <memoryapi.h>
#  include <processthreadsapi.h>
#  include <profileapi.h>
#  include <synchapi.h>
#  include <sysinfoapi.h>
#  include <time.h>
#else
#  include <pthread.h>
#  include <sys/mman.h>
#  include <sys/time.h>
#  include <time.h>
#  include <unistd.h>
#  if !defined(__HAIKU__)
#    include <sys/syscall.h>
#  endif
#  if defined(__FreeBSD__)
#    include <pthread_np.h>
#    include <sys/param.h>
#    include <sys/cpuset.h>
#    include <sys/resource.h>
#    include <sys/types.h>
#    include <sys/umtx.h>
#  elif defined(__linux__)
#    include <limits.h>
#    include <linux/futex.h>
#    include <sched.h>
#    include <sys/auxv.h>
#    include <sys/resource.h>
#  elif defined(__NetBSD__)
#    include <sched.h>
#    include <sys/futex.h>
#    include <sys/resource.h>
#  elif AIWN_OS_BSD_WX
#    include <sys/futex.h>
#    include <sys/resource.h>
#  elif defined(__APPLE__)
#    include <pthread/qos.h>
#    if defined(__aarch64__)
#      include <mach/arm/thread_status.h>
#      include <sys/ucontext.h>
#    endif
#  elif !AIWN_ARCH_WASM && !defined(__HAIKU__)
#    include <sched.h>
#    include <sys/resource.h>
#  endif
#endif

#if AIWN_ARCH_E2K
#  include "e2k_bridge.h"
#  include <stdio.h>
// The entry/exit gate mirrors these slots in %g16 and %g17 while HolyC
// runs. Host C code must never repurpose %g13 (Linux thread pointer).
_Static_assert(offsetof(AirE2kThread, fs) == AIWN_TLS_FS_OFF, "e2k Fs offset");
_Static_assert(offsetof(AirE2kThread, gs) == AIWN_TLS_GS_OFF, "e2k Gs offset");
#elif defined(__x86_64__)
#  ifndef _WIN32
#    include <setjmp.h>
#    if defined(__OpenBSD__)
#      include <tib.h>
#      define POOP_TLS
#    elif defined(__NetBSD__)
/* _lwp_setprivate() is declared in <lwp.h>, not <sys/tls.h>.  Do not include
   <libelf.h> alongside <link.h>: on NetBSD 10.0 they pull in conflicting
   <sys/elfdefinitions.h> and <sys/exec_elf.h> Elf32_Ehdr typedefs. */
#      include <lwp.h>
#      include <link.h>
#      include <sys/param.h>
#      include <sys/tls.h>
#    elif defined(__HAIKU__)
/* Haiku declares ucontext_t / mcontext_t in <signal.h>. */
#    else
#      ifndef __USE_GNU
#        define __USE_GNU
#      endif
#      include <sys/ucontext.h>
#      ifndef REG_R8
enum {
  REG_R8 = 0, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15,
  REG_RDI, REG_RSI, REG_RBP, REG_RBX, REG_RDX, REG_RAX, REG_RCX, REG_RSP,
  REG_RIP, REG_EFL, REG_CSGSFS, REG_ERR, REG_TRAPNO, REG_OLDMASK, REG_CR2
};
#      endif
#    endif
#    if defined(__FreeBSD__) || defined(__NetBSD__)
#      include <machine/sysarch.h>
#    endif
#  endif
#  ifndef __SEG_FS
#    ifdef __clang__
#      define __seg_fs __attribute__((address_space(257)))
#      define __seg_gs __attribute__((address_space(256)))
#    else
#      error Compiler too old (should never happen)
#    endif
#  endif
#endif

#ifdef __APPLE__
#  define pthread_setname_np(a, b) pthread_setname_np(b)
#elif defined(__NetBSD__)
#  define pthread_setname_np(a, b) pthread_setname_np(a, b, 0)
#endif

/* ============================================================================
 * 2. Architecture TLS accessors (HolyFs / HolyGs)
 * ============================================================================ */
#if defined(__x86_64__)
/****************************************************************
 * The Windows TIB has an ULONG[31] array at offset %gs:0x80
 * This array's size is 0x80, which gives us plenty of space
 * from [0x80,0x100)
 *
 * On Wine a structure called struct ntuser_thread_info that
 * takes up 0x40 is at the start of the reserved area, so we
 * need to look at the end. on the DEC Alpha the first ULONG
 * of the TIB area is ued by Wow64ExitThread which shouldn't
 * be a concern since UserReserved has already been occupied
 * by Wine. Problem being Wow64ExitThread uses UserReserved[0].
 * UserReserved starts from %gs:0xCF as far as I am aware.
 * and base/fs/mup/lock.c, base/fs/srv/lock.c use UserReserved
 * from index 0 to 2. Now we're only left with whatever is in
 * between the struct ntuser_thread_info and UserReserved, or
 * use UserReserved[3] and UserReserved[4]. The answer is obvious.
 * (Wow64ExitThread is in base/wow64/wow64/thread.c)
 * (source: https://github.com/tongzx/nt5src)
 *
 * Linux/FreeBSD use FS for TLS, but we will allocate space on
 * %gs for compatibility with windows ABI. (__bootstrap_tls())
 ***************************************************************/
#  define FS_OFF 0xF0
#  define GS_OFF 0xF8
#  if AIWN_CAP_TLS_FS_SEGMENT
#    define ThreadFs (*(void *__seg_fs *)FS_OFF)
#    define ThreadGs (*(void *__seg_fs *)GS_OFF)
#  else
#    define ThreadFs (*(void *__seg_gs *)FS_OFF)
#    define ThreadGs (*(void *__seg_gs *)GS_OFF)
#  endif
#elif defined(__aarch64__)
static _Thread_local void *__fsgs[2];
#  define FS_OFF   0
#  define GS_OFF   8
#  define ThreadFs __fsgs[0]
#  define ThreadGs __fsgs[1]
#elif defined(__riscv) || defined(__riscv__) || defined(__s390x__)
static _Thread_local void *ThreadFs;
static _Thread_local void *ThreadGs;
#elif AIWN_ARCH_WASM
/* Emscripten pthreads give every worker its own TLS block.  The UI task and
 * the core1 seth task switch Fs/Gs concurrently, so these cannot be ordinary
 * process globals (that made the worker overwrite the main thread's Fs). */
static _Thread_local void *ThreadFs;
static _Thread_local void *ThreadGs;
#endif

#if AIWN_ARCH_E2K
void *GetHolyGsPtr(void) { return (void *)(uintptr_t)AIWN_TLS_GS_OFF; }
void *GetHolyFsPtr(void) { return (void *)(uintptr_t)AIWN_TLS_FS_OFF; }
void SetHolyFs(void *new) { air_e2k_thread()->fs = (uintptr_t)new; }
void SetHolyGs(void *new) { air_e2k_thread()->gs = (uintptr_t)new; }
void *GetHolyFs(void) { return (void *)(uintptr_t)air_e2k_thread()->fs; }
void *GetHolyGs(void) { return (void *)(uintptr_t)air_e2k_thread()->gs; }
#else
#  if defined(__riscv) || defined(__riscv__)
void *GetHolyGsPtr(void) {
  char *gs = (char *)&ThreadGs, *tls;
  asm volatile("mv\t%0,tp" : "=r"(tls));
  return (void *)(uintptr_t)(gs - tls);
}
void *GetHolyFsPtr(void) {
  char *fs = (char *)&ThreadFs, *tls;
  asm volatile("mv\t%0,tp" : "=r"(tls));
  return (void *)(uintptr_t)(fs - tls);
}
#  elif defined(__s390x__)
/* Keep Fs in user Access Registers a2:a3 and Gs in a4:a5 (Linux s390x
 * preserves all 16 ARs per thread and reserves only a0:a1 for ELF TLS).
 * Returning 0 from GetHolyFsPtr/GetHolyGsPtr directs AIR_SEG_LOAD to read
 * a2:a3 / a4:a5 directly with zero memory loads. */
void *GetHolyGsPtr(void) { return (void *)0; }
void *GetHolyFsPtr(void) { return (void *)0; }
#  elif defined(__x86_64__) || defined(__aarch64__)
void *GetHolyGsPtr(void) { return (void *)GS_OFF; }
void *GetHolyFsPtr(void) { return (void *)FS_OFF; }
#  elif !AIWN_ARCH_WASM
#    error This isn't an architecture that's supported yet. Check again later.
#  endif

#  if defined(__s390x__)
void SetHolyFs(void *new) {
  ThreadFs = new;
  uint64_t v = (uint64_t)(uintptr_t)new;
  uint32_t hi = (uint32_t)(v >> 32), lo = (uint32_t)v;
  __asm__ __volatile__("sar %%a2,%0\n\tsar %%a3,%1" : : "d"(hi), "d"(lo));
}
void SetHolyGs(void *new) {
  ThreadGs = new;
  uint64_t v = (uint64_t)(uintptr_t)new;
  uint32_t hi = (uint32_t)(v >> 32), lo = (uint32_t)v;
  __asm__ __volatile__("sar %%a4,%0\n\tsar %%a5,%1" : : "d"(hi), "d"(lo));
}
void *GetHolyFs(void) {
  uint64_t v;
  __asm__ __volatile__("ear %0,%%a2\n\tsllg %0,%0,32\n\tear %0,%%a3" : "=d"(v));
  return (void *)(uintptr_t)v;
}
void *GetHolyGs(void) {
  uint64_t v;
  __asm__ __volatile__("ear %0,%%a4\n\tsllg %0,%0,32\n\tear %0,%%a5" : "=d"(v));
  return (void *)(uintptr_t)v;
}
#  else
void SetHolyFs(void *new) { ThreadFs = new; }
void SetHolyGs(void *new) { ThreadGs = new; }
void *GetHolyFs(void) { return ThreadFs; }
void *GetHolyGs(void) { return ThreadGs; }
#  endif
#endif

/* ============================================================================
 * 3. Platform TLS bootstrap & CPU core state
 * ============================================================================ */
#if AIWN_ARCH_WASM
#  include "platform/multic_other.inc"
#else

#  if AIWN_ARCH_E2K
void __bootstrap_tls(void) {
  // Initialise the shadow state before an interrupt can reach this thread.
  (void)air_e2k_thread();
}
#  elif defined(__aarch64__)
void __bootstrap_tls(void) {
  asm("mov\tx28,%0" : : "r"(__fsgs));
}
#  elif defined(__s390x__)
void __bootstrap_tls(void) {
  /* s390x ELF reserves access registers a0:a1 for the TLS thread pointer,
   * initialized by libc/pthread before thread entry. */
}
#  elif defined(__x86_64__) && !defined(_WIN64)
static int __setgs(void *gs) {
  int ret = -1;
#    ifdef __linux__
  asm("syscall"   //    (not defined in musl)
      : "=a"(ret) //         ARCH_SET_GS
      : "0"(SYS_arch_prctl), "D"(0x1001), "S"(gs)
      : "rcx", "r11", "memory");
#    elif defined(__FreeBSD__)
  ret = amd64_set_gsbase(gs);
#    endif
  return ret;
}

#    if !defined(__OpenBSD__) && !defined(__NetBSD__) && !defined(__HAIKU__)
static pthread_once_t fsgsbase_once = PTHREAD_ONCE_INIT;
static int fsgsbase_ok;

#      ifndef __linux__
static sigjmp_buf jmpb;

static void __sigillhndlr(int sig) {
  (void)sig;
  siglongjmp(jmpb, 1);
}
#      endif

static void fsgsbase_probe(void) {
  unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
  asm("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
  volatile int ok = 0;
  if (eax >= 7u) {
    eax = 7u;
    ecx = 0u;
    asm("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
    ok = (int)(ebx & 1u);
  }
#      ifdef __linux__
  /* Linux exposes CR4.FSGSBASE via AT_HWCAP2 bit 1 (HWCAP2_FSGSBASE), avoiding
   * SIGILL/setjmp entirely; still require CPUID leaf 7 above so QEMU user-mode
   * emulating a pre-IvyBridge CPU (e.g. Opteron_G1) on a modern host won't use
   * wrgsbase when the emulated CPU lacks FSGSBASE. */
#        ifndef HWCAP2_FSGSBASE
#          define HWCAP2_FSGSBASE (1UL << 1)
#        endif
  if (ok)
    ok = (getauxval(AT_HWCAP2) & HWCAP2_FSGSBASE) != 0;
#      else
  if (ok) {
    /* CPUID can advertise FSGSBASE while the kernel leaves CR4.FSGSBASE off;
     * the instruction then raises SIGILL. The base written here is replaced
     * by the caller's own block immediately afterwards. */
    struct sigaction sa = {.sa_handler = __sigillhndlr}, old_sa;
    sigaction(SIGILL, &sa, &old_sa);
    if (!sigsetjmp(jmpb, 1))
      asm volatile("wrgsbase\t%0" : : "r"((void *)0) : "memory");
    else
      ok = 0;
    sigaction(SIGILL, &old_sa, NULL);
  }
#      endif
  __atomic_store_n(&fsgsbase_ok, ok, __ATOMIC_RELEASE);
}
#    endif

#    ifdef __NetBSD__
static int cb(struct dl_phdr_info *data, size_t len, void *user) {
  (void)len;
  size_t *ip = user;
  const Elf_Phdr *phdr = data->dlpi_phdr;
  const Elf_Phdr *phlimit = data->dlpi_phdr + data->dlpi_phnum;
  for (; phdr < phlimit; ++phdr)
    if (phdr->p_type == PT_TLS)
      *ip += roundup2(phdr->p_memsz, phdr->p_align ? phdr->p_align : 1);
  return 0;
}
#    endif

void __bootstrap_tls(void) {
#    ifdef __OpenBSD__
  struct tib *old = TCB_TO_TIB(__get_tcb());
  /* The initial thread's TIB is allocated with extra=0, so reading past
   * sizeof(struct tib) faults into OpenBSD's guard page whenever `old` lands
   * at page offset 0xfc0 (~1/64 runs). Copy only `struct tib` and zero the
   * extra area holding HolyFs/HolyGs at %fs:0xf0/%fs:0xf8. */
  struct tib *new =
      _dl_allocate_tib(TIB_EXTRA_ALIGN + 0x100); // Fs x Gs pointers end at 0xf8
  memcpy(new, old, sizeof(struct tib));
  memset((char *)new + sizeof(struct tib), 0, TIB_EXTRA_ALIGN + 0x100);
  new->__tib_self = (void *)new;
  __set_tcb(TIB_TO_TCB(new));
#    elif defined(__NetBSD__)
  // https://maskray.me/blog/2021-02-14-all-about-thread-local-storage
  // /usr/src/lib/libc/tls/tls.c
  // [library tls][binary tls][tcb][Holy{F,G}s]
  // -                        ^%fs            +
  static size_t sz = 0;
  if (sz == 0)
    dl_iterate_phdr(cb, &sz);
  size_t alloc_sz = roundup2(sz, 64);
  size_t pad = alloc_sz - sz;
  struct tls_tcb *old = *(void *__seg_fs *)0;
  void *mem = NULL;
  if (posix_memalign(&mem, 64, alloc_sz + sizeof *old + 0x100) != 0 || !mem)
    _Exit(-1);
  memset(mem, 0, alloc_sz + sizeof *old + 0x100);
  memcpy((char *)mem + pad, (char *)old - sz, sz + sizeof *old);
  struct tls_tcb *new = (struct tls_tcb *)((char *)mem + alloc_sz);
  new->tcb_self = new;
  _lwp_setprivate(new); // netbsd resets sysarch after a signal handler
#    elif defined(__HAIKU__)
  /* Haiku x86-64 already maps a 64-slot (0x000..0x1F8) per-thread TLS array
     at %fs:0 for every thread; slots 30 (0xF0) and 31 (0xF8) hold HolyFs/Gs
     without needing wrgsbase or arch_prctl. */
  (void)__setgs;
#    else
  /* Probe FSGSBASE once per process: the SIGILL handler, jmp_buf and the
   * result are process-global, so concurrent core threads must not race it. */
  pthread_once(&fsgsbase_once, fsgsbase_probe);
  /* %gs:0xF0/0xF8 hold HolyFs/HolyGs; the block is owned by this thread for
   * the lifetime of the process (core threads never exit). */
  void *tls = calloc(1, 0x100);
  if (!tls)
    _Exit(-1);
  if (__atomic_load_n(&fsgsbase_ok, __ATOMIC_ACQUIRE)) {
    asm volatile("wrgsbase\t%0" : : "r"(tls) : "memory");
  } else {
    PV(!__setgs(tls)); // both syscall and sysarch return 0 on success
    fprintf(stderr, "\e[0;31mCRITICAL\e[0m: Unable to set %%gs: %s\n",
            strerror(errno));
    fflush(stderr);
    // do not ever change this to normal exit()
    // this is a harsh exit that ignores atexit
    _Exit(-1);
  }
#    endif
}
#  else
void __bootstrap_tls(void) {}
#  endif

typedef struct {
  void *fp, *gs;
  int64_t num;
  int64_t arg;
  void *profiler_int;
  CHashTable *parent_table;
#  if AIWN_ARCH_E2K
  void (*boot)(int64_t *);
#    ifdef __linux__
  int numa_bound;
#    endif
#  endif
  char name[16];
} CorePair;

#  ifndef _WIN64
typedef struct {
  pthread_t pt;
  int wake_futex, no_sleep;
#    if AIWN_ARCH_E2K
  AirE2kThread *guest;
  uint64_t queued;
  int joinable, joining;
  int64_t next_sample;
#    endif
  void (*profiler_int)(void *fs);
  int64_t profiler_freq;
  struct itimerval profile_timer;
#    if defined(POOP_TLS) && defined(__OpenBSD__)
  struct tib *otib;
  pid_t tid;
#    endif
#    ifdef __APPLE__
  pthread_mutex_t wake_mutex;
  pthread_cond_t wake_cond;
  bool wake_pending;
#    endif
} CCPU;

#    if !AIWN_ARCH_E2K
static void ProfRt(int sig, siginfo_t *info, void *__ctx);
static void InteruptRt(int sig, siginfo_t *info, void *__ctx);
static void Div0Rt(int sig);
static void ExitCoreRt(int sig);
#    endif
#  else
typedef struct {
  HANDLE thread, tid;
  HANDLE wake_event, sleep_timer;
  bool sleep_timer_is_t2;
  CONTEXT ctx;
  int64_t sleep, no_sleep;
  void *profiler_int;
  int64_t profiler_freq, next_prof_int;
  uint8_t *alt_stack;
} CCPU;
static int64_t nproc;
#  endif

//
//  Heres the deal,main.c Calls Boot without iniialzing Core 0 in command line
//  mode,MAke sure it defaults to 0 This is because we boot into core 0,-1 leads
//  to weird memory behavior. 21 Nrootconauto
//
static _Thread_local size_t core_num = 0;
static CCPU cores[128];
// Src/FULL_PACKAGE.HC has 64 cpu_structs, and HolyC uses 64-bit core masks.
enum { GUEST_CPU_LIMIT = 64 };
_Static_assert(GUEST_CPU_LIMIT <= ARRAY_LEN(cores),
               "guest CPU limit exceeds host core storage");

static int64_t BoundGuestCpuCount(int64_t count) {
  return AIWN_CLAMP(count, (int64_t)1, (int64_t)GUEST_CPU_LIMIT);
}

/* Startup CPU topology snapshot, captured once before any guest thread pins
 * itself.  Core 0's threadrt() calls aiwn_pin_thread_affinity(0) before
 * Boot() reaches mp_cnt(), and worker pthreads spawned by Core 0 inherit
 * Core 0's 1-CPU affinity mask.  Both mp_cnt() and aiwn_pin_thread_affinity()
 * therefore read from this immutable startup snapshot rather than re-querying
 * sched_getaffinity(0, ...) after pinning has narrowed the calling mask. */
#  if AIWN_OS_WINDOWS
static INIT_ONCE win_cpu_count_once = INIT_ONCE_STATIC_INIT;
static int64_t win_guest_cpu_count = 1;
static int win_allowed_cpus[GUEST_CPU_LIMIT];
static int win_allowed_cpu_count = 0;
#  elif !AIWN_ARCH_WASM && !AIWN_OS_HAIKU
static int startup_allowed_cpus[GUEST_CPU_LIMIT];
static int startup_allowed_cpu_count = 0;
#  endif

CHashTable *glbl_table;

/* ============================================================================
 * 4. Worker thread priority, CPU affinity & POSIX signal setup
 * ============================================================================ */
#  if AIWN_ARCH_E2K
#    include "platform/multic_other.inc"
#  else
#    if AIWN_OS_WINDOWS
/* Best-effort thread priority boost & CPU affinity pinning for guest worker
 * cores. Disabled when AIWN_NO_AFFINITY is set to a non-zero value. */
static void aiwn_raise_thread_priority(int urgent) {
  if (!SetThreadPriority(GetCurrentThread(),
                         urgent ? THREAD_PRIORITY_HIGHEST
                                : THREAD_PRIORITY_ABOVE_NORMAL)) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  }
}

static void aiwn_pin_thread_affinity(int core) {
  PV(core < 0);
  static const char *no_aff_env = AIWN_ENV_UNREAD;
  const char *no_aff = aiwn_env_once_str(&no_aff_env, "AIWN_NO_AFFINITY");
  PV(no_aff && no_aff[0] != '\0' && no_aff[0] != '0');
  /* Populate startup topology snapshot before pinning Core 0. */
  (void)mp_cnt();
  if (win_allowed_cpu_count > 0) {
    DWORD target = (DWORD)win_allowed_cpus[core % win_allowed_cpu_count];
    SetThreadAffinityMask(GetCurrentThread(), ((DWORD_PTR)1) << target);
    return;
  }
  DWORD total = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
  PV(total == 0);
  DWORD target = (DWORD)core % total;
  if (target < 64) {
    SetThreadAffinityMask(GetCurrentThread(), ((DWORD_PTR)1) << target);
    return;
  }
  WORD groups = GetActiveProcessorGroupCount();
  DWORD idx = target;
  DOi(g, groups, {
    DWORD cnt = GetActiveProcessorCount((WORD)g);
    if (idx < cnt) {
      GROUP_AFFINITY ga = {.Group = (WORD)g, .Mask = ((KAFFINITY)1) << idx};
      SetThreadGroupAffinity(GetCurrentThread(), &ga, NULL);
      break;
    }
    idx -= cnt;
  });
}

#      define aiwn_setup_worker_platform(pair) ((void)(pair))
#    else
#      if !AIWN_ARCH_WASM && !AIWN_OS_HAIKU &&                                 \
          (defined(__linux__) || defined(__FreeBSD__) || defined(__NetBSD__))
static int aiwn_pick_target_cpu(int core, int64_t guest_cpus) {
  if (startup_allowed_cpu_count > 0)
    return startup_allowed_cpus[core % startup_allowed_cpu_count];
  return guest_cpus > 0 ? core % (int)guest_cpus : -1;
}
#      endif

/* Best-effort thread priority boost for guest worker cores. Unprivileged
 * POSIX callers ignore EPERM/EACCES silently without affecting errno. */
static void aiwn_raise_thread_priority(int urgent) {
#      if defined(__APPLE__)
  pthread_set_qos_class_self_np(
      urgent ? QOS_CLASS_USER_INTERACTIVE : QOS_CLASS_USER_INITIATED, 0);
#      elif !AIWN_ARCH_WASM && !defined(__HAIKU__)
  int saved_errno = errno;
  (void)setpriority(PRIO_PROCESS, 0, urgent ? -5 : -2);
  int policy = 0;
  struct sched_param sp = {0};
  if (pthread_getschedparam(pthread_self(), &policy, &sp) == 0) {
    int pmin = sched_get_priority_min(policy);
    int pmax = sched_get_priority_max(policy);
    if (pmax > pmin) {
      sp.sched_priority = urgent ? pmax : (pmin + pmax) / 2;
      (void)pthread_setschedparam(pthread_self(), policy, &sp);
    }
  }
  errno = saved_errno;
#      else
  (void)urgent;
#      endif
}

/* Best-effort CPU affinity pinning for guest worker cores so each HolyC core
 * stays warm in its local L1/L2 cache instead of bouncing across sockets.
 * Disabled when AIWN_NO_AFFINITY is set to a non-zero value. */
static void aiwn_pin_thread_affinity(int core) {
  PV(core < 0);
  static const char *no_aff_env = AIWN_ENV_UNREAD;
  const char *no_aff = aiwn_env_once_str(&no_aff_env, "AIWN_NO_AFFINITY");
  PV(no_aff && no_aff[0] != '\0' && no_aff[0] != '0');
  /* Ensure the startup topology snapshot is populated before pinning.
   * Because main() and SpawnCore() invoke mp_cnt() before launching Core 0,
   * the snapshot already reflects the unpinned process-wide mask. */
  int64_t guest_cpus = mp_cnt();
#      if defined(__linux__) && !AIWN_ARCH_WASM
  int target = aiwn_pick_target_cpu(core, guest_cpus);
  if (target >= 0 && target < CPU_SETSIZE) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(target, &set);
    (void)pthread_setaffinity_np(pthread_self(), sizeof set, &set);
  } else if (target >= CPU_SETSIZE) {
    cpu_set_t *set = CPU_ALLOC(target + 1);
    if (set) {
      size_t size = CPU_ALLOC_SIZE(target + 1);
      CPU_ZERO_S(size, set);
      CPU_SET_S(target, size, set);
      (void)pthread_setaffinity_np(pthread_self(), size, set);
      CPU_FREE(set);
    }
  }
#      elif defined(__FreeBSD__)
  int target = aiwn_pick_target_cpu(core, guest_cpus);
  if (target >= 0 && target < CPU_SETSIZE) {
    cpuset_t set;
    CPU_ZERO(&set);
    CPU_SET(target, &set);
    (void)pthread_setaffinity_np(pthread_self(), sizeof set, &set);
  }
#      elif defined(__NetBSD__)
  int target = aiwn_pick_target_cpu(core, guest_cpus);
  if (target >= 0) {
    cpuset_t *set = cpuset_create();
    if (set) {
      cpuset_zero(set);
      cpuset_set((cpuid_t)target, set);
      (void)pthread_setaffinity_np(pthread_self(), cpuset_size(set), set);
      cpuset_destroy(set);
    }
  }
#      else
  /* macOS, OpenBSD, Haiku, and WebAssembly do not expose per-CPU pinning. */
  (void)core;
  (void)guest_cpus;
#      endif
}

static void aiwn_setup_worker_platform(const CorePair *pair) {
#      if defined(__OpenBSD__)
  (void)pair;
#        ifdef POOP_TLS
  cores[core_num].otib = TCB_TO_TIB(__get_tcb());
  cores[core_num].tid = TCB_TO_TIB(__get_tcb())->tib_tid;
#        endif
  void *stk_sp = mmap(0, SIGSTKSZ, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
#      else
#        ifndef __HAIKU__
  pthread_setname_np(pthread_self(), pair->name);
#        else
  (void)pair;
#        endif
  void *stk_sp = malloc(SIGSTKSZ);
#      endif
  stack_t stk = {.ss_sp = stk_sp, .ss_size = SIGSTKSZ};
  sigaltstack(&stk, 0);
  static const struct {
    int sig;
    struct sigaction sa;
  } sigs[] = {
      {SIGFPE, {.sa_handler = Div0Rt}},
      {SIGUSR1, {.sa_sigaction = InteruptRt, .sa_flags = SA_SIGINFO}},
      {SIGUSR2, {.sa_handler = ExitCoreRt}},
      {SIGPROF, {.sa_sigaction = ProfRt, .sa_flags = SA_ONSTACK | SA_SIGINFO}},
  };
  DO(ARRAY_LEN(sigs), sigaction(sigs[i].sig, &sigs[i].sa, 0));
}
#    endif

static void *threadrt(void *_pair) {
  CorePair *pair = _pair;
  /* Bootstrap TLS before touching _Thread_local core_num so OpenBSD's
   * _dl_allocate_tib() switch does not reset core_num back to 0. */
  __bootstrap_tls();
  core_num = pair->num;
  aiwn_raise_thread_priority(1);
  aiwn_pin_thread_affinity((int)core_num);
  aiwn_setup_worker_platform(pair);
  InstallDbgSignalsForThread();
  DebuggerClientWatchThisTID();
  Fs = calloc(sizeof *Fs, 1);
  VFsThrdInit();
  TaskInit(Fs, NULL, 0);
  HashTableChain(Fs->hash_table, pair->parent_table);
  SetHolyGs(pair->gs);
  void *fp = pair->fp;
  free(pair);
  FFI_CALL_TOS_0(fp);
  __builtin_trap();
}
#  endif

#  if AIWN_OS_HAIKU
#    include "platform/multic_other.inc"
#  elif !defined(_WIN32)
#    include "platform/multic_posix.inc"
#  else
#    include "platform/multic_win32.inc"
#  endif
#endif
