#include "aiwn_arch.h"
#include "aiwn_dsl.h"
#define SDL_MAIN_HANDLED 1
#if defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT && !AIWN_ARCH_WASM
#  define EMSCRIPTEN_KEEPALIVE
#endif
#define AIWN_BOOTSTRAP
#define AIWNIOS_TESTS
#include <stdatomic.h>

#include "argtable3.h"
#if AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
#  include "aiwn_wasm.h"
#  include "aiwn_wasm_bundle.h"
#endif
#if AIWN_ARCH_E2K
#  include "e2k_runtime.h"
#  include "vendor/air/src/e2k_decode.h"
#endif
#include "aiwn_asm.h"
#include "aiwn.h"
#include "aiwn_fs.h"
#include "aiwn_lexparser.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include "aiwn_pgo.h"
#include "air/abi_profile.h"
#include "aiwn_que.h"
#include "aiwn_ui.h"
#include "aiwn_sock.h"
#include "aiwn_backend.h"
#include "hc_ir_mirror.h" // Stage 0 IR handoff descriptor
extern int64_t __HC_DirectHandoff(HcHandoffMeta *);
#include "isocline.h"

/* ============================================================================
 * 1. Platform headers & small OS compatibility shims
 * ============================================================================ */
#if !AIWN_ARCH_WASM
// On Linux this suppresses immintrin.h (its AVX types clash with the
// compiler's own use of them here).  mingw's SDL headers include x86intrin.h,
// which needs those AVX types, so the define must not leak into Windows.
#  if !defined(_WIN32) && !defined(WIN32)
#    define _IMMINTRIN_H_INCLUDED
#  endif
#  include <SDL.h>
#  if AIWN_ARCH_E2K && defined(SDL_VIDEO_DRIVER_X11_DYNAMIC)
/* SDL's X11 symbol probes invoke the MCST loader's context syscalls on
 * ordinary misses. Use direct X11 linking in the target SDL build. */
#    error "Elbrus requires SDL2 with SDL_X11_SHARED=OFF; see docs/E2K_PORT.md"
#  endif
#else
#  include <SDL2/SDL.h>
#  include <emscripten.h>
#  include <pthread.h>
#endif
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__) && !defined(__EMSCRIPTEN__)
#  include <sys/syscall.h>
#endif
#ifndef _WIN64
#  include <sys/resource.h>
#endif
#if defined(WIN32) || defined(_WIN32)
#  include <windows.h>
#  include <bcrypt.h>
#  include <shlobj.h>
#  ifdef _WIN64
#    include <processthreadsapi.h>
#  endif
#else
#  include <pwd.h>
#  include <sys/types.h>
#endif
#if defined(__APPLE__)
#  include <libkern/OSCacheControl.h>
#endif
// clang-format off
#ifdef __FreeBSD__
#include <machine/sysarch.h>
#include <sys/types.h>
#include <sys/ioctl.h>
#include <dev/io/iodev.h>
#include <machine/iodev.h>
#endif
// clang-format on

/* ABI profiles describe the code this binary generates: the wasm-HCRT
 * emitter (a native host build with AIWN_WASM_HCRT=1) emits Wasm64. */
#if AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
#  define AIWN_AIR_ABI_ARCH AIR_ARCH_WASM64
#elif AIWN_ARCH_X86_64
#  define AIWN_AIR_ABI_ARCH AIR_ARCH_X86_64
#elif AIWN_ARCH_AARCH64
#  define AIWN_AIR_ABI_ARCH AIR_ARCH_AARCH64
#elif AIWN_ARCH_RISCV64
#  define AIWN_AIR_ABI_ARCH AIR_ARCH_RV64
#elif AIWN_ARCH_S390X
#  define AIWN_AIR_ABI_ARCH AIR_ARCH_S390X
#elif AIWN_ARCH_E2K
#  define AIWN_AIR_ABI_ARCH AIR_ARCH_E2K
#else
#  error "AirAbiParseSpec: unknown host architecture"
#endif

static inline void aiwn_icache_invalidate(void *ptr, int64_t len) {
#if defined(__APPLE__)
  sys_icache_invalidate(ptr, (size_t)len);
#else
  AIWN_CLEAR_CACHE(ptr, (char *)ptr + len);
#endif
}

#if defined(_WIN32) || defined(WIN32)
static inline void aiwn_terminate_now(int64_t code) {
  while (1)
    TerminateProcess(GetCurrentProcess(), (UINT)code);
}
static inline void aiwn_init_abi_and_limits(void) {}
static inline int aiwn_stdin_is_console(void) {
  /* On Windows, redirecting stdin from NUL (< /dev/null under MSYS2) yields a
   * FILE_TYPE_CHAR handle for which _isatty(0) is nonzero even though it is
   * not a real console; isocline would spin retrying GetNumberOfConsoleInputEvents.
   * Only invoke ic_readline when stdin is a genuine console handle. */
  DWORD con_mode = 0;
  HANDLE h_in = GetStdHandle(STD_INPUT_HANDLE);
  return h_in != INVALID_HANDLE_VALUE && GetConsoleMode(h_in, &con_mode);
}
#else
static inline void aiwn_terminate_now(int64_t code) {
  fflush(NULL);
  _Exit((int)code);
}
static inline void aiwn_init_abi_and_limits(void) {
#  if AIWN_ARCH_X86_64 && !AIWN_ARCH_WASM
  AirAbiProfile aiwn_default_abi;
  air_abi_profile_init_preset(AIR_ABI_AIWNIOS_SYSV, &aiwn_default_abi);
  (void)air_abi_set_fallback_profile(&aiwn_default_abi);
#  endif
  struct rlimit rl;
  if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
    rl.rlim_cur = rl.rlim_max;
    setrlimit(RLIMIT_NOFILE, &rl);
  }
}
#  define aiwn_stdin_is_console() (1)
#endif

#if AIWN_ARCH_WASM
#  define aiwn_sdl_error_box(msg) fprintf(stderr, "%s", (msg))
#  define aiwn_wasm_awake()       AiwnWasmAwake()
#else
#  define aiwn_sdl_error_box(msg) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "AIWNIOS", (msg), NULL)
#  define aiwn_wasm_awake()       ((void)0)
#endif

/* ============================================================================
 * 2. Globals & CLI argument handles
 * ============================================================================ */
void InputLoop(void *ul);
extern CHashTable *glbl_table;
extern int64_t user_ev_num;

typedef union {
  double d;
  uint64_t i;
} dbl2u64;

int64_t sdl_window_grab_enable = 0;
struct arg_lit *arg_help, *arg_asan_enable, *sixty_fps, *arg_cmd_line,
    *arg_cmd_line2 = NULL, *arg_fork, *arg_no_debug, *arg_grab, *arg_fast_fail,
    *arg_s, *arg_verify_code, *arg_bootstrap_bin;
struct arg_str *arg_boot_opt_level, *arg_jit_opt_level, *arg_mount;
struct arg_file *arg_t_dir, *arg_host_dir, *arg_boot_files, *arg_pidfile;
static struct arg_end *_arg_end;
static int64_t is_fast_fail = 0;
static int64_t quit = 0, quit_code = 0;
static const char *t_drive;
static char *loaded_hcrt;
#if AIWN_ARCH_WASM
static char *loaded_hcrt_ptr = NULL;
int aiwn_wasm_run_mode; /* 1 = RUN (loads HCRT), 0 = bootstrap */
#endif

static void ExitAiwnios(int64_t *);

/* ============================================================================
 * 3. Symbol registration & core runtime helpers
 * ============================================================================ */
#ifdef AIWNIOS_TESTS
// Import PrintI first
static void PrintI(char *str, int64_t i) {
  printf("%s:%lld\n", str, (long long)i);
}
static void PrintF(char *str, double f) {
  printf("%s:%lf\n", str, f);
}
static void STK_PrintI(int64_t *stk) { PrintI((char *)stk[0], stk[1]); }
static int64_t STK_PrintF(int64_t *stk) {
#if AIWN_F64_IS_BF32
  uint32_t u = (uint32_t)stk[1]; float f; memcpy(&f, &u, 4);
  PrintF(((char **)stk)[0], (double)f);
#else
  PrintF(((char **)stk)[0], ((double *)stk)[1]);
#endif
  return 0;
}

static int64_t STK_DolDocDumpIR(int64_t *stk) {
  int64_t len = 0, ir_cnt = 0;
  CCmpCtrl *cctrl = (CCmpCtrl *)(stk[2]);
  CCodeCtrl *cc = cctrl->code_ctrl;
  for (CIRNode *c = CIR_First(cc); c != CIR_HEAD_NODE(cc); c = ICFwd(cc, c))
    ir_cnt++;
  CIRNode **array = A_MALLOC(ir_cnt * sizeof(void *), NULL);
  int64_t idx = 0;
  // REVERSE polish notation
  for (CIRNode *c = CIR_First(cc); c != CIR_HEAD_NODE(cc); c = ICFwd(cc, c))
    array[ir_cnt - ++idx] = c;
  DO(ir_cnt, len = DolDocDumpIR(cc, (char *)stk[0], len, array[i]));
  A_FREE(array);
  return len;
}

static void PrsAddSymbolImpl(char *name, void *ptr, int64_t arity,
                             int64_t ret_void) {
#  if AIWN_ARCH_E2K
  // The binding creates the thunk, so its result kind must be known first.
  AiwnE2kRegisterCImport(ptr, ret_void);
#  endif
  PrsBindCSymbol(name, (int64_t (*)(int64_t *))ptr, arity);
#  if AIWN_ARCH_WASM
  AiwnWasmRegisterCImport(ptr, name, arity, 0, ret_void);
#  else
  (void)ret_void;
#  endif
}
/* The wasm FFI trampoline must call each STK_* wrapper through a function
 * pointer with the *exact* wasm signature: a void-returning wrapper called as
 * i64-returning traps with "function signature mismatch".  Capture the real
 * return type at registration time rather than guessing at dispatch time. */
#  define PrsAddSymbol(name, ptr, arity)                                       \
    PrsAddSymbolImpl((name), (void *)(ptr), (arity),                           \
                     (__builtin_types_compatible_p(__typeof__(ptr),            \
                                                   void(int64_t *)) ||         \
                      __builtin_types_compatible_p(__typeof__(ptr),            \
                                                   void (*)(int64_t *))))
static void PrsAddSymbolNaked(char *name, void *ptr, int64_t arity) {
#  if !AIWN_ARCH_WASM
  if (ptr && Fs && Fs->code_heap)
    ptr = CL_MakeNearJumpStub(Fs->code_heap, ptr);
#  endif
  PrsBindCSymbolNaked(name, ptr, arity);
#  if AIWN_ARCH_WASM
  AiwnWasmRegisterCImport(ptr, name, arity, 1, 0);
#  endif
}
#endif

static double Pow10(double d) { return pow(10, d); }
#if AIWN_F64_IS_BF32
static float Pow10F(float d) { return powf(10.0f, d); }
static float ArgF(float x, float y) { return atan2f(y, x); }
#endif

static void *MemSetU16(int16_t *dst, int16_t with, int64_t cnt) {
  int64_t i = 0;
  uint64_t w64 = (uint16_t)with; w64 |= w64 << 16; w64 |= w64 << 32;
  for (; i + 16 <= cnt; i += 16) {
    memcpy(dst + i + 0,  &w64, 8); memcpy(dst + i + 4,  &w64, 8);
    memcpy(dst + i + 8,  &w64, 8); memcpy(dst + i + 12, &w64, 8);
  }
  for (; i < cnt; i++) dst[i] = with;
  return dst;
}
static void *MemSetU32(int32_t *dst, int32_t with, int64_t cnt) {
  int64_t i = 0;
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__e2k__)
  typedef int32_t v4i32_ms __attribute__((vector_size(16)));
  const v4i32_ms v = {with, with, with, with};
  for (; i + 16 <= cnt; i += 16) {
    memcpy(dst + i + 0,  &v, 16); memcpy(dst + i + 4,  &v, 16);
    memcpy(dst + i + 8,  &v, 16); memcpy(dst + i + 12, &v, 16);
  }
#endif
  for (; i < cnt; i++) dst[i] = with;
  return dst;
}
static void *MemSetU64(int64_t *dst, int64_t with, int64_t cnt) {
  int64_t i = 0;
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__e2k__)
  typedef int64_t v2i64_ms __attribute__((vector_size(16)));
  const v2i64_ms v = {with, with};
  for (; i + 8 <= cnt; i += 8) {
    memcpy(dst + i + 0, &v, 16); memcpy(dst + i + 2, &v, 16);
    memcpy(dst + i + 4, &v, 16); memcpy(dst + i + 6, &v, 16);
  }
#endif
  for (; i < cnt; i++) dst[i] = with;
  return dst;
}

static void STK_AiwniosSetVolume(int64_t *stk) {
#if AIWN_F64_IS_BF32
  uint32_t u = (uint32_t)stk[0]; float f; memcpy(&f, &u, 4); AiwniosSetVolume((double)f);
#else
  AiwniosSetVolume(*(double *)stk);
#endif
}
static int64_t STK_AiwniosGetVolume(int64_t *stk) {
  (void)stk;
#if AIWN_F64_IS_BF32
  float f = (float)AiwniosGetVolume(); uint32_t u; memcpy(&u, &f, 4); return (int64_t)u;
#else
  dbl2u64 un = {.d = AiwniosGetVolume()};
  return un.i;
#endif
}
static int64_t STK_60fps(int64_t *stk) { (void)stk; return sixty_fps->count != 0; }

/* ============================================================================
 * 4. WASM IRQ clock & stack/timer primitives
 * ============================================================================ */
#if AIWN_ARCH_WASM
/* the WASM threads proposal gives us a real worker to act as the
 * TempleOS IRQ clock.  One dedicated pthread samples the clock and publishes
 * elapsed microseconds into this shared-memory word; HolyC time imports read
 * it with a relaxed atomic load (a plain wasm i64.atomic.load), so a HOT
 * __GetTicks() no longer crosses into JS once per call.  Only the worker pays
 * for the JS clock import, and it does so off the main thread's wasm stack.
 * The atomic (not volatile) is required: two agents really do race here. */
_Atomic int64_t aiwn_wasm_clock_us;
_Atomic int64_t aiwn_wasm_last_yield_us;
_Atomic uint8_t aiwn_wasm_poll_flag;
static _Atomic(int64_t *) aiwn_wasm_jiffies_ptr;
static pthread_once_t aiwn_clock_once = PTHREAD_ONCE_INIT;

static void *aiwn_clock_thread(void *unused) {
  int64_t origin = 0;
  (void)unused;
  /* Give the worker a stable, descriptive name of our own instead of relying
   * on Emscripten's 'em-pthread' sentinel (which it only reads at startup). */
  EM_ASM({ self.name = 'aiwn-clock'; });
  for (;;) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    int64_t now = (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
    if (!origin)
      origin = now;
    int64_t elapsed = now - origin;
    atomic_store_explicit(&aiwn_wasm_clock_us, elapsed, memory_order_relaxed);
    int64_t *jp =
        atomic_load_explicit(&aiwn_wasm_jiffies_ptr, memory_order_acquire);
    if (jp)
      __atomic_store_n(jp, elapsed / 1000, __ATOMIC_RELAXED);
    /* Timer-driven break-check epoch: only arm the single-byte JIT loop poll
     * flag if the main thread has gone >=50 ms without yielding.  Normal
     * 30/60 FPS loops never trigger a JSPI event-loop suspension. */
    int64_t last_y =
        atomic_load_explicit(&aiwn_wasm_last_yield_us, memory_order_relaxed);
    if (elapsed - last_y >= 50000)
      atomic_store_explicit(&aiwn_wasm_poll_flag, 1, memory_order_relaxed);
    /* Yield the worker briefly; 100 us keeps HP timing useful without
     * pinning a core at the JS clock-import rate. */
    struct timespec nap = {0, 100000};
    nanosleep(&nap, NULL);
  }
  return NULL;
}

