#  include "c/aiwn_asm.h"
#  include "c/aiwn_wasm.h"
#  include "c/aiwn_except.h"
#  include "c/aiwn_hash.h"
#  include "c/aiwn_mem.h"
#  include "c/aiwn_multic.h"
#  include "c/aiwn_que.h"
#  include <emscripten.h>
#  include <stdint.h>
#  include <string.h>
void DebuggerClientSetGreg(void *task, int64_t which, int64_t v) {
  AiwnWasmDebuggerSetGreg(task, which, v);
}
void DebuggerClientStart(void *task, void **write_regs_to) {
  AiwnWasmDebuggerStart(task, write_regs_to);
}
void DebuggerClientEnd(void *task, int64_t wants_singlestep) {
  AiwnWasmDebuggerEnd(task, wants_singlestep);
}
void DebuggerClientWatchThisTID() {
}
void DebuggerBegin() {
}
void InstallDbgSignalsForThread() {
}
