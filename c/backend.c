// HolyC-to-AIR backend and C <-> AIR bridge. The private implementation
// fragments below form one translation unit: helpers and state stay private, and
// hot lowering calls remain eligible for inlining on every target.
#include "aiwn_backend.h"

#include "aiwn_hash.h"
#include "aiwn_lexparser.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"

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
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend/options.inc"
#include "backend/state.inc"

/* ---- Inline assembly relocation helpers --------------------------------- */
static int collect_asm_relocs(const CLFlatNode *nd, AsmReloc **out) {
  void *ptr = nd->misc4;
  int n = CL_AsmRelocCount(ptr);
  *out = NULL;
  if (n <= 0)
    return 0;
  AsmReloc *r = calloc((size_t)n, sizeof *r);
  if (!r)
    FAIL("out of memory");
  for (int i = 0; i < n; i++) {
    AsmRelocOut o;
    memset(&o, 0, sizeof o);
    CL_AsmRelocAt(ptr, i, &o);
    r[i].off = o.off;
    r[i].width = o.width;
    r[i].kind = o.kind;
    r[i].flags = o.flags;
    r[i].addend = o.addend;
    memcpy(r[i].name, o.name, sizeof r[i].name);
    r[i].name[sizeof r[i].name - 1] = 0;
  }
  *out = r;
  return n;
aiwn_fail:
  return 0;
}

static void asm_write_patch(unsigned char *site, int width, int64_t value) {
  uint64_t u = (uint64_t)value;
  for (int i = 0; i < width; i++)
    site[i] = (unsigned char)(u >> (8 * i));
}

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

#include "air/asm_contract.h"
#if AIWN_BLOCK_NATIVE
#  include "backend/jvm.inc"
#endif
#if AIWN_BLOCK_NATIVE || AIWN_BLOCK_WASM || AIWN_BLOCK_E2K
#  include "backend/block_lower.inc"
#endif
#if AIWN_BLOCK_E2K
#  include "backend/e2k_publish.inc"
#endif
#if !AIWN_BLOCK_NATIVE
int64_t CL_TierLookup(const void *addr, void **code_out, int64_t *size_out,
                      int64_t *pgo_out) {
  if (code_out) *code_out = NULL;
  if (size_out) *size_out = 0;
  if (pgo_out) *pgo_out = -1;
  if (!addr) return -1;
#  if defined(__EMSCRIPTEN__)
  uint64_t idx = (uint64_t)(uintptr_t)addr;
  int64_t base = AiwnWasmBundleBase();
  int64_t count = AiwnWasmBundleCount();
  if (count > 0 && base >= 0 &&
      idx >= (uint64_t)base && idx < (uint64_t)base + (uint64_t)count)
    return 3;
#  endif
  if (AiwnIsHcrtAddr(addr)) return 3;
  return -1;
}
#endif