static void aiwn_clock_start(void) {
  pthread_t tid;
  atomic_store_explicit(&aiwn_wasm_clock_us, 0, memory_order_relaxed);
  atomic_store_explicit(&aiwn_wasm_last_yield_us, 0, memory_order_relaxed);
  atomic_store_explicit(&aiwn_wasm_poll_flag, 0, memory_order_relaxed);
  if (!pthread_create(&tid, NULL, aiwn_clock_thread, NULL))
    pthread_detach(tid);
}
int64_t AiwnWasmClockAddress(void) {
  return (int64_t)(uintptr_t)&aiwn_wasm_clock_us;
}
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmPollFlagAddr(void) {
  return (int64_t)(uintptr_t)&aiwn_wasm_poll_flag;
}
EMSCRIPTEN_KEEPALIVE void AiwnWasmTouchYield(void) {
  int64_t now = atomic_load_explicit(&aiwn_wasm_clock_us, memory_order_relaxed);
  atomic_store_explicit(&aiwn_wasm_last_yield_us, now, memory_order_relaxed);
  atomic_store_explicit(&aiwn_wasm_poll_flag, 0, memory_order_relaxed);
  if (!atomic_load_explicit(&aiwn_wasm_jiffies_ptr, memory_order_relaxed)) {
    void *CL_SymValByName(const char *name);
    void *v = CL_SymValByName("cnts");
    if (v)
      atomic_store_explicit(&aiwn_wasm_jiffies_ptr, (int64_t *)v,
                            memory_order_release);
  }
}

char *getstkptr() {
  char *ret;
  asm("global.get __stack_pointer\n\t"
      "local.set %0\n\t"
      : "=r"(ret));
  return ret;
}
char *setstkptr(char *ret) {
  asm volatile("local.get %0\n\t"
               "global.set __stack_pointer\n\t" ::"r"(ret));
  asm("global.get __stack_pointer\n\t"
      "local.set %0\n\t"
      : "=r"(ret));
  return ret;
}
#endif

static int64_t __GetTicksHP(void) {
#if AIWN_ARCH_WASM
  return atomic_load_explicit(&aiwn_wasm_clock_us, memory_order_relaxed);
#elif defined(_WIN32) || defined(WIN32)
  int64_t GetTicksHP(void);
  return GetTicksHP(); // From multic.c
#else
  struct timespec ts;
  static _Atomic int64_t initial = 0;
  clock_gettime(CLOCK_REALTIME, &ts);
  int64_t theTick = ts.tv_nsec / 1000 + ts.tv_sec * 1000000U;
  int64_t origin = atomic_load_explicit(&initial, memory_order_relaxed);
  if (!origin) {
    int64_t expected = 0;
    P(atomic_compare_exchange_strong_explicit(&initial, &expected, theTick,
                                              memory_order_relaxed,
                                              memory_order_relaxed),
      0); // this caller established the origin
    origin = expected;
  }
  return theTick - origin;
#endif
}
static int64_t __GetTicks(void) { return __GetTicksHP() / 1000; }

/* ============================================================================
 * 5. ABI profiles, Assemblair, x86 I/O ports & CSPRNG
 * ============================================================================ */
static int64_t AirAbiParseSpec(const char *spec, AirAbiProfile *out) {
  char err[160];
  if (!spec || air_abi_profile_parse(spec, AIWN_AIR_ABI_ARCH, 1, out, err,
                                     sizeof err) != 0) {
    fprintf(stderr, "AirAbi: %s\n", spec ? err : "missing ABI specification");
    return -1;
  }
  return 0;
}
static int64_t STK_AirAbiSet(int64_t *a) {
  AirAbiProfile profile;
  P(AirAbiParseSpec((const char *)(uintptr_t)a[0], &profile) != 0, -1);
  air_abi_target_reset_profile_stack();
  return air_abi_target_push_profile(&profile);
}
static int64_t STK_AirAbiPush(int64_t *a) {
  AirAbiProfile profile;
  P(AirAbiParseSpec((const char *)(uintptr_t)a[0], &profile) != 0, -1);
  return air_abi_target_push_profile(&profile);
}
static int64_t STK_AirAbiPop(int64_t *unused) {
  (void)unused;
  return air_abi_target_pop_profile();
}
static int64_t STK_AirAbiCurrent(int64_t *unused) {
  (void)unused;
  const AirAbiProfile *profile = air_abi_target_current_profile();
  return (int64_t)(uintptr_t)(profile ? profile->name : "");
}
static int64_t STK_AirAbiReset(int64_t *unused) {
  (void)unused;
  air_abi_target_reset_profile_stack();
  return 0;
}

#ifdef AIWN_HAVE_ASSEMBLAIR
#  include "holyc_host.h"
static int64_t STK_AsmEncodeNative(int64_t *a) {
  return assemblair_holyc_host((const char *)a[0], a[1], (const int64_t *)a[2],
                               a[3], (unsigned char *)a[4], 15, (int64_t *)a[5]);
}
static int64_t STK_AsmVerifyNative(int64_t *a) {
  return assemblair_holyc_verify((const int64_t *)a[0], (const int64_t *)a[1], a[2]);
}
static int64_t STK_AsmVerifyNativeFpr(int64_t *a) {
  return assemblair_holyc_verify_fpr((const int64_t *)a[0], (const int64_t *)a[1], a[2], a[3]);
}
static int64_t STK_AsmContractRegister(int64_t *a) {
  AirAsmContractRegister((const void *)(uintptr_t)a[0], (uint64_t)a[1], (uint64_t)a[2]);
  return 1;
}
static int64_t STK_AsmCheckInline(int64_t *a) {
  return assemblair_holyc_inline_check((int)a[0], (const char *)a[1], a[2], (int64_t *)a[3]);
}
static int64_t STK_AsmInlineEmit(int64_t *a) {
  return assemblair_holyc_inline_emit((int)a[0], (const char *)a[1], a[2],
                                      (const int64_t *)a[3], a[4],
                                      (unsigned char *)a[5], a[6], (int64_t *)a[7]);
}
#endif

static inline void aiwn_open_io_ports(void);
#if defined(__x86_64__)
static int __iofd_warned;
#  if defined(__FreeBSD__) || defined(__linux__)
static int __iofd = -1, __iofd_errno = -1, __iofd_cur_port = -1;
static char const *__iofd_str;
static int io_port_warn_closed(void) {
  P(__iofd != -1, 0);
  if (!__iofd_warned) {
    fprintf(stderr, "Couldn't open %s: %s\n", __iofd_str,
            strerror(__iofd_errno));
    __iofd_warned = 1;
  }
  return 1;
}
#    ifdef __linux__
static inline void aiwn_open_io_ports(void) {
  __iofd = open(__iofd_str = "/dev/port", O_RDWR);
  if (-1 == __iofd) __iofd_errno = errno;
}
static inline void io_port_seek(uint64_t port) {
  if ((int64_t)port != __iofd_cur_port && lseek(__iofd, port, SEEK_SET) != -1)
    __iofd_cur_port = (int)port;
}
static void __aiwn_out(uint64_t wut, uint64_t port, uint64_t sz) {
  PV(io_port_warn_closed());
  io_port_seek(port);
  ssize_t ignored = write(__iofd, &wut, sz);
  (void)ignored;
}
static uint64_t __aiwn_in(uint64_t port, uint64_t sz) {
  P(io_port_warn_closed(), -1ul);
  uint64_t res = 0;
  io_port_seek(port);
  ssize_t ignored = read(__iofd, &res, sz);
  (void)ignored;
  return res;
}
#    else
static inline void aiwn_open_io_ports(void) {
  __iofd = open(__iofd_str = "/dev/io", O_RDWR);
  if (-1 == __iofd) __iofd_errno = errno;
}
static void __aiwn_out(uint64_t wut, uint64_t port, uint64_t sz) {
  PV(io_port_warn_closed());
  ioctl(__iofd, IODEV_PIO,
        &(struct iodev_pio_req){
            .access = IODEV_PIO_WRITE,
            .port = port,
            .width = sz,
            .val = wut,
        });
}
static uint64_t __aiwn_in(uint64_t port, uint64_t sz) {
  P(io_port_warn_closed(), -1ul);
  // IODEV_PIO_READ: reads from req.port into req.val --man 4 io
  struct iodev_pio_req req = {
      .access = IODEV_PIO_READ,
      .port = port,
      .width = sz,
  };
  ioctl(__iofd, IODEV_PIO, &req);
  return req.val;
}
#    endif
#  else
static inline void aiwn_open_io_ports(void) {}
static void __aiwn_out(uint64_t ul1, uint64_t ul2, uint64_t ul3) {
  (void)ul1; (void)ul2; (void)ul3;
  PV(__iofd_warned);
  fprintf(stderr, "In/Out not supported on this OS\n");
  __iofd_warned = 1;
}
static uint64_t __aiwn_in(uint64_t ul1, uint64_t ul2) {
  (void)ul1; (void)ul2;
  P(__iofd_warned, -1ull);
  fprintf(stderr, "In/Out not supported on this OS\n");
  __iofd_warned = 1;
  return -1ull;
}
#  endif
#  if !AIWN_OS_BSD_WX
#    define IO_PORT_OP(n, bytes)                                               \
      static void STK_OutU##n(uint64_t *stk) { __aiwn_out(stk[1], stk[0], bytes); } \
      static uint64_t STK_InU##n(uint64_t *stk) { return __aiwn_in(stk[0], bytes); }
IO_PORT_OP(8, 1)
IO_PORT_OP(16, 2)
IO_PORT_OP(32, 4)
#    undef IO_PORT_OP
#  endif
#  ifdef _WIN32
#    define RepIn(n)  static void STK_RepInU##n(uint64_t *stk) { (void)STK_InU32(stk); }
#    define RepOut(n) static void STK_RepOutU##n(uint64_t *stk) { (void)STK_InU32(stk); }
#  elif !AIWN_OS_BSD_WX
#    define RepIn(n)                                                           \
      static void STK_RepInU##n(uint64_t *stk) {                               \
        uint64_t port = stk[2], cnt = stk[1];                                  \
        uint##n##_t *buf = (uint##n##_t *)(uintptr_t)stk[0];                   \
        DO(cnt, buf[i] = __aiwn_in(port, n / 8) & ((1ull << n) - 1));          \
      }
#    define RepOut(n)                                                          \
      static void STK_RepOutU##n(uint64_t *stk) {                              \
        uint64_t port = stk[2], cnt = stk[1];                                  \
        uint##n##_t *buf = (uint##n##_t *)(uintptr_t)stk[0];                   \
        DO(cnt, __aiwn_out(buf[i] & ((1ull << n) - 1), port, n / 8));          \
      }
#  else
#    define RepOut(x)
#    define RepIn(x)
#  endif
RepIn(8); RepIn(16); RepIn(32);
RepOut(8); RepOut(16); RepOut(32);
#  undef RepIn
#  undef RepOut
#else
static inline void aiwn_open_io_ports(void) {}
#endif

/* Fill `dst` with `len` cryptographically strong random bytes:
 *   - Windows: BCryptGenRandom(BCRYPT_USE_SYSTEM_PREFERRED_RNG)
 *   - macOS / BSDs: userspace ChaCha20 arc4random_buf (0 syscalls, 0 fds)
 *   - Linux: SYS_getrandom (handles EINTR, 0 fds; falls back to /dev/urandom)
 *   - Other POSIX / WASM: /dev/urandom with EINTR/short-read loop */
static int aiwn_csprng_fill_os(char *dst, int64_t len) {
#ifdef _WIN32
  int64_t done = 0;
  while (done < len) {
    ULONG chunk = (ULONG)AIWN_MIN(len - done, (int64_t)0x40000000LL);
    P(!BCRYPT_SUCCESS(BCryptGenRandom(NULL, (PUCHAR)(dst + done), chunk,
                                      BCRYPT_USE_SYSTEM_PREFERRED_RNG)),
      0);
    done += (int64_t)chunk;
  }
  return 1;
#elif (defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) ||   \
       defined(__NetBSD__)) &&                                                 \
    !defined(__EMSCRIPTEN__)
  arc4random_buf(dst, (size_t)len);
  return 1;
#else
  int64_t done = 0;
#  if defined(__s390x__) && defined(__linux__)
  extern int aiwn_s390x_trng_fill(void *dst, int64_t len);
  if (aiwn_s390x_trng_fill(dst, len)) return 1;
#  endif
#  if defined(__linux__) && !defined(__EMSCRIPTEN__) && defined(SYS_getrandom)
  static int getrandom_ok = 1;
  if (__atomic_load_n(&getrandom_ok, __ATOMIC_RELAXED)) {
    while (done < len) {
      ssize_t r = syscall(SYS_getrandom, dst + done, (size_t)(len - done), 0);
      if (r > 0) {
        done += (int64_t)r;
        continue;
      }
      if (r < 0 && errno == EINTR)
        continue;
      if (r < 0 && errno == ENOSYS) {
        __atomic_store_n(&getrandom_ok, 0, __ATOMIC_RELAXED);
        break;
      }
      return 0;
    }
    P(done == len, 1);
  }
#  endif
  static _Thread_local int urandom_fd = -1;
  if (urandom_fd < 0)
    urandom_fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  P(urandom_fd < 0, 0);
  while (done < len) {
    ssize_t r = read(urandom_fd, dst + done, (size_t)(len - done));
    if (r > 0) {
      done += (int64_t)r;
      continue;
    }
    if (r < 0 && errno == EINTR)
      continue;
    return 0;
  }
  return 1;
#endif
}

static int64_t STK_CSPRNG(int64_t *stk) {
  int64_t sz = stk[1];
  char *buf = (char *)stk[0];
  /* 4 KiB thread-local entropy pool amortizes OS calls across TLS/QUIC/WS/fuzz
   * requests (128 x 32B draws per refill). */
  enum { CSPRNG_POOL_SZ = 4096 };
  static _Thread_local char pool[CSPRNG_POOL_SZ];
  static _Thread_local int64_t avail = 0;
  P(!buf || sz < 0, 0);
  P(!sz, 1);
  if (sz <= CSPRNG_POOL_SZ) {
    if (avail < sz) {
      if (!aiwn_csprng_fill_os(pool, CSPRNG_POOL_SZ)) {
        avail = 0;
        return 0;
      }
      avail = CSPRNG_POOL_SZ;
    }
    int64_t off = CSPRNG_POOL_SZ - avail;
    memcpy(buf, pool + off, (size_t)sz);
    memset(pool + off, 0, (size_t)sz); /* forward secrecy: wipe consumed bytes */
    avail -= sz;
    return 1;
  }
  return aiwn_csprng_fill_os(buf, sz);
}

