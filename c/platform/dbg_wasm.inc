#  include "aiwn_asm.h"
#  include "aiwn_wasm.h"
#  include "aiwn_except.h"
#  include "aiwn_hash.h"
#  include "aiwn_mem.h"
#  include "aiwn_multic.h"
#  include "aiwn_que.h"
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
