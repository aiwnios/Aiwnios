#pragma once
#include <stdint.h>
struct CHeapCtrl;
#if AIR_E2K_PROFILE
void AiwnE2kReportProfile(void);
#endif
int64_t AiwnE2kTaskSave(void *dest);
void AiwnE2kTaskRestore(int64_t *words);
/* Only for recoverable C imports that immediately return to the gateway
 * on success. Fatal allocator/parser diagnostics still use AIWNIOS_throw. */
int AiwnE2kTryThrow(uint64_t code);

/* Called next to PrsBindCSymbol, while the actual STK_* return type is
 * visible. Both the function and export table may request a binding. */
void AiwnE2kRegisterCImport(void *ptr, int64_t ret_void);

/* Fixed-arity native scalars only: int64, double and pointers share ABI
 * slots, with their original bit patterns. Narrow integer results still
 * require the appropriate AIR extension. No native variadics/aggregates.
 * Own the returned thunk like any other CL_CodeAlloc allocation. */
void *AiwnE2kNativeThunk(struct CHeapCtrl *heap, void *ptr, int64_t arity);
void *AiwnE2kStackThunk(struct CHeapCtrl *heap, void *ptr, int64_t arity);