/* ============================================================================
 * 6. STK_* FFI wrappers
 * ============================================================================ */
int64_t UnixNow(void) { return (int64_t)time(NULL); }
static double Arg(double x, double y) { return atan2(y, x); }

static char *AiwniosGetClipboard(void) {
#if AIWN_ARCH_WASM
  int64_t len = AiwnWasmGetClipboard(NULL, 0);
  if (len >= 0) {
    char *ret = A_MALLOC(len + 1, NULL);
    P(!ret, A_STRDUP("", NULL));
    AiwnWasmGetClipboard(ret, len + 1);
    return ret;
  }
#endif
  P(!SDL_HasClipboardText(), A_STRDUP("", NULL));
  char *has = SDL_GetClipboardText();
  P(!has, A_STRDUP("", NULL));
  char *ret = A_STRDUP(has, NULL);
  SDL_free(has);
  return ret;
}
static void AiwniosSetClipboard(char *c) {
  PV(!c);
  SDL_SetClipboardText(c);
#if AIWN_ARCH_WASM
  AiwnWasmSetClipboard(c);
#endif
}

static void TaskContextSetRIP(int64_t *ctx, void *p) {
#if defined(_M_ARM64) || defined(__aarch64__)
  ctx[12] = (int64_t)p;
#else
  ctx[0] = (int64_t)p;
#endif
}

_Static_assert(sizeof(double) == sizeof(uint64_t), "wut");

#define STK_R0(n, f)               static int64_t STK_##n(int64_t *s) { (void)s; return (int64_t)(uintptr_t)(f()); }
#define STK_R1(n, f, a)            static int64_t STK_##n(int64_t *s) { return (int64_t)(uintptr_t)(f((a)(uintptr_t)s[0])); }
#define STK_R2(n, f, a,b)          static int64_t STK_##n(int64_t *s) { return (int64_t)(uintptr_t)(f((a)(uintptr_t)s[0], (b)(uintptr_t)s[1])); }
#define STK_R3(n, f, a,b,c)        static int64_t STK_##n(int64_t *s) { return (int64_t)(uintptr_t)(f((a)(uintptr_t)s[0], (b)(uintptr_t)s[1], (c)(uintptr_t)s[2])); }
#define STK_R4(n, f, a,b,c,d)      static int64_t STK_##n(int64_t *s) { return (int64_t)(uintptr_t)(f((a)(uintptr_t)s[0], (b)(uintptr_t)s[1], (c)(uintptr_t)s[2], (d)(uintptr_t)s[3])); }
#define STK_R5(n, f, a,b,c,d,e)    static int64_t STK_##n(int64_t *s) { return (int64_t)(uintptr_t)(f((a)(uintptr_t)s[0], (b)(uintptr_t)s[1], (c)(uintptr_t)s[2], (d)(uintptr_t)s[3], (e)(uintptr_t)s[4])); }
#define STK_R6(n, f, a,b,c,d,e,g)  static int64_t STK_##n(int64_t *s) { return (int64_t)(uintptr_t)(f((a)(uintptr_t)s[0], (b)(uintptr_t)s[1], (c)(uintptr_t)s[2], (d)(uintptr_t)s[3], (e)(uintptr_t)s[4], (g)(uintptr_t)s[5])); }
#define STK_V0(n, f)               static int64_t STK_##n(int64_t *s) { (void)s; f(); return 0; }
#define STK_V1(n, f, a)            static int64_t STK_##n(int64_t *s) { f((a)(uintptr_t)s[0]); return 0; }
#define STK_V2(n, f, a,b)          static int64_t STK_##n(int64_t *s) { f((a)(uintptr_t)s[0], (b)(uintptr_t)s[1]); return 0; }
#define STK_V3(n, f, a,b,c)        static int64_t STK_##n(int64_t *s) { f((a)(uintptr_t)s[0], (b)(uintptr_t)s[1], (c)(uintptr_t)s[2]); return 0; }
#define STK_V5(n, f, a,b,c,d,e)    static int64_t STK_##n(int64_t *s) { f((a)(uintptr_t)s[0], (b)(uintptr_t)s[1], (c)(uintptr_t)s[2], (d)(uintptr_t)s[3], (e)(uintptr_t)s[4]); return 0; }
#define STK_V6(n, f, a,b,c,d,e,g)  static int64_t STK_##n(int64_t *s) { f((a)(uintptr_t)s[0], (b)(uintptr_t)s[1], (c)(uintptr_t)s[2], (d)(uintptr_t)s[3], (e)(uintptr_t)s[4], (g)(uintptr_t)s[5]); return 0; }
#define STK_V7(n, f, a,b,c,d,e,g,h) static int64_t STK_##n(int64_t *s) { f((a)(uintptr_t)s[0], (b)(uintptr_t)s[1], (c)(uintptr_t)s[2], (d)(uintptr_t)s[3], (e)(uintptr_t)s[4], (g)(uintptr_t)s[5], (h)(uintptr_t)s[6]); return 0; }

static void STK_TaskContextSetRIP(int64_t *stk) { TaskContextSetRIP((int64_t *)(stk[0]), (void *)stk[1]); }
static int64_t STK_AIWNIOS_makecontext(int64_t *stk) { return AIWNIOS_makecontext((void *)stk[0], (void *)stk[1], (void *)stk[2]); }
static void STK___HC_SetAOTRelocBeforeRIP(int64_t *stk) { __HC_SetAOTRelocBeforeRIP((void *)stk[0], (int64_t)stk[1]); }
static void STK___HC_CodeMiscIsUsed(int64_t *stk) { __HC_CodeMiscIsUsed((CCodeMisc *)stk[0]); }
static int64_t STK_AiwniosSetClipboard(int64_t *stk) { AiwniosSetClipboard((char *)stk[0]); return 0; }
static int64_t STK_AiwniosGetClipboard(int64_t *stk) { (void)stk; return (int64_t)AiwniosGetClipboard(); }
static int64_t STK_CmpCtrlDel(int64_t *stk) { CmpCtrlDel((CCmpCtrl *)stk[0]); return 0; }
static int64_t STK_Btc(int64_t *stk) { return Btc((void *)stk[0], stk[1]); }
static int64_t STK_Btr(int64_t *stk) { return Btr((void *)stk[0], stk[1]); }
static int64_t STK_LBtr(int64_t *stk) { return LBtr((void *)stk[0], stk[1]); }
static int64_t STK_LBts(int64_t *stk) { return LBts((void *)stk[0], stk[1]); }
static int64_t STK_Bt(int64_t *stk) { return Bt((void *)stk[0], stk[1]); }
static int64_t STK_LBtc(int64_t *stk) { return LBtc((void *)stk[0], stk[1]); }
static int64_t STK_Bts(int64_t *stk) { return Bts((void *)stk[0], stk[1]); }
static int64_t STK_HeapCtrlInit(int64_t *stk) { return (int64_t)HeapCtrlInit((CHeapCtrl *)stk[0], (CTask *)stk[1], stk[2]); }
static void STK_HeapCtrlDel(int64_t *stk) { HeapCtrlDel((CHeapCtrl *)stk[0]); }
static int64_t STK___AIWNIOS_MAlloc(int64_t *stk) { return (int64_t)__AIWNIOS_MAlloc(stk[0], (CTask *)stk[1]); }
static int64_t STK___AIWNIOS_CAlloc(int64_t *stk) { return (int64_t)__AIWNIOS_CAlloc(stk[0], (CTask *)stk[1]); }
static void STK___HC_ICSetLock(int64_t *stk) { __HC_ICSetLock((CIRNode *)(uintptr_t)stk[0]); }
static int64_t STK___HC_DirectHandoff(int64_t *stk) { return __HC_DirectHandoff((HcHandoffMeta *)stk[0]); }
static void STK___AIWNIOS_Free(int64_t *stk) { __AIWNIOS_Free((void *)stk[0]); }

static int64_t STK_MemCpy(int64_t *stk) {
  return stk[2] <= 0 ? stk[0]
                     : (int64_t)(uintptr_t)memmove((void *)(uintptr_t)stk[0],
                                                   (const void *)(uintptr_t)stk[1],
                                                   (size_t)stk[2]);
}
static int64_t STK_MemSet(int64_t *stk) {
  return stk[2] <= 0 ? stk[0]
                     : (int64_t)(uintptr_t)memset((void *)(uintptr_t)stk[0],
                                                  (int)stk[1], (size_t)stk[2]);
}
static int64_t STK_StrCpy(int64_t *stk) {
  return (int64_t)memmove((char *)stk[0], (char *)stk[1],
                          strlen((char *)stk[1]) + 1);
}
extern const uint8_t *HwStrStr(const uint8_t *, const uint8_t *);
static int64_t STK_StrMatch(int64_t *stk) {
  return (int64_t)(uintptr_t)HwStrStr((const uint8_t *)stk[1],
                                      (const uint8_t *)stk[0]);
}
static int64_t STK_StrIMatch(int64_t *stk) {
#ifndef _WIN64
  return (int64_t)(uintptr_t)strcasestr((char *)stk[1], (char *)stk[0]);
#else
  // SDL forces UTF8, so roll our own.
  char *haystack = (char *)stk[1], *needle = (char *)stk[0];
  int64_t len = strlen(needle), len2 = strlen(haystack);
  for (int64_t i = 0; i + len <= len2; i++)
    if (!__builtin_strncasecmp(needle, haystack + i, len))
      return (int64_t)(uintptr_t)(haystack + i);
  return 0;
#endif
}

STK_R1(MSize, MSize, void *)
STK_V1(__SleepHP, MPSleepHP, int64_t)
STK_R0(__GetTicksHP, __GetTicksHP)
STK_R2(__AIWNIOS_StrDup, __AIWNIOS_StrDup, char *, void *)
STK_R3(MemSetU16, MemSetU16, void *, int16_t, int64_t)
STK_R3(MemSetU32, MemSetU32, void *, int32_t, int64_t)
STK_R3(MemSetU64, MemSetU64, void *, int64_t, int64_t)
#define STK_MemSetI64 STK_MemSetU64
STK_R1(StrLen, strlen, char *)
STK_R2(StrCmp, strcmp, char *, char *)
STK_R3(StrNCmp, __builtin_strncmp, char *, char *, size_t)
STK_R2(StrICmp, __builtin_strcasecmp, char *, char *)
STK_R3(StrNICmp, __builtin_strncasecmp, char *, char *, size_t)
STK_R3(memcmp, memcmp, void *, void *, size_t)
STK_R1(Bsf, Bsf, int64_t)
STK_R1(Bsr, Bsr, int64_t)
STK_V2(DebuggerClientStart, DebuggerClientStart, void *, void **)
STK_V2(DebuggerClientEnd, DebuggerClientEnd, void *, int64_t)
STK_V1(SetHolyFs, SetHolyFs, void *)
STK_R0(GetHolyFs, GetHolyFs)
STK_V1(SetHolyGs, SetHolyGs, void *)
STK_R0(GetHolyGs, GetHolyGs)
STK_V1(MPSleepHP, MPSleepHP, int64_t)
STK_V1(MPAwake, MPAwake, int64_t)
STK_R0(__GetTicks, __GetTicks)
STK_V1(ImportSymbolsToHolyC, ImportSymbolsToHolyC, void *)
STK_V2(ImportSymbolsToHolyCDirect, ImportSymbolsToHolyCDirect, void *, void *)
STK_V1(__HC_CmpCtrl_SetAOT, __HC_CmpCtrl_SetAOT, CCmpCtrl *)
STK_V1(__HC_CmpCtrl_ClearAOT, __HC_CmpCtrl_ClearAOT, CCmpCtrl *)

static void STK_PutS(int64_t *stk) {
  fprintf(stdout, "%s", (char *)stk[0]);
  fflush(stdout);
}
#define STK_PutS2 STK_PutS
static void STK_SpawnCore(int64_t *stk) {
  SpawnCore((void *)stk[0], (void *)stk[1], stk[2]);
}
static int64_t STK_mp_cnt(int64_t *stk) { (void)stk; return mp_cnt(); }
static void STK___Sleep(int64_t *stk) {
#if AIWN_ARCH_WASM
  (void)stk;
  AiwnWasmAwake();
#else
  MPSleepHP(stk[0] * 1e3);
#endif
}
static int64_t STK_IsValidPtr(int64_t *stk) {
#if AIWN_ARCH_WASM
  (void)stk;
  return 1; // Whoops
#else
  return IsValidPtr((char *)stk[0]);
#endif
}

/* Bootstrap can rely on the runtime's fixed host string-import ABI, but
 * not on arbitrary HolyC functions with the same spelling. Match the actual
 * registered implementation, rejecting shadowing or missing bindings. */
static int bootstrap_read_only_import(const char *name) {
  P(!name || !Fs || !Fs->hash_table, 0);
  static const struct { const char *name; void *fn; } map[] = {
      {"StrLen", (void *)STK_StrLen}, {"StrMatch", (void *)STK_StrMatch},
      {"StrIMatch", (void *)STK_StrIMatch}, {"StrCmp", (void *)STK_StrCmp},
      {"StrNCmp", (void *)STK_StrNCmp}, {"StrICmp", (void *)STK_StrICmp},
      {"StrNICmp", (void *)STK_StrNICmp},
      {"CL_Sin", (void *)CL_Sin}, {"CL_Cos", (void *)CL_Cos},
      {"CL_Tan", (void *)CL_Tan}, {"CL_Atan", (void *)CL_Atan},
      {"CL_Pow", (void *)CL_Pow},
      {"__GetTicksHP", (void *)STK___GetTicksHP},
  };
  DO(ARRAY_LEN(map), {
    if (strcmp(name, map[i].name))
      continue;
    CHash *sym = HashFind((char *)name, Fs->hash_table,
                          HTT_FUN | HTT_GLBL_VAR | HTT_EXPORT_SYS_SYM, 1);
    void *expected = map[i].fn;
    P(!sym, 0);
    P(sym->type & HTT_EXPORT_SYS_SYM, ((CHashExport *)sym)->oval == expected);
    if (sym->type & HTT_FUN) {
      CHashFun *fun = (CHashFun *)sym;
      return (fun->base.flags & CLSF_CIMPORT) && fun->orig_fun_ptr == expected;
    }
    return 0;
  });
  return 0;
}

#if AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
/* HolyC-visible wrapper for a JSPI task switch (see c/wasm_state.c). */
static int64_t STK_AiwnWasmYield(int64_t *stk) { AiwnWasmYield(stk[0], stk[1]); return 0; }
/* The bundle's runtime dispatch compares an indirect callee against this
   table index to route the task switch to its Suspending import. */
EMSCRIPTEN_KEEPALIVE int64_t AiwnWasmYieldWrapperIndex(void) {
  return (int64_t)(uintptr_t)STK_AiwnWasmYield;
}
static int64_t STK_AiwnWasmMakeContext(int64_t *stk) {
  return (int64_t)(uintptr_t)AiwnWasmMakeContext(
      (int64_t *)(uintptr_t)stk[0], (void *)(uintptr_t)stk[1],
      (void *)(uintptr_t)stk[2]);
}
static int64_t STK_AiwnWasmTaskContextSetRIP(int64_t *stk) {
  AiwnWasmTaskContextSetRIP((int64_t *)(uintptr_t)stk[0],
                            (void *)(uintptr_t)stk[1]);
  return 0;
}
static int64_t STK_AiwnWasmPause(int64_t *stk) { (void)stk; AiwnWasmPause(); return 0; }
/* JS self-profiling (Chromium).  The STK_* array ABI carries (buf, cap[,
 * min_hits]); the wrappers suspend the calling JSPI stack until JS settles.
 * The EM_ASYNC_JS functions only exist in the Emscripten build, so the native
 * HCRT-builder build must not compile these wrappers. */
