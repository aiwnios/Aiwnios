#include "aiwn_arch.h"
#define SDL_MAIN_HANDLED 1
#if defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT && !AIWN_ARCH_WASM
#  define EMSCRIPTEN_KEEPALIVE
#endif
#define AIWN_BOOTSTRAP
#define AIWNIOS_TESTS
#include <stdatomic.h>

#include "argtable3.h"
#if defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT && !AIWN_ARCH_WASM
#  include "aiwn_wasm.h"
#  include "aiwn_wasm_bundle.h"
#endif
#include "aiwn_arch.h"
#if AIWN_ARCH_E2K
#  include "e2k_runtime.h"
#  include "vendor/air/src/e2k_decode.h"
#endif
#include "aiwn_asm.h"
#include "aiwn_except.h"
#include "aiwn_fs.h"
#include "aiwn_lexparser.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include "aiwn_pgo.h"
#include "air/abi_profile.h"
#include "aiwn_que.h"
#include "aiwn_ui.h"
#include "aiwn_sock.h"
#if AIWN_ARCH_WASM
#  include "aiwn_wasm.h"
#  include "aiwn_wasm_bundle.h"
#endif
#include "aiwn_backend.h"
#include "backend/aot_inline_bridge.h"
#include "backend/jvm_bridge.h"
#include "hc_ir_mirror.h" // Stage 0 IR handoff descriptor
extern int64_t __HC_DirectHandoff(HcHandoffMeta *);
#include "isocline.h"
#if !AIWN_ARCH_WASM
// On Linux this suppresses immintrin.h (its AVX types clash with the
// compiler's own use of them here).  mingw's SDL headers include x86intrin.h,
// which needs those AVX types, so the define must not leak into Windows.
#  if !defined(_WIN32) && !defined(WIN32)
#    define _IMMINTRIN_H_INCLUDED
#  endif
#  include <SDL2/SDL.h>
#else
#  include <SDL2/SDL.h>
#  include <emscripten.h>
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
#if defined(__linux__) && !defined(__EMSCRIPTEN__)
#  include <sys/syscall.h>
#endif
#include <time.h>
#include <unistd.h>
#ifdef AIWN_JVM_EMBED
#include <asm/prctl.h>
#include <pthread.h>
#include <sys/syscall.h>
#endif
#ifndef _WIN64
#  include <sys/resource.h>
#endif
void InputLoop(void *ul);
extern CHashTable *glbl_table;
extern int64_t user_ev_num;
#if defined(WIN32) || defined(_WIN32)
#  include <windows.h>
#  include <bcrypt.h>
#  include <shlobj.h>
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
#ifdef _WIN64
#  include <processthreadsapi.h>
#endif
typedef union {
  double d;
  uint64_t i;
} dbl2u64;

int64_t sdl_window_grab_enable = 0;
static _Thread_local int embedded_compiler;
struct arg_lit *arg_help, *arg_asan_enable,
    *sixty_fps, *arg_cmd_line, *arg_cmd_line2 = NULL, *arg_fork, *arg_no_debug,
                               *arg_grab, *arg_fast_fail, *arg_s,
                               *arg_verify_code, *arg_bootstrap_bin;
struct arg_str *arg_boot_opt_level, *arg_jit_opt_level, *arg_mount;
struct arg_file *arg_t_dir, *arg_host_dir, *arg_boot_files, *arg_pidfile;
static struct arg_end *_arg_end;

#ifdef AIWNIOS_TESTS
// Import PrintI first
static void PrintI(char *str, int64_t i) {
  printf("%s:%lld\n", str, (long long)i);
}

static void PrintF(char *str, double f) {
  printf("%s:%lf\n", str, f);
}
static void STK_PrintI(int64_t *stk) {
  PrintI((char *)stk[0], stk[1]);
}
static int64_t STK_PrintF(int64_t *stk) {
  PrintF(((char **)stk)[0], ((double *)stk)[1]);
  return 0;
}

static int64_t STK_DolDocDumpIR(int64_t *stk) {
  int64_t len = 0, ir_cnt, idx;
  CCmpCtrl *cctrl = (CCmpCtrl *)(stk[2]);
  CCodeCtrl *cc = cctrl->code_ctrl;
  CIRNode *c, **array;
  ir_cnt = 0;
  for (c = CIR_First(cc); c != CIR_HEAD_NODE(cc); c = ICFwd(cc, c)) {
    ir_cnt++;
  }
  array = A_MALLOC(ir_cnt * sizeof(void *), NULL);
  idx = 0;
  // REVERSE polish notation
  for (c = CIR_First(cc); c != CIR_HEAD_NODE(cc); c = ICFwd(cc, c)) {
    array[ir_cnt - ++idx] = c;
  }
  for (idx = 0; idx != ir_cnt; idx++)
    len = DolDocDumpIR(cc, (char *)stk[0], len, array[idx]);
  A_FREE(array);
  return len;
}
static void ExitAiwnios(int64_t *);
static void PrsAddSymbolImpl(char *name, void *ptr, int64_t arity, int64_t ret_void) {
#if AIWN_ARCH_E2K
  // The binding creates the thunk, so its result kind must be known first.
  AiwnE2kRegisterCImport(ptr, ret_void);
#endif
  PrsBindCSymbol(name, (int64_t (*)(int64_t *))ptr, arity);
#if AIWN_ARCH_WASM
  AiwnWasmRegisterCImport(ptr, name, arity, 0, ret_void);
#endif
}
/* The wasm FFI trampoline must call each STK_* wrapper through a function
 * pointer with the *exact* wasm signature: a void-returning wrapper called as
 * i64-returning traps with "function signature mismatch".  Capture the real
 * return type at registration time rather than guessing at dispatch time. */
#define PrsAddSymbol(name, ptr, arity)                                        \
  PrsAddSymbolImpl((name), (void *)(ptr), (arity),                            \
                   (__builtin_types_compatible_p(__typeof__(ptr),            \
                                                 void (int64_t *)) ||         \
                    __builtin_types_compatible_p(__typeof__(ptr),            \
                                                 void (*)(int64_t *))))
static void PrsAddSymbolNaked(char *name, void *ptr, int64_t arity) {
#if !AIWN_ARCH_WASM
  if (ptr && Fs && Fs->code_heap)
    ptr = CL_MakeNearJumpStub(Fs->code_heap, ptr);
#endif
  PrsBindCSymbolNaked(name, ptr, arity);
#if AIWN_ARCH_WASM
  AiwnWasmRegisterCImport(ptr, name, arity, 1, 0);
#endif
}

#endif

static double Pow10(double d) {
  return pow(10, d);
}

static void *MemSetU16(int16_t *dst, int16_t with, int64_t cnt) {
  for (int64_t i = 0; i < cnt; i++)
    dst[i] = with;
  return dst;
}
static void *MemSetU32(int32_t *dst, int32_t with, int64_t cnt) {
  for (int64_t i = 0; i < cnt; i++)
    dst[i] = with;
  return dst;
}
static void STK_AiwniosSetVolume(int64_t *stk) {
  AiwniosSetVolume(*(double *)stk);
}
static int64_t STK_AiwniosGetVolume(int64_t *stk) {
  dbl2u64 un;
  un.d = AiwniosGetVolume();
  return un.i;
}
static void *MemSetU64(int64_t *dst, int64_t with, int64_t cnt) {
  for (int64_t i = 0; i < cnt; i++)
    dst[i] = with;
  return dst;
}
static int64_t STK_60fps(int64_t *stk) {
  return sixty_fps->count != 0;
}
#if AIWN_ARCH_WASM
#  include <pthread.h>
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
    atomic_store_explicit(&aiwn_wasm_clock_us, elapsed,
                          memory_order_relaxed);
    int64_t *jp = atomic_load_explicit(&aiwn_wasm_jiffies_ptr,
                                       memory_order_acquire);
    if (jp)
      __atomic_store_n(jp, elapsed / 1000, __ATOMIC_RELAXED);
    /* Timer-driven break-check epoch: only arm the single-byte JIT loop poll
     * flag if the main thread has gone >=50 ms without yielding.  Normal
     * 30/60 FPS loops never trigger a JSPI event-loop suspension. */
    int64_t last_y = atomic_load_explicit(&aiwn_wasm_last_yield_us,
                                          memory_order_relaxed);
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
  int64_t theTick, origin;
  clock_gettime(CLOCK_REALTIME, &ts);
  theTick = ts.tv_nsec / 1000;
  theTick += ts.tv_sec * 1000000U;
  origin = atomic_load_explicit(&initial, memory_order_relaxed);
  if (!origin) {
    int64_t expected = 0;
    if (atomic_compare_exchange_strong_explicit(&initial, &expected, theTick,
                                                memory_order_relaxed,
                                                memory_order_relaxed))
      return 0; // this caller established the origin
    origin = expected;
  }
  return theTick - origin;
#endif
}
static int64_t __GetTicks(void) {
  return __GetTicksHP() / 1000;
}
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
  if (AirAbiParseSpec((const char *)(uintptr_t)a[0], &profile) != 0) return -1;
  air_abi_target_reset_profile_stack();
  return air_abi_target_push_profile(&profile);
}
static int64_t STK_AirAbiPush(int64_t *a) {
  AirAbiProfile profile;
  if (AirAbiParseSpec((const char *)(uintptr_t)a[0], &profile) != 0) return -1;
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
#include "holyc_host.h"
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
#if defined(__x86_64__)
static int __iofd_warned;
#  if defined(__FreeBSD__) || defined(__linux__)
static int __iofd = -1, __iofd_errno = -1, __iofd_cur_port = -1;
static char const *__iofd_str;
static void __aiwn_out(uint64_t wut, uint64_t port, uint64_t sz) {
  if (-1 == __iofd) {
    if (__iofd_warned)
      return;
    fprintf(stderr, "Couldn't open %s: %s\n", __iofd_str,
            strerror(__iofd_errno));
    __iofd_warned = 1;
    return;
  }
#    ifdef __linux__
  if ((int64_t)port != __iofd_cur_port) {
    if (lseek(__iofd, port, SEEK_SET) != -1)
      __iofd_cur_port = (int)port;
  }
  ssize_t ignored = write(__iofd, &wut, sz);
  (void)ignored;
#    elif defined(__FreeBSD__)
  ioctl(__iofd, IODEV_PIO,
        &(struct iodev_pio_req){
            .access = IODEV_PIO_WRITE,
            .port = port,
            .width = sz,
            .val = wut,
        });
#    endif
}
static uint64_t __aiwn_in(uint64_t port, uint64_t sz) {
  if (-1 == __iofd) {
    if (__iofd_warned)
      return -1ul;
    fprintf(stderr, "Couldn't open %s: %s\n", __iofd_str,
            strerror(__iofd_errno));
    __iofd_warned = 1;
    return -1ul;
  }
#    ifdef __linux__
  uint64_t res = 0;
  if ((int64_t)port != __iofd_cur_port) {
    if (lseek(__iofd, port, SEEK_SET) != -1)
      __iofd_cur_port = (int)port;
  }
  ssize_t ignored = read(__iofd, &res, sz);
  (void)ignored;
  return res;
#    elif defined(__FreeBSD__)
  // IODEV_PIO_READ
  //     The operation is an "in" type.  A value will be read
  //     from the specified port (retrieved from the port member)
  //     and the result will be stored in the val member.
  //  --man 4 io
  struct iodev_pio_req req = {
      .access = IODEV_PIO_READ,
      .port = port,
      .width = sz,
  };
  ioctl(__iofd, IODEV_PIO, &req);
  return req.val;
#    endif
}
#  else
static void __aiwn_out(uint64_t ul1, uint64_t ul2, uint64_t ul3) {
  (void)ul1;
  (void)ul2;
  (void)ul3;
  if (__iofd_warned)
    return;
  fprintf(stderr, "In/Out not supported on this OS\n");
  __iofd_warned = 1;
}
static uint64_t __aiwn_in(uint64_t ul1, uint64_t ul2) {
  (void)ul1;
  (void)ul2;
  if (__iofd_warned)
    return -1ull;
  fprintf(stderr, "In/Out not supported on this OS\n");
  __iofd_warned = 1;
  return -1ull;
}
#  endif
#  if !AIWN_OS_BSD_WX
static void STK_OutU8(uint64_t *stk) {
  __aiwn_out(stk[1], stk[0], 1);
}
static void STK_OutU16(uint64_t *stk) {
  __aiwn_out(stk[1], stk[0], 2);
}
static void STK_OutU32(uint64_t *stk) {
  __aiwn_out(stk[1], stk[0], 4);
}
static uint64_t STK_InU8(uint64_t *stk) {
  return __aiwn_in(stk[0], 1);
}
static uint64_t STK_InU16(uint64_t *stk) {
  return __aiwn_in(stk[0], 2);
}
static uint64_t STK_InU32(uint64_t *stk) {
  return __aiwn_in(stk[0], 4);
}
#  endif
#  ifdef _WIN32
#    define RepIn(n)                                                           \
      static void STK_RepInU##n(uint64_t *stk) { (void)STK_InU32(stk); }
#    define RepOut(n)                                                          \
      static void STK_RepOutU##n(uint64_t *stk) { (void)STK_InU32(stk); }
#  elif !AIWN_OS_BSD_WX
#    define RepIn(n)                                                           \
      static void STK_RepInU##n(uint64_t *stk) {                               \
        uint64_t port = stk[2], cnt = stk[1];                                  \
        uint##n##_t *buf = (uint##n##_t *)(uintptr_t)stk[0];                   \
        for (uint64_t i = 0; i < cnt; i++)                                     \
          buf[i] = __aiwn_in(port, n / 8) & ((1ull << n) - 1);                 \
      }