/* ---- Compile orchestration (AIR is the sole backend) -------------------- */
static char *compile_impl(CCmpCtrl *cc, int64_t *res_sz, char **dbg_info,
                          CHeapCtrl *heap) {
  CLFuncInfo info;
  CL_GetFuncInfo(cc, &info);
  CLIrArray arr = CL_IrArrayBuild(cc);
  if (!arr.order || !arr.chunks || arr.n_order <= 0)
    FAIL("IR view empty");
#if AIWN_BLOCK_WASM
  if (info.is_aot && CL_AotBundleActive()) {
    const char *why = NULL;
    char *entry = air_try_wasm_aot(cc, &arr, &info, res_sz, dbg_info, &why);
    if (entry)
      return entry;
    const char *name = CL_AotFunName(cc);
    FAIL("AIR Wasm AOT failed on '%s': %s", name && *name ? name : "<anon>",
         why ? why : "unknown");
  }
#  if defined(__EMSCRIPTEN__)
  if (!info.is_aot) {
    const char *why = NULL;
    char *result = air_try_wasm(cc, &arr, &info, res_sz, dbg_info, &why);
    if (result)
      return result;
    const char *name =
        aiwn_compile_dbg_name(CL_CurFuncName(cc), &arr, (uint32_t)arr.n_order);
    FAIL("AIR Wasm JIT failed on '%s': %s", name, why ? why : "unknown");
  }
#  endif
#endif
#if AIWN_BLOCK_E2K
  {
    const char *why = NULL;
    char *entry = air_try_e2k(cc, &arr, &info, res_sz, dbg_info, heap, &why);
    if (entry)
      return entry;
    const char *fn = info.is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
    FAIL("AIR e2k failed on '%s' (aot=%d nodes=%d): %s",
         fn && *fn ? fn : "<anon>", info.is_aot, arr.n_order - 1,
         why ? why : "unknown");
  }
#elif AIWN_BLOCK_NATIVE
  {
    const char *block_reason = NULL;
    char *entry = air_try_compile(cc, &arr, &info, res_sz, dbg_info, heap,
                                  &block_reason);
    if (aiwn_env_snapshot().block_trace) {
      const char *fn = info.is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
      fprintf(stderr, "air-backend %s fun='%s' entry=%p nodes=%d bytes=%lld%s%s\n",
              entry ? "owned" : "failed", fn && *fn ? fn : "<anon>",
              (void *)entry, arr.n_order - 1,
              (long long)(entry && res_sz ? *res_sz : 0),
              block_reason ? " reason=" : "", block_reason ? block_reason : "");
    }
    if (entry)
      return entry;
    const char *fn = info.is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
    FAIL("AIR backend failed on '%s' (aot=%d nodes=%d): %s",
         fn && *fn ? fn : "<anon>", info.is_aot, arr.n_order - 1,
         block_reason ? block_reason : "unknown");
  }
#else
  (void)res_sz;
  (void)dbg_info;
  (void)heap;
  FAIL("Unsupported target architecture for AIR backend");
#endif
aiwn_fail:
  return NULL;
}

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
#if AIWN_ARCH_X86_64 && !defined(_WIN32) && !defined(__EMSCRIPTEN__)
  static _Thread_local int aiwn_abi_fallback_inited;
  if (!aiwn_abi_fallback_inited) {
    AirAbiProfile def_abi;
    air_abi_profile_init_preset(AIR_ABI_AIWNIOS_SYSV, &def_abi);
    (void)air_abi_set_fallback_profile(&def_abi);
    aiwn_abi_fallback_inited = 1;
  }
#endif
  CCodeCtrl *code = cctrl ? cctrl->code_ctrl : NULL;
  if (!code) return NULL;
  int target_pushed = -1;
  if (code->has_target_abi) {
    target_pushed = air_abi_push_profile(&code->target_abi);
    code->has_target_abi = false;
  }
  char *result = compile_impl(cctrl, res_sz, dbg_info, heap);
  if (target_pushed == 0) air_abi_pop_profile();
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

// ---------------------------------------------------------------------------
// C <-> AIR bridge subsections (merged into backend TU)
// ---------------------------------------------------------------------------
#define CL_IS_SET(p) ((p) && (void *)(p) != INVALID_PTR)
extern int64_t DoNothing(void);

// CAsmReloc and AsmRelocOut must stay byte-identical: CL_AsmRelocAt copies
// between them field-by-field, and the backend relies on the sizes matching.
_Static_assert(sizeof(CAsmReloc) == sizeof(AsmRelocOut),
               "CAsmReloc size changed");
_Static_assert(__builtin_offsetof(CAsmReloc, addend) ==
                   __builtin_offsetof(AsmRelocOut, addend),
               "CAsmReloc addend offset changed");
_Static_assert(__builtin_offsetof(CAsmReloc, name) ==
                   __builtin_offsetof(AsmRelocOut, name),
               "CAsmReloc name offset changed");

#include "backend/ir.inc"
#include "backend/symbols.inc"
#include "backend/asm_relocs.inc"
#include "backend/runtime.inc"
#include "backend/ffi_thunks.inc"