#  if AIWN_ARCH_WASM
static int64_t STK_AiwnWasmProfStart(int64_t *stk) { return AiwnWasmProfStart(stk[0], stk[1]); }
static int64_t STK_AiwnWasmProfStop(int64_t *stk) { return AiwnWasmProfStop(stk[0], stk[1], stk[2]); }
#  endif
/* Loop-backedge Ctrl+Alt+C delivery. */
static int64_t STK_AiwnWasmBreakCheck(int64_t *stk) { (void)stk; return AiwnWasmBreakCheck(); }
/* CallerRep(): host stack of generated wasm frames. */
static int64_t STK_AiwnWasmCallStack(int64_t *stk) { return AiwnWasmCallStack(stk[0], stk[1]); }
static int64_t STK_AiwnWasmSymVal(int64_t *stk) { return AiwnWasmSymVal((const char *)(uintptr_t)stk[0]); }
static int64_t STK_AiwnWasmUfIndex(int64_t *stk) { return (int64_t)(uintptr_t)AiwnWasmUfIndex(stk[0]); }
static int64_t STK_AiwnWasmLastModuleBytes(int64_t *stk) { (void)stk; return (int64_t)(uintptr_t)AiwnWasmLastModuleBytes(); }
static int64_t STK_AiwnWasmBundleBytes(int64_t *stk) {
  size_t len = 0;
  uint8_t *bytes = AiwnWasmBundleBytes(&len);
  if (stk)
    stk[0] = (int64_t)len;
  return (int64_t)(uintptr_t)bytes;
}
static int64_t STK_AiwnWasmDataAlloc(int64_t *stk) { return (int64_t)(uintptr_t)AiwnWasmDataAlloc((size_t)stk[0]); }
static int64_t STK_AiwnWasmDataBase(int64_t *stk) { (void)stk; return (int64_t)(uintptr_t)AiwnWasmDataBase(); }
static int64_t STK_AiwnWasmDataUsed(int64_t *stk) { (void)stk; return (int64_t)AiwnWasmDataUsed(); }
static int64_t STK_AiwnWasmDataMark(int64_t *stk) { (void)stk; AiwnWasmDataMark(); return 0; }
static int64_t STK_AiwnWasmDataStart(int64_t *stk) { (void)stk; return (int64_t)AiwnWasmDataStart(); }
static int64_t STK_CL_AotBundleBegin(int64_t *stk) { (void)stk; CL_AotBundleBegin(); return 0; }
static int64_t STK_CL_AotBundleBase(int64_t *stk) { (void)stk; return (int64_t)CL_AotBundleBase(); }
static int64_t STK_CL_AotBundleFinish(int64_t *stk) {
  size_t len = 0;
  int nfuncs = 0;
  uint8_t *bytes = CL_AotBundleFinish(&len, &nfuncs);
  *(int64_t *)(uintptr_t)stk[0] = (int64_t)len;
  *(int64_t *)(uintptr_t)stk[1] = (int64_t)nfuncs;
  return (int64_t)(uintptr_t)bytes;
}
static int64_t STK_CL_AotFuncCount(int64_t *stk) { (void)stk; return (int64_t)CL_AotFuncCount(); }
static int64_t STK_CL_AotFuncName(int64_t *stk) { return (int64_t)(uintptr_t)CL_AotFuncName((int)stk[0]); }
static int64_t STK_CL_AotFuncIndex(int64_t *stk) { return (int64_t)CL_AotFuncIndex((int)stk[0]); }
static int64_t STK_CL_AotSlotReset(int64_t *stk) { (void)stk; CL_AotSlotReset(); return 0; }
static int64_t STK_CL_AotSlotCount(int64_t *stk) { (void)stk; return (int64_t)CL_AotSlotCount(); }
static int64_t STK_CL_AotSlotName(int64_t *stk) { return (int64_t)(uintptr_t)CL_AotSlotName((int)stk[0]); }
static int64_t STK_CL_AotSlotAddress(int64_t *stk) { return (int64_t)(uintptr_t)CL_AotSlotAddress((int)stk[0]); }
#endif
#if !AIWN_ARCH_WASM && !defined(AIWN_WASM_HCRT)
static int64_t STK_CL_AotNativeBatchBegin(int64_t *stk) { (void)stk; CL_AotNativeBatchBegin(); return 0; }
static int64_t STK_CL_AotNativeBatchActive(int64_t *stk) { (void)stk; return CL_AotNativeBatchActive(); }
static int64_t STK_CL_AotNativeBatchStage(int64_t *stk) {
  return CL_AotNativeBatchStage((CCmpCtrl *)(uintptr_t)stk[0], stk[1], stk[2]);
}
static int64_t STK_CL_AotNativeBatchCompileAll(int64_t *stk) { (void)stk; CL_AotNativeBatchCompileAll(); return 0; }
static int64_t STK_CL_AotNativeBatchPublish(int64_t *stk) {
  return (int64_t)(uintptr_t)CL_AotNativeBatchPublish(
      (CCmpCtrl *)(uintptr_t)stk[0], stk[1], stk[2],
      (int64_t *)(uintptr_t)stk[3], (char **)(uintptr_t)stk[4],
      (CHeapCtrl *)(uintptr_t)stk[5]);
}
static int64_t STK_CL_AotNativeBatchPad(int64_t *stk) {
  return CL_AotNativeBatchPad(stk[0], stk[1]);
}
static int64_t STK_CL_AotNativeBatchDiscard(int64_t *stk) { (void)stk; CL_AotNativeBatchDiscard(); return 0; }
#endif

STK_V3(_HC_AsmRelocRegister, __HC_AsmRelocRegister, char *, CAsmReloc *, int64_t)
STK_R0(CL_AotAsmRelocCount, CL_AotAsmRelocCount)
STK_V5(CL_AotAsmRelocAt, CL_AotAsmRelocAt, int64_t, void **, char **, int64_t *, int64_t *)
STK_V1(SetCaptureMouse, SetCaptureMouse, int64_t)
STK_R3(__HC_CodeMiscStrNew, __HC_CodeMiscStrNew, CCmpCtrl *, char *, int64_t)
STK_R2(__HC_CodeMiscLabelNew, __HC_CodeMiscLabelNew, CCmpCtrl *, void **)
STK_R0(__HC_CmpCtrlNew, __HC_CmpCtrlNew)
STK_R1(CL_BackendOwnsOptimizations, CL_BackendOwnsOptimizations, int64_t)
STK_R1(__HC_CodeCtrlPush, __HC_CodeCtrlPush, CCmpCtrl *)
STK_R1(__HC_CodeCtrlPop, __HC_CodeCtrlPop, CCmpCtrl *)
STK_R4(__HC_Compile, __HC_Compile, CCmpCtrl *, int64_t *, char **, CHeapCtrl *)
STK_V2(__HC_ICSetLine, __HC_ICSetLine, CIRNode *, int64_t)
STK_R1(Misc_Caller, Misc_Caller, int64_t)
STK_V1(VFsSetPwd, VFsSetPwd, char *)
STK_R1(VFsFileExists, VFsFileExists, char *)
STK_R1(VFsIsDir, VFsIsDir, char *)
STK_R2(VFsFileRead, VFsFileRead, char *, int64_t *)
STK_R3(VFsFileWrite, VFsFileWrite, char *, char *, int64_t)
STK_R1(VFsDel, VFsDel, char *)
STK_R1(VFsDirMk, VFsDirMk, char *)
STK_R2(VFsFOpen, VFsFOpen, char *, int64_t)
STK_V1(VFsFClose, VFsFClose, int64_t)
STK_R2(VFsFSeek, VFsFSeek, int64_t, int64_t)
STK_V1(VFsSetDrv, VFsSetDrv, int64_t)
STK_R1(VFsDriveMounted, VFsDriveMounted, char)
STK_R1(VFsUnixTime, VFsUnixTime, char *)
STK_R2(VFsTrunc, VFsTrunc, char *, int64_t)
STK_R1(VFsFSize, VFsFSize, char *)
#if AIWN_ARCH_E2K || AIWN_USE_IO_URING || defined(_WIN64)
STK_R2(VFsFileInfo, VFsFileInfo, char *, int64_t *)
STK_R1(VFsDirInfo, VFsDirInfo, int64_t **)
STK_R3(VFsFReadSized, VFsFileReadSized, char *, int64_t *, int64_t)
#endif
STK_R0(UnixNow, UnixNow)
STK_V2(GrPaletteColorSet, GrPaletteColorSet, int64_t, uint64_t)
STK_V1(SetKBCallback, SetKBCallback, void *)
STK_V1(SndFreq, SndFreq, int64_t)
extern uint64_t NNPAQuery(void);
extern int64_t NNPAMatMulF32(float *, const float *, const float *, int64_t, int64_t, int64_t);
extern int64_t NNPAMatMulF64(double *, const double *, const double *, int64_t, int64_t, int64_t);
extern int64_t NNPAMatMulI8(float *, const int8_t *, const int8_t *, int64_t, int64_t, int64_t);
extern int64_t NNPAAddF32(float *, const float *, const float *, int64_t);
extern int64_t NNPAReluF32(float *, const float *, int64_t);
extern int64_t NNPAGeluF32(float *, const float *, int64_t);
extern int64_t NNPASoftmaxF32(float *, const float *, int64_t, int64_t);
extern int64_t NNPAReduceMaxF32(float *, const float *, int64_t, int64_t);
extern int64_t NNPAArgMaxF32(uint32_t *, const float *, int64_t, int64_t);
extern int64_t NNPAInvSqrtF32(float *, const float *, int64_t);
#if AIWN_ARCH_WASM
STK_R0(NNPAQuery, NNPAQuery)
STK_R6(NNPAMatMulF32, NNPAMatMulF32, float *, const float *, const float *, int64_t, int64_t, int64_t)
STK_R6(NNPAMatMulF64, NNPAMatMulF64, double *, const double *, const double *, int64_t, int64_t, int64_t)
STK_R6(NNPAMatMulI8, NNPAMatMulI8, float *, const int8_t *, const int8_t *, int64_t, int64_t, int64_t)
STK_R4(NNPAAddF32, NNPAAddF32, float *, const float *, const float *, int64_t)
STK_R3(NNPAReluF32, NNPAReluF32, float *, const float *, int64_t)
STK_R3(NNPAGeluF32, NNPAGeluF32, float *, const float *, int64_t)
STK_R4(NNPASoftmaxF32, NNPASoftmaxF32, float *, const float *, int64_t, int64_t)
STK_R4(NNPAReduceMaxF32, NNPAReduceMaxF32, float *, const float *, int64_t, int64_t)
STK_R4(NNPAArgMaxF32, NNPAArgMaxF32, uint32_t *, const float *, int64_t, int64_t)
STK_R3(NNPAInvSqrtF32, NNPAInvSqrtF32, float *, const float *, int64_t)
#endif
extern int64_t GrDepthHLineSpan(uint8_t *, int32_t *, int64_t, int64_t, int64_t, uint64_t);
extern int64_t GrDepthVLineSpan(uint8_t *, int32_t *, int64_t, int64_t, int64_t, uint64_t);
extern int64_t GrFillTri0Fast(uint8_t *, int32_t *, uint64_t, const int32_t *, const int32_t *, const int32_t *);
extern int64_t Gr3MeshFast(uint8_t *, int32_t *, uint64_t, const int32_t *, const int32_t *, const int32_t *);
extern void GrUpdateTextLayerFast(uint8_t *, int64_t, const uint32_t *, const uint64_t *, const uint64_t *, uint64_t);
extern void GrBatchBegin(void);
extern int64_t GrBatchFlush(void);
extern void GrBatchEnd(void);
extern int64_t GrBatchActive(void);
extern int64_t GrBatchSubmitDesc(const void *);
extern void AiwnMat4x4BatchI32(const int64_t *, int64_t, int64_t, int64_t, int64_t, const int32_t *, int32_t *);
extern uint8_t *AiwnStrFirstOcc(const uint8_t *, const uint8_t *);
extern uint8_t *AiwnStrUtil(uint8_t *, int64_t);
extern void *RseqArea(void);
extern int64_t RseqCpuId(void);
extern int64_t RseqNodeId(void);
extern int64_t RseqMmCid(void);
#if AIWN_ARCH_WASM
STK_R6(GrDepthHLineSpan, GrDepthHLineSpan, uint8_t *, int32_t *, int64_t, int64_t, int64_t, uint64_t)
STK_R6(GrDepthVLineSpan, GrDepthVLineSpan, uint8_t *, int32_t *, int64_t, int64_t, int64_t, uint64_t)
STK_R6(GrFillTri0Fast, GrFillTri0Fast, uint8_t *, int32_t *, uint64_t, const int32_t *, const int32_t *, const int32_t *)
STK_R6(Gr3MeshFast, Gr3MeshFast, uint8_t *, int32_t *, uint64_t, const int32_t *, const int32_t *, const int32_t *)
STK_V6(GrUpdateTextLayerFast, GrUpdateTextLayerFast, uint8_t *, int64_t, const uint32_t *, const uint64_t *, const uint64_t *, uint64_t)
STK_V0(GrBatchBegin, GrBatchBegin)
STK_R0(GrBatchFlush, GrBatchFlush)
STK_V0(GrBatchEnd, GrBatchEnd)
STK_R0(GrBatchActive, GrBatchActive)
STK_R1(GrBatchSubmitDesc, GrBatchSubmitDesc, const void *)
STK_V7(Mat4x4BatchI32, AiwnMat4x4BatchI32, const int64_t *, int64_t, int64_t, int64_t, int64_t, const int32_t *, int32_t *)
#endif
STK_R2(AiwnStrFirstOcc, AiwnStrFirstOcc, const uint8_t *, const uint8_t *)
STK_R2(AiwnStrUtil, AiwnStrUtil, uint8_t *, int64_t)
STK_R0(RseqArea, RseqArea)
STK_R0(RseqCpuId, RseqCpuId)
STK_R0(RseqNodeId, RseqNodeId)
STK_R0(RseqMmCid, RseqMmCid)
STK_V1(SetMSCallback, SetMSCallback, void *)
STK_V1(InteruptCore, InteruptCore, int64_t)
STK_V3(__HC_CodeMiscInterateThroughRefs, __HC_CodeMiscInterateThroughRefs, CCodeMisc *, void (*)(void *, void *), void *)
STK_R4(__HC_CodeMiscJmpTableNew, __HC_CodeMiscJmpTableNew, CCmpCtrl *, CCodeMisc *, void **, int64_t)
STK_R2(BoundsCheck, BoundsCheck, void *, int64_t *)
STK_R1(CLGetOptLevel, CL_GetOptLevel, int)
STK_R1(CLTierGetStats, CL_TierGetStats, int64_t)
STK_R0(NetLastError, NetLastError)
STK_R2(NetPollForHangup, NetPollForHangup, int64_t, int64_t *)
STK_R5(NetPoll, NetPoll, int64_t *, int64_t *, int64_t *, int64_t, int64_t)
STK_R0(NetMuxNew, NetMuxNew)
STK_R4(NetMuxAdd, NetMuxAdd, struct CNetMux *, int64_t, int64_t, int64_t)
STK_R4(NetMuxMod, NetMuxMod, struct CNetMux *, int64_t, int64_t, int64_t)
STK_R2(NetMuxDel, NetMuxDel, struct CNetMux *, int64_t)
STK_R6(NetMuxWait, NetMuxWait, struct CNetMux *, int64_t *, int64_t *, int64_t *, int64_t, int64_t)
STK_V1(NetMuxFree, NetMuxFree, struct CNetMux *)
STK_R1(NetIP4ByHost, NetIP4ByHost, char *)
STK_R2(NetPollForWrite, NetPollForWrite, int64_t, int64_t *)
STK_R2(NetPollForRead, NetPollForRead, int64_t, int64_t *)
STK_R3(NetWrite, NetWrite, int64_t, char *, int64_t)
STK_R3(NetRead, NetRead, int64_t, char *, int64_t)
STK_R4(NetSendVec, NetSendVec, int64_t, char **, int64_t *, int64_t)
STK_R2(NetShutdown, NetShutdown, int64_t, int64_t)
STK_V1(NetClose, NetClose, int64_t)
STK_R2(NetAccept, NetAccept, int64_t, struct CNetAddr **)
STK_R2(NetAcceptPeer, NetAcceptPeer, int64_t, struct CInAddr **)
STK_R2(NetListen, NetListen, int64_t, int64_t)
STK_R2(NetBindIn, NetBindIn, int64_t, struct CNetAddr *)
STK_R3(NetSetOpt, NetSetOpt, int64_t, int64_t, int64_t)
STK_R2(NetGetOpt, NetGetOpt, int64_t, int64_t)
STK_R1(NetLocalAddr, NetLocalAddr, int64_t)
STK_R1(NetPeerAddr, NetPeerAddr, int64_t)
STK_R2(NetUDPBind, NetUDPBind, int64_t, struct CInAddr *)
STK_V3(DebuggerClientSetGreg, DebuggerClientSetGreg, void *, int64_t, int64_t)
STK_R1(NetSocketNew, NetSocketNew, int64_t)
STK_R1(NetUDPSocketNew, NetUDPSocketNew, int64_t)
STK_R3(NetAddrNew, NetAddrNew, char *, int64_t, int64_t)
STK_V0(AiwniosTUIEnable, AiwniosTUIEnable)
STK_R3(NetUDPAddrNew, NetUDPAddrNew, char *, int64_t, int64_t)
STK_V1(NetAddrDel, NetAddrDel, struct CNetAddr *)
STK_R2(NetConnect, NetConnect, int64_t, struct CNetAddr *)
STK_R3(NetConnectTimeout, NetConnectTimeout, int64_t, struct CNetAddr *, int64_t)
STK_V3(MPSetProfilerInt, MPSetProfilerInt, void *, int64_t, int64_t)
STK_R4(NetUDPRecvFrom, NetUDPRecvFrom, int64_t, char *, int64_t, struct CInAddr **)
STK_R4(NetUDPSendTo, NetUDPSendTo, int64_t, char *, int64_t, struct CInAddr *)
STK_V1(NetUDPAddrDel, NetUDPAddrDel, struct CInAddr *)

