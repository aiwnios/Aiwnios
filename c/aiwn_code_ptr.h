#pragma once
/* AIWN: one place that turns an internal code pointer into a pointer safe to
 * publish to generated code, hash entries, import slots and AOT records.
 *
 * On Linux/Windows/macOS the write and execute aliases are the same address,
 * so this is the identity.  On OpenBSD/NetBSD the runtime maps code twice
 * (W^X); MIR's generator works in the RW alias while every address baked into
 * machine code must name the RX alias. */
#include "aiwn_arch.h"

#ifdef __cplusplus
extern "C" {
#endif

void *MemGetExecPtr(void *ptr);

static inline void *aiwn_publish_code_ptr(void *ptr) {
#if AIWN_OS_BSD_WX
  return MemGetExecPtr(ptr);
#else
  return ptr;
#endif
}

#ifdef __cplusplus
}
#endif