#    define RepOut(n)                                                          \
      static void STK_RepOutU##n(uint64_t *stk) {                              \
        uint64_t port = stk[2], cnt = stk[1];                                  \
        uint##n##_t *buf = (uint##n##_t *)(uintptr_t)stk[0];                   \
        for (uint64_t i = 0; i < cnt; i++)                                     \
          __aiwn_out(buf[i] & ((1ull << n) - 1), port, n / 8);                 \
      }
#  else
#    define RepOut(x)
#    define RepIn(x)
#  endif
RepIn(8);
RepIn(16);
RepIn(32);
RepOut(8);
RepOut(16);
RepOut(32);
#  undef RepIn
#  undef RepOut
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
    int64_t rem = len - done;
    ULONG chunk = rem > 0x40000000LL ? 0x40000000UL : (ULONG)rem;
    if (!BCRYPT_SUCCESS(BCryptGenRandom(NULL, (PUCHAR)(dst + done), chunk,
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
      return 0;
    done += (int64_t)chunk;
  }
  return 1;
#elif (defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || \
       defined(__NetBSD__)) && !defined(__EMSCRIPTEN__)
  arc4random_buf(dst, (size_t)len);
  return 1;
#else
  int64_t done = 0;
#  if defined(__linux__) && !defined(__EMSCRIPTEN__) && defined(SYS_getrandom)
  static _Atomic int getrandom_ok = 1;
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
    if (done == len)
      return 1;
  }
#  endif
  static _Thread_local int urandom_fd = -1;
  if (urandom_fd < 0)
    urandom_fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (urandom_fd < 0)
    return 0;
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
  if (!buf || sz < 0)
    return 0;
  if (!sz)
    return 1;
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
int64_t UnixNow(void) {
  return (int64_t)time(NULL);
}
static double Arg(double x, double y) {
  return atan2(y, x);
}
static char *AiwniosGetClipboard(void) {
  char *has, *ret;
#if AIWN_ARCH_WASM
  int64_t len = AiwnWasmGetClipboard(NULL, 0);
  if (len >= 0) {
    ret = A_MALLOC(len + 1, NULL);
    if (!ret)
      return A_STRDUP("", NULL);
    AiwnWasmGetClipboard(ret, len + 1);
    return ret;
  }
#endif
  if (!SDL_HasClipboardText())
    return A_STRDUP("", NULL);
  has = SDL_GetClipboardText();
  if (!has)
    return A_STRDUP("", NULL);
  ret = A_STRDUP(has, NULL);
  SDL_free(has);
  return ret;
}
static void AiwniosSetClipboard(char *c) {
  if (c) {
    SDL_SetClipboardText(c);
#if AIWN_ARCH_WASM
    AiwnWasmSetClipboard(c);
#endif
  }
}

static void TaskContextSetRIP(int64_t *ctx, void *p) {
#if defined(_M_ARM64) || defined(__aarch64__)
  ctx[12] = (int64_t)p;
#else
  ctx[0] = (int64_t)p;
#endif
}

static void STK_TaskContextSetRIP(int64_t *stk) {
  TaskContextSetRIP((int64_t *)(stk[0]), (void *)stk[1]);
}

static int64_t STK_AIWNIOS_makecontext(int64_t *stk) {
  return AIWNIOS_makecontext((void *)stk[0], (void *)stk[1], (void *)stk[2]);
}

static void STK___HC_SetAOTRelocBeforeRIP(int64_t *stk) {
  __HC_SetAOTRelocBeforeRIP((void *)stk[0], (int64_t)stk[1]);
}

static void STK___HC_CodeMiscIsUsed(int64_t *stk) {
  __HC_CodeMiscIsUsed((CCodeMisc *)stk[0]);
}

static int64_t STK_AiwniosSetClipboard(int64_t *stk) {
  AiwniosSetClipboard((char *)stk[0]);
  return 0;
}

static int64_t STK_AiwniosGetClipboard(int64_t *stk) {
  return (int64_t)AiwniosGetClipboard();
}

static int64_t STK_CmpCtrlDel(int64_t *stk) {
  CmpCtrlDel((CCmpCtrl *)stk[0]);
  return 0;
}

_Static_assert(sizeof(double) == sizeof(uint64_t), "wut");

static int64_t STK_Btc(int64_t *stk) {
  return Btc((void *)stk[0], stk[1]);
}

static int64_t STK_Btr(int64_t *stk) {
  return Btr((void *)stk[0], stk[1]);
}
static int64_t STK_LBtr(int64_t *stk) {
  return LBtr((void *)stk[0], stk[1]);
}
static int64_t STK_LBts(int64_t *stk) {
  return LBts((void *)stk[0], stk[1]);
}
static int64_t STK_Bt(int64_t *stk) {
  return Bt((void *)stk[0], stk[1]);
}
static int64_t STK_LBtc(int64_t *stk) {
  return LBtc((void *)stk[0], stk[1]);
}
static int64_t STK_Bts(int64_t *stk) {
  return Bts((void *)stk[0], stk[1]);
}

static int64_t STK_HeapCtrlInit(int64_t *stk) {
  return (int64_t)HeapCtrlInit((CHeapCtrl *)stk[0], (CTask *)stk[1], stk[2]);
}

static void STK_HeapCtrlDel(int64_t *stk) {
  HeapCtrlDel((CHeapCtrl *)stk[0]);
}

static int64_t STK___AIWNIOS_MAlloc(int64_t *stk) {
  return (int64_t)__AIWNIOS_MAlloc(stk[0], (CTask *)stk[1]);
}
static int64_t STK___AIWNIOS_CAlloc(int64_t *stk) {
  return (int64_t)__AIWNIOS_CAlloc(stk[0], (CTask *)stk[1]);
}

static void STK___HC_ICSetLock(int64_t *stk) {
  __HC_ICSetLock((CIRNode *)(uintptr_t)stk[0]);
}

static int64_t STK___HC_DirectHandoff(int64_t *stk) {
  return __HC_DirectHandoff((HcHandoffMeta *)stk[0]);
}

static void STK___AIWNIOS_Free(int64_t *stk) {
  __AIWNIOS_Free((void *)stk[0]);
}

static int64_t STK_MSize(int64_t *stk) {
  return MSize((void *)stk[0]);
}

static void STK___SleepHP(int64_t *stk) {
  MPSleepHP(stk[0]);
}

static int64_t STK___GetTicksHP(int64_t *stk) {
  return __GetTicksHP();
}

static int64_t STK___AIWNIOS_StrDup(int64_t *stk) {
  return (int64_t)__AIWNIOS_StrDup((char *)stk[0], (void *)stk[1]);
}

static int64_t STK_MemCpy(int64_t *stk) {
  if (stk[2] <= 0)
    return stk[0];
  return (int64_t)(uintptr_t)memmove((void *)(uintptr_t)stk[0],
                                     (const void *)(uintptr_t)stk[1],
                                     (size_t)stk[2]);
}

static int64_t STK_MemSet(int64_t *stk) {
  if (stk[2] <= 0)
    return stk[0];
  return (int64_t)(uintptr_t)memset((void *)(uintptr_t)stk[0], (int)stk[1],
                                    (size_t)stk[2]);
}

static int64_t STK_MemSetU16(int64_t *stk) {
  return (int64_t)MemSetU16((void *)stk[0], stk[1], stk[2]);
}

static int64_t STK_MemSetU32(int64_t *stk) {
  return (int64_t)MemSetU32((void *)stk[0], stk[1], stk[2]);
}

static int64_t STK_MemSetU64(int64_t *stk) {
  return (int64_t)MemSetU64((void *)stk[0], stk[1], stk[2]);
}

static int64_t STK_MemSetI64(int64_t *stk) {
  return (int64_t)MemSetU64((void *)stk[0], stk[1], stk[2]);
}

static int64_t STK_StrLen(int64_t *stk) {
  return strlen((char *)stk[0]);
}

static int64_t STK_StrCmp(int64_t *stk) {
  // dont cast, sign extend
  return strcmp((char *)stk[0], (char *)stk[1]);
}

static int64_t STK_StrCpy(int64_t *stk) {
  return (int64_t)memmove((char *)stk[0], (char *)stk[1],
                          strlen((char *)stk[1]) + 1);
}

static int64_t STK_StrNCmp(int64_t *stk) {
  return __builtin_strncmp((char *)stk[0], (char *)stk[1], (size_t)stk[2]);
}

static int64_t STK_StrICmp(int64_t *stk) {
  return __builtin_strcasecmp((char *)stk[0], (char *)stk[1]);
}

static int64_t STK_StrNICmp(int64_t *stk) {
  return __builtin_strncasecmp((char *)stk[0], (char *)stk[1], (size_t)stk[2]);
}

static int64_t STK_StrMatch(int64_t *stk) {
  return (int64_t)__builtin_strstr((char *)stk[1], (char *)stk[0]);
}

