#pragma once
// the single C/C++ view of the target architecture.  CMake writes the
// AIWN_ARCH_* macros into c/generated.h; nothing here re-detects the host via
// __aarch64__ except a consistency assertion.  Rust has the mirror in
// cranelift_backend/src/arch.rs, MIR has the mirror in vendor/mir/mir-*.h.
#include <stddef.h>
#include "generated.h"

// target OS capabilities.  AIWN_OS_* come from c/generated.h (CMake's
// AIWN_OS switch); the compiler-predefined __OpenBSD__/__NetBSD__ are accepted
// as a fallback for standalone compiles.  Code generation and runtime paths
// test these named switches instead of spelling out an OS at each site.
#if defined(__OpenBSD__) && !AIWN_OS_OPENBSD
#  undef AIWN_OS_OPENBSD
#  define AIWN_OS_OPENBSD 1
#endif
#if defined(__NetBSD__) && !AIWN_OS_NETBSD
#  undef AIWN_OS_NETBSD
#  define AIWN_OS_NETBSD 1
#endif
#if defined(__HAIKU__)
#  undef AIWN_OS_HAIKU
#  define AIWN_OS_HAIKU 1
#elif !defined(AIWN_OS_HAIKU)
#  define AIWN_OS_HAIKU 0
#endif
#define AIWN_OS_BSD_WX        (AIWN_OS_OPENBSD || AIWN_OS_NETBSD)
#define AIWN_OS_HAS_PORT_IO   (!AIWN_OS_BSD_WX && !AIWN_ARCH_E2K && !AIWN_ARCH_S390X)
// The two BSD targets forbid W^X violations with a dual RX/RW mapping of the
// same pages: all code writes go through MemGetWritePtr() and every address
// handed to the loader/HolyC through MemGetExecPtr().
#define AIWN_CAP_TLS_FS_SEGMENT (AIWN_OS_BSD_WX || AIWN_OS_HAIKU) // 0x64 fs, else 0x65 gs
#define AIWN_CAP_DUAL_CODE_MAP  (AIWN_OS_BSD_WX || AIWN_OS_HAIKU)
#if !AIWN_OS_BSD_WX && (defined(__linux__) || defined(_WIN64)) &&             \
    (AIWN_ARCH_X86_64 || AIWN_ARCH_E2K)
#  define AIWN_CAP_SLAB 1
#else
#  define AIWN_CAP_SLAB 0
#endif

