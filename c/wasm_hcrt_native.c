/* Native-host support for emitting a WASM-target HCRT2.BIN.  The host runs
 * native code; only the AOT image's format is WebAssembly.  Nothing here is
 * linked into the browser runtime (that uses wasm_state.c instead). */
#include "aiwn_wasm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

static unsigned char *aiwn_wasm_native_arena;
static size_t aiwn_wasm_native_used, aiwn_wasm_native_start;

static void aiwn_wasm_native_init(void) {
  if (aiwn_wasm_native_arena)
    return;
  void *p = mmap((void *)(uintptr_t)AIWN_WASM_DATA_FIXED_BASE,
                 AIWN_WASM_DATA_ARENA_SIZE, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (p == MAP_FAILED) {
    fprintf(stderr, "AIWN FATAL: cannot reserve WASM AOT data arena at 0x%llx\n",
            (unsigned long long)AIWN_WASM_DATA_FIXED_BASE);
    abort();
  }
  aiwn_wasm_native_arena = p;
}

void *AiwnWasmDataBase(void) {
  aiwn_wasm_native_init();
  return aiwn_wasm_native_arena;
}
size_t AiwnWasmDataUsed(void) { return aiwn_wasm_native_used; }
void AiwnWasmDataMark(void) { aiwn_wasm_native_start = aiwn_wasm_native_used; }
size_t AiwnWasmDataStart(void) { return aiwn_wasm_native_start; }

void *AiwnWasmDataAlloc(size_t n) {
  aiwn_wasm_native_init();
  size_t off = (aiwn_wasm_native_used + 15u) & ~(size_t)15u;
  if (off + n > AIWN_WASM_DATA_ARENA_SIZE) {
    fprintf(stderr, "AIWN FATAL: AOT data arena exhausted\n");
    abort();
  }
  memset(aiwn_wasm_native_arena + off, 0, n);
  aiwn_wasm_native_used = off + n;
  return aiwn_wasm_native_arena + off;
}

void AiwnWasmDataLoad(size_t start, const void *src, size_t n) {
  aiwn_wasm_native_init();
  if (start + n > AIWN_WASM_DATA_ARENA_SIZE)
    abort();
  memcpy(aiwn_wasm_native_arena + start, src, n);
  if (start + n > aiwn_wasm_native_used)
    aiwn_wasm_native_used = start + n;
}

/* The native HCRT emitter never runs CallerRep(); keep the image's import
 * resolvable so bootstrap output stays free of unresolved-reference noise. */
int64_t AiwnWasmBreakCheck(void) { return 0; }
int64_t AiwnWasmCallStack(int64_t dst, int64_t cap) {
  (void)dst;
  (void)cap;
  return 0;
}
int64_t AiwnWasmSymVal(const char *name) { (void)name; return 0; }
uint8_t *AiwnWasmUfIndex(int64_t index) {
  (void)index;
  return NULL;
}

void AiwnWasmPause(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
int AiwnWasmLateLink(void) {
  fprintf(stderr, "AIWN FATAL: AiwnWasmLateLink called in native HCRT emitter\n");
  abort();
}

/* HolyC-visible names used by the bootstrap compiler text.  AOT bodies never
 * execute in this process, so these only need to keep the self-hosted
 * compiler's task bookkeeping consistent while it emits the image. */
void AiwnWasmYield(int64_t self, int64_t next) { (void)self; (void)next; }

void *AiwnWasmMakeContext(int64_t *state, void *function, void *stack) {
  memset(state, 0, 2048);
  state[0] = (int64_t)AIWN_WASM_STATE_MAGIC;
  state[AIWN_WASM_STATE_FUNC / 8] = (int64_t)(uintptr_t)function;
  state[AIWN_WASM_STATE_RBP / 8] = (int64_t)(uintptr_t)stack;
  return state;
}

void AiwnWasmTaskContextSetRIP(int64_t *state, void *function) {
  state[0] = (int64_t)AIWN_WASM_STATE_MAGIC;
  state[AIWN_WASM_STATE_PC / 8] = 0;
  state[AIWN_WASM_STATE_FUNC / 8] = (int64_t)(uintptr_t)function;
  state[AIWN_WASM_STATE_RESUME / 8] = 1;
}

int64_t AiwnWasmTaskContextGetRIP(const int64_t *state) {
  return state[AIWN_WASM_STATE_FUNC / 8];
}
int64_t AiwnWasmTaskContextGetRBP(const int64_t *state) {
  return state[AIWN_WASM_STATE_RBP / 8];
}
