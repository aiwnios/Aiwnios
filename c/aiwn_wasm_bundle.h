#pragma once
/* bytes of the single AOT bundle module from the loaded HCRT image.
   The loader hands them to AiwnWasmLinkBundle(); remembering them here lets
   the HolyC Uf()/WasmUf() disassembler read the same module at runtime. */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AiwnWasmBranchHint {
  uint32_t offset; /* byte offset of `if`/`br_if` from start of func body */
  uint8_t taken;   /* 0 = unlikely, 1 = likely */
} AiwnWasmBranchHint;

typedef struct AiwnWasmBundleFunc {
  const uint8_t *body;
  size_t body_len;
  const char *name;
  const AiwnWasmBranchHint *hints;
  size_t nhints;
} AiwnWasmBundleFunc;

void AiwnWasmBundleRemember(uint8_t *bytes, size_t len);
uint8_t *AiwnWasmBundleBytes(size_t *len);

/* Shared WASM64 AOT bundle container assembler: emits 9 types, 13 imports,
 * __aiwn_bundle_end global, __aiwn_init_data (memory.init + data.drop), active
 * element segment at `base`, DataCount, Code, passive Data, and AIWNIOS-HCRT
 * debug name section. Returns a malloc'd buffer (caller frees) and sets
 * *out_len. */
uint8_t *AiwnWasmAssembleBundle(const AiwnWasmBundleFunc *funcs, size_t nfuncs,
                                int64_t base, int shared_memory,
                                uint64_t data_base, const uint8_t *data,
                                size_t data_len, size_t *out_len);

void AiwnWasmAotBundleBegin(uint64_t base, int shared_memory);
uint64_t AiwnWasmAotBundleAppend(const char *name, uint8_t *body, size_t len);
int AiwnWasmAotBundleActive(void);
int AiwnWasmAotBundleCount(void);
uint8_t *AiwnWasmAotBundleFinish(uint64_t data_base, const void *data,
                                 size_t data_len, size_t *out_len,
                                 int *out_nfuncs);

#ifdef __cplusplus
}
#endif
