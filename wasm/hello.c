/* Phase 0 scaffold: proves emcmake configures the tree with AIWN_BACKEND=WASM
   and that emcc links a runnable WASM binary with the exported, growable table
   the late-linking emitter needs.  This is not the Aiwnios runtime yet. */
#include <emscripten.h>
#include <stdio.h>

int main(void) {
  printf("hello-wasm: AIWN_BACKEND=WASM scaffold OK\n");
  return 0;
}