// the self-hosted compiler tags each AOT statement compile with its
// enclosing HolyC function name.  Cranelift builds do not link c/backend.c,
// which used to bind this lazily, so bind the same stack wrapper at startup
// in every build.  The name lives in C-only backend_user_data0.
static int64_t STK_CL_AotSetFunName(int64_t *stk) {
  CCmpCtrl *cc = (CCmpCtrl *)(uintptr_t)stk[0];
  const char *name = (const char *)(uintptr_t)stk[1];
  P(!cc, 0);
  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0 =
      (name && *name) ? (int64_t)(uintptr_t)strdup(name) : 0;
  return 0;
}

static int64_t STK_VFsBlkRead(int64_t *stk) {
  return VFsFBlkRead((void *)(uintptr_t)stk[0], stk[1] * stk[2], stk[3]);
}
static int64_t STK_VFsBlkWrite(int64_t *stk) {
  return VFsFBlkWrite((void *)(uintptr_t)stk[0], stk[1] * stk[2], stk[3]);
}
static void STK_UpdateScreen(int64_t *stk) {
  UpdateScreen((char *)(uintptr_t)stk[0], stk[1], stk[2], stk[3]);
  aiwn_wasm_awake();
}
static void STK_DrawWindowNew(int64_t *stk) {
  (void)stk;
#if !AIWN_ARCH_WASM
  DrawWindowNew();
#endif
}

#if AIWN_ARCH_E2K
// One FFI crossing per wide instruction. The byte limit comes from the
// function's text extent, never from an instruction's untrusted length.
static int64_t STK_E2kDecode(int64_t *stk) {
  P(stk[1] < 8, 0);
  return (int64_t)air_e2k_decode((const uint8_t *)(uintptr_t)stk[0],
                                 (size_t)stk[1], (uint64_t *)(uintptr_t)stk[2]);
}
extern int64_t STK_AiwnE2kSlotName(int64_t *stk);
extern int64_t STK_AiwnE2kTextInfo(int64_t *stk);
static void STK_E2kBoundsFail(int64_t *stk) {
  AiwnBoundsFail((void *)(uintptr_t)stk[0], stk[1]);
}
#endif

// HolyC FFI: CL_SetOptLevel(which, level).  which 0=bootstrap/AOT, 1=runtime
// JIT; level 0=none, 1=speed, 2=speed_and_size.  Returns the previous level.
static int64_t STK_CLSetOptLevel(int64_t *stk) {
  int64_t prev = CL_GetOptLevel((int)stk[0]);
  CL_SetOptLevel((int)stk[0], (int)stk[1]);
  return prev;
}
static int64_t STK_CLTierLookup(int64_t *stk) {
  void *code = NULL;
  int64_t size = 0;
  int64_t pgo = -1;
  int64_t tier = CL_TierLookup((const void *)(uintptr_t)stk[0], &code, &size,
                               stk[3] ? &pgo : NULL);
  if (stk[1]) *(void **)(uintptr_t)stk[1] = code;
  if (stk[2]) *(int64_t *)(uintptr_t)stk[2] = size;
  if (stk[3]) *(int64_t *)(uintptr_t)stk[3] = pgo;
  return tier;
}

static int64_t STK_VFsDir(int64_t *dummy __attribute__((unused))) {
  char **ass = VFsDir();
  P(!ass, 0);
  int64_t cnt = 0;
  while (ass[cnt])
    ++cnt;
  int64_t *ret = A_CALLOC(8 * (cnt + 1), NULL);
  DO(cnt, ret[i] = (int64_t)(uintptr_t)ass[i]);
  A_FREE(ass);
  return (int64_t)(uintptr_t)ret;
}

int64_t IsCmdLineMode(void) {
  return arg_bootstrap_bin->count != 0 || arg_cmd_line->count != 0;
}
int64_t IsCmdLineMode2(void) {
  P(arg_cmd_line2 == NULL, 0);
  return arg_cmd_line2->count != 0;
}
static int64_t STK_IsCmdLineMode(int64_t *dummy __attribute__((unused))) { return IsCmdLineMode(); }
static int64_t STK_IsCmdLineMode2(int64_t *dummy __attribute__((unused))) { return IsCmdLineMode2(); }
int64_t STK_TermSize(int64_t *stk) {
  TermSize((int64_t *)(stk[0]), (int64_t *)(stk[1]));
  return 0;
}

static int64_t CmdLineGetStr(int64_t *stk) {
  if (!aiwn_stdin_is_console()) {
    char buf[4096];
    if (!fgets(buf, (int)sizeof(buf), stdin)) {
      int64_t rc = 0;
      ExitAiwnios(&rc);
      return 0;
    }
    size_t len = strlen(buf);
    while (len > 0 && AIWN_IN(buf[len - 1], '\n', '\r'))
      buf[--len] = '\0';
    return (int64_t)(uintptr_t)A_STRDUP(buf, 0);
  }
  AIWN_AUTO_FREE char *s = ic_readline((const char *)(uintptr_t)*stk);
  if (!s) {
    /* On EOF (closed stdin pipe / Ctrl-D), exit cleanly rather than returning
     * "" (which spins the HolyC REPL at 100% CPU) or NULL (which HolyC's
     * GetStr() dereferences unconditionally via `!*st`). */
    int64_t rc = 0;
    ExitAiwnios(&rc);
    return 0;
  }
  return (int64_t)(uintptr_t)A_STRDUP(s, 0);
}

int64_t CmdLineBootFiles(int64_t *dummy __attribute__((unused))) {
#if AIWN_ARCH_WASM
  return 0;
#else
  return (int64_t)(uintptr_t)arg_boot_files->filename;
#endif
}
int64_t CmdLineBootFileCnt(int64_t *dummy __attribute__((unused))) {
#if AIWN_ARCH_WASM
  return 0;
#else
  return arg_boot_files->count;
#endif
}
static int64_t STK_WriteProtectMemCpy(int64_t *stk) {
  char *ptr = (void *)stk[0];
  int64_t r = (int64_t)WriteProtectMemCpy(ptr, (char *)stk[1], stk[2]);
  aiwn_icache_invalidate(ptr, stk[2]);
  return r;
}
int64_t IsFastFail(void) { return is_fast_fail; }
int64_t STK_IsFastFail(int64_t *dummy __attribute__((unused))) { return IsFastFail(); }

/* ============================================================================
 * 7. Boot symbol table & bootstrap compilation
 * ============================================================================ */
typedef struct {
  const char *name;
  void *fn;
  uint8_t arity;
  uint8_t naked;
  uint8_t ret_void;
} BootSym;
#define BS_IS_VOID(fn)                                                         \
  _Generic((fn), void (*)(int64_t *): 1, void (*)(uint64_t *): 1, default: 0)
#define BS(name, fn, arity) {name, (void *)(fn), arity, 0, (uint8_t)BS_IS_VOID(fn)}
#define BSN(name, fn, arity) {name, (void *)(fn), arity, 1, 0}

