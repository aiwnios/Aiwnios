#pragma once
#include <stdint.h>
struct CHeapCtrl;

/* Called next to PrsBindCSymbol, while the actual STK_* return type is
 * visible. Both the function and export table may request a binding. */
void AiwnE2kRegisterCImport(void *ptr, int64_t ret_void);

/* Fixed-arity native scalars only: int64, double and pointers share ABI
 * slots, with their original bit patterns. Narrow integer results still
 * require the appropriate AIR extension. No native variadics/aggregates.
 * Own the returned thunk like any other CL_CodeAlloc allocation. */
void *AiwnE2kNativeThunk(struct CHeapCtrl *heap, void *ptr, int64_t arity);
void *AiwnE2kStackThunk(struct CHeapCtrl *heap, void *ptr, int64_t arity);
