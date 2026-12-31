#pragma once
/* Single C11 view of the target architecture, OS capabilities, and small
 * portability macros.  Derived directly from compiler-predefined macros (with
 * #ifndef overrides for compile-emulation harnesses such as tests/bsd_emu.sh)
 * so every translation unit and standalone test compiles with zero generated
 * config headers. */
#include <stddef.h>

/* Linux builds require GNU libc (glibc).  musl libc is explicitly unsupported
 * (its pthread/TLS/signal-stack/dl/malloc semantics diverge from glibc while
 * refusing to expose a __MUSL__ macro). */
#if defined(__linux__) && !defined(__ANDROID__) && \
    !defined(__wasm__) && !defined(__wasm32__) && !defined(__wasm64__) && \
    !defined(__EMSCRIPTEN__)
#  include <features.h>
#  if !defined(__GLIBC__)
#    error "Aiwnios on Linux requires GNU libc (glibc); musl libc (and gcompat) are NOT supported. On Alpine/musl hosts, install a real glibc toolchain/sysroot (e.g. Bootlin *-glibc tarball or a glibc container/chroot) and build with: ./scripts/build-native.sh --cmake --glibc-toolchain /path/to/glibc-toolchain"
#  endif
#endif


/* ---- Target architecture (exactly one is 1) ----------------------------- */
#ifndef AIWN_ARCH_WASM
#  if defined(__wasm__) || defined(__wasm32__) || defined(__wasm64__) || \
      defined(__EMSCRIPTEN__)
#    define AIWN_ARCH_WASM 1
#  else
#    define AIWN_ARCH_WASM 0
#  endif
#endif
#ifndef AIWN_ARCH_X86_64
#  if !AIWN_ARCH_WASM && (defined(__x86_64__) || defined(_M_X64))
#    define AIWN_ARCH_X86_64 1
#  else
#    define AIWN_ARCH_X86_64 0
#  endif
#endif
#ifndef AIWN_ARCH_AARCH64
#  if !AIWN_ARCH_WASM && (defined(__aarch64__) || defined(_M_ARM64))
#    define AIWN_ARCH_AARCH64 1
#  else
#    define AIWN_ARCH_AARCH64 0
#  endif
#endif
#ifndef AIWN_ARCH_RISCV64
#  if !AIWN_ARCH_WASM && (defined(__riscv) || defined(__riscv__)) && \
      defined(__riscv_xlen) && __riscv_xlen == 64
#    define AIWN_ARCH_RISCV64 1
#  else
#    define AIWN_ARCH_RISCV64 0
#  endif
#endif
#ifndef AIWN_ARCH_E2K
#  if !AIWN_ARCH_WASM && (defined(__e2k__) || defined(__e2k))
#    define AIWN_ARCH_E2K 1
#  else
#    define AIWN_ARCH_E2K 0
#  endif
#endif
#ifndef AIWN_ARCH_S390X
#  if !AIWN_ARCH_WASM && defined(__s390x__)
#    define AIWN_ARCH_S390X 1
#  else
#    define AIWN_ARCH_S390X 0
#  endif
#endif

/* ---- Target OS predicates (0 or 1, DCE-friendly) ------------------------ */
#ifndef AIWN_OS_OPENBSD
#  if defined(__OpenBSD__)
#    define AIWN_OS_OPENBSD 1
#  else
#    define AIWN_OS_OPENBSD 0
#  endif
#endif
#ifndef AIWN_OS_NETBSD
#  if defined(__NetBSD__)
#    define AIWN_OS_NETBSD 1
#  else
#    define AIWN_OS_NETBSD 0
#  endif
#endif
#ifndef AIWN_OS_HAIKU
#  if defined(__HAIKU__)
#    define AIWN_OS_HAIKU 1
#  else
#    define AIWN_OS_HAIKU 0
#  endif
#endif
#ifndef AIWN_OS_WINDOWS
#  if defined(_WIN32) || defined(_WIN64) || defined(WIN32)
#    define AIWN_OS_WINDOWS 1
#  else
#    define AIWN_OS_WINDOWS 0
#  endif
#endif
#ifndef AIWN_OS_LINUX
#  if defined(__linux__) && !AIWN_ARCH_WASM
#    define AIWN_OS_LINUX 1
#  else
#    define AIWN_OS_LINUX 0
#  endif
#endif
#ifndef AIWN_OS_APPLE
#  if defined(__APPLE__)
#    define AIWN_OS_APPLE 1
#  else
#    define AIWN_OS_APPLE 0
#  endif
#endif
#ifndef AIWN_OS_FREEBSD
#  if defined(__FreeBSD__)
#    define AIWN_OS_FREEBSD 1
#  else
#    define AIWN_OS_FREEBSD 0
#  endif
#endif

