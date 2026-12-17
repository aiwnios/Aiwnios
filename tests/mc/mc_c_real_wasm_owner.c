/* Real-code verifier for c/wasm_state.c (aiwn_owner_put / aiwn_owner_get2
 * spinlock-guarded open-addressed task-ownership table).
 * Directly #includes the ACTUAL c/wasm_state.c — ZERO toy re-implementations. */
#include "wasm_state.c"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>

/* Stubs for external symbols referenced by other functions in wasm_state.c. */
void *CL_SymValByName(const char *name) { (void)name; return NULL; }
int64_t AiwnWasmDisasm(const uint8_t *buf, size_t len, char *out, size_t cap) {
  (void)buf; (void)len; (void)out; (void)cap;
  return 0;
}
void *GetHolyFs(void) { return NULL; }
void SetHolyFs(void *p) { (void)p; }
void *GetHolyGs(void) { return NULL; }
void AiwnWasmTouchYield(void) {}
int64_t AiwnWasmBundleBase(void) { return 0; }
uint8_t *AiwnWasmBundleBytes(size_t *len) { if (len) *len = 0; return NULL; }
int64_t AiwnWasmBundleCount(void) { return 0; }
char *AiwnWasmDisasOrdinal(const unsigned char *module, size_t len,
                           unsigned ordinal) {
  (void)module; (void)len; (void)ordinal;
  return NULL;
}

typedef struct {
  int tid;
  int count;
} OwnerWorkerArg;

static void *owner_worker(void *arg) {
  OwnerWorkerArg *a = (OwnerWorkerArg *)arg;
  int64_t base = (int64_t)(a->tid + 1) * 10000LL;
  for (int i = 0; i < a->count; i++) {
    int64_t task = base + (int64_t)i * 16LL;
    int64_t core = (int64_t)((a->tid + i) & 7);
    aiwn_owner_put(task, core);
    /* Immediately verify visibility and no torn (task, core) pair. */
    int64_t got = aiwn_owner_get2(task);
    assert(got == core);
    /* Update to a new core and verify atomic overwrite. */
    int64_t core2 = (core + 3) & 7;
    aiwn_owner_put(task, core2);
    assert(aiwn_owner_get2(task) == core2);
  }
  return NULL;
}

void mc_test_real_wasm_owner(void) {
  memset(aiwn_task_owners, 0, sizeof(aiwn_task_owners));
  __atomic_store_n(&aiwn_task_owners_lock, 0, __ATOMIC_RELAXED);

  /* Missing task returns -1 from aiwn_owner_get2 and 0 from aiwn_owner_get. */
  assert(aiwn_owner_get2(0x12340) == -1);
  assert(aiwn_owner_get(0x12340) == 0);

  /* 4 concurrent threads inserting & updating 500 distinct tasks each (2000 total
   * < 4096 slots, ~49% load factor with heavy linear probing & spinlock contention). */
  enum { NTH = 4, PER_TH = 500 };
  pthread_t th[NTH];
  OwnerWorkerArg args[NTH];
  for (int t = 0; t < NTH; t++) {
    args[t] = (OwnerWorkerArg){.tid = t, .count = PER_TH};
    assert(pthread_create(&th[t], NULL, owner_worker, &args[t]) == 0);
  }
  for (int t = 0; t < NTH; t++)
    assert(pthread_join(th[t], NULL) == 0);

  /* Verify every single inserted key retained its exact final core! */
  for (int t = 0; t < NTH; t++) {
    int64_t base = (int64_t)(t + 1) * 10000LL;
    for (int i = 0; i < PER_TH; i++) {
      int64_t task = base + (int64_t)i * 16LL;
      int64_t expected = (((t + i) & 7) + 3) & 7;
      assert(aiwn_owner_get2(task) == expected);
    }
  }
  /* Verify spinlock is released. */
  assert(__atomic_load_n(&aiwn_task_owners_lock, __ATOMIC_SEQ_CST) == 0);

  printf("[C-REAL] c/wasm_state.c (aiwn_owner_put/get2 + spinlock): "
         "%d threads x %d tasks (%d updates) verified, 0 torn reads.\n",
         NTH, PER_TH, NTH * PER_TH * 2);
}