#if AIWN_ARCH_X86_64
#  if !defined(__x86_64__) && !defined(_M_X64)
#    error "generated.h says x86_64 but the compiler targets another arch"
#  endif
#  define AIWN_ARCH_NAME "x86_64"
// Registers usable as explicit `reg Rn` variables.  R15 is the classic
// pinned-register request; R0-R14 are the Cranelift/MIR physical pins.
#  define AIWN_PINNED_GPR      15
#  define AIWN_MAX_REG_VAR     15
#  if defined(_WIN32) || defined(_WIN64)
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
#  if !defined(__aarch64__) && !defined(_M_ARM64)
#    error "generated.h says aarch64 but the compiler targets another arch"
#  endif
#  define AIWN_ARCH_NAME "aarch64"
// x28 holds __fsgs[2] and is reserved by -ffixed-x28 plus both backends.
#  define AIWN_PINNED_GPR      28
#  define AIWN_MAX_REG_VAR     30
#  define AIWN_MAX_INT_REG_ARGS 8
#  define AIWN_MAX_FP_REG_ARGS  8
#  define AIWN_VARARG_SYSV_AH   0
#  define AIWN_VARARG_AAPCS64   1
#  define AIWN_TLS_FS_OFF       0
#  define AIWN_TLS_GS_OFF       8
#elif AIWN_ARCH_E2K
#  if !defined(__e2k__) && !defined(__e2k)
#    error "generated.h says e2k but the compiler targets another arch"
#  endif
#  define AIWN_ARCH_NAME "e2k"
// AIR owns the entire guest register window. The first eight scalar words
// share one argument bank, not eight integer plus eight float registers.
// Fs/Gs offsets below refer to the host shadow pair, not Linux's TLS base.
#  define AIWN_PINNED_GPR      0
#  define AIWN_MAX_REG_VAR     0
#  define AIWN_MAX_INT_REG_ARGS 8
#  define AIWN_MAX_FP_REG_ARGS  8
#  define AIWN_VARARG_SYSV_AH   0
#  define AIWN_VARARG_AAPCS64   0
#  define AIWN_TLS_FS_OFF       0
#  define AIWN_TLS_GS_OFF       8
#elif AIWN_ARCH_WASM
#  if !defined(__wasm__) && !defined(__wasm32__) && !defined(__EMSCRIPTEN__)
#    error "generated.h says wasm32 but the compiler targets another arch"
#  endif
#  define AIWN_ARCH_NAME "wasm32"
// WASM has no physical GPRs to pin, no segment-based TLS and no code/data
// dual mapping.  Explicit `reg Rn` is rejected by aiwn_regvar_valid(); Fs/Gs
// go through imported accessor functions returning offsets in linear memory.
// W^X stays scoped to the three native targets via AIWN_CAP_DUAL_CODE_MAP
// above (which is AIWN_OS_BSD_WX, hence 0 here) -- it is not a wasm concern.
#  define AIWN_PINNED_GPR      0
#  define AIWN_MAX_REG_VAR     0
#  define AIWN_MAX_INT_REG_ARGS 0
#  define AIWN_MAX_FP_REG_ARGS  0
#  define AIWN_VARARG_SYSV_AH   0
#  define AIWN_VARARG_AAPCS64   0
#  define AIWN_TLS_FS_OFF       0
#  define AIWN_TLS_GS_OFF       0
#elif AIWN_ARCH_RISCV64
#  if !defined(__riscv) && !defined(__riscv__)
#    error "generated.h says riscv64 but the compiler targets another arch"
#  endif
#  if __riscv_xlen != 64
#    error "only RV64 is supported"
#  endif
#  define AIWN_ARCH_NAME "riscv64"
// `tp` is the RISC-V thread pointer and is reserved by the toolchain
// for __thread.  Fs/Gs live in the per-thread TLS block at negative offsets
// from tp (c/multic.c), so no explicit global-pointer register is needed.
// The allocatable explicit reg vars are x1-x27: x0 is zero, x2/x3/x4 are
// sp/gp/tp, x8 is fp, and x30/x31 are MIR's fixed generator scratch regs.
#  define AIWN_PINNED_GPR      0
#  define AIWN_MAX_REG_VAR     27
// RISC-V SysV: a0-a7 for integer args, fa0-fa7 for FP args; results in
// a0/a1 and fa0/fa1.  MIR's riscv64 generator implements this ABI natively.
#  define AIWN_MAX_INT_REG_ARGS 8
#  define AIWN_MAX_FP_REG_ARGS  8
#  define AIWN_VARARG_SYSV_AH   0
#  define AIWN_VARARG_AAPCS64   0
// Offsets of the two __thread pointer slots from tp (filled in at runtime by
// GetHolyFsPtr/GetHolyGsPtr; these are placeholder values for C-side users
// that only need a nonzero marker).
#  define AIWN_TLS_FS_OFF       (-16)
#  define AIWN_TLS_GS_OFF       (-8)
#elif AIWN_ARCH_S390X
#  if !defined(__s390x__)
#    error "generated.h says s390x but the compiler targets another arch"
#  endif
#  define AIWN_ARCH_NAME "s390x"
#  define AIWN_BIG_ENDIAN         1
#  define AIWN_BIG_ENDIAN_RUNTIME 1
#  define TARGET_S390X            1
// Linux s390x ELF reserves r15 (SP), r14 (LR), r11 (FP), and AIR reserves
// r0/r1/r12/r13 as scratch/even-odd pairs.  Explicit `reg Rn` variables are
// rejected on those fixed registers by aiwn_regvar_valid().
#  define AIWN_PINNED_GPR       0
#  define AIWN_MAX_REG_VAR      15
#  define AIWN_MAX_INT_REG_ARGS 5
#  define AIWN_MAX_FP_REG_ARGS  4
#  define AIWN_VARARG_SYSV_AH   0
#  define AIWN_VARARG_AAPCS64   0
// TLS base resides in access registers a0:a1; Fs/Gs slots live at negative
// offsets in the per-thread TLS block (filled at runtime by multic.c).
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

// named capabilities for the few backend code-generation switches.
// The backend tests these instead of spelling out an architecture, so adding
// a target means defining capabilities here (and the Rust/MIR mirrors), not
// editing a dozen #if sites.
#define AIWN_CAP_PHYSICAL_REG_VARS  (!AIWN_ARCH_WASM && !AIWN_ARCH_E2K)
#define AIWN_CAP_BITSTRING_LLSC     (AIWN_ARCH_AARCH64 || AIWN_ARCH_RISCV64) // byte-index LL/SC bit ops
#define AIWN_CAP_BLOB_REF_ADR       AIWN_ARCH_AARCH64  // PC-relative ADR+ADD refs
#define AIWN_CAP_BLOB_REF_AUIPC     AIWN_ARCH_RISCV64  // PC-relative AUIPC+ADDI refs
#define AIWN_CAP_SHORTREF_PTR_SLOT  AIWN_ARCH_AARCH64  // patch target is a slot
#define AIWN_CAP_SHORTREF_JALR      AIWN_ARCH_RISCV64  // patch target is AUIPC+JALR
#define AIWN_CAP_FRAME_PTR_FROM_V0  (AIWN_ARCH_AARCH64 || AIWN_ARCH_RISCV64) // AOT wrapper FP <- fa0/d0
#define AIWN_CAP_DEREF_VIA_LOAD     AIWN_ARCH_AARCH64  // GLOBAL value needs ldr
#define AIWN_CAP_RAW_NOP_AARCH64    AIWN_ARCH_AARCH64  // mov w0,#0; ret stub
#define AIWN_CAP_RAW_NOP_RISCV64    AIWN_ARCH_RISCV64  // li a0,0; ret stub
#define AIWN_CAP_RAW_NOP_S390X      AIWN_ARCH_S390X    // lghi r2,0; br r14 stub
#define AIWN_CAP_SEG_LOAD_TP        (AIWN_ARCH_RISCV64 || AIWN_ARCH_S390X) // Fs/Gs are TLS-relative

