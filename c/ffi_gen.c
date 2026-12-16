#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include "cl_bridge.h"
#include <string.h>
#if AIWN_ARCH_E2K
#include "aiwn_asm.h"
#include "e2k_runtime.h"
#include "vendor/air/src/e2k_bridge.h"

void *GenFFIBinding(CHeapCtrl *heap, void *fptr, int64_t arity) {
  return AiwnE2kStackThunk(heap, fptr, arity);
}
void *GenFFIBindingNaked(CHeapCtrl *heap, void *fptr, int64_t arity) {
  /* These functions manipulate the caller's guest frame. Inserting a
   * native call or another gateway here would save the wrong continuation. */
  if (fptr == (void *)AiwnE2kTaskSave)
    return (void *)air_e2k_guest_task_save;
  if (fptr == (void *)AIWNIOS_getcontext)
    return (void *)air_e2k_guest_setjmp;
  if (fptr == (void *)AIWNIOS_setcontext)
    return (void *)air_e2k_guest_longjmp;
  if (fptr == (void *)TempleOS_Call)
    return (void *)air_e2k_guest_call;
  if (fptr == (void *)TempleOS_CallN)
    return (void *)air_e2k_guest_call_args;
  if (fptr == (void *)Misc_BP)
    return (void *)air_e2k_guest_bp;
  return AiwnE2kNativeThunk(heap, fptr, arity);
}
#elif defined(__EMSCRIPTEN__)
/* AIWN WASM: a C function pointer is already a wasm table index.  Wrapping it
   in the native FFI thunk would emit x86 machine code into linear memory and
   publish an address that is not a table index, so symbol values (exe_addr,
   fun_ptr, reloc slots) would be unusable as FFI callees.  The aux modules
   call C imports through the Suspending __aiwn_ffi import, which converts
   arguments from the host signature map; the callee must be the real C
   function, i.e. `fptr` itself. */
void *GenFFIBinding(CHeapCtrl *heap, void *fptr, int64_t arity) {
  (void)heap;
  (void)arity;
  return fptr;
}
void *GenFFIBindingNaked(CHeapCtrl *heap, void *fptr, int64_t arity) {
  (void)heap;
  (void)arity;
  return fptr;
}
#else
// The Cranelift backend uses the platform register ABI for all values, so the
// STK_* C-import wrappers are entered through a Cranelift-generated thunk that
// materializes an int64_t[] and tail-calls the wrapper.  A "naked" binding is
// the raw C function itself (no argument array).
void *GenFFIBinding(CHeapCtrl *heap, void *fptr, int64_t arity) {
  return CL_MakeFFIThunk(heap, fptr, arity);
}
void *GenFFIBindingNaked(CHeapCtrl *heap, void *fptr, int64_t arity) {
  (void)heap;
  (void)arity;
  return fptr;
}
#endif