#define AIWN_OS_BSD_WX          (AIWN_OS_OPENBSD || AIWN_OS_NETBSD)
#define AIWN_OS_HAS_PORT_IO     (!AIWN_OS_BSD_WX && !AIWN_ARCH_E2K && !AIWN_ARCH_S390X)
/* Dual-mapped W^X hosts forbid simultaneous write+exec on one mapping: code
 * writes go through MemGetWritePtr() and published addresses through
 * MemGetExecPtr().  These hosts also place HolyC Fs/Gs in %fs instead of %gs. */
#define AIWN_CAP_TLS_FS_SEGMENT (AIWN_OS_BSD_WX || AIWN_OS_HAIKU)
#define AIWN_CAP_DUAL_CODE_MAP  (AIWN_OS_BSD_WX || AIWN_OS_HAIKU)
#define AIWN_CAP_SLAB           ((AIWN_OS_LINUX || AIWN_OS_WINDOWS || \
                                  AIWN_OS_BSD_WX || AIWN_OS_HAIKU) && \
                                 (AIWN_ARCH_X86_64 || AIWN_ARCH_E2K))

/* ---- Per-architecture ABI & TLS parameters ------------------------------ */
#if AIWN_ARCH_X86_64
#  define AIWN_ARCH_NAME        "x86_64"
#  define AIWN_PINNED_GPR       15
#  define AIWN_MAX_REG_VAR      15
#  if AIWN_OS_WINDOWS
#    define AIWN_MAX_INT_REG_ARGS 4
#    define AIWN_MAX_FP_REG_ARGS  4
#  else
#    define AIWN_MAX_INT_REG_ARGS 6
#    define AIWN_MAX_FP_REG_ARGS  8
#  endif
#  define AIWN_VARARG_SYSV_AH   1
#  define AIWN_VARARG_AAPCS64   0
#  define AIWN_TLS_FS_OFF       0xF0
#  define AIWN_TLS_GS_OFF       0xF8
#elif AIWN_ARCH_AARCH64
#  define AIWN_ARCH_NAME        "aarch64"
/* x28 holds the HolyC TLS base and is reserved via -ffixed-x28. */
#  define AIWN_PINNED_GPR       28
#  define AIWN_MAX_REG_VAR      30
#  define AIWN_MAX_INT_REG_ARGS 8
#  define AIWN_MAX_FP_REG_ARGS  8
#  define AIWN_VARARG_SYSV_AH   0
#  define AIWN_VARARG_AAPCS64   1
#  define AIWN_TLS_FS_OFF       0
#  define AIWN_TLS_GS_OFF       8
#elif AIWN_ARCH_E2K
#  define AIWN_ARCH_NAME        "e2k"
/* E2K manages register windows in hardware; Fs/Gs offsets index the host
 * shadow pair rather than Linux's %g13 thread pointer. */
#  define AIWN_PINNED_GPR       0
#  define AIWN_MAX_REG_VAR      0
#  define AIWN_MAX_INT_REG_ARGS 8
#  define AIWN_MAX_FP_REG_ARGS  8
#  define AIWN_VARARG_SYSV_AH   0
#  define AIWN_VARARG_AAPCS64   0
#  define AIWN_TLS_FS_OFF       0
#  define AIWN_TLS_GS_OFF       8
#elif AIWN_ARCH_WASM
#  define AIWN_ARCH_NAME        "wasm32"
#  define AIWN_PINNED_GPR       0
#  define AIWN_MAX_REG_VAR      0
#  define AIWN_MAX_INT_REG_ARGS 0
#  define AIWN_MAX_FP_REG_ARGS  0
#  define AIWN_VARARG_SYSV_AH   0
#  define AIWN_VARARG_AAPCS64   0
#  define AIWN_TLS_FS_OFF       0
#  define AIWN_TLS_GS_OFF       0
#elif AIWN_ARCH_RISCV64
#  define AIWN_ARCH_NAME        "riscv64"
/* tp is reserved by SysV ABI for TLS; Fs/Gs live at negative offsets from tp. */
#  define AIWN_PINNED_GPR       0
#  define AIWN_MAX_REG_VAR      27
#  define AIWN_MAX_INT_REG_ARGS 8
#  define AIWN_MAX_FP_REG_ARGS  8
#  define AIWN_VARARG_SYSV_AH   0
#  define AIWN_VARARG_AAPCS64   0
#  define AIWN_TLS_FS_OFF       (-16)
#  define AIWN_TLS_GS_OFF       (-8)
#elif AIWN_ARCH_S390X
#  define AIWN_ARCH_NAME        "s390x"
#  define AIWN_BIG_ENDIAN         1
#  define AIWN_BIG_ENDIAN_RUNTIME 1
#  define TARGET_S390X            1
/* Linux s390x reserves r15 (SP), r14 (LR), r11 (FP), and r0/r1/r12/r13. */
#  define AIWN_PINNED_GPR       0
#  define AIWN_MAX_REG_VAR      15
#  define AIWN_MAX_INT_REG_ARGS 5
#  define AIWN_MAX_FP_REG_ARGS  4
#  define AIWN_VARARG_SYSV_AH   0
#  define AIWN_VARARG_AAPCS64   0
#  define AIWN_TLS_FS_OFF       (-16)
#  define AIWN_TLS_GS_OFF       (-8)
#else
#  error "unsupported AIWN architecture"
#endif

