#include "c/wasm_disasm.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  int nfuncs = AiwnWasmFuncCount(data, size);
  int nimports = AiwnWasmImportFuncCount(data, size);
  if (nfuncs > 0) {
    unsigned limit = (unsigned)nfuncs < 8 ? (unsigned)nfuncs : 8;
    for (unsigned i = 0; i < limit; i++) {
      char *s = AiwnWasmDisasOrdinal(data, size, i);
      free(s);
      if (nimports >= 0) {
        (void)AiwnWasmExportNameOf(data, size, (unsigned)nimports + i);
      }
    }
  }
  /* Also probe out-of-range / arbitrary indices to verify bounds checks. */
  if (size > 0) {
    unsigned idx = data[0];
    char *s = AiwnWasmDisasFn(data, size, idx);
    free(s);
    (void)AiwnWasmExportNameOf(data, size, idx);
  }
  return 0;
}
