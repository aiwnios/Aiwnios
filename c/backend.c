// HolyC-to-AIR backend. The private implementation fragments below form one
// translation unit: helpers and state stay private, and hot lowering calls
// remain eligible for inlining on every target.
#include "aiwn_code_ptr.h"
#include "cl_bridge.h"

#include "aiwn_hash.h"
#include "aiwn_lexparser.h"
#include "aiwn_mem.h"

#include "aiwn_arch.h"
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
#  include "aiwn_wasm_bundle.h"
#endif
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
#include "backend/data.inc"
#include "backend/calls.inc"
#include "backend/wasm.inc"
#if AIWN_ARCH_RISCV64 || AIWN_ARCH_AARCH64
#  define AIWN_BLOCK_RISC 1
#else
#  define AIWN_BLOCK_RISC 0
#endif
#define AIWN_BLOCK_S390X AIWN_ARCH_S390X
#define AIWN_BLOCK_NATIVE ((AIWN_ARCH_X86_64 || AIWN_BLOCK_RISC || AIWN_BLOCK_S390X) && !AIWN_ARCH_WASM)
#if AIWN_ARCH_E2K && defined(AIR_ENABLE_E2K_BACKEND) && AIR_ENABLE_E2K_BACKEND
#  define AIWN_BLOCK_E2K 1
#  include "e2k_runtime.h"
#else
#  define AIWN_BLOCK_E2K 0
#endif
#if AIWN_WASM_EMIT
#  define AIWN_BLOCK_WASM 1
#else
#  define AIWN_BLOCK_WASM 0
#endif

/* Keep source semantics in CIR, and let AIR own performance optimization.
 * Full CIR legacy optimizer is retained for non-e2k targets and disabled on e2k. */
int64_t CL_BackendOwnsOptimizations(int64_t is_aot) {
  (void)is_aot;
#if AIWN_BLOCK_E2K
  return 1;
#else
  return !AiwnCirLegacyOpt();
#endif
}

#if AIWN_BLOCK_NATIVE
#  include "backend/jvm.inc"
#endif
#if AIWN_BLOCK_NATIVE || AIWN_BLOCK_WASM || AIWN_BLOCK_E2K
#  include "backend/block_lower.inc"
#endif
#if AIWN_BLOCK_E2K
#  include "backend/e2k_publish.inc"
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
  CL_AotAsmRelocClear();
  aiwn_failed = 0;
#if defined(__APPLE__) && AIWN_ARCH_AARCH64
  int old = SetWriteNP(0);
#endif
  char *result = compile_impl(cctrl, res_sz, dbg_info, heap);
  /* These are borrowed HolyC handoff identities for this compile only. */
  cctrl->backend_user_data1 = 0;
  cctrl->backend_user_data2 = 0;
  cctrl->backend_user_data3 = 0;
  cctrl->backend_user_data4 = 0;
  cctrl->backend_user_data5 = 0;
#if defined(__APPLE__) && AIWN_ARCH_AARCH64
  SetWriteNP(old);
#endif
  if (!result && aiwn_failed)
    fprintf(stderr, "AIR backend: %s\n", aiwn_err_msg);
  return result;
}