#ifndef AIWN_BIG_ENDIAN
#  define AIWN_BIG_ENDIAN 0
#endif
#ifndef AIWN_BIG_ENDIAN_RUNTIME
#  define AIWN_BIG_ENDIAN_RUNTIME AIWN_BIG_ENDIAN
#endif

/* ---- Backend capability predicates -------------------------------------- */
#define AIWN_CAP_PHYSICAL_REG_VARS  (!AIWN_ARCH_WASM && !AIWN_ARCH_E2K)
#define AIWN_CAP_BITSTRING_LLSC     (AIWN_ARCH_AARCH64 || AIWN_ARCH_RISCV64)
#define AIWN_CAP_BLOB_REF_ADR       AIWN_ARCH_AARCH64
#define AIWN_CAP_BLOB_REF_AUIPC     AIWN_ARCH_RISCV64
#define AIWN_CAP_SHORTREF_PTR_SLOT  AIWN_ARCH_AARCH64
#define AIWN_CAP_SHORTREF_JALR      AIWN_ARCH_RISCV64
#define AIWN_CAP_FRAME_PTR_FROM_V0  (AIWN_ARCH_AARCH64 || AIWN_ARCH_RISCV64)
#define AIWN_CAP_DEREF_VIA_LOAD     AIWN_ARCH_AARCH64
#define AIWN_CAP_RAW_NOP_AARCH64    AIWN_ARCH_AARCH64
#define AIWN_CAP_RAW_NOP_RISCV64    AIWN_ARCH_RISCV64
#define AIWN_CAP_RAW_NOP_S390X      AIWN_ARCH_S390X
#define AIWN_CAP_SEG_LOAD_TP        (AIWN_ARCH_RISCV64 || AIWN_ARCH_S390X)

/* WebAssembly engines compile/instantiate modules directly; there is no host
 * instruction cache to flush and Clang rejects llvm.clear_cache on wasm. */
#if AIWN_ARCH_WASM
#  define AIWN_CLEAR_CACHE(start, end) ((void)(start), (void)(end))
#else
#  define AIWN_CLEAR_CACHE(start, end) __builtin___clear_cache((start), (end))
#endif

#define AIWN_PINNED_R15_ID (-1001)
#define AIWN_REGVAR_BASE   (-2000)

/* ---- Small Cosmopolitan-style helper macros ----------------------------- */
#ifndef ARRAYLEN
#  define ARRAYLEN(a) (sizeof(a) / sizeof((a)[0]))
#endif
#ifndef ROUNDUP
#  define ROUNDUP(x, k) (((x) + ((k) - 1)) & ~((k) - 1))
#endif
#ifndef ROUNDDOWN
#  define ROUNDDOWN(x, k) ((x) & ~((k) - 1))
#endif
#ifndef LIKELY
#  define LIKELY(x) __builtin_expect(!!(x), 1)
#endif
#ifndef UNLIKELY
#  define UNLIKELY(x) __builtin_expect(!!(x), 0)
#endif

/* Explicit reg vars are encoded as -2000-n (legacy R15: -1001).  Reject fixed
 * ABI registers (platform/TLS/FP/LR/SP and backend scratch pairs). */
static inline int aiwn_regvar_valid(int n) {
#if !AIWN_CAP_PHYSICAL_REG_VARS
  (void)n;
  return 0;
#else
  return n >= 0 && n <= AIWN_MAX_REG_VAR
#  if AIWN_ARCH_AARCH64
         && n != 18 && n != 28 && n != 29 && n != 30
#  elif AIWN_ARCH_RISCV64
         && n != 0 && n != 1 && n != 2 && n != 3 && n != 4 && n != 7 && n != 8 && n < 28
#  elif AIWN_ARCH_S390X
         && n != 0 && n != 1 && n != 11 && n != 12 && n != 13 && n != 14 && n != 15
#  endif
      ;
#endif
}

/* On IBM Z (s390x), HolyC F64 uses native 4-byte BFP32 (float, sizeof(F64)==4)
 * for 2x FP32 throughput and 1-cycle VCRNF/VCLFNH conversion into NNPA DLF16. */
#if defined(__s390x__)
#  define AIWN_F64_IS_BF32 1
typedef float aiwn_f64_t;
#else
#  define AIWN_F64_IS_BF32 0
typedef double aiwn_f64_t;
#endif