static void RegisterBootSymbolsOnce(void) {
  static const BootSym syms[] = {
      BS("DolDocDumpIR", STK_DolDocDumpIR, 3),
      BS("ScreenUpdateInProgress", ScreenUpdateInProgress, 0),
      BS("SetVolume", STK_AiwniosSetVolume, 1),
      BS("GetVolume", STK_AiwniosGetVolume, 0),
      BS("CmdLineBootFiles", CmdLineBootFiles, 0),
      BS("CmdLineBootFileCnt", CmdLineBootFileCnt, 0),
      BS("CmdLineGetStr", CmdLineGetStr, 1),
      BS("MPSetProfilerInt", STK_MPSetProfilerInt, 3),
      BS("BoundsCheck", STK_BoundsCheck, 2),
      BS("CL_SetOptLevel", STK_CLSetOptLevel, 2),
      BS("CL_GetOptLevel", STK_CLGetOptLevel, 1),
      BS("CL_TierGetStats", STK_CLTierGetStats, 1),
      BS("CL_TierLookup", STK_CLTierLookup, 4),
#if AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
      BS("TaskContextSetRIP", STK_AiwnWasmTaskContextSetRIP, 2),
      BS("TaskContextGetRIP", AiwnWasmTaskContextGetRIP, 1),
      BS("TaskContextGetRBP", AiwnWasmTaskContextGetRBP, 1),
      BS("MakeContext", STK_AiwnWasmMakeContext, 3),
      BS("AiwnWasmYield", STK_AiwnWasmYield, 2),
      BS("AiwnWasmPause", STK_AiwnWasmPause, 0),
      BS("AiwnWasmLastModuleBytes", STK_AiwnWasmLastModuleBytes, 0),
      BS("AiwnWasmBundleBytes", STK_AiwnWasmBundleBytes, 1),
      BS("AiwnWasmDataAlloc", STK_AiwnWasmDataAlloc, 1),
      BS("AiwnWasmDataBase", STK_AiwnWasmDataBase, 0),
      BS("AiwnWasmDataUsed", STK_AiwnWasmDataUsed, 0),
      BS("AiwnWasmDataMark", STK_AiwnWasmDataMark, 0),
      BS("AiwnWasmDataStart", STK_AiwnWasmDataStart, 0),
#if AIWN_ARCH_WASM
      // JS self-profiling: EM_ASYNC_JS wrappers exist only in the browser build.
      BS("AiwnWasmProfStart", STK_AiwnWasmProfStart, 2),
      BS("AiwnWasmProfStop", STK_AiwnWasmProfStop, 3),
      BS("AiwnWasmCallStack", STK_AiwnWasmCallStack, 2),
      BS("AiwnWasmBreakCheck", STK_AiwnWasmBreakCheck, 0),
      BS("AiwnWasmSymVal", STK_AiwnWasmSymVal, 1),
      BS("AiwnWasmUfIndex", STK_AiwnWasmUfIndex, 1),
#endif
      BS("CL_AotBundleBegin", STK_CL_AotBundleBegin, 0),
      BS("CL_AotBundleFinish", STK_CL_AotBundleFinish, 2),
      BS("CL_AotBundleBase", STK_CL_AotBundleBase, 0),
      BS("CL_AotFuncCount", STK_CL_AotFuncCount, 0),
      BS("CL_AotFuncName", STK_CL_AotFuncName, 1),
      BS("CL_AotFuncIndex", STK_CL_AotFuncIndex, 1),
      BS("CL_AotSlotReset", STK_CL_AotSlotReset, 0),
      BS("CL_AotSlotCount", STK_CL_AotSlotCount, 0),
      BS("CL_AotSlotName", STK_CL_AotSlotName, 1),
      BS("CL_AotSlotAddress", STK_CL_AotSlotAddress, 1),
#else
      BS("TaskContextSetRIP", STK_TaskContextSetRIP, 2),
      BS("MakeContext", STK_AIWNIOS_makecontext, 3),
#  if AIWN_ARCH_E2K
      BSN("AiwnE2kTaskSave", AiwnE2kTaskSave, 1),
      BS("AiwnE2kTaskRestore", AiwnE2kTaskRestore, 3),
      BS("AiwnE2kNativeName", STK_AiwnE2kNativeName, 2),
      BS("AiwnE2kDecode", STK_E2kDecode, 3),
      BSN("__air_e2k_memmove", (void *)memmove, 3),
      BSN("__air_e2k_memset", (void *)memset, 3),
      BSN("__air_e2k_memcmp", (void *)memcmp, 3),
      BS("AiwnE2kSlotName", STK_AiwnE2kSlotName, 1),
      BS("AiwnE2kTextInfo", STK_AiwnE2kTextInfo, 4),
#  endif
#endif
      BS("__HC_AsmRelocRegister", STK__HC_AsmRelocRegister, 3),
#ifdef AIWN_HAVE_ASSEMBLAIR
      BS("__HC_AsmEncodeNative", STK_AsmEncodeNative, 6),
      BS("__HC_AsmVerifyNative", STK_AsmVerifyNative, 3),
      BS("__HC_AsmVerifyNativeFpr", STK_AsmVerifyNativeFpr, 4),
      BS("__HC_AsmContractRegister", STK_AsmContractRegister, 3),
      BS("__HC_AsmCheckInline", STK_AsmCheckInline, 4),
      BS("__HC_AsmInlineEmit", STK_AsmInlineEmit, 8),
#endif
      BS("CL_AotSetFunName", STK_CL_AotSetFunName, 2),
      BS("CL_AirInlineScope", AiwnAotInlineScope, 2),
#if !AIWN_ARCH_WASM && !defined(AIWN_WASM_HCRT)
      BS("CL_AotNativeBatchBegin", STK_CL_AotNativeBatchBegin, 0),
      BS("CL_AotNativeBatchActive", STK_CL_AotNativeBatchActive, 0),
      BS("CL_AotNativeBatchStage", STK_CL_AotNativeBatchStage, 3),
      BS("CL_AotNativeBatchCompileAll", STK_CL_AotNativeBatchCompileAll, 0),
      BS("CL_AotNativeBatchPublish", STK_CL_AotNativeBatchPublish, 6),
      BS("CL_AotNativeBatchPad", STK_CL_AotNativeBatchPad, 2),
      BS("CL_AotNativeBatchDiscard", STK_CL_AotNativeBatchDiscard, 0),
#endif
      BS("CL_AotAsmRelocCount", STK_CL_AotAsmRelocCount, 0),
      BS("CL_AotAsmRelocAt", STK_CL_AotAsmRelocAt, 5),
      BS("__HC_SetAOTRelocBeforeRIP", STK___HC_SetAOTRelocBeforeRIP, 2),
      BS("__HC_CodeMiscIsUsed", STK___HC_CodeMiscIsUsed, 1),
      BS("AiwniosSetClipboard", STK_AiwniosSetClipboard, 1),
      BS("AiwniosGetClipboard", STK_AiwniosGetClipboard, 0),
      BS("__HC_CmpCtrlDel", STK_CmpCtrlDel, 1),
      BS("IsFastFail", STK_IsFastFail, 0),
      BS("Btc", STK_Btc, 2),
      BS("HeapCtrlInit", STK_HeapCtrlInit, 3),
      BS("HeapCtrlDel", STK_HeapCtrlDel, 1),
      BS("__MAlloc", STK___AIWNIOS_MAlloc, 2),
      BS("__CAlloc", STK___AIWNIOS_CAlloc, 2),
      BS("Free", STK___AIWNIOS_Free, 1),
      BS("__HC_ICSetLock", STK___HC_ICSetLock, 1),
      BS("__HC_DirectHandoff", STK___HC_DirectHandoff, 1),
      BS("MSize", STK_MSize, 1),
      BS("__SleepHP", STK___SleepHP, 1),
      BS("__GetTicksHP", STK___GetTicksHP, 0),
      BS("__StrNew", STK___AIWNIOS_StrDup, 2),
#define AIWN_MEMORY(name, arity, ...) BS(#name, STK_##name, arity),
/* Native STK_ imports with a bounded, synchronous guest implementation.
 * Keep registration and checked import prototypes together. Each type is
 * the compiler's canonical base name, pointer depth and raw type, not a
 * carrier. */
AIWN_MEMORY(MemCpy,    3, "U8i:1:2", "U8i:1:2", "U8i:1:2", "I64i:0:7")
AIWN_MEMORY(MemSet,    3, "U8i:1:2", "U8i:1:2", "U8i:0:2", "I64i:0:7")
AIWN_MEMORY(MemSetU16, 3, "U8i:1:2", "U16:1:9", "U16i:0:4", "I64i:0:7")
AIWN_MEMORY(MemSetU32, 3, "U8i:1:2", "U32:1:9", "U32i:0:6", "I64i:0:7")
AIWN_MEMORY(MemSetU64, 3, "U8i:1:2", "U64:1:9", "U64i:0:8", "I64i:0:7")
AIWN_MEMORY(MemSetI64, 3, "U8i:1:2", "I64:1:9", "I64i:0:7", "I64i:0:7")
AIWN_MEMORY(StrLen,    1, "I64i:0:7", "U8i:1:2")
AIWN_MEMORY(StrMatch,  2, "U8i:1:2", "U8i:1:2", "U8i:1:2")
AIWN_MEMORY(StrIMatch, 2, "U8i:1:2", "U8i:1:2", "U8i:1:2")
AIWN_MEMORY(StrCmp,    2, "I64i:0:7", "U8i:1:2", "U8i:1:2")
AIWN_MEMORY(StrNCmp,   3, "I64i:0:7", "U8i:1:2", "U8i:1:2", "I64i:0:7")
AIWN_MEMORY(StrCpy,    2, "U8i:1:2", "U8i:1:2", "U8i:1:2")
AIWN_MEMORY(StrICmp,   2, "I64i:0:7", "U8i:1:2", "U8i:1:2")
AIWN_MEMORY(StrNICmp,  3, "I64i:0:7", "U8i:1:2", "U8i:1:2", "I64i:0:7")
#undef AIWN_MEMORY
#if defined(__x86_64__) && !AIWN_OS_BSD_WX
      BS("OutU8", STK_OutU8, 2), BS("OutU16", STK_OutU16, 2),
      BS("OutU32", STK_OutU32, 2), BS("RepOutU8", STK_RepOutU8, 3),
      BS("RepOutU16", STK_RepOutU16, 3), BS("RepOutU32", STK_RepOutU32, 3),
      BS("InU8", STK_InU8, 1), BS("InU16", STK_InU16, 1),
      BS("InU32", STK_InU32, 1), BS("RepInU8", STK_RepInU8, 3),
      BS("RepInU16", STK_RepInU16, 3), BS("RepInU32", STK_RepInU32, 3),
#endif
      // Direct native C ABI registration for all 17 F64 math imports: zero STK_*
      // wrapper or CL_MakeFFIThunk trampoline overhead on direct or indirect calls.
#if AIWN_F64_IS_BF32
      BSN("Cos", (void *)(float (*)(float))cosf, 1),
      BSN("Sin", (void *)(float (*)(float))sinf, 1),
      BSN("Tan", (void *)(float (*)(float))tanf, 1),
      {"Arg", (void *)(float (*)(float, float))ArgF, 2, 1},
      BSN("ACos", (void *)(float (*)(float))acosf, 1),
      BSN("ASin", (void *)(float (*)(float))asinf, 1),
      BSN("ATan", (void *)(float (*)(float))atanf, 1),
      BSN("Exp", (void *)(float (*)(float))expf, 1),
      BSN("Log10", (void *)(float (*)(float))log10f, 1),
      BSN("Log2", (void *)(float (*)(float))log2f, 1),
      BSN("Pow10", (void *)(float (*)(float))Pow10F, 1),
      {"Pow", (void *)(float (*)(float, float))powf, 2, 1},
      BSN("Round", (void *)(float (*)(float))roundf, 1),
      BSN("Ln", (void *)(float (*)(float))logf, 1),
      BSN("Floor", (void *)(float (*)(float))floorf, 1),
      BSN("Ceil", (void *)(float (*)(float))ceilf, 1),
      BSN("Sqrt", (void *)(float (*)(float))sqrtf, 1),
#else
      BSN("Cos", (void *)(double (*)(double))cos, 1),
      BSN("Sin", (void *)(double (*)(double))sin, 1),
      BSN("Tan", (void *)(double (*)(double))tan, 1),
      {"Arg", (void *)(double (*)(double, double))Arg, 2, 1},
      BSN("ACos", (void *)(double (*)(double))acos, 1),
      BSN("ASin", (void *)(double (*)(double))asin, 1),
      BSN("ATan", (void *)(double (*)(double))atan, 1),
      BSN("Exp", (void *)(double (*)(double))exp, 1),
      BSN("Log10", (void *)(double (*)(double))log10, 1),
      BSN("Log2", (void *)(double (*)(double))log2, 1),
      BSN("Pow10", (void *)(double (*)(double))Pow10, 1),
      {"Pow", (void *)(double (*)(double, double))pow, 2, 1},
      BSN("Round", (void *)(double (*)(double))round, 1),
      BSN("Ln", (void *)(double (*)(double))log, 1),
      BSN("Floor", (void *)(double (*)(double))floor, 1),
      BSN("Ceil", (void *)(double (*)(double))ceil, 1),
      BSN("Sqrt", (void *)(double (*)(double))sqrt, 1),
#endif
      // Raw SysV helpers used by AIR-generated AOT code.
      BSN("CL_Sin", (void *)CL_Sin, 1), BSN("CL_Cos", (void *)CL_Cos, 1),
      BSN("CL_Tan", (void *)CL_Tan, 1), BSN("CL_Atan", (void *)CL_Atan, 1),
      BSN("CL_Pow", (void *)CL_Pow, 2), BSN("CL_IsFFIThunk", (void *)CL_IsFFIThunk, 1),
      BS("PrintI", STK_PrintI, 2), BS("PrintF", STK_PrintF, 2),
      BS("MemCmp", STK_memcmp, 3), BS("Bt", STK_Bt, 2),
      BS("LBtc", STK_LBtc, 2), BS("LBts", STK_LBts, 2),
      BS("LBtr", STK_LBtr, 2), BS("Bts", STK_Bts, 2),
      BS("Btr", STK_Btr, 2), BS("Bsf", STK_Bsf, 1), BS("Bsr", STK_Bsr, 1),
      BS("DbgPutS", STK_PutS, 1), BS("PutS", STK_PutS, 1), BS("PutS2", STK_PutS2, 1),
      BS("SetFs", STK_SetHolyFs, 1), BS("Fs", STK_GetHolyFs, 0),
      BS("WriteProtectMemCpy", STK_WriteProtectMemCpy, 3),
#if AIWN_ARCH_WASM
      BSN("GetRBP", &AiwnWasmTaskContextGetFP, 0),
      BSN("AIWNIOS_SetJmp", NULL, 1), BSN("AIWNIOS_LongJmp", NULL, 1),
      BSN("Call", AiwnWasmCall, 1), BSN("CallArgs", AiwnWasmCallArgs, 3),
#else
      BSN("GetRBP", &Misc_BP, 0),
      BSN("AIWNIOS_SetJmp", AIWNIOS_getcontext, 1),
      BSN("AIWNIOS_LongJmp", AIWNIOS_setcontext, 1),
      BSN("Call", TempleOS_Call, 1), BSN("CallArgs", TempleOS_CallN, 3),
#endif
      BS("DebuggerClientSetGreg", STK_DebuggerClientSetGreg, 3),
      BS("DebuggerClientStart", STK_DebuggerClientStart, 2),
      BS("DebuggerClientEnd", STK_DebuggerClientEnd, 2),
      BS("SpawnCore", STK_SpawnCore, 3), BS("MPSleepHP", STK_MPSleepHP, 1),
      BS("MPAwake", STK_MPAwake, 1), BS("mp_cnt", STK_mp_cnt, 0),
      BS("Gs", STK_GetHolyGs, 0), BS("SetGs", STK_SetHolyGs, 1),
      BS("__GetTicks", STK___GetTicks, 0), BS("__Sleep", STK___Sleep, 1),
      BS("ImportSymbolsToHolyC", STK_ImportSymbolsToHolyC, 1),
      BS("ImportSymbolsToHolyCDirect", STK_ImportSymbolsToHolyCDirect, 2),
      BS("IsValidPtr", STK_IsValidPtr, 1),
      BS("__HC_CmpCtrl_SetAOT", STK___HC_CmpCtrl_SetAOT, 1),
      BS("__HC_CmpCtrl_ClearAOT", STK___HC_CmpCtrl_ClearAOT, 1),
      BS("__HC_CodeMiscStrNew", STK___HC_CodeMiscStrNew, 3),
      BS("__HC_CodeMiscLabelNew", STK___HC_CodeMiscLabelNew, 2),
      BS("__HC_CmpCtrlNew", STK___HC_CmpCtrlNew, 0),
      BS("CL_BackendOwnsOptimizations", STK_CL_BackendOwnsOptimizations, 1),
      BS("__HC_CodeCtrlPush", STK___HC_CodeCtrlPush, 1),
      BS("__HC_CodeCtrlPop", STK___HC_CodeCtrlPop, 1),
      BS("__HC_Compile", STK___HC_Compile, 4),
      BS("__HC_CodeMiscJmpTableNew", STK___HC_CodeMiscJmpTableNew, 4),
      BS("__HC_ICSetLine", STK___HC_ICSetLine, 2),
      BS("__HC_CodeMiscInterateThroughRefs", STK___HC_CodeMiscInterateThroughRefs, 3),
      BS("Caller", STK_Misc_Caller, 1),
      BS("VFsSetPwd", STK_VFsSetPwd, 1), BS("VFsExists", STK_VFsFileExists, 1),
      BS("VFsIsDir", STK_VFsIsDir, 1), BS("VFsFSize", STK_VFsFSize, 1),
      BS("FSize", STK_VFsFSize, 1),
#if AIWN_ARCH_E2K || AIWN_USE_IO_URING || defined(_WIN64)
      BS("VFsFileInfo", STK_VFsFileInfo, 2),
      BS("VFsDirInfo", STK_VFsDirInfo, 1),
      BS("VFsFReadSized", STK_VFsFReadSized, 3),
#endif
      BS("VFsFRead", STK_VFsFileRead, 2), BS("VFsFWrite", STK_VFsFileWrite, 3),
      BS("VFsDel", STK_VFsDel, 1), BS("VFsDir", STK_VFsDir, 0),
      BS("VFsDirMk", STK_VFsDirMk, 1), BS("VFsFBlkRead", STK_VFsBlkRead, 4),
      BS("VFsFBlkWrite", STK_VFsBlkWrite, 4), BS("VFsFOpen", STK_VFsFOpen, 2),
      BS("VFsFClose", STK_VFsFClose, 1), BS("VFsFSeek", STK_VFsFSeek, 2),
      BS("VFsSetDrv", STK_VFsSetDrv, 1), BS("VFsDriveMounted", STK_VFsDriveMounted, 1),
      BS("FUnixTime", STK_VFsUnixTime, 1), BS("VFsFTrunc", STK_VFsTrunc, 2),
      BS("UnixNow", STK_UnixNow, 0),
      BS("__GrPaletteColorSet", STK_GrPaletteColorSet, 2),
      BS("DrawWindowNew", STK_DrawWindowNew, 0),
      BS("UpdateScreen", STK_UpdateScreen, 4),
      BS("SetKBCallback", STK_SetKBCallback, 1), BS("SndFreq", STK_SndFreq, 1),
      BS("SetMSCallback", STK_SetMSCallback, 1),
      BS("InteruptCore", STK_InteruptCore, 1),
      BS("ExitAiwnios", ExitAiwnios, 1),
      BS("NetLastError", STK_NetLastError, 0),
      BS("NetSocketNew", STK_NetSocketNew, 1),
      BS("NetUDPAddrNew", STK_NetUDPAddrNew, 3),
      BS("NetUDPSocketNew", STK_NetUDPSocketNew, 1),
      BS("NetUDPBind", STK_NetUDPBind, 2),
      BS("NetUDPRecvFrom", STK_NetUDPRecvFrom, 4),
      BS("NetUDPSendTo", STK_NetUDPSendTo, 4),
      BS("NetUDPAddrDel", STK_NetUDPAddrDel, 1),
      BS("NetIP4ByHost", STK_NetIP4ByHost, 1),
      BS("NetBindIn", STK_NetBindIn, 2), BS("NetListen", STK_NetListen, 2),
      BS("NetAccept", STK_NetAccept, 2), BS("NetAcceptPeer", STK_NetAcceptPeer, 2),
      BS("NetShutdown", STK_NetShutdown, 2), BS("NetClose", STK_NetClose, 1),
      BS("NetRead", STK_NetRead, 3), BS("NetWrite", STK_NetWrite, 3),
      BS("NetSendVec", STK_NetSendVec, 4),
      BS("NetSetOpt", STK_NetSetOpt, 3), BS("NetGetOpt", STK_NetGetOpt, 2),
      BS("NetLocalAddr", STK_NetLocalAddr, 1), BS("NetPeerAddr", STK_NetPeerAddr, 1),
      BS("NetPollForHangup", STK_NetPollForHangup, 2),
      BS("NetPollForRead", STK_NetPollForRead, 2),
      BS("NetPollForWrite", STK_NetPollForWrite, 2),
      BS("NetPoll", STK_NetPoll, 5),
      BS("NetMuxNew", STK_NetMuxNew, 0), BS("NetMuxAdd", STK_NetMuxAdd, 4),
      BS("NetMuxMod", STK_NetMuxMod, 4), BS("NetMuxDel", STK_NetMuxDel, 2),
      BS("NetMuxWait", STK_NetMuxWait, 6), BS("NetMuxFree", STK_NetMuxFree, 1),
      BS("NetAddrDel", STK_NetAddrDel, 1), BS("NetAddrNew", STK_NetAddrNew, 3),
      BS("NetConnect", STK_NetConnect, 2),
      BS("NetConnectTimeout", STK_NetConnectTimeout, 3),
      BS("_SixtyFPS", STK_60fps, 0),
      BS("IsCmdLineMode", STK_IsCmdLineMode, 0),
      BS("AiwniosTUIEnable", STK_AiwniosTUIEnable, 0),
      BS("IsCmdLineMode2", STK_IsCmdLineMode2, 0),
      BS("TermSize", STK_TermSize, 2),
      BS("AIWNIOS_SetCaptureMouse", STK_SetCaptureMouse, 1),
      BS("CSPRNG", STK_CSPRNG, 2),
#if AIWN_ARCH_WASM
      BS("NNPAQuery", STK_NNPAQuery, 0),
      BS("NNPAMatMulF32", STK_NNPAMatMulF32, 6),
      BS("NNPAMatMulF64", STK_NNPAMatMulF64, 6),
      BS("NNPAMatMulI8", STK_NNPAMatMulI8, 6),
      BS("NNPAAddF32", STK_NNPAAddF32, 4),
      BS("NNPAReluF32", STK_NNPAReluF32, 3),
      BS("NNPAGeluF32", STK_NNPAGeluF32, 3),
      BS("NNPASoftmaxF32", STK_NNPASoftmaxF32, 4),
      BS("NNPAReduceMaxF32", STK_NNPAReduceMaxF32, 4),
      BS("NNPAArgMaxF32", STK_NNPAArgMaxF32, 4),
      BS("NNPAInvSqrtF32", STK_NNPAInvSqrtF32, 3),
      BS("GrDepthHLineSpan", STK_GrDepthHLineSpan, 6),
      BS("GrDepthVLineSpan", STK_GrDepthVLineSpan, 6),
      BS("GrFillTri0Fast", STK_GrFillTri0Fast, 6),
      BS("Gr3MeshFast", STK_Gr3MeshFast, 6),
      BS("GrUpdateTextLayerFast", STK_GrUpdateTextLayerFast, 6),
      BS("GrBatchBegin", STK_GrBatchBegin, 0),
      BS("GrBatchFlush", STK_GrBatchFlush, 0),
      BS("GrBatchEnd", STK_GrBatchEnd, 0),
      BS("GrBatchActive", STK_GrBatchActive, 0),
      BS("GrBatchSubmitDesc", STK_GrBatchSubmitDesc, 1),
      BS("Mat4x4BatchI32", STK_Mat4x4BatchI32, 7),
#else
      BSN("NNPAQuery", NNPAQuery, 0),
      BSN("NNPAMatMulF32", NNPAMatMulF32, 6),
      BSN("NNPAMatMulF64", NNPAMatMulF64, 6),
      BSN("NNPAMatMulI8", NNPAMatMulI8, 6),
      BSN("NNPAAddF32", NNPAAddF32, 4),
      BSN("NNPAReluF32", NNPAReluF32, 3),
      BSN("NNPAGeluF32", NNPAGeluF32, 3),
      BSN("NNPASoftmaxF32", NNPASoftmaxF32, 4),
      BSN("NNPAReduceMaxF32", NNPAReduceMaxF32, 4),
      BSN("NNPAArgMaxF32", NNPAArgMaxF32, 4),
      BSN("NNPAInvSqrtF32", NNPAInvSqrtF32, 3),
      BSN("GrDepthHLineSpan", GrDepthHLineSpan, 6),
      BSN("GrDepthVLineSpan", GrDepthVLineSpan, 6),
      BSN("GrFillTri0Fast", GrFillTri0Fast, 6),
      BSN("Gr3MeshFast", Gr3MeshFast, 6),
      BSN("GrUpdateTextLayerFast", GrUpdateTextLayerFast, 6),
      BSN("GrBatchBegin", GrBatchBegin, 0),
      BSN("GrBatchFlush", GrBatchFlush, 0),
      BSN("GrBatchEnd", GrBatchEnd, 0),
      BSN("GrBatchActive", GrBatchActive, 0),
      BSN("GrBatchSubmitDesc", GrBatchSubmitDesc, 1),
      BSN("Mat4x4BatchI32", AiwnMat4x4BatchI32, 7),
#endif
      BS("StrFirstOcc", STK_AiwnStrFirstOcc, 2),
      BS("StrUtil", STK_AiwnStrUtil, 2),
      BS("RseqArea", STK_RseqArea, 0),
      BS("RseqCpuId", STK_RseqCpuId, 0),
      BS("RseqNodeId", STK_RseqNodeId, 0),
      BS("RseqMmCid", STK_RseqMmCid, 0),
  };
  DO(ARRAY_LEN(syms), {
    if (syms[i].naked)
      PrsAddSymbolNaked((char *)syms[i].name, syms[i].fn, syms[i].arity);
    else
      PrsAddSymbolImpl((char *)syms[i].name, syms[i].fn, syms[i].arity,
                       syms[i].ret_void);
  });
  if (!arg_bootstrap_bin->count) {
    PrsAddSymbol("AirAbiSet", STK_AirAbiSet, 1);
    PrsAddSymbol("AirAbiPush", STK_AirAbiPush, 1);
    PrsAddSymbol("AirAbiPop", STK_AirAbiPop, 0);
    PrsAddSymbol("AirAbiCurrent", STK_AirAbiCurrent, 0);
    PrsAddSymbol("AirAbiReset", STK_AirAbiReset, 0);
  }
  // __Fs and __Gs store the address of the TLS slot directly.
  PrsAddSymbolNaked("__Fs", NULL, 0);
#if !AIWN_ARCH_WASM
  ((CHashExport *)HashFind("__Fs", Fs->hash_table, HTT_EXPORT_SYS_SYM, 1))
      ->val = GetHolyFsPtr();
  PrsAddSymbolNaked("__Gs", NULL, 0);
  ((CHashExport *)HashFind("__Gs", Fs->hash_table, HTT_EXPORT_SYS_SYM, 1))
      ->val = GetHolyGsPtr();
#endif
  CHashGlblVar *pgo_sym = A_CALLOC(sizeof(CHashGlblVar), NULL);
  pgo_sym->base.str = A_STRDUP("__aiwn_pgo_counters", NULL);
  pgo_sym->base.type = HTT_GLBL_VAR;
  pgo_sym->data_addr = AiwnPgoCounterArray();
  HashAdd(&pgo_sym->base, Fs->hash_table);
}

