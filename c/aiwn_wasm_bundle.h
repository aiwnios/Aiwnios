#pragma once
/* AIWN: bytes of the single AOT bundle module from the loaded HCRT image.
   The loader hands them to AiwnWasmLinkBundle(); remembering them here lets
   the HolyC Uf()/WasmUf() disassembler read the same module at runtime. */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void AiwnWasmBundleRemember(uint8_t *bytes, size_t len);
uint8_t *AiwnWasmBundleBytes(size_t *len);

#ifdef __cplusplus
}
#endif