static int64_t STK_StrIMatch(int64_t *stk) {
#ifndef _WIN64
  return (int64_t)(uintptr_t)strcasestr((char *)stk[1], (char *)stk[0]);
#else
  // SDL forces UTF8,so roll our own
  char *heystack = (char *)stk[1], *needle = (char *)stk[0];
  int64_t i = 0, len = strlen(needle), len2 = strlen(heystack);
  if (len > len2)
    return 0;
  for (i = 0; i <= len2 - len; i++)
    if (!__builtin_strncasecmp(needle, heystack + i, len))
      return (int64_t)(uintptr_t)(heystack + i);
  return 0;
#endif
}
/* Bootstrap can rely on the runtime's fixed host string-import ABI, but
 * not on arbitrary HolyC functions with the same spelling. Match the actual
 * registered implementation, rejecting shadowing or missing bindings. */
static int bootstrap_read_only_import(const char *name) {
  if (!name || !Fs || !Fs->hash_table) return 0;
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
  for (size_t i = 0; i < sizeof map / sizeof *map; i++) {
    if (strcmp(name, map[i].name)) continue;
    CHash *sym = HashFind((char *)name, Fs->hash_table,
                         HTT_FUN | HTT_GLBL_VAR | HTT_EXPORT_SYS_SYM, 1);
    void *expected = map[i].fn;
    if (!sym) return 0;
    if (sym->type & HTT_EXPORT_SYS_SYM)
      return ((CHashExport *)sym)->oval == expected;
    if (sym->type & HTT_FUN) {
      CHashFun *fun = (CHashFun *)sym;
      return (fun->base.flags & CLSF_CIMPORT) && fun->orig_fun_ptr == expected;
    }
    return 0;
  }
  return 0;
}


#if AIWN_ARCH_WASM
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

static int64_t STK_memcmp(int64_t *stk) {
  return (int64_t)memcmp((void *)stk[0], (void *)stk[1], stk[2]);
}

static int64_t STK_Bsf(int64_t *stk) {
  return Bsf(stk[0]);
}
static int64_t STK_Bsr(int64_t *stk) {
  return Bsr(stk[0]);
}

static int64_t STK_DebuggerClientStart(int64_t *s) {
  DebuggerClientStart((void *)(uintptr_t)s[0], (void **)(uintptr_t)s[1]);
  return 0;
}

static int64_t STK_DebuggerClientEnd(int64_t *s) {
  DebuggerClientEnd((void *)(uintptr_t)s[0], s[1]);
  return 0;
}

static void STK_PutS(int64_t *stk) {
  fprintf(stdout, "%s", (char *)stk[0]);
  fflush(stdout);
}

static void STK_PutS2(int64_t *stk) {
  fprintf(stdout, "%s", (char *)stk[0]);
  fflush(stdout);
}

static void STK_SetHolyFs(int64_t *stk) {
  SetHolyFs((void *)stk[0]);
}

static int64_t STK_GetHolyFs(int64_t *stk) {

  return (int64_t)GetHolyFs();
}
static int64_t STK_GetHolyGs(int64_t *stk) {
  return (int64_t)GetHolyGs();
}

static void STK_SpawnCore(int64_t *stk) {
  if (embedded_compiler) return;
  SpawnCore((void *)stk[0], (void *)stk[1], stk[2]);
}

static void STK_MPSleepHP(int64_t *stk) {
  MPSleepHP(stk[0]);
}

static void STK_MPAwake(int64_t *stk) {
  MPAwake(stk[0]);
}

static int64_t STK_mp_cnt(int64_t *stk) {
  if (embedded_compiler) return 1;
  return mp_cnt();
}

static void STK_SetHolyGs(int64_t *stk) {
  SetHolyGs((void *)stk[0]);
}
static int64_t STK___GetTicks(int64_t *stk) {
  return __GetTicks();
}

static void STK___Sleep(int64_t *stk) {
#if AIWN_ARCH_WASM
  AiwnWasmAwake();
#else
  MPSleepHP(stk[0] * 1e3);
#endif
}

#if AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
/* HolyC-visible wrapper for a JSPI task switch (see c/wasm_state.c). */
static int64_t STK_AiwnWasmYield(int64_t *stk) {
  AiwnWasmYield(stk[0], stk[1]);
  return 0;
}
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
static int64_t STK_AiwnWasmPause(int64_t *stk) {
  (void)stk;
  AiwnWasmPause();
  return 0;
}
/* JS self-profiling (Chromium).  The STK_* array ABI carries (buf, cap[,
 * min_hits]); the wrappers suspend the calling JSPI stack until JS settles.
 * The EM_ASYNC_JS functions only exist in the Emscripten build, so the native
 * HCRT-builder build must not compile these wrappers. */