// WebAssembly modules are compiled/instantiated by the engine; there is no
// host instruction cache to flush and Clang rejects llvm.clear_cache on wasm.
#if AIWN_ARCH_WASM
#  define AIWN_CLEAR_CACHE(start, end) ((void) (start), (void) (end))
#else
#  define AIWN_CLEAR_CACHE(start, end) __builtin___clear_cache ((start), (end))
#endif

#define AIWN_PINNED_R15_ID (-1001)
#define AIWN_REGVAR_BASE   (-2000)

// Explicit reg vars are encoded as -2000-n (legacy R15: -1001).  On AArch64
// exclude x18 (platform register), x28 (TLS base), x29 (FP), and x30 (LR).
// On RV64 exclude x0 (zero), x1 (ra/link), x2 (sp), x3 (gp), x4 (tp/TLS),
// x8 (fp), and x7/x28-x31 (generator scratch), matching risc64_layout.h.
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
         /* r0/r1/r12/r13 scratch, r11 fp, r14 lr, r15 sp. */
         && n != 0 && n != 1 && n != 11 && n != 12 && n != 13 && n != 14 && n != 15
#  endif
      ;
#endif
}

// MIR's hard-register names (see vendor/mir/mir-x86_64.h and
// vendor/mir/mir-aarch64.h).  The backend uses these when declaring global
// func regs for explicit reg variables.
#if AIWN_ARCH_X86_64
static const char *const aiwn_hard_ireg_names[16] = {
    "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
    "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
static const char *const aiwn_hard_freg_names[16] = {
    "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
    "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15"};
#elif !AIWN_CAP_PHYSICAL_REG_VARS
// There are no physical register names exposed to HolyC on these targets.
static const char *const aiwn_hard_ireg_names[1] = {NULL};
static const char *const aiwn_hard_freg_names[1] = {NULL};
#elif AIWN_ARCH_AARCH64
static const char *const aiwn_hard_ireg_names[31] = {
    "r0",  "r1",  "r2",  "r3",  "r4",  "r5",  "r6",  "r7",
    "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15",
    "r16", "r17", "r18", "r19", "r20", "r21", "r22", "r23",
    "r24", "r25", "r26", "r27", "r28", "r29", "r30"};
static const char *const aiwn_hard_freg_names[32] = {
    "v0",  "v1",  "v2",  "v3",  "v4",  "v5",  "v6",  "v7",
    "v8",  "v9",  "v10", "v11", "v12", "v13", "v14", "v15",
    "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23",
    "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31"};
#elif AIWN_ARCH_RISCV64
static const char *const aiwn_hard_ireg_names[32] = {
    "r0",  "r1",  "r2",  "r3",  "r4",  "r5",  "r6",  "r7",
    "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15",
    "r16", "r17", "r18", "r19", "r20", "r21", "r22", "r23",
    "r24", "r25", "r26", "r27", "r28", "r29", "r30", "r31"};
static const char *const aiwn_hard_freg_names[32] = {
    "f0",  "f1",  "f2",  "f3",  "f4",  "f5",  "f6",  "f7",
    "f8",  "f9",  "f10", "f11", "f12", "f13", "f14", "f15",
    "f16", "f17", "f18", "f19", "f20", "f21", "f22", "f23",
    "f24", "f25", "f26", "f27", "f28", "f29", "f30", "f31"};
#elif AIWN_ARCH_S390X
static const char *const aiwn_hard_ireg_names[16] = {
    "r0", "r1", "r2",  "r3",  "r4",  "r5",  "r6",  "r7",
    "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
static const char *const aiwn_hard_freg_names[16] = {
    "f0", "f1", "f2",  "f3",  "f4",  "f5",  "f6",  "f7",
    "f8", "f9", "f10", "f11", "f12", "f13", "f14", "f15"};
#endif
