#include "c/aiwn_wasm_bundle.h"
#include "c/wasm_disasm.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size < 8)
    return 0;
  size_t nfuncs = 1 + (data[0] % 4);
  int shared_memory = data[1] & 1;
  int64_t base = 0x100000 + ((int64_t)data[2] << 8);
  uint64_t data_base = 0x200000 + ((uint64_t)data[3] << 8);
  const uint8_t *rest = data + 4;
  size_t rem = size - 4;

  AiwnWasmBundleFunc funcs[4];
  AiwnWasmBranchHint hints[4];
  memset(funcs, 0, sizeof(funcs));
  size_t chunk = rem / (nfuncs + 1);
  for (size_t i = 0; i < nfuncs; i++) {
    funcs[i].body = rest + i * chunk;
    funcs[i].body_len = chunk;
    funcs[i].name = (i & 1) ? "fuzz_fn" : NULL;
    hints[i].offset = (uint32_t)(chunk ? (data[0] % chunk) : 0);
    hints[i].taken = (uint8_t)(i & 1);
    funcs[i].hints = (i & 1) ? &hints[i] : NULL;
    funcs[i].nhints = (i & 1) ? 1 : 0;
  }
  const uint8_t *seg = rest + nfuncs * chunk;
  size_t seg_len = rem - nfuncs * chunk;

  size_t out_len = 0;
  uint8_t *mod = AiwnWasmAssembleBundle(funcs, nfuncs, base, shared_memory,
                                        data_base, seg, seg_len, &out_len);
  if (mod) {
    /* Round-trip the assembled bundle through the WASM disassembler. */
    (void)AiwnWasmFuncCount(mod, out_len);
    char *wat = AiwnWasmDisasOrdinal(mod, out_len, 0);
    free(wat);
    free(mod);
  }
  return 0;
}
