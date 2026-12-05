#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include "cl_bridge.h"
#include <string.h>
#ifdef USE_BYTECODE
#  include "aiwn_bytecode.h"
void *GenFFIBinding(CHeapCtrl *heap, void *fptr, int64_t arity) {
  (void)heap;
  return BCGenerateFFICall(fptr);
}
void *GenFFIBindingNaked(CHeapCtrl *heap, void *fptr, int64_t arity) {
  (void)heap;
  return BCGenerateFFICall(fptr);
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
