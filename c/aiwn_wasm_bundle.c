/* AIWN: remember the AOT bundle module bytes so the in-image debugger can
   disassemble HolyC functions (Src/UAsmWasm.HC).  The pointer is into the
   loaded image's linear memory and stays valid for the process lifetime. */
#include "aiwn_wasm_bundle.h"

static uint8_t *aiwn_wasm_bundle_bytes;
static size_t aiwn_wasm_bundle_len;

void AiwnWasmBundleRemember(uint8_t *bytes, size_t len) {
  aiwn_wasm_bundle_bytes = bytes;
  aiwn_wasm_bundle_len = len;
}

uint8_t *AiwnWasmBundleBytes(size_t *len) {
  if (len)
    *len = aiwn_wasm_bundle_len;
  return aiwn_wasm_bundle_bytes;
}
