/* AIWN: WebAssembly s-expression disassembler for the WASM port.  The HolyC
   Uf() equivalent renders one function in the WASI text style, e.g.
       (func 1
         (local i32)
         (i64.const 72)
         (global.get 0) ;; env.__aiwn_table_index
         (end)
       )
   The decoder is standalone (no backend, loader or runtime dependencies) and
   every read is bounded by the module and function body lengths. */
#ifndef AIWN_WASM_DISASM_H
#define AIWN_WASM_DISASM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Disassemble one function from a wasm module.  `func_index` is the wasm
   function index, imports included.  Returns a malloc'd NUL-terminated string
   (caller frees) or NULL for malformed/truncated input.  An opcode outside the
   decoder table is rendered as "(unknown 0xNN)" and ends that body safely. */
char *AiwnWasmDisasFn(const unsigned char *module, size_t len,
                      unsigned func_index);
/* Disassemble by defined function ordinal. Imported functions are skipped. */
char *AiwnWasmDisasOrdinal(const unsigned char *module, size_t len,
                          unsigned ordinal);

/* Number of defined (code-section) functions, or -1 if the module is
   malformed.  Imported functions are not counted. */
int AiwnWasmFuncCount(const unsigned char *module, size_t len);
/* Number of imported functions; add this to a code-section ordinal to get
   the WebAssembly function index used by call_indirect/Error().stack. */
int AiwnWasmImportFuncCount(const unsigned char *module, size_t len);

/* Export name for a function index, or NULL when the function is not
   exported.  The pointer is thread-local scratch storage overwritten by the
   next call on the same thread; the caller must not free it. */
const char *AiwnWasmExportNameOf(const unsigned char *module, size_t len,
                                 unsigned func_index);

#ifdef __cplusplus
}
#endif

#endif /* AIWN_WASM_DISASM_H */
