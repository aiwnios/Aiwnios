/*
 * GenMC / C11 verification harness for the shared aiwn_task_owners hash table
 * and cross-core wake word in c/wasm_state.c.
 *
 * Run with GenMC:
 *   genmc -- tests/mc/genmc_wasm_owners.c
 * Or natively:
 *   clang -std=c11 -O1 -fsanitize=address,undefined -pthread \
 *     tests/mc/genmc_wasm_owners.c -o /tmp/genmc_wasm_owners
 */

#include "mc_shims.h"
#include <string.h>

#define MC_OWNER_SLOTS 8 /* Small power-of-2 to force hash probe collisions */

typedef struct {
  int64_t task, core;
} McTaskOwner;

static McTaskOwner mc_task_owners[MC_OWNER_SLOTS];
static int mc_task_owners_lock;
static int64_t mc_core_wake[2];
static int64_t mc_published_task;

static inline void mc_owner_lock(void) {
  while (__atomic_exchange_n(&mc_task_owners_lock, 1, __ATOMIC_ACQUIRE)) {
    while (__atomic_load_n(&mc_task_owners_lock, __ATOMIC_RELAXED))
      MC_PAUSE();
  }
}

static inline void mc_owner_unlock(void) {
  __atomic_store_n(&mc_task_owners_lock, 0, __ATOMIC_RELEASE);
}

static uint64_t mc_owner_hash(int64_t k) {
  uint64_t x = (uint64_t)k;
  x ^= x >> 30;
  x *= 0xbf58476d1ce4e5b9ULL;
  x ^= x >> 27;
  x *= 0x94d049bb133111ebULL;
  return (x ^ x >> 31) & (MC_OWNER_SLOTS - 1);
}

static void mc_owner_put(int64_t task, int64_t core) {
  uint64_t i = mc_owner_hash(task);
  mc_owner_lock();
  for (uint64_t k = 0; k < MC_OWNER_SLOTS; k++) {
    McTaskOwner *o = &mc_task_owners[(i + k) & (MC_OWNER_SLOTS - 1)];
    if (!o->task || o->task == task) {
      o->task = task;
      o->core = core;
      break;
    }
  }
  mc_owner_unlock();
}

static int64_t mc_owner_get2(int64_t task) {
  uint64_t i = mc_owner_hash(task);
  int64_t core = -1;
  mc_owner_lock();
  for (uint64_t k = 0; k < MC_OWNER_SLOTS; k++) {
    McTaskOwner *o = &mc_task_owners[(i + k) & (MC_OWNER_SLOTS - 1)];
    if (!o->task)
      break;
    if (o->task == task) {
      core = o->core;
      break;
    }
  }
  mc_owner_unlock();
  return core;
}

static void *core0_worker(void *arg) {
  (void)arg;
  mc_owner_put(0x1000, 0);
  mc_owner_put(0x1008, 0);
  int64_t t = __atomic_load_n(&mc_published_task, __ATOMIC_ACQUIRE);
  if (t) {
    int64_t c = mc_owner_get2(t);
    /* Once published, the table must never return a torn core (0) or miss. */
    assert(c == 1);
    __atomic_fetch_add(&mc_core_wake[c], 1, __ATOMIC_SEQ_CST);
  }
  return NULL;
}

static void *core1_worker(void *arg) {
  (void)arg;
  mc_owner_put(0x2000, 1);
  mc_owner_put(0x2008, 1);
  __atomic_store_n(&mc_published_task, 0x2000, __ATOMIC_RELEASE);
  int64_t c = mc_owner_get2(0x2008);
  assert(c == 1);
  return NULL;
}

static void run_once(void) {
  memset(mc_task_owners, 0, sizeof mc_task_owners);
  mc_task_owners_lock = 0;
  mc_core_wake[0] = 0;
  mc_core_wake[1] = 0;
  __atomic_store_n(&mc_published_task, 0, __ATOMIC_RELAXED);

  pthread_t t0, t1;
  int rc0 = pthread_create(&t0, NULL, core0_worker, NULL);
  int rc1 = pthread_create(&t1, NULL, core1_worker, NULL);
  assert(rc0 == 0 && rc1 == 0);
  pthread_join(t0, NULL);
  pthread_join(t1, NULL);

  assert(mc_owner_get2(0x1000) == 0);
  assert(mc_owner_get2(0x1008) == 0);
  assert(mc_owner_get2(0x2000) == 1);
  assert(mc_owner_get2(0x2008) == 1);
  assert(mc_owner_get2(0x9999) == -1);
  assert(mc_task_owners_lock == 0);
}

int main(void) {
#ifdef __GENMC__
  run_once();
#else
  for (int i = 0; i < 2000; i++)
    run_once();
#endif
  return 0;
}
