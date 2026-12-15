// HolyC-to-MIR backend. The private implementation fragments below form one
// translation unit: helpers and state stay private, and hot lowering calls
// remain eligible for inlining on every target.
#include "aiwn_code_ptr.h"
#include "cl_bridge.h"

#include "aiwn_hash.h"
#include "aiwn_lexparser.h"
#include "aiwn_mem.h"

#include "aiwn_arch.h"
#include "mir-gen.h"
#include "mir.h"
#if AIWN_ARCH_WASM || (defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT)
#  define AIWN_WASM_EMIT 1
#else
#  define AIWN_WASM_EMIT 0
#endif
#if defined(AIWN_WASM_HCRT) && AIWN_WASM_HCRT
#  define AIWN_WASM_HCRT_C 1
#else
#  define AIWN_WASM_HCRT_C 0
#endif
#if AIWN_WASM_EMIT
#  include "aiwn_wasm.h"
extern uint8_t *MIR_wasm_pending(size_t *len);
void MIR_wasm_bundle_begin(MIR_context_t ctx, uint64_t base, unsigned flags);
int MIR_wasm_bundle_count(void);
uint64_t MIR_wasm_bundle_append_air(MIR_context_t ctx, const char *name,
                                     uint8_t *body, size_t len);
uint8_t *MIR_wasm_bundle_finish(MIR_context_t ctx, uint64_t data_base,
                                const void *data, size_t data_len,
                                size_t *out_len, int *out_nfuncs);
#endif

// CPUID is an x86-only instruction; aarch64 has no <cpuid.h> and the
// AVX/VEX-MOVQ selection below is unconditionally disabled there.
#if AIWN_ARCH_X86_64 && (defined(__GNUC__) || defined(__clang__))
#  include <cpuid.h>
#endif

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend/options.inc"
#include "backend/state.inc"
#include "backend/context.inc"
#include "backend/mir_builder.inc"
#include "backend/values.inc"
#include "backend/data.inc"
#include "backend/calls.inc"
#include "backend/wasm.inc"
#include "backend/lower.inc"
#include "backend/codegen.inc"
#if AIWN_ARCH_RISCV64 || (AIWN_ARCH_AARCH64 && defined(__linux__))
#define AIWN_BLOCK_RISC 1
#else
#define AIWN_BLOCK_RISC 0
#endif
#define AIWN_BLOCK_NATIVE ((AIWN_ARCH_X86_64 || AIWN_BLOCK_RISC) && !AIWN_WASM_EMIT)
#if AIWN_WASM_EMIT
#define AIWN_BLOCK_WASM 1
#else
#define AIWN_BLOCK_WASM 0
#endif
/* Keep source semantics in CIR, but give the selected AIR backend ownership
 * of performance optimization. Opting into the legacy pass order is useful
 * for benchmarks and diagnosis; the default for non-AIR paths is unchanged. */
int64_t CL_BackendOwnsOptimizations(int64_t is_aot) {
  if (AiwnCirLegacyOpt())
    return 0;
#if AIWN_BLOCK_NATIVE
  (void)is_aot;
  return aiwn_env_snapshot().block_backend;
#elif AIWN_BLOCK_WASM
  if (is_aot)
    return CL_AotBundleActive() &&
           (aiwn_env_flag("AIWN_AIR_WASM_AOT_STRICT", 1) ||
            aiwn_env_flag("AIWN_AIR_WASM_AOT", 1));
#if defined(__EMSCRIPTEN__)
  return AiwnWasmAirJitEnabled() > 0;
#endif
#endif
  (void)is_aot;
  return 0;
}

#if AIWN_BLOCK_NATIVE
#include "backend/jvm.inc"
#endif
#if AIWN_BLOCK_NATIVE || AIWN_BLOCK_WASM
#include "backend/block_lower.inc"
#endif
#include "backend/compile.inc"

// ---------------------------------------------------------------------------
// C entry point
// ---------------------------------------------------------------------------
char *CL_Compile(CCmpCtrl *cctrl, int64_t *res_sz, char **dbg_info,
                 CHeapCtrl *heap) {
  aiwn_bind_aot_name_bridge();
#if AIWN_BLOCK_NATIVE
  air_jvm_install_bridge();
#endif
  // match Cranelift's -march=native choice for raw bitcasts: VEX VMOVQ
  // when AVX is available, SSE2 MOVQ otherwise (Core 2 Duo and friends).
  static int vex_selected;
  // CPUID runs exactly once per process; tell GCC/Clang this is the
  // unlikely path so the hot CL_Compile prologue stays a single test/branch.
#if defined(__GNUC__) || defined(__clang__)
#  define AIWN_ONCE_UNLIKELY(c) __builtin_expect_with_probability((c), 0, .999)
#else
#  define AIWN_ONCE_UNLIKELY(c) (c)
#endif
  if (AIWN_ONCE_UNLIKELY(!vex_selected)) {
    vex_selected = 1;
    // query CPUID directly.  glibc's __builtin_cpu_supports() can be
    // initialized from the host auxv, which reports host features even under
    // qemu-user with a pre-AVX -cpu model; CPUID reflects the emulated ISA.
#if AIWN_ARCH_X86_64 && (defined(__GNUC__) || defined(__clang__))
    unsigned eax, ebx, ecx, edx;
    int avx = 0;
    if (__get_cpuid(1, &eax, &ebx, &ecx, &edx))
      avx = (ecx & (1u << 28)) != 0;
    // explicit conservative override, useful when a CPUID/auxv
    // mismatch (e.g. qemu-user -cpu) would otherwise select VEX code.
    if (aiwn_env_no_avx())
      avx = 0;
    _MIR_aiwn_set_use_vex_movq(avx);
#else
    _MIR_aiwn_set_use_vex_movq(0);
#endif
  }
#undef AIWN_ONCE_UNLIKELY
  CL_AotAsmRelocClear();
  aiwn_open_ctx = NULL;
  aiwn_open_func = NULL;
  aiwn_failed = 0;
#if defined(AIWN_MIR_APPLE_JIT)
  int old = SetWriteNP(0);
#endif
  char *result = compile_impl(cctrl, res_sz, dbg_info, heap);
  /* These are borrowed HolyC handoff identities for this compile only. */
  cctrl->backend_user_data1 = 0;
  cctrl->backend_user_data2 = 0;
  cctrl->backend_user_data3 = 0;
  cctrl->backend_user_data4 = 0;
  cctrl->backend_user_data5 = 0;
#if defined(AIWN_MIR_APPLE_JIT)
  SetWriteNP(old);
#endif
  // report an explicit propagation failure once, at the API boundary,
  // exactly where the old setjmp handler printed it.
  if (!result && aiwn_failed)
    fprintf(stderr, "MIR backend: %s\n", aiwn_err_msg);
  return result;
}
