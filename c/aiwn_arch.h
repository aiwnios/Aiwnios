#pragma once
// AIWN: the single C/C++ view of the target architecture.  CMake writes the
// AIWN_ARCH_* macros into c/generated.h; nothing here re-detects the host via
// __aarch64__ except a consistency assertion.  Rust has the mirror in
// cranelift_backend/src/arch.rs, MIR has the mirror in vendor/mir/mir-*.h.
#include <stddef.h>
#include "generated.h"

// AIWN: target OS capabilities.  AIWN_OS_* come from c/generated.h (CMake's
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
#define AIWN_OS_BSD_WX        (AIWN_OS_OPENBSD || AIWN_OS_NETBSD)
#define AIWN_OS_HAS_PORT_IO   (!AIWN_OS_BSD_WX)
// The two BSD targets forbid W^X violations with a dual RX/RW mapping of the
// same pages: all code writes go through MemGetWritePtr() and every address
// handed to the loader/HolyC through MemGetExecPtr().
#define AIWN_CAP_TLS_FS_SEGMENT AIWN_OS_BSD_WX // 0x64 fs, else 0x65 gs
#define AIWN_CAP_DUAL_CODE_MAP  AIWN_OS_BSD_WX

#if AIWN_ARCH_X86_64
#  if !defined(__x86_64__) && !defined(_M_X64)
#    error "generated.h says x86_64 but the compiler targets another arch"
#  endif
#  define AIWN_ARCH_NAME "x86_64"
// Registers usable as explicit `reg Rn` variables.  R15 is the classic
// pinned-register request; R0-R14 are the Cranelift/MIR physical pins.
#  define AIWN_PINNED_GPR      15
#  define AIWN_MAX_REG_VAR     15
#  define AIWN_MAX_INT_REG_ARGS 6
#  define AIWN_MAX_FP_REG_ARGS  8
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
#else
#  error "unsupported AIWN architecture"
#endif

// AIWN: named capabilities for the few backend code-generation switches.
// The backend tests these instead of spelling out an architecture, so adding
// a target means defining capabilities here (and the Rust/MIR mirrors), not
// editing a dozen #if sites.
#define AIWN_CAP_BITSTRING_LLSC     AIWN_ARCH_AARCH64  // byte-index LL/SC bit ops
#define AIWN_CAP_BLOB_REF_ADR       AIWN_ARCH_AARCH64  // PC-relative ADR+ADD refs
#define AIWN_CAP_SHORTREF_PTR_SLOT  AIWN_ARCH_AARCH64  // patch target is a slot
#define AIWN_CAP_FRAME_PTR_FROM_V0  AIWN_ARCH_AARCH64  // AOT wrapper x29 <- d0
#define AIWN_CAP_DEREF_VIA_LOAD     AIWN_ARCH_AARCH64  // GLOBAL value needs ldr
#define AIWN_CAP_RAW_NOP_AARCH64    AIWN_ARCH_AARCH64  // mov w0,#0; ret stub

// WebAssembly modules are compiled/instantiated by the engine; there is no
// host instruction cache to flush and Clang rejects llvm.clear_cache on wasm.
#if AIWN_ARCH_WASM
#  define AIWN_CLEAR_CACHE(start, end) ((void) (start), (void) (end))
#else
#  define AIWN_CLEAR_CACHE(start, end) __builtin___clear_cache ((start), (end))
#endif

#define AIWN_PINNED_R15_ID (-1001)
#define AIWN_REGVAR_BASE   (-2000)

// Explicit reg vars are encoded as -2000-n (legacy R15: -1001).  Reject x28
// on aarch64: writing it would move the TLS pointer into a compiler-visible
// register and corrupt every subsequent Fs/Gs access.
static inline int aiwn_regvar_valid(int n) {
#if AIWN_ARCH_WASM
  return 0; // no physical registers in WebAssembly
#else
  return n >= 0 && n <= AIWN_MAX_REG_VAR
#  if AIWN_ARCH_AARCH64
         && n != 28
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
#elif AIWN_ARCH_WASM
// Placeholders only: the WASM emitter rejects every use of a physical reg.
static const char *const aiwn_hard_ireg_names[1] = {NULL};
static const char *const aiwn_hard_freg_names[1] = {NULL};
#else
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
#endif