#if AIWN_ARCH_WASM
static int64_t STK_AiwnWasmProfStart(int64_t *stk) {
  return AiwnWasmProfStart(stk[0], stk[1]);
}
static int64_t STK_AiwnWasmProfStop(int64_t *stk) {
  return AiwnWasmProfStop(stk[0], stk[1], stk[2]);
}
#endif
/* Loop-backedge Ctrl+Alt+C delivery. */
static int64_t STK_AiwnWasmBreakCheck(int64_t *stk) {
  (void)stk;
  return AiwnWasmBreakCheck();
}
/* CallerRep(): host stack of generated wasm frames. */
static int64_t STK_AiwnWasmCallStack(int64_t *stk) {
  return AiwnWasmCallStack(stk[0], stk[1]);
}
static int64_t STK_AiwnWasmSymVal(int64_t *stk) {
  return AiwnWasmSymVal((const char *)(uintptr_t)stk[0]);
}
static int64_t STK_AiwnWasmUfIndex(int64_t *stk) {
  return (int64_t)(uintptr_t)AiwnWasmUfIndex(stk[0]);
}
static int64_t STK_AiwnWasmLastModuleBytes(int64_t *stk) {
  (void)stk;
  return (int64_t)(uintptr_t)AiwnWasmLastModuleBytes();
}
static int64_t STK_AiwnWasmBundleBytes(int64_t *stk) {
  size_t len = 0;
  uint8_t *bytes = AiwnWasmBundleBytes(&len);
  if (stk)
    stk[0] = (int64_t)len;
  return (int64_t)(uintptr_t)bytes;
}
static int64_t STK_AiwnWasmDataAlloc(int64_t *stk) {
  return (int64_t)(uintptr_t)AiwnWasmDataAlloc((size_t)stk[0]);
}
static int64_t STK_AiwnWasmDataBase(int64_t *stk) {
  (void)stk;
  return (int64_t)(uintptr_t)AiwnWasmDataBase();
}
static int64_t STK_AiwnWasmDataUsed(int64_t *stk) {
  (void)stk;
  return (int64_t)AiwnWasmDataUsed();
}
static int64_t STK_AiwnWasmDataMark(int64_t *stk) {
  (void)stk;
  AiwnWasmDataMark();
  return 0;
}
static int64_t STK_AiwnWasmDataStart(int64_t *stk) {
  (void)stk;
  return (int64_t)AiwnWasmDataStart();
}
static int64_t STK_CL_AotBundleBegin(int64_t *stk) { (void)stk; CL_AotBundleBegin(); return 0; }
static int64_t STK_CL_AotBundleBase(int64_t *stk) { (void)stk; return (int64_t)CL_AotBundleBase(); }
static int64_t STK_CL_AotBundleFinish(int64_t *stk) {
  size_t len = 0; int nfuncs = 0;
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
static int64_t STK_CL_AotSlotName(int64_t *stk) {
  return (int64_t)(uintptr_t)CL_AotSlotName((int)stk[0]);
}
static int64_t STK_CL_AotSlotAddress(int64_t *stk) {
  return (int64_t)(uintptr_t)CL_AotSlotAddress((int)stk[0]);
}
#endif

static void STK_ImportSymbolsToHolyC(int64_t *stk) {
  ImportSymbolsToHolyC((void *)stk[0]);
}
static void STK_ImportSymbolsToHolyCDirect(int64_t *stk) {
  ImportSymbolsToHolyCDirect((void *)stk[0], (void *)stk[1]);
}

static int64_t STK_IsValidPtr(int64_t *stk) {
#if AIWN_ARCH_WASM
  return 1; // Whoops
#else
  return IsValidPtr((char *)stk[0]);
#endif
}
static void STK___HC_CmpCtrl_SetAOT(int64_t *stk) {
  __HC_CmpCtrl_SetAOT((CCmpCtrl *)stk[0]);
}
static void STK___HC_CmpCtrl_ClearAOT(int64_t *stk) {
  __HC_CmpCtrl_ClearAOT((CCmpCtrl *)stk[0]);
}



static int64_t STK__HC_AsmRelocRegister(int64_t *stk) {
  __HC_AsmRelocRegister((char *)stk[0], (CAsmReloc *)stk[1], stk[2]);
  return 0;
}

// the self-hosted compiler tags each AOT statement compile with its
// enclosing HolyC function name.  Cranelift builds do not link c/backend.c,
// which used to bind this lazily, so bind the same stack wrapper at startup
// in every build.  The name lives in C-only backend_user_data0.
static int64_t STK_CL_AotSetFunName(int64_t *stk) {
  CCmpCtrl *cc = (CCmpCtrl *)(uintptr_t)stk[0];
  const char *name = (const char *)(uintptr_t)stk[1];
  if (!cc)
    return 0;
  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0 =
      (name && *name) ? (int64_t)(uintptr_t)strdup(name) : 0;
  return 0;
}

static int64_t STK_CL_AotAsmRelocCount(int64_t *stk) {
  return CL_AotAsmRelocCount();
}
static int64_t STK_CL_AotAsmRelocAt(int64_t *stk) {
  CL_AotAsmRelocAt(stk[0], (void **)stk[1], (char **)stk[2], (int64_t *)stk[3],
                   (int64_t *)stk[4]);
  return 0;
}















static int64_t STK_SetCaptureMouse(int64_t *stk) {
  SetCaptureMouse(stk[0]);
  return 0;
}












static int64_t STK___HC_CodeMiscStrNew(int64_t *stk) {
  return (int64_t)__HC_CodeMiscStrNew((CCmpCtrl *)stk[0], (char *)stk[1],
                                      stk[2]);
}
static int64_t STK___HC_CodeMiscLabelNew(int64_t *stk) {
  return (int64_t)__HC_CodeMiscLabelNew((CCmpCtrl *)stk[0], (void **)stk[1]);
}
static int64_t STK___HC_CmpCtrlNew(int64_t *stk) {
  return (int64_t)__HC_CmpCtrlNew();
}
static int64_t STK_CL_BackendOwnsOptimizations(int64_t *stk) {
  return CL_BackendOwnsOptimizations(stk[0]);
}
static int64_t STK___HC_CodeCtrlPush(int64_t *stk) {
  return (int64_t)(uintptr_t)__HC_CodeCtrlPush((CCmpCtrl *)(uintptr_t)stk[0]);
}
static int64_t STK___HC_CodeCtrlPop(int64_t *stk) {
  return (int64_t)(uintptr_t)__HC_CodeCtrlPop((CCmpCtrl *)(uintptr_t)stk[0]);
}
static int64_t STK___HC_Compile(int64_t *stk) {
  return (int64_t)(uintptr_t)__HC_Compile(
      (CCmpCtrl *)(uintptr_t)stk[0], (int64_t *)(uintptr_t)stk[1],
      (char **)(uintptr_t)stk[2], (CHeapCtrl *)(uintptr_t)stk[3]);
}

static void STK___HC_ICSetLine(int64_t *stk) {
  __HC_ICSetLine((CIRNode *)(uintptr_t)stk[0], stk[1]);
}

static int64_t STK_Misc_Caller(int64_t *stk) {
  return (int64_t)(uintptr_t)Misc_Caller(stk[0]);
}
static void STK_VFsSetPwd(int64_t *stk) {
  VFsSetPwd((char *)(uintptr_t)stk[0]);
}
static int64_t STK_VFsFileExists(int64_t *stk) {
  return VFsFileExists((char *)(uintptr_t)stk[0]);
}
static int64_t STK_VFsIsDir(int64_t *stk) {
  return VFsIsDir((char *)(uintptr_t)stk[0]);
}
static int64_t STK_VFsFileRead(int64_t *stk) {
  return (int64_t)(uintptr_t)VFsFileRead((char *)(uintptr_t)stk[0],
                                         (int64_t *)(uintptr_t)stk[1]);
}
static int64_t STK_VFsFileWrite(int64_t *stk) {
  return VFsFileWrite((char *)(uintptr_t)stk[0], (char *)(uintptr_t)stk[1],
                      stk[2]);
}
static int64_t STK_VFsDel(int64_t *stk) {
  return VFsDel((char *)(uintptr_t)stk[0]);
}
static int64_t STK_VFsDirMk(int64_t *stk) {
  return VFsDirMk((char *)(uintptr_t)stk[0]);
}
static int64_t STK_VFsBlkRead(int64_t *stk) {
  return VFsFBlkRead((void *)(uintptr_t)stk[0], stk[1] * stk[2], stk[3]);
}
static int64_t STK_VFsBlkWrite(int64_t *stk) {
  return VFsFBlkWrite((void *)(uintptr_t)stk[0], stk[1] * stk[2], stk[3]);
}
static int64_t STK_VFsFOpen(int64_t *stk) {
  return VFsFOpen((char *)(uintptr_t)stk[0], stk[1]);
}
static void STK_VFsFClose(int64_t *stk) {
  VFsFClose(stk[0]);
}
static int64_t STK_VFsFSeek(int64_t *stk) {
  return VFsFSeek(stk[0], stk[1]);
}
static void STK_VFsSetDrv(int64_t *stk) {
  VFsSetDrv(stk[0]);
}
static int64_t STK_VFsDriveMounted(int64_t *stk) {
  return VFsDriveMounted((char)stk[0]);
}
static int64_t STK_VFsUnixTime(int64_t *stk) {
  return VFsUnixTime((char *)(uintptr_t)stk[0]);
}
static int64_t STK_VFsTrunc(int64_t *stk) {
  return VFsTrunc((char *)(uintptr_t)stk[0], stk[1]);
}
static void STK_UpdateScreen(int64_t *stk) {
  UpdateScreen((char *)(uintptr_t)stk[0], stk[1], stk[2], stk[3]);
#if AIWN_ARCH_WASM
  AiwnWasmAwake();
#endif
}
static int64_t STK_VFsFSize(int64_t *stk) {
  return VFsFSize((char *)(uintptr_t)stk[0]);
}
#if AIWN_ARCH_E2K || AIWN_USE_IO_URING || defined(_WIN64)
static int64_t STK_VFsFileInfo(int64_t *stk) {
  return VFsFileInfo((char *)stk[0], (int64_t *)stk[1]);
}
static int64_t STK_VFsDirInfo(int64_t *stk) {
  return (int64_t)VFsDirInfo((int64_t **)stk[0]);
}
static int64_t STK_VFsFReadSized(int64_t *stk) {
  return VFsFileReadSized((char *)stk[0], (int64_t *)stk[1], stk[2]);
}
#endif
static int64_t STK_UnixNow(int64_t *stk) {
  return UnixNow();
}
static void STK_GrPaletteColorSet(int64_t *stk) {
  GrPaletteColorSet(stk[0], stk[1]);
}
static void STK_DrawWindowNew(int64_t *stk) {
#if !AIWN_ARCH_WASM
  DrawWindowNew();
#endif
}
static void STK_SetKBCallback(int64_t *stk) {
  SetKBCallback((void *)(uintptr_t)stk[0]);
}
static void STK_SndFreq(int64_t *stk) {
  SndFreq(stk[0]);
}
static void STK_SetMSCallback(int64_t *stk) {
  SetMSCallback((void *)(uintptr_t)stk[0]);
}
static void STK_InteruptCore(int64_t *stk) {
  InteruptCore(stk[0]);
}
static void STK___HC_CodeMiscInterateThroughRefs(int64_t *stk) {
  __HC_CodeMiscInterateThroughRefs(
      (CCodeMisc *)(uintptr_t)stk[0],
      (void (*)(void *, void *))(uintptr_t)stk[1],
      (void *)(uintptr_t)stk[2]);
}
static int64_t STK___HC_CodeMiscJmpTableNew(int64_t *stk) {
  return (int64_t)(uintptr_t)__HC_CodeMiscJmpTableNew(
      (CCmpCtrl *)(uintptr_t)stk[0], (CCodeMisc *)(uintptr_t)stk[1],
      (void **)(uintptr_t)stk[2], stk[3]);
}

#if AIWN_ARCH_E2K
// One FFI crossing per wide instruction. The byte limit comes from the
// function's text extent, never from an instruction's untrusted length.
static int64_t STK_E2kDecode(int64_t *stk) {
  if (stk[1] < 8) return 0;
  return (int64_t)air_e2k_decode((const uint8_t *)(uintptr_t)stk[0],
                                (size_t)stk[1], (uint64_t *)(uintptr_t)stk[2]);
}

extern int64_t STK_AiwnE2kSlotName(int64_t *stk);
extern int64_t STK_AiwnE2kTextInfo(int64_t *stk);

static void STK_E2kBoundsFail(int64_t *stk) {
  AiwnBoundsFail((void *)(uintptr_t)stk[0], stk[1]);
}
#endif

static int64_t STK_BoundsCheck(int64_t *stk) {
  return (int64_t)(uintptr_t)BoundsCheck((void *)(uintptr_t)stk[0],
                                         (int64_t *)(uintptr_t)stk[1]);
}

// HolyC FFI: CL_SetOptLevel(which, level).  which 0=bootstrap/AOT, 1=runtime
// JIT; level 0=none, 1=speed, 2=speed_and_size.  Returns the previous level.
static int64_t STK_CLSetOptLevel(int64_t *stk) {
  int64_t prev = CL_GetOptLevel((int)stk[0]);
  CL_SetOptLevel((int)stk[0], (int)stk[1]);
  return prev;
}
static int64_t STK_CLGetOptLevel(int64_t *stk) {
  return CL_GetOptLevel((int)stk[0]);
}
static int64_t STK_CLTierGetStats(int64_t *stk) {
  return CL_TierGetStats(stk[0]);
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

static int64_t STK_NetLastError(int64_t *dummy __attribute__((unused))) {
  return NetLastError();
}

static int64_t STK_NetPollForHangup(int64_t *stk) {
  return NetPollForHangup(stk[0], (int64_t *)(uintptr_t)stk[1]);
}

static int64_t STK_NetPoll(int64_t *stk) {
  return NetPoll((int64_t *)(uintptr_t)stk[0], (int64_t *)(uintptr_t)stk[1],
                 (int64_t *)(uintptr_t)stk[2], stk[3], stk[4]);
}

static int64_t STK_NetMuxNew(int64_t *dummy __attribute__((unused))) {
  return (int64_t)(uintptr_t)NetMuxNew();
}

static int64_t STK_NetMuxAdd(int64_t *stk) {
  return NetMuxAdd((struct CNetMux *)(uintptr_t)stk[0], stk[1], stk[2], stk[3]);
}

static int64_t STK_NetMuxMod(int64_t *stk) {
  return NetMuxMod((struct CNetMux *)(uintptr_t)stk[0], stk[1], stk[2], stk[3]);
}

static int64_t STK_NetMuxDel(int64_t *stk) {
  return NetMuxDel((struct CNetMux *)(uintptr_t)stk[0], stk[1]);
}

static int64_t STK_NetMuxWait(int64_t *stk) {
  return NetMuxWait((struct CNetMux *)(uintptr_t)stk[0],
                    (int64_t *)(uintptr_t)stk[1], (int64_t *)(uintptr_t)stk[2],
                    (int64_t *)(uintptr_t)stk[3], stk[4], stk[5]);
}

static void STK_NetMuxFree(int64_t *stk) {
  NetMuxFree((struct CNetMux *)(uintptr_t)stk[0]);
}

static int64_t STK_NetIP4ByHost(int64_t *stk) {
  return NetIP4ByHost((char *)(uintptr_t)stk[0]);
}

static int64_t STK_NetPollForWrite(int64_t *stk) {
  return NetPollForWrite(stk[0], (int64_t *)(uintptr_t)stk[1]);
}

static int64_t STK_NetPollForRead(int64_t *stk) {
  return NetPollForRead(stk[0], (int64_t *)(uintptr_t)stk[1]);
}

static int64_t STK_NetWrite(int64_t *stk) {
  return NetWrite(stk[0], (char *)(uintptr_t)stk[1], stk[2]);
}

static int64_t STK_NetRead(int64_t *stk) {
  return NetRead(stk[0], (char *)(uintptr_t)stk[1], stk[2]);
}

static int64_t STK_NetSendVec(int64_t *stk) {
  return NetSendVec(stk[0], (char **)(uintptr_t)stk[1],
                    (int64_t *)(uintptr_t)stk[2], stk[3]);
}

static int64_t STK_NetShutdown(int64_t *stk) {
  return NetShutdown(stk[0], stk[1]);
}

static void STK_NetClose(int64_t *stk) {
  NetClose(stk[0]);
}

static int64_t STK_NetAccept(int64_t *stk) {
  return NetAccept(stk[0], (struct CNetAddr **)(uintptr_t)stk[1]);
}

static int64_t STK_NetAcceptPeer(int64_t *stk) {
  return NetAcceptPeer(stk[0], (struct CInAddr **)(uintptr_t)stk[1]);
}

static int64_t STK_NetListen(int64_t *stk) {
  return NetListen(stk[0], stk[1]);
}

static int64_t STK_NetBindIn(int64_t *stk) {
  return NetBindIn(stk[0], (struct CNetAddr *)(uintptr_t)stk[1]);
}

static int64_t STK_NetSetOpt(int64_t *stk) {
  return NetSetOpt(stk[0], stk[1], stk[2]);
}

static int64_t STK_NetGetOpt(int64_t *stk) {
  return NetGetOpt(stk[0], stk[1]);
}

static int64_t STK_NetLocalAddr(int64_t *stk) {
  return (int64_t)(uintptr_t)NetLocalAddr(stk[0]);
}

static int64_t STK_NetPeerAddr(int64_t *stk) {
  return (int64_t)(uintptr_t)NetPeerAddr(stk[0]);
}

static int64_t STK_NetUDPBind(int64_t *stk) {
  return NetUDPBind(stk[0], (struct CInAddr *)(uintptr_t)stk[1]);
}

static int64_t STK_DebuggerClientSetGreg(int64_t *stk) {
  DebuggerClientSetGreg((void *)(uintptr_t)stk[0], stk[1], stk[2]);
  return 0;
}

static int64_t STK_NetSocketNew(int64_t *stk) {
  return NetSocketNew(stk[0]);
}
static int64_t STK_NetUDPSocketNew(int64_t *stk) {
  return NetUDPSocketNew(stk[0]);
}

static int64_t STK_NetAddrNew(int64_t *stk) {
  return (int64_t)(uintptr_t)NetAddrNew((char *)(uintptr_t)stk[0], stk[1],
                                        stk[2]);
}

static int64_t STK_AiwniosTUIEnable(int64_t *dummy __attribute__((unused))) {
  AiwniosTUIEnable();
  return 0;
}
static int64_t STK_NetUDPAddrNew(int64_t *stk) {
  return (int64_t)(uintptr_t)NetUDPAddrNew((char *)(uintptr_t)stk[0], stk[1],
                                           stk[2]);
}

static void STK_NetAddrDel(int64_t *stk) {
  NetAddrDel((struct CNetAddr *)(uintptr_t)stk[0]);
}
static int64_t STK_NetConnect(int64_t *stk) {
  return NetConnect(stk[0], (struct CNetAddr *)(uintptr_t)stk[1]);
}
static int64_t STK_NetConnectTimeout(int64_t *stk) {
  return NetConnectTimeout(stk[0], (struct CNetAddr *)(uintptr_t)stk[1], stk[2]);
}
static void STK_MPSetProfilerInt(int64_t *stk) {
  MPSetProfilerInt((void *)(uintptr_t)stk[0], stk[1], stk[2]);
}

static int64_t STK_NetUDPRecvFrom(int64_t *stk) {
  return NetUDPRecvFrom(stk[0], (char *)(uintptr_t)stk[1], stk[2],
                        (struct CInAddr **)(uintptr_t)stk[3]);
}

static int64_t STK_NetUDPSendTo(int64_t *stk) {
  return NetUDPSendTo(stk[0], (char *)(uintptr_t)stk[1], stk[2],
                      (struct CInAddr *)(uintptr_t)stk[3]);
}
static void STK_NetUDPAddrDel(int64_t *stk) {
  NetUDPAddrDel((struct CInAddr *)(uintptr_t)stk[0]);
}

static int64_t STK_VFsDir(int64_t *dummy __attribute__((unused))) {
  char **ass = VFsDir();
  if (!ass)
    return 0;
  int64_t cnt = 0, *ret;
  while (ass[cnt])
    ++cnt;
  ++cnt;
  ret = A_CALLOC(8 * cnt, NULL);
  for (cnt = 0; ass[cnt]; ++cnt)
    ret[cnt] = (int64_t)(uintptr_t)ass[cnt];
  A_FREE(ass);
  return (int64_t)(uintptr_t)ret;
}

static int64_t STK_AiwnIsEmbeddedCompiler(int64_t *unused) {
  (void)unused;
  return embedded_compiler;
}

int64_t IsCmdLineMode(void) {
  if (embedded_compiler) return 1;
  return arg_bootstrap_bin->count != 0 || arg_cmd_line->count != 0;
}
int64_t IsCmdLineMode2(void) {
  if (arg_cmd_line2 == NULL)
    return 0;
  return arg_cmd_line2->count != 0;
}
static int64_t STK_IsCmdLineMode(int64_t *dummy __attribute__((unused))) {
  return IsCmdLineMode();
}

static int64_t STK_IsCmdLineMode2(int64_t *dummy __attribute__((unused))) {
  return IsCmdLineMode2();
}
int64_t STK_TermSize(int64_t *stk) {
  TermSize((int64_t *)(stk[0]), (int64_t *)(stk[1]));
  return 0;
}

static void _freestr(void *p) {
  free(*(void **)p);
}

static int64_t CmdLineGetStr(int64_t *stk) {
#if defined(_WIN32) || defined(WIN32)
  /* On Windows, redirecting stdin from NUL (< /dev/null under MSYS2) yields a
   * FILE_TYPE_CHAR handle for which _isatty(0) is nonzero even though it is
   * not a real console; isocline would spin retrying GetNumberOfConsoleInputEvents.
   * Only invoke ic_readline when stdin is a genuine console handle. */
  DWORD con_mode = 0;
  HANDLE h_in = GetStdHandle(STD_INPUT_HANDLE);
  if (h_in == INVALID_HANDLE_VALUE || !GetConsoleMode(h_in, &con_mode)) {
    char buf[4096];
    if (!fgets(buf, (int)sizeof(buf), stdin)) {
      int64_t rc = 0;
      ExitAiwnios(&rc);
      return 0;
    }
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
      buf[--len] = '\0';
    return (int64_t)(uintptr_t)A_STRDUP(buf, 0);
  }
#endif
  char __attribute__((cleanup(_freestr))) *s =
      ic_readline((const char *)(uintptr_t)*stk);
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
#endif
  return (int64_t)(uintptr_t)arg_boot_files->filename;
}
int64_t CmdLineBootFileCnt(int64_t *dummy __attribute__((unused))) {
#if AIWN_ARCH_WASM
  return 0;
#endif
  return arg_boot_files->count;
}
static int64_t STK_WriteProtectMemCpy(int64_t *stk) {
  char *ptr = (void *)stk[0];
  int64_t r = (int64_t)WriteProtectMemCpy(ptr, (char *)stk[1], stk[2]);
#if defined(__APPLE__)
  sys_icache_invalidate(ptr, stk[2]);
#else
  AIWN_CLEAR_CACHE(ptr, (char *)ptr + stk[2]);
#endif
  return r;
}
static int64_t is_fast_fail = 0;
int64_t IsFastFail(void) {
  return is_fast_fail;
}
int64_t STK_IsFastFail(int64_t *dummy __attribute__((unused))) {
  return IsFastFail();
}

static void RegisterBootSymbolsOnce(void) {
  PrsAddSymbol("DolDocDumpIR", STK_DolDocDumpIR, 3);
  PrsAddSymbol("ScreenUpdateInProgress", ScreenUpdateInProgress, 0);
  PrsAddSymbol("SetVolume", STK_AiwniosSetVolume, 1);
  PrsAddSymbol("GetVolume", STK_AiwniosGetVolume, 0);
  PrsAddSymbol("CmdLineBootFiles", CmdLineBootFiles, 0);
  PrsAddSymbol("CmdLineBootFileCnt", CmdLineBootFileCnt, 0);
  PrsAddSymbol("CmdLineGetStr", CmdLineGetStr, 1);
  PrsAddSymbol("MPSetProfilerInt", STK_MPSetProfilerInt, 3);
  PrsAddSymbol("BoundsCheck", STK_BoundsCheck, 2);
  PrsAddSymbol("CL_SetOptLevel", STK_CLSetOptLevel, 2);
  PrsAddSymbol("CL_GetOptLevel", STK_CLGetOptLevel, 1);
  PrsAddSymbol("CL_TierGetStats", STK_CLTierGetStats, 1);
  PrsAddSymbol("CL_TierLookup", STK_CLTierLookup, 4);
#if AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
  PrsAddSymbol("TaskContextSetRIP", STK_AiwnWasmTaskContextSetRIP, 2);
  PrsAddSymbol("TaskContextGetRIP", AiwnWasmTaskContextGetRIP, 1);
  PrsAddSymbol("TaskContextGetRBP", AiwnWasmTaskContextGetRBP, 1);
  PrsAddSymbol("MakeContext", STK_AiwnWasmMakeContext, 3);
  PrsAddSymbol("AiwnWasmYield", STK_AiwnWasmYield, 2);
  PrsAddSymbol("AiwnWasmPause", STK_AiwnWasmPause, 0);
  PrsAddSymbol("AiwnWasmLastModuleBytes", STK_AiwnWasmLastModuleBytes, 0);
  PrsAddSymbol("AiwnWasmBundleBytes", STK_AiwnWasmBundleBytes, 1);
  PrsAddSymbol("AiwnWasmDataAlloc", STK_AiwnWasmDataAlloc, 1);
  PrsAddSymbol("AiwnWasmDataBase", STK_AiwnWasmDataBase, 0);
  PrsAddSymbol("AiwnWasmDataUsed", STK_AiwnWasmDataUsed, 0);
  PrsAddSymbol("AiwnWasmDataMark", STK_AiwnWasmDataMark, 0);
  PrsAddSymbol("AiwnWasmDataStart", STK_AiwnWasmDataStart, 0);
#if AIWN_ARCH_WASM
  /* JS self-profiling: EM_ASYNC_JS wrappers exist only in the browser
     build; the native HCRT builder must not bind these symbols. */
  PrsAddSymbol("AiwnWasmProfStart", STK_AiwnWasmProfStart, 2);
  PrsAddSymbol("AiwnWasmProfStop", STK_AiwnWasmProfStop, 3);
  PrsAddSymbol("AiwnWasmCallStack", STK_AiwnWasmCallStack, 2);
  PrsAddSymbol("AiwnWasmBreakCheck", STK_AiwnWasmBreakCheck, 0);
  PrsAddSymbol("AiwnWasmSymVal", STK_AiwnWasmSymVal, 1);
  PrsAddSymbol("AiwnWasmUfIndex", STK_AiwnWasmUfIndex, 1);
#endif
  PrsAddSymbol("CL_AotBundleBegin", STK_CL_AotBundleBegin, 0);
  PrsAddSymbol("CL_AotBundleFinish", STK_CL_AotBundleFinish, 2);
  PrsAddSymbol("CL_AotBundleBase", STK_CL_AotBundleBase, 0);
  PrsAddSymbol("CL_AotFuncCount", STK_CL_AotFuncCount, 0);
  PrsAddSymbol("CL_AotFuncName", STK_CL_AotFuncName, 1);
  PrsAddSymbol("CL_AotFuncIndex", STK_CL_AotFuncIndex, 1);
  PrsAddSymbol("CL_AotSlotReset", STK_CL_AotSlotReset, 0);
  PrsAddSymbol("CL_AotSlotCount", STK_CL_AotSlotCount, 0);
  PrsAddSymbol("CL_AotSlotName", STK_CL_AotSlotName, 1);
  PrsAddSymbol("CL_AotSlotAddress", STK_CL_AotSlotAddress, 1);
#else
  PrsAddSymbol("TaskContextSetRIP", STK_TaskContextSetRIP, 2);
  PrsAddSymbol("MakeContext", STK_AIWNIOS_makecontext, 3);
#  if AIWN_ARCH_E2K
  PrsAddSymbolNaked("AiwnE2kTaskSave", AiwnE2kTaskSave, 1);
  PrsAddSymbol("AiwnE2kTaskRestore", AiwnE2kTaskRestore, 3);
  PrsAddSymbol("AiwnE2kNativeName", STK_AiwnE2kNativeName, 2);
#  endif
#endif
  PrsAddSymbol("__HC_AsmRelocRegister", STK__HC_AsmRelocRegister, 3);
#ifdef AIWN_HAVE_ASSEMBLAIR
  PrsAddSymbol("__HC_AsmEncodeNative", STK_AsmEncodeNative, 6);
  PrsAddSymbol("__HC_AsmVerifyNative", STK_AsmVerifyNative, 3);
  PrsAddSymbol("__HC_AsmVerifyNativeFpr", STK_AsmVerifyNativeFpr, 4);
  PrsAddSymbol("__HC_AsmContractRegister", STK_AsmContractRegister, 3);
  PrsAddSymbol("__HC_AsmCheckInline", STK_AsmCheckInline, 4);
  PrsAddSymbol("__HC_AsmInlineEmit", STK_AsmInlineEmit, 8);
#endif
  PrsAddSymbol("CL_AotSetFunName", STK_CL_AotSetFunName, 2);
  PrsAddSymbol("CL_AirInlineScope", AiwnAotInlineScope, 2);
  PrsAddSymbol("CL_JvmModuleScope", AiwnJvmModuleScope, 2);
  PrsAddSymbol("CL_JvmModuleGlobal", AiwnJvmModuleGlobal, 4);
  PrsAddSymbol("AiwnIsEmbeddedCompiler", STK_AiwnIsEmbeddedCompiler, 0);
  PrsAddSymbol("CL_AotAsmRelocCount", STK_CL_AotAsmRelocCount, 0);
  PrsAddSymbol("CL_AotAsmRelocAt", STK_CL_AotAsmRelocAt, 5);
  PrsAddSymbol("__HC_SetAOTRelocBeforeRIP", STK___HC_SetAOTRelocBeforeRIP, 2);
  PrsAddSymbol("__HC_CodeMiscIsUsed", STK___HC_CodeMiscIsUsed, 1);
  PrsAddSymbol("AiwniosSetClipboard", STK_AiwniosSetClipboard, 1);
  PrsAddSymbol("AiwniosGetClipboard", STK_AiwniosGetClipboard, 0);
  PrsAddSymbol("__HC_CmpCtrlDel", STK_CmpCtrlDel, 1);
  // Direct native C ABI registration for all 17 F64 math imports: zero STK_*
  // wrapper or CL_MakeFFIThunk trampoline overhead on direct or indirect calls.
  PrsAddSymbolNaked("Cos", (void *)(double (*)(double))cos, 1);
  PrsAddSymbolNaked("Sin", (void *)(double (*)(double))sin, 1);
  PrsAddSymbolNaked("Tan", (void *)(double (*)(double))tan, 1);
  PrsAddSymbolNaked("Arg", (void *)(double (*)(double, double))Arg, 2);
  PrsAddSymbolNaked("ACos", (void *)(double (*)(double))acos, 1);
  PrsAddSymbol("IsFastFail", STK_IsFastFail, 0);
  PrsAddSymbolNaked("ASin", (void *)(double (*)(double))asin, 1);
  PrsAddSymbolNaked("ATan", (void *)(double (*)(double))atan, 1);
  PrsAddSymbolNaked("Exp", (void *)(double (*)(double))exp, 1);
  PrsAddSymbol("Btc", STK_Btc, 2);
  PrsAddSymbol("HeapCtrlInit", STK_HeapCtrlInit, 3);
  PrsAddSymbol("HeapCtrlDel", STK_HeapCtrlDel, 1);
  PrsAddSymbol("__MAlloc", STK___AIWNIOS_MAlloc, 2);
  PrsAddSymbol("__CAlloc", STK___AIWNIOS_CAlloc, 2);
  PrsAddSymbol("Free", STK___AIWNIOS_Free, 1);
  PrsAddSymbol("__HC_ICSetLock", STK___HC_ICSetLock, 1);
  PrsAddSymbol("__HC_DirectHandoff", STK___HC_DirectHandoff, 1);
  if (!arg_bootstrap_bin->count) {
    PrsAddSymbol("AirAbiSet", STK_AirAbiSet, 1);
    PrsAddSymbol("AirAbiPush", STK_AirAbiPush, 1);
    PrsAddSymbol("AirAbiPop", STK_AirAbiPop, 0);
    PrsAddSymbol("AirAbiCurrent", STK_AirAbiCurrent, 0);
    PrsAddSymbol("AirAbiReset", STK_AirAbiReset, 0);
  }
  PrsAddSymbol("MSize", STK_MSize, 1);
  PrsAddSymbol("__SleepHP", STK___SleepHP, 1);
  PrsAddSymbol("__GetTicksHP", STK___GetTicksHP, 0);
  PrsAddSymbol("__StrNew", STK___AIWNIOS_StrDup, 2);
#define X(a, b) PrsAddSymbol(#a, STK_##a, b)
#define AIWN_MEMORY(name, arity, ...) X(name, arity);
#include "guest_memory.inc"
#undef AIWN_MEMORY
#if defined(__x86_64__) && !AIWN_OS_BSD_WX
  X(OutU8, 2);
  X(OutU16, 2);
  X(OutU32, 2);
  X(RepOutU8, 3);
  X(RepOutU16, 3);
  X(RepOutU32, 3);
  X(InU8, 1);
  X(InU16, 1);
  X(InU32, 1);
  X(RepInU8, 3);
  X(RepInU16, 3);
  X(RepInU32, 3);
#endif
#undef X
  PrsAddSymbolNaked("Log10", (void *)(double (*)(double))log10, 1);
  PrsAddSymbolNaked("Log2", (void *)(double (*)(double))log2, 1);
  PrsAddSymbolNaked("Pow10", (void *)(double (*)(double))Pow10, 1);
  PrsAddSymbolNaked("Pow", (void *)(double (*)(double, double))pow, 2);
  PrsAddSymbol("PrintI", STK_PrintI, 2);
  PrsAddSymbol("PrintF", STK_PrintF, 2);
  PrsAddSymbolNaked("Round", (void *)(double (*)(double))round, 1);
  PrsAddSymbolNaked("Ln", (void *)(double (*)(double))log, 1);
  PrsAddSymbolNaked("Floor", (void *)(double (*)(double))floor, 1);
  PrsAddSymbolNaked("Ceil", (void *)(double (*)(double))ceil, 1);
  PrsAddSymbolNaked("Sqrt", (void *)(double (*)(double))sqrt, 1);
  // Raw SysV helpers used by AIR-generated AOT code. These are named
  // explicitly so the HCRT module loader can relocate them.
  PrsAddSymbolNaked("CL_Sin", (void *)CL_Sin, 1);
  PrsAddSymbolNaked("CL_Cos", (void *)CL_Cos, 1);
  PrsAddSymbolNaked("CL_Tan", (void *)CL_Tan, 1);
  PrsAddSymbolNaked("CL_Atan", (void *)CL_Atan, 1);
  PrsAddSymbolNaked("CL_Pow", (void *)CL_Pow, 2);
  PrsAddSymbolNaked("CL_IsFFIThunk", (void *)CL_IsFFIThunk, 1);
#if AIWN_ARCH_E2K
  PrsAddSymbol("AiwnE2kDecode", STK_E2kDecode, 3);
  // AIR emits symbolic references to these libc operations in AOT code.
  PrsAddSymbolNaked("__air_e2k_memmove", (void *)memmove, 3);
  PrsAddSymbolNaked("__air_e2k_memset", (void *)memset, 3);
  PrsAddSymbolNaked("__air_e2k_memcmp", (void *)memcmp, 3);
#endif
#if AIWN_ARCH_E2K
  PrsAddSymbol("AiwnE2kSlotName", STK_AiwnE2kSlotName, 1);
  PrsAddSymbol("AiwnE2kTextInfo", STK_AiwnE2kTextInfo, 4);
#endif
  PrsAddSymbol("MemCmp", STK_memcmp, 3);
  PrsAddSymbol("Bt", STK_Bt, 2);
  PrsAddSymbol("LBtc", STK_LBtc, 2);
  PrsAddSymbol("LBts", STK_LBts, 2);
  PrsAddSymbol("LBtr", STK_LBtr, 2);
  PrsAddSymbol("Bts", STK_Bts, 2);
  PrsAddSymbol("Btr", STK_Btr, 2);
  PrsAddSymbol("Bsf", STK_Bsf, 1);
  PrsAddSymbol("Bsr", STK_Bsr, 1);
  PrsAddSymbol("DbgPutS", STK_PutS, 1);
  PrsAddSymbol("PutS", STK_PutS, 1);
  PrsAddSymbol("PutS2", STK_PutS2, 1);
  PrsAddSymbol("SetFs", STK_SetHolyFs, 1);
  PrsAddSymbol("Fs", STK_GetHolyFs, 0);
  PrsAddSymbol("WriteProtectMemCpy", STK_WriteProtectMemCpy, 3);
#if AIWN_ARCH_WASM
  PrsAddSymbolNaked("GetRBP", &AiwnWasmTaskContextGetFP, 0);
#else
  PrsAddSymbolNaked("GetRBP", &Misc_BP, 0);
#endif
  // __Fs and __Gs are special: store the address of the TLS slot directly.
  PrsAddSymbolNaked("__Fs", NULL, 0);
#if !AIWN_ARCH_WASM
  ((CHashExport *)HashFind("__Fs", Fs->hash_table, HTT_EXPORT_SYS_SYM, 1))
      ->val = GetHolyFsPtr();
  PrsAddSymbolNaked("__Gs", NULL, 0);
  ((CHashExport *)HashFind("__Gs", Fs->hash_table, HTT_EXPORT_SYS_SYM, 1))
      ->val = GetHolyGsPtr();
#endif
  PrsAddSymbol("DebuggerClientSetGreg", STK_DebuggerClientSetGreg, 3);
  PrsAddSymbol("DebuggerClientStart", STK_DebuggerClientStart, 2);
  PrsAddSymbol("DebuggerClientEnd", STK_DebuggerClientEnd, 2);
  PrsAddSymbol("SpawnCore", STK_SpawnCore, 3);
  PrsAddSymbol("MPSleepHP", STK_MPSleepHP, 1);
  PrsAddSymbol("MPAwake", STK_MPAwake, 1);
  PrsAddSymbol("mp_cnt", STK_mp_cnt, 0);
  PrsAddSymbol("Gs", STK_GetHolyGs, 0);
  PrsAddSymbol("SetGs", STK_SetHolyGs, 1);
  PrsAddSymbol("__GetTicks", STK___GetTicks, 0);
  PrsAddSymbol("__Sleep", STK___Sleep, 1);
  PrsAddSymbol("ImportSymbolsToHolyC", STK_ImportSymbolsToHolyC, 1);
  PrsAddSymbol("ImportSymbolsToHolyCDirect", STK_ImportSymbolsToHolyCDirect, 2);
#if AIWN_ARCH_WASM
  PrsAddSymbolNaked("AIWNIOS_SetJmp", NULL, 1);
  PrsAddSymbolNaked("AIWNIOS_LongJmp", NULL, 1);
  PrsAddSymbolNaked("Call", AiwnWasmCall, 1);
  PrsAddSymbolNaked("CallArgs", AiwnWasmCallArgs, 3);
#else
  PrsAddSymbolNaked("AIWNIOS_SetJmp", AIWNIOS_getcontext, 1);
  PrsAddSymbolNaked("AIWNIOS_LongJmp", AIWNIOS_setcontext, 1);
  PrsAddSymbolNaked("Call", TempleOS_Call, 1);
  PrsAddSymbolNaked("CallArgs", TempleOS_CallN, 3);
#endif
  PrsAddSymbol("IsValidPtr", STK_IsValidPtr, 1);
  PrsAddSymbol("__HC_CmpCtrl_SetAOT", STK___HC_CmpCtrl_SetAOT, 1);
  PrsAddSymbol("__HC_CmpCtrl_ClearAOT", STK___HC_CmpCtrl_ClearAOT, 1);
  PrsAddSymbol("__HC_CodeMiscStrNew", STK___HC_CodeMiscStrNew, 3);
  PrsAddSymbol("__HC_CodeMiscLabelNew", STK___HC_CodeMiscLabelNew, 2);
  PrsAddSymbol("__HC_CmpCtrlNew", STK___HC_CmpCtrlNew, 0);
  PrsAddSymbol("CL_BackendOwnsOptimizations", STK_CL_BackendOwnsOptimizations, 1);
  PrsAddSymbol("__HC_CodeCtrlPush", STK___HC_CodeCtrlPush, 1);
  PrsAddSymbol("__HC_CodeCtrlPop", STK___HC_CodeCtrlPop, 1);
  PrsAddSymbol("__HC_Compile", STK___HC_Compile, 4);
  PrsAddSymbol("__HC_CodeMiscJmpTableNew", STK___HC_CodeMiscJmpTableNew, 4);
  PrsAddSymbol("__HC_ICSetLine", STK___HC_ICSetLine, 2);
  PrsAddSymbol("__HC_CodeMiscInterateThroughRefs",
               STK___HC_CodeMiscInterateThroughRefs, 3);
  PrsAddSymbol("Caller", STK_Misc_Caller, 1);
  PrsAddSymbol("VFsSetPwd", STK_VFsSetPwd, 1);
  PrsAddSymbol("VFsExists", STK_VFsFileExists, 1);
  PrsAddSymbol("VFsIsDir", STK_VFsIsDir, 1);
  PrsAddSymbol("VFsFSize", STK_VFsFSize, 1);
#if AIWN_ARCH_E2K || AIWN_USE_IO_URING || defined(_WIN64)
  PrsAddSymbol("VFsFileInfo", STK_VFsFileInfo, 2);
  PrsAddSymbol("VFsDirInfo", STK_VFsDirInfo, 1);
  PrsAddSymbol("VFsFReadSized", STK_VFsFReadSized, 3);
#endif
  PrsAddSymbol("VFsFRead", STK_VFsFileRead, 2);
  PrsAddSymbol("VFsFWrite", STK_VFsFileWrite, 3);
  PrsAddSymbol("VFsDel", STK_VFsDel, 1);
  PrsAddSymbol("VFsDir", STK_VFsDir, 0);
  PrsAddSymbol("VFsDirMk", STK_VFsDirMk, 1);
  PrsAddSymbol("VFsFBlkRead", STK_VFsBlkRead, 4);
  PrsAddSymbol("VFsFBlkWrite", STK_VFsBlkWrite, 4);
  PrsAddSymbol("VFsFOpen", STK_VFsFOpen, 2);
  PrsAddSymbol("VFsFClose", STK_VFsFClose, 1);
  PrsAddSymbol("VFsFSeek", STK_VFsFSeek, 2);
  PrsAddSymbol("VFsSetDrv", STK_VFsSetDrv, 1);
  PrsAddSymbol("VFsDriveMounted", STK_VFsDriveMounted, 1);
  PrsAddSymbol("FUnixTime", STK_VFsUnixTime, 1);
  PrsAddSymbol("FSize", STK_VFsFSize, 1);
  PrsAddSymbol("VFsFTrunc", STK_VFsTrunc, 2);
  PrsAddSymbol("UnixNow", STK_UnixNow, 0);
  PrsAddSymbol("__GrPaletteColorSet", STK_GrPaletteColorSet, 2);
  PrsAddSymbol("DrawWindowNew", STK_DrawWindowNew, 0);
  PrsAddSymbol("UpdateScreen", STK_UpdateScreen, 4);
  PrsAddSymbol("SetKBCallback", STK_SetKBCallback, 1);
  PrsAddSymbol("SndFreq", STK_SndFreq, 1);
  PrsAddSymbol("SetMSCallback", STK_SetMSCallback, 1);
  PrsAddSymbol("InteruptCore", STK_InteruptCore, 1);
  PrsAddSymbol("ExitAiwnios", ExitAiwnios, 1);
  PrsAddSymbol("NetLastError", STK_NetLastError, 0);
  PrsAddSymbol("NetSocketNew", STK_NetSocketNew, 1);
  PrsAddSymbol("NetUDPAddrNew", STK_NetUDPAddrNew, 3);
  PrsAddSymbol("NetUDPSocketNew", STK_NetUDPSocketNew, 1);
  PrsAddSymbol("NetUDPBind", STK_NetUDPBind, 2);
  PrsAddSymbol("NetUDPRecvFrom", STK_NetUDPRecvFrom, 4);
  PrsAddSymbol("NetUDPSendTo", STK_NetUDPSendTo, 4);
  PrsAddSymbol("NetUDPAddrDel", STK_NetUDPAddrDel, 1);
  PrsAddSymbol("NetIP4ByHost", STK_NetIP4ByHost, 1);
  PrsAddSymbol("NetBindIn", STK_NetBindIn, 2);
  PrsAddSymbol("NetListen", STK_NetListen, 2);
  PrsAddSymbol("NetAccept", STK_NetAccept, 2);
  PrsAddSymbol("NetAcceptPeer", STK_NetAcceptPeer, 2);
  PrsAddSymbol("NetShutdown", STK_NetShutdown, 2);
  PrsAddSymbol("NetClose", STK_NetClose, 1);
  PrsAddSymbol("NetRead", STK_NetRead, 3);
  PrsAddSymbol("NetWrite", STK_NetWrite, 3);
  PrsAddSymbol("NetSendVec", STK_NetSendVec, 4);
  PrsAddSymbol("NetSetOpt", STK_NetSetOpt, 3);
  PrsAddSymbol("NetGetOpt", STK_NetGetOpt, 2);
  PrsAddSymbol("NetLocalAddr", STK_NetLocalAddr, 1);
  PrsAddSymbol("NetPeerAddr", STK_NetPeerAddr, 1);
  PrsAddSymbol("NetPollForHangup", STK_NetPollForHangup, 2);
  PrsAddSymbol("NetPollForRead", STK_NetPollForRead, 2);
  PrsAddSymbol("NetPollForWrite", STK_NetPollForWrite, 2);
  PrsAddSymbol("NetPoll", STK_NetPoll, 5);
  PrsAddSymbol("NetMuxNew", STK_NetMuxNew, 0);
  PrsAddSymbol("NetMuxAdd", STK_NetMuxAdd, 4);
  PrsAddSymbol("NetMuxMod", STK_NetMuxMod, 4);
  PrsAddSymbol("NetMuxDel", STK_NetMuxDel, 2);
  PrsAddSymbol("NetMuxWait", STK_NetMuxWait, 6);
  PrsAddSymbol("NetMuxFree", STK_NetMuxFree, 1);
  PrsAddSymbol("NetAddrDel", STK_NetAddrDel, 1);
  PrsAddSymbol("NetAddrNew", STK_NetAddrNew, 3);
  PrsAddSymbol("NetConnect", STK_NetConnect, 2);
  PrsAddSymbol("NetConnectTimeout", STK_NetConnectTimeout, 3);
  PrsAddSymbol("_SixtyFPS", STK_60fps, 0);
  PrsAddSymbol("IsCmdLineMode", STK_IsCmdLineMode, 0);
  PrsAddSymbol("AiwniosTUIEnable", STK_AiwniosTUIEnable, 0);
  PrsAddSymbol("IsCmdLineMode2", STK_IsCmdLineMode2, 0);
  PrsAddSymbol("TermSize", STK_TermSize, 2);
  PrsAddSymbol("AIWNIOS_SetCaptureMouse", STK_SetCaptureMouse, 1);
  PrsAddSymbol("CSPRNG", STK_CSPRNG, 2);
  {
    CHashGlblVar *pgo_sym = A_CALLOC(sizeof(CHashGlblVar), NULL);
    pgo_sym->base.str = A_STRDUP("__aiwn_pgo_counters", NULL);
    pgo_sym->base.type = HTT_GLBL_VAR;
    pgo_sym->data_addr = AiwnPgoCounterArray();
    HashAdd(&pgo_sym->base, Fs->hash_table);
  }
}

static void BootAiwnios(char *bootstrap_text) {
  char *override = embedded_compiler ? NULL : getenv("AIWN_BOOT_OVERRIDE");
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
  void *to_run;
  int old;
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
      to_run = Compile(ccmp, NULL, NULL, ccmp->final_hc);

      old = SetWriteNP(1);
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
static int64_t quit = 0, quit_code = 0;
static const char *t_drive;
static char *loaded_hcrt;
#if AIWN_ARCH_WASM
static char *loaded_hcrt_ptr = NULL;
#endif
static void Boot(int64_t *dummy __attribute__((unused))) {
  int64_t len, size, hcrt_size;
  char *hcrt;
#if AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
  /* The HolyC CTask class is larger than the C mirror and the scheduler
     (c/wasm_state.c) addresses fields up to ~3 KiB; give the boot task room. */
  Fs = calloc(1, 16384);
#else
  Fs = calloc(sizeof(CTask), 1);
#endif
  TaskInit(Fs, NULL, 0);
  char *host_abi;
  {
    /* Heap, not a VLA: t_drive comes from -t/the registry and is unbounded. */
    const char *drive = t_drive ? t_drive : ".";
    size_t bin_len = strlen(drive) + sizeof "/HCRT2.BIN";
    char *bin = malloc(bin_len);
    if (!bin) {
      fprintf(stderr, "aiwnios: out of memory\n");
      exit(1);
    }
    snprintf(bin, bin_len, "%s/HCRT2.BIN", drive);
    size = 0;
    hcrt = FileRead(bin, &size);
    hcrt_size = size;
    free(bin);
  }
  if (!arg_bootstrap_bin->count && (!hcrt || hcrt_size <= 0)) {
    fprintf(stderr,
            "aiwnios: missing HCRT2.BIN in '%s' (run with -b to bootstrap or -t <dir>).\n",
            t_drive ? t_drive : ".");
    quit_code = 1;
    exit(1);
  }
  if (!embedded_compiler) InstallDbgSignalsForThread();
  VFsMountDrive('T', (char *)t_drive);
  if (arg_host_dir && arg_host_dir->count)
    VFsMountDrive('U', (char *)arg_host_dir->filename[0]);
  if (arg_mount) {
    for (int mi = 0; mi < arg_mount->count; mi++) {
      const char *spec = arg_mount->sval[mi];
      if (spec && isalpha((unsigned char)spec[0]) && spec[1] == '=' && spec[2])
        VFsMountDrive(spec[0], (char *)(spec + 2));
    }
  }
  if (arg_bootstrap_bin->count) {
    char const *extra = "";
#if AIWN_CAP_TLS_FS_SEGMENT
    // HolyC's TLS relocation rewrite and OPTf_GLBLS_ON_DATA_HEAP check this
    // define so W^X / %fs-TLS targets keep globals on the RW data heap and
    // emit %fs (0x64) segment loads.
    extra = "#define __OpenBSD__";
#endif
#if !AIWN_OS_BSD_WX && defined(__linux__) && AIWN_ARCH_X86_64 &&              \
    !(defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
    // The C runtime backs allocations with never-unmapped slabs on this
    // target; expose that to HolyC so TaskValidate can skip the validity
    // syscall (on other targets CTask pointers may be unmapped and must be
    // probed with IsValidPtr).  The BSD W^X targets use a different backing
    // allocator, so they must not inherit this define.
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
#if AIWN_ARCH_E2K
    host_abi = "E2K";
    len = snprintf(NULL, 0, BOOTSTRAP_FMT, "E2K", ";", host_abi, extra);
    char buf[len + 1];
    sprintf(buf, BOOTSTRAP_FMT, "E2K", ";", host_abi, extra);
#elif defined(__aarch64__) || defined(_M_ARM64)
#  if defined(__APPLE__)
    host_abi = "Apple";
    // Apple Silicon needs globals on the data heap (W^X); Linux aarch64 has
    // an RWX code heap and keeps the default location.
    extra = "#define TARGET_AARCH64_APPLE 1\n";
#  else
    host_abi = "SysV";
#  endif
    len = snprintf(NULL, 0, BOOTSTRAP_FMT, "AARCH64", ";", host_abi, extra);
    char buf[len + 1];
    sprintf(buf, BOOTSTRAP_FMT, "AARCH64", ";", host_abi, extra);
#elif AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
    host_abi = "WASM";
    extra = "";
    len = snprintf(NULL, 0, BOOTSTRAP_FMT, "WASM", "AiwnWasmPause;", host_abi, extra);
    char buf[len + 1];
    sprintf(buf, BOOTSTRAP_FMT, "WASM", "AiwnWasmPause;", host_abi, extra);
#elif defined(__x86_64__)
#  ifdef _WIN32
    host_abi = "Win";
#  elif AIWN_CAP_TLS_FS_SEGMENT
    host_abi = "OpenBSD";
#  else
    host_abi = "SysV";
#  endif
    len = snprintf(NULL, 0, BOOTSTRAP_FMT, "X86", ";", host_abi, extra);
    char buf[len + 1];
    sprintf(buf, BOOTSTRAP_FMT, "X86", ";", host_abi, extra);
#elif defined(__riscv) || defined(__riscv__)
    host_abi = "SysV";
    len = snprintf(NULL, 0, BOOTSTRAP_FMT, "RISCV", ";", host_abi, extra);
    char buf[len + 1];
    sprintf(buf, BOOTSTRAP_FMT, "RISCV", ";", host_abi, extra);
#elif defined(__s390x__)
    host_abi = "SysV";
    extra = "#define TARGET_BIG_ENDIAN 1\n";
    len = snprintf(NULL, 0, BOOTSTRAP_FMT, "S390X", ";", host_abi, extra);
    char buf[len + 1];
    sprintf(buf, BOOTSTRAP_FMT, "S390X", ";", host_abi, extra);
#else
#  error "Arch not supported"
#endif
    AiwnSetBootstrapCompiler(bootstrap_read_only_import);
    BootAiwnios(buf);
    AiwnSetBootstrapCompiler(NULL);
  } else
    BootAiwnios(NULL);
#if AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
  /* -b is a BUILD: it compiles twice and writes HCRT2.BIN.  It must never
     load or run the runtime it just produced (that is wasm/run.html's job). */
  if (arg_bootstrap_bin->count)
    return;
#endif
  glbl_table = Fs->hash_table;
  if (hcrt) {
#ifdef AIWN_JVM_EMBED
    extern char *AiwnLoadEmbeddedHcrt(char *, int64_t);
    if (embedded_compiler) {
      loaded_hcrt = AiwnLoadEmbeddedHcrt(hcrt, hcrt_size);
      return;
    }
#endif
    loaded_hcrt = AiwnLoadHcrt(hcrt, hcrt_size);
    (void)loaded_hcrt;
  }
}
static void AiwniosBye(void) {
  static int64_t done = 0;
  if (!done) {
    done = 1;
#if AIWN_ARCH_E2K && AIR_E2K_PROFILE
    AiwnE2kReportProfile(); // _Exit skips atexit and TLS destructors.
#endif
    AiwnPgoFlushProfile(); // Flush/merge AIWN_PGO_GEN counts before _Exit().
    AiwniosTUIDisable();
    DeinitVideo();
    DeinitSound();
    SDL_Quit();
    // SDL cleanup can still leave a worker core winding down or an SDL thread
    // holding a lock; returning from main/atexit has been observed to hang with
    // the window already gone.  Once the surfaces are released, terminate the
    // process outright so a close always completes.
#if defined(_WIN32) || defined(WIN32)
    while (1)
      TerminateProcess(GetCurrentProcess(), (UINT)quit_code);
#else
    fflush(NULL);
    _Exit((int)quit_code);
#endif
  }
}
static void ExitAiwnios(int64_t *stk) {
  if (embedded_compiler) return;
  quit = 1, quit_code = stk[0];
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

#ifdef AIWN_JVM_EMBED
// Native compiler use is intentionally confined to a single host OS thread.
// Avoid the executable's main(), signal handlers, scheduler and process exit.
// The caller supplies a private T drive and trusted, matching HCRT2.BIN.
__attribute__((visibility("default")))
int AiwnCompileJvmInProcess(const char *boot, const char *methods,
                           const char *class_name, const char *output, int unsafe_memory) {
  static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
  static pthread_t owner;
  static int started;
  static struct arg_lit not_bootstrap;
  static _Thread_local unsigned char holy_segment[256];
  if (!boot || !methods || !class_name || !output || boot[0] != '/' || output[0] != '/' ||
      (unsafe_memory != 0 && unsafe_memory != 1))
    return -1;
  pthread_mutex_lock(&lock);
  int result = -2;
  if (started && (!pthread_equal(owner, pthread_self()) || strcmp(boot, t_drive)))
    goto done;
  uintptr_t old_gs;
  if (syscall(SYS_arch_prctl, ARCH_GET_GS, &old_gs) ||
      syscall(SYS_arch_prctl, ARCH_SET_GS, holy_segment))
    goto done;
  embedded_compiler = 1;
  if (!started) {
    t_drive = strdup(boot);
    if (!t_drive) goto restore;
    started = 1;
    owner = pthread_self();
    arg_bootstrap_bin = &not_bootstrap;
    is_fast_fail = 1;
    Boot(NULL);
  }
  result = -3;
  if (loaded_hcrt) {
    void *cmp = CL_SymValByName("Cmp");
    if (cmp) {
      AiwnJvmEmbeddedRequest(methods, class_name, output, unsafe_memory);
      result = (int)FFI_CALL_TOS_4(cmp, (intptr_t)"T:/Module.HC",
                                 0, (intptr_t)"T:/Module.BIN", 0);
      AiwnJvmEmbeddedRequest(NULL, NULL, NULL, 0);
      if (!result && access(output, R_OK)) result = -4;
    }
  }
restore:
  embedded_compiler = 0;
  if (syscall(SYS_arch_prctl, ARCH_SET_GS, old_gs)) result = -5;
done:
  pthread_mutex_unlock(&lock);
  return result;
}
#endif
#if AIWN_ARCH_WASM
extern void EMInputLoopRun(void *);
extern char *LoadMainsWasm(char *, char *);

/* Submit to the focused task's input queue. It executes the command on its
 * own HolyC stack. */
EMSCRIPTEN_KEEPALIVE int AiwnWasmRunText(const char *text) {
  if (!text || !*text)
    return 1;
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
#if AIWN_ARCH_WASM
int aiwn_wasm_run_mode; /* 1 = RUN (loads HCRT), 0 = bootstrap */
#endif
int main(int argc, char **argv) {
  SDL_SetMainReady();
#if AIWN_ARCH_WASM
  /* Match the clock worker's naming convention on the UI thread. */
  EM_ASM({ self.name = 'aiwn-main'; });
#endif
  setlocale(LC_ALL, "C");
#if AIWN_ARCH_X86_64 && !defined(_WIN32) && !AIWN_ARCH_WASM
  {
    AirAbiProfile aiwn_default_abi;
    air_abi_profile_init_preset(AIR_ABI_AIWNIOS_SYSV, &aiwn_default_abi);
    (void)air_abi_set_fallback_profile(&aiwn_default_abi);
  }
#endif
#ifndef _WIN64
  struct rlimit rl;
  if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
    rl.rlim_cur = rl.rlim_max;
    setrlimit(RLIMIT_NOFILE, &rl);
  }
#endif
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
  int64_t errors;
  errors = arg_parse(argc, argv, argtable);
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
  if (arg_boot_opt_level->count) {
    int64_t lvl = CL_OptLevelFromName(arg_boot_opt_level->sval[0]);
    if (lvl < 0) {
      fprintf(stderr,
              "Unknown bootstrap opt level '%s' (use none, speed, "
              "speed_and_size).\n",
              arg_boot_opt_level->sval[0]);
      quit_code = 2;
      exit(2);
    }
    CL_SetOptLevel(0, lvl);
  }
  if (arg_jit_opt_level->count) {
    int64_t lvl = CL_OptLevelFromName(arg_jit_opt_level->sval[0]);
    if (lvl < 0) {
      fprintf(stderr,
              "Unknown JIT opt level '%s' (use none, speed, speed_and_size).\n",
              arg_jit_opt_level->sval[0]);
      quit_code = 2;
      exit(2);
    }
    CL_SetOptLevel(1, lvl);
  }
  if (arg_grab->count)
    sdl_window_grab_enable = 1;
#if defined(__x86_64__) && (defined(__FreeBSD__) || defined(__linux__))
#  ifdef __linux__
  __iofd = open(__iofd_str = "/dev/port", O_RDWR);
#  elif defined(__FreeBSD__)
  __iofd = open(__iofd_str = "/dev/io", O_RDWR);
#  endif
  if (-1 == __iofd)
    __iofd_errno = errno;
#endif
#ifndef __APPLE__
  void DebuggerBegin(void);
  if (!arg_no_debug->count)
    DebuggerBegin();
#endif
  atexit(&AiwniosBye);
#ifndef _WIN32
  if (arg_fork->count) {
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid > 0)
      return 0; // parent
    assert(setsid() >= 0);
    signal(SIGCHLD, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    pid = fork();
    assert(pid >= 0);
    if (pid > 0)
      return 0; // parent(child of previous parent, we want the grandchild)
    if (arg_pidfile->count) {
      int fd = open(arg_pidfile->filename[0], O_RDWR | O_CREAT, 0666);
      if (-1 == fd)
        goto nowrite;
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
  nowrite:
    umask(0);
  }
#endif
  t_drive = NULL;
  if (arg_asan_enable->count)
    InitBoundsChecker();
  if (arg_t_dir->count)
    t_drive = arg_t_dir->filename[0];
  else if (arg_bootstrap_bin->count)
    t_drive = "."; // Bootstrap in current directory
  {
#if AIWN_ARCH_WASM
    if (!t_drive)
      t_drive = ".";
#elif !defined(WIN32) && !defined(_WIN32)
    struct passwd *pwd = getpwuid(getuid());
    const char *dft = "/.local/share/aiwnios/T";
    char *home = ".";
    if (pwd)
      home = pwd->pw_dir;
    if (!arg_t_dir->count && !arg_bootstrap_bin->count) {
      /* ResolveBootDir() strdup()s the path it keeps. */
      size_t n = strlen(home) + strlen(dft) + 1;
      char *home_t = malloc(n);
      if (!home_t) {
        fprintf(stderr, "aiwnios: out of memory\n");
        exit(1);
      }
      snprintf(home_t, n, "%s%s", home, dft);
      t_drive = ResolveBootDir(home_t);
      free(home_t);
    }
#else
    char home_dir[MAX_PATH];
    strcpy(home_dir, "");
    SHGetFolderPathA(NULL, CSIDL_PROFILE, NULL, 0, home_dir);
    snprintf(home_dir + strlen(home_dir), sizeof home_dir - strlen(home_dir),
             "\\.local\\share\\aiwnios\\T");
    if (!arg_t_dir->count && !arg_bootstrap_bin->count)
      t_drive = ResolveBootDir(home_dir);
#endif
  }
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
#if AIWN_ARCH_WASM
      fprintf(stderr, "%s", buf);
#else
      SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "AIWNIOS", buf, NULL);
#endif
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
  arg_freetable(argtable, sizeof(argtable) / sizeof(*argtable));
  return quit_code;
}
