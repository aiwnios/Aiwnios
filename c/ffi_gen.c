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