static void BootAiwnios(char *bootstrap_text) {
  char *override = getenv("AIWN_BOOT_OVERRIDE");
  if (override)
    bootstrap_text = override;
  if (AiwnDumpIRCached())
    setvbuf(stdout, NULL, _IONBF, 0);
  // Register runtime C symbols once per active Fs->hash_table (initial boot
  // table, plus once if FULL_PACKAGE.HC switches Fs to adam_task) rather than
  // re-registering ~180 symbols on every top-level statement.
  CHashTable *registered_ht = Fs->hash_table;
  RegisterBootSymbolsOnce();
  // Run a dummy expression to link the functions into the hash table
  CLexer *lex = LexerNew("None", !bootstrap_text ? "1+1;" : bootstrap_text);
  CCmpCtrl *ccmp = CmpCtrlNew(lex);
  ccmp->flags |= CCF_STRINGS_ON_HEAP; // We free the code data,so dont put code
                                      // data with string data
  CodeCtrlPush(ccmp);
#if AIWN_ARCH_E2K
  // The initial bootstrap statement is JIT-compiled before other imports.
  if (aiwn_bc_base)
    PrsAddSymbol("__air_e2k_bounds_fail", STK_E2kBoundsFail, 2);
#endif
  Lex(lex);
  while (PrsStmt(ccmp)) {
    // Declarations and preprocessor statements emit no IR; skip compiling empty units.
    if (CIR_First(ccmp->code_ctrl) != CIR_HEAD_NODE(ccmp->code_ctrl)) {
      void *to_run = Compile(ccmp, NULL, NULL, ccmp->final_hc);
      int old = SetWriteNP(1);
      FFI_CALL_TOS_0(to_run);
      SetWriteNP(old);
      A_FREE(to_run);
    }
    CodeCtrlPop(ccmp);
    CodeCtrlPush(ccmp);
    if (Fs->hash_table != registered_ht) {
      RegisterBootSymbolsOnce();
      registered_ht = Fs->hash_table;
    }
  }
  CmpCtrlDel(ccmp);
  LexerDel(lex);
}

#if AIWN_CAP_TLS_FS_SEGMENT
// HolyC's TLS relocation rewrite and OPTf_GLBLS_ON_DATA_HEAP check this
// define so W^X / %fs-TLS targets keep globals on the RW data heap and
// emit %fs (0x64) segment loads.
#  define AIWN_BOOT_EXTRA_TLS "#define __OpenBSD__"
#else
#  define AIWN_BOOT_EXTRA_TLS ""
#endif
#if !AIWN_OS_BSD_WX && defined(__linux__) && AIWN_ARCH_X86_64 &&               \
    !(defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
// The C runtime backs allocations with never-unmapped slabs on this target;
// expose that to HolyC so TaskValidate can skip the validity syscall (on
// other targets CTask pointers may be unmapped and must be probed with
// IsValidPtr).  The BSD W^X targets use a different backing allocator, so
// they must not inherit this define.
#  define AIWN_SLAB_BOOTSTRAP_LINE "#define AIWN_SLAB_ALLOC 1\n"
#else
#  define AIWN_SLAB_BOOTSTRAP_LINE ""
#endif
#if AIWN_ARCH_E2K || defined(_WIN64)
/* Expose batched VFS directory/file metadata (VFsDirInfo/VFsFileInfo) to
 * HolyC so VirtFilesFind avoids 5 per-entry NT path syscalls. */
#  define AIWN_VFS_BATCH_LINE "#define AIWN_VFS_BATCH 1\n"
#else
#  define AIWN_VFS_BATCH_LINE ""
#endif
#ifdef AIWN_HAVE_ASSEMBLAIR
#  define AIWN_ASSEMBLAIR_BOOTSTRAP_LINE "#define AIWN_HAVE_ASSEMBLAIR 1\n"
#else
#  define AIWN_ASSEMBLAIR_BOOTSTRAP_LINE ""
#endif

static void aiwn_get_boot_target(const char **target, const char **pause,
                                 const char **abi, const char **extra) {
  *pause = ";";
  *extra = AIWN_BOOT_EXTRA_TLS;
#if AIWN_ARCH_E2K
  *target = "E2K";
  *abi = "E2K";
#elif defined(__aarch64__) || defined(_M_ARM64)
  *target = "AARCH64";
#  if defined(__APPLE__)
  *abi = "Apple";
  // Apple Silicon needs globals on the data heap (W^X); Linux aarch64 has
  // an RWX code heap and keeps the default location.
  *extra = "#define TARGET_AARCH64_APPLE 1\n";
#  else
  *abi = "SysV";
#  endif
#elif AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
  *target = "WASM";
  *pause = "AiwnWasmPause;";
  *abi = "WASM";
  *extra = "";
#elif defined(__x86_64__)
  *target = "X86";
  *abi =
#  ifdef _WIN32
      "Win";
#  elif AIWN_CAP_TLS_FS_SEGMENT
      "OpenBSD";
#  else
      "SysV";
#  endif
#elif defined(__riscv) || defined(__riscv__)
  *target = "RISCV";
  *abi = "SysV";
#elif defined(__s390x__)
  *target = "S390X";
  *abi = "SysV";
  *extra = "#define TARGET_BIG_ENDIAN 1\n";
#else
#  error "Arch not supported"
#endif
}

static void Boot(int64_t *dummy __attribute__((unused))) {
#if AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
  /* The HolyC CTask class is larger than the C mirror and the scheduler
     (c/wasm_state.c) addresses fields up to ~3 KiB; give the boot task room. */
  Fs = calloc(1, 16384);
#else
  Fs = calloc(sizeof(CTask), 1);
#endif
  TaskInit(Fs, NULL, 0);
  int64_t hcrt_size = 0;
  char *hcrt;
  {
    /* Heap, not a VLA: t_drive comes from -t/the registry and is unbounded. */
    const char *drive = t_drive ? t_drive : ".";
    size_t bin_len = strlen(drive) + sizeof "/HCRT2.BIN";
    AIWN_AUTO_FREE char *bin = malloc(bin_len);
    if (!bin) {
      fprintf(stderr, "aiwnios: out of memory\n");
      exit(1);
    }
    snprintf(bin, bin_len, "%s/HCRT2.BIN", drive);
    hcrt = FileRead(bin, &hcrt_size);
  }
  if (!arg_bootstrap_bin->count && (!hcrt || hcrt_size <= 0)) {
    fprintf(stderr,
            "aiwnios: missing HCRT2.BIN in '%s' (run with -b to bootstrap or -t <dir>).\n",
            t_drive ? t_drive : ".");
    quit_code = 1;
    exit(1);
  }
  InstallDbgSignalsForThread();
  VFsMountDrive('T', (char *)t_drive);
  if (arg_host_dir && arg_host_dir->count)
    VFsMountDrive('U', (char *)arg_host_dir->filename[0]);
  if (arg_mount) {
    DO(arg_mount->count, {
      const char *spec = arg_mount->sval[i];
      if (spec && isalpha((unsigned char)spec[0]) && spec[1] == '=' && spec[2])
        VFsMountDrive(spec[0], (char *)(spec + 2));
    });
  }
  if (arg_bootstrap_bin->count) {
#define BOOTSTRAP_FMT                                                          \
  "#define TARGET_%s 1\n"                                                      \
  "#define lastclass \"U8\"\n"                                                 \
  "#define firstsize 0\n" /* stage 1 only: no inferred-size call during boot */ \
  "#define public \n"                                                          \
  "#define IMPORT_AIWNIOS_SYMS 1\n"                                            \
  "#define TEXT_MODE 1\n"                                                      \
  "#define BOOTSTRAP 1\n" AIWN_SLAB_BOOTSTRAP_LINE AIWN_VFS_BATCH_LINE         \
  AIWN_ASSEMBLAIR_BOOTSTRAP_LINE                                               \
  "#define PAUSE %s\n" /*bootstrap has no asm; wasm calls the runtime hint*/  \
  "#define HOST_ABI '%s'\n"                                                    \
  "%s\n"                                                                       \
  "#include \"Src/FULL_PACKAGE.HC\";;\n"
    const char *boot_target, *boot_pause, *host_abi, *extra;
    aiwn_get_boot_target(&boot_target, &boot_pause, &host_abi, &extra);
    int64_t len = snprintf(NULL, 0, BOOTSTRAP_FMT, boot_target, boot_pause,
                           host_abi, extra);
    char buf[len + 1];
    sprintf(buf, BOOTSTRAP_FMT, boot_target, boot_pause, host_abi, extra);
    AiwnSetBootstrapCompiler(bootstrap_read_only_import);
    BootAiwnios(buf);
    AiwnSetBootstrapCompiler(NULL);
#undef BOOTSTRAP_FMT
  } else {
    BootAiwnios(NULL);
  }
#if AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
  /* -b is a BUILD: it compiles twice and writes HCRT2.BIN.  It must never
     load or run the runtime it just produced (that is wasm/run.html's job). */
  PV(arg_bootstrap_bin->count);
#endif
  glbl_table = Fs->hash_table;
  if (hcrt && hcrt_size > 0) {
    loaded_hcrt = AiwnLoadHcrt(hcrt, hcrt_size);
    (void)loaded_hcrt;
  }
}

/* ============================================================================
 * 8. Shutdown, WASM entrypoints & main() platform helpers
 * ============================================================================ */
enum { AIWN_ATEXIT_MAX = 32 };
static void (*aiwn_atexit_fns[AIWN_ATEXIT_MAX])(void);
static _Atomic int aiwn_atexit_cnt;

void AiwnAtExit(void (*fn)(void)) {
  PV(!fn);
  int slot = atomic_fetch_add_explicit(&aiwn_atexit_cnt, 1, memory_order_acq_rel);
  if (slot >= 0 && slot < AIWN_ATEXIT_MAX)
    aiwn_atexit_fns[slot] = fn;
}

static void AiwnRunAtExit(void) {
  int n = atomic_exchange_explicit(&aiwn_atexit_cnt, AIWN_ATEXIT_MAX, memory_order_acq_rel);
  if (n > AIWN_ATEXIT_MAX) n = AIWN_ATEXIT_MAX;
  for (int i = n; i-- > 0;)
    if (aiwn_atexit_fns[i]) aiwn_atexit_fns[i]();
}

static void AiwniosBye(void) {
  static int64_t done = 0;
  PV(done);
  done = 1;
#if AIWN_ARCH_E2K && AIR_E2K_PROFILE
  AiwnE2kReportProfile(); // _Exit skips atexit and TLS destructors.
#endif
  AiwnRunAtExit();
  AiwnPgoFlushProfile(); // Flush/merge AIWN_PGO_GEN counts before _Exit().
  AiwniosTUIDisable();
  DeinitVideo();
  DeinitSound();
  SDL_Quit();
  // SDL cleanup can still leave a worker core winding down or an SDL thread
  // holding a lock; returning from main/atexit has been observed to hang with
  // the window already gone.  Once the surfaces are released, terminate the
  // process outright so a close always completes.
  aiwn_terminate_now(quit_code);
}

static void ExitAiwnios(int64_t *stk) {
  quit = 1;
  quit_code = stk[0];
  if (arg_cmd_line->count || arg_bootstrap_bin->count) {
    if (arg_bootstrap_bin->count && !stk[0]) {
      if (AiwnJitInlineEnabled())
        AiwnJitInlineSaveHcrt(t_drive);
      AiwnHcrtLlvmLtoFinish();
      if (AiwnPgoInstrumentEnabled())
        AiwnPgoSaveMap(t_drive);
      if (AiwnPgoUseEnabled())
        AiwnPgoReportUseStats();
    }
    AiwniosBye();
#if AIWN_ARCH_WASM
    /* -b compiles twice and writes HCRT2.BIN; it must NOT continue into the
       runtime tail (WinMgr/GUI).  exit() alone leaves the wasm instance
       callable, so force the emscripten runtime down. */
    emscripten_force_exit((int)stk[0]);
#endif
    exit(stk[0]);
  } else {
    SDL_Event qev = {0};
    qev.type = SDL_QUIT;
    qev.quit.timestamp = SDL_GetTicks();
    SDL_PushEvent(&qev);
  }
}

#if AIWN_ARCH_WASM
extern void EMInputLoopRun(void *);
extern char *LoadMainsWasm(char *, char *);

/* Submit to the focused task's input queue. It executes the command on its
 * own HolyC stack. */
EMSCRIPTEN_KEEPALIVE int AiwnWasmRunText(const char *text) {
  P(!text || !*text, 1);
  void *fn = CL_SymValByName("AiwnWasmQueueCommand");
  return fn && FFI_CALL_TOS_1(fn, (int64_t)(uintptr_t)text);
}

EMSCRIPTEN_KEEPALIVE int EMMainLoop(void) {
  if (loaded_hcrt) {
    /* The bundle's continuation slot must point at the boot task before any
     * generated function runs (a Yield saves its pc/locals there). */
    AiwnWasmSetFsTask((int64_t)(uintptr_t)Fs);
    loaded_hcrt_ptr = LoadMainsWasm(loaded_hcrt_ptr, loaded_hcrt);
  }
  EMInputLoopRun(&quit);
  return quit != 0;
}
#endif

static int aiwn_daemonize_if_requested(void) {
#ifndef _WIN32
  P(!arg_fork->count, 0);
  pid_t pid = fork();
  assert(pid >= 0);
  P(pid > 0, 1); // parent
  assert(setsid() >= 0);
  signal(SIGCHLD, SIG_IGN);
  signal(SIGHUP, SIG_IGN);
  pid = fork();
  assert(pid >= 0);
  P(pid > 0, 1); // parent(child of previous parent, we want the grandchild)
  if (arg_pidfile->count) {
    int fd = open(arg_pidfile->filename[0], O_RDWR | O_CREAT, 0666);
    if (fd != -1) {
      if (ftruncate(fd, 0) == 0) {
        char buf[0x20];
        int written = snprintf(buf, sizeof buf, "%jd", (intmax_t)getpid());
        if (written > 0) {
          ssize_t ignored = write(fd, buf, (size_t)written);
          (void)ignored;
        }
      }
      close(fd);
    }
  }
  umask(0);
#endif
  return 0;
}

static const char *aiwn_resolve_default_t_drive(void) {
  P(arg_t_dir->count, arg_t_dir->filename[0]);
  P(arg_bootstrap_bin->count, "."); // Bootstrap in current directory
#if AIWN_ARCH_WASM
  return ".";
#elif !defined(WIN32) && !defined(_WIN32)
  struct passwd *pwd = getpwuid(getuid());
  const char *dft = "/.local/share/aiwnios/T";
  const char *home = pwd ? pwd->pw_dir : ".";
  /* ResolveBootDir() strdup()s the path it keeps. */
  size_t n = strlen(home) + strlen(dft) + 1;
  AIWN_AUTO_FREE char *home_t = malloc(n);
  if (!home_t) {
    fprintf(stderr, "aiwnios: out of memory\n");
    exit(1);
  }
  snprintf(home_t, n, "%s%s", home, dft);
  return ResolveBootDir(home_t);
#else
  char home_dir[MAX_PATH] = "";
  SHGetFolderPathA(NULL, CSIDL_PROFILE, NULL, 0, home_dir);
  size_t used = strlen(home_dir);
  snprintf(home_dir + used, sizeof home_dir - used,
           "\\.local\\share\\aiwnios\\T");
  return ResolveBootDir(home_dir);
#endif
}

static int aiwn_parse_opt_flag(const struct arg_str *arg, int which,
                               const char *label) {
  P(!arg->count, 0);
  int64_t lvl = CL_OptLevelFromName(arg->sval[0]);
  if (lvl < 0) {
    fprintf(stderr,
            "Unknown %s opt level '%s' (use none, speed, speed_and_size).\n",
            label, arg->sval[0]);
    quit_code = 2;
    exit(2);
  }
  CL_SetOptLevel(which, lvl);
  return 1;
}

int main(int argc, char **argv) {
  SDL_SetMainReady();
#if AIWN_ARCH_WASM
  /* Match the clock worker's naming convention on the UI thread. */
  EM_ASM({ self.name = 'aiwn-main'; });
#endif
  setlocale(LC_ALL, "C");
  aiwn_init_abi_and_limits();
  __bootstrap_tls();
  void *argtable[] = {
      arg_help = arg_lit0("h", "help", "Show the help message"),
      arg_t_dir = arg_file0("t", NULL, "Directory",
                            "Specify the boot drive(dft is current dir)."),
      arg_host_dir = arg_file0("U", "host-drive", "Directory",
                               "Mount a host directory as the U drive."),
      arg_mount = arg_strn("m", "mount", "L=Directory", 0, 26,
                           "Mount host directory as drive letter L (e.g. -m U=/tmp)."),
      arg_bootstrap_bin =
          arg_lit0("b", "bootstrap",
                   "Build a new binary with the \"slim\" compiler of aiwnios."),
      arg_asan_enable =
          arg_lit0("a", "address-sanitize", "Enable bounds checking."),
#if !defined(WIN32) && !defined(_WIN32)
      arg_fork =
          arg_lit0("f", "fork", "Fork to background (for FreeBSD daemons)"),
      arg_pidfile =
          arg_file0("p", "pidfile", "<path>", "PID file (for services)"),
#endif
      arg_grab = arg_lit0(
          "g", "grab-focus",
          "Grab the keyboard(Windows/Logo key will be handled by aiwnios)"),
      arg_verify_code = arg_lit0(
          "V", "verify-code",
          "Run the AIR verifier on every compiled function (off by default)."),
      arg_boot_opt_level =
          arg_str0(NULL, "boot-opt-level", "<level>",
                   "AIR opt level for the bootstrap compiler: none, "
                   "speed, speed_and_size (default speed_and_size)."),
      arg_jit_opt_level =
          arg_str0(NULL, "jit-opt-level", "<level>",
                   "AIR opt level for runtime JIT: none, speed, "
                   "speed_and_size (default speed)."),
      arg_no_debug = arg_lit0(
          "d", "user-debugger",
          "Faults will be handled by an external debugger(such as gdb)."),
      sixty_fps = arg_lit0("6", "60fps", "Run in 60 fps mode."),
      arg_cmd_line = arg_lit0("c", NULL, "Run in command line mode(dumb)."),
      arg_cmd_line2 = arg_lit0(
          NULL, "tui", "Run in text mode (command line mode on steroids)."),
      arg_boot_files =
          arg_filen(NULL, NULL, "Command Line Boot files", 0, 100000,
                    "Files to run on  boot in command line mode."),
      arg_s = arg_lit0("s", "sound", "sound in cmdline"),
      arg_fast_fail =
          arg_lit0("F", "fast-fail",
                   "Instantly fail on signals(like segmentation faults)."),
      _arg_end = arg_end(22),
  };
  int64_t errors = arg_parse(argc, argv, argtable);
  if (errors || arg_help->count) {
    if (errors) {
      arg_print_errors(stderr, _arg_end, "aiwnios");
      fprintf(stderr, "Usage: aiwnios\n");
      arg_print_glossary(stderr, argtable, "  %-25s %s\n");
      quit_code = 2;
      exit(2);
    }
    printf("Usage: aiwnios\n");
    arg_print_glossary(stdout, argtable, "  %-25s %s\n");
    quit_code = 0;
    exit(0);
  }
  if (arg_fast_fail->count)
    is_fast_fail = 1;
  // The Cranelift verifier is off by default; `--verify-code` turns it on.
  // AIWN_VERIFY_CODE=1 in the environment forces it on regardless (the dev
  // harnesses set it so a hand-typed command line still gets verified).
  CL_SetVerifyCode(arg_verify_code->count ? 1 : 0);
  // Cranelift opt levels.  --boot-opt-level affects the AOT bootstrap compiler;
  // --jit-opt-level affects code compiled after HCRT2 is loaded.  The defaults
  // in the backend are speed_and_size and speed respectively.
  (void)aiwn_parse_opt_flag(arg_boot_opt_level, 0, "bootstrap");
  (void)aiwn_parse_opt_flag(arg_jit_opt_level, 1, "JIT");
  if (arg_grab->count)
    sdl_window_grab_enable = 1;
  aiwn_open_io_ports();
#ifndef __APPLE__
  void DebuggerBegin(void);
  if (!arg_no_debug->count)
    DebuggerBegin();
#endif
  atexit(&AiwniosBye);
  P(aiwn_daemonize_if_requested(), 0);
  if (arg_asan_enable->count)
    InitBoundsChecker();
  t_drive = aiwn_resolve_default_t_drive();
#if AIWN_ARCH_WASM
  aiwn_wasm_run_mode = arg_bootstrap_bin->count == 0;
#endif
  if (!(arg_cmd_line->count || arg_bootstrap_bin->count)) {
    InitSound();
    if (0 > SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
      const char *p = SDL_GetError();
      if (!p)
        p = "???";
      int64_t l = snprintf(NULL, 0, "Failed to init SDL(%s)", p);
      char buf[l + 1];
      sprintf(buf, "Failed to init SDL(%s)", p);
      aiwn_sdl_error_box(buf);
      quit_code = EXIT_FAILURE;
      exit(EXIT_FAILURE);
    }
    user_ev_num = SDL_RegisterEvents(1);
#if AIWN_ARCH_WASM
    /* Start the shared-memory IRQ clock before Boot(): HolyC's early time
     * reads must see a live word, not a zero that never advances. */
    pthread_once(&aiwn_clock_once, aiwn_clock_start);
    DrawWindowNew();
    Boot(NULL);
    /* JSPI: drive the loop from JS so EMMainLoop is called through a
       promise-capable entry; emscripten_set_main_loop uses a plain dynCall
       that cannot suspend. */
    AiwnWasmStartMainLoop();
    return 0;
#else
    // This is ok,ask nroot why if you care to know
#  if AIWN_ARCH_E2K
    AiwnE2kBoot(Boot, 1);
#  else
    /* Snapshot the process's initial allowed CPU mask before Core 0's thread
     * pins itself in threadrt(); otherwise Boot() would observe mp_cnt == 1
     * and spawned worker cores would inherit Core 0's 1-CPU mask. */
    (void)mp_cnt();
    SpawnCore(&Boot, argv[0], 0);
#  endif
    InputLoop(&quit);
#endif
  } else {
    if (arg_s->count)
      InitSound();
#if AIWN_ARCH_E2K
    AiwnE2kBoot(Boot, 0);
#else
    Boot((int64_t *)argv[0]);
#endif
  }
  AiwniosBye(); // My RISCV(and presumably others) dont like atexit with
                // SDL_QUIT
  arg_freetable(argtable, ARRAY_LEN(argtable));
  return quit_code;
}
