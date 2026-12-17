/*
 * GenMC / C11 verification harness for the 3-state futex sleep/wake protocol
 * in c/platform/multic_posix.inc (MPSleepHP / MPAwake).
 *
 * State encoding on wake_futex:
 *   0 = idle / running
 *   1 = waiting in futex
 *   2 = pending wake
 *
 * Run with GenMC:
 *   genmc -- tests/mc/genmc_multic_posix.c
 * Or natively:
 *   clang -std=c11 -O1 -fsanitize=address,undefined -pthread \
 *     tests/mc/genmc_multic_posix.c -o /tmp/genmc_multic_posix
 */

#include "mc_shims.h"

static McFutex g_core0_futex;
static int g_work_ready;
static int g_waker_done;

/* Mirrors c/platform/multic_posix.inc MPSleepHP() */
static void mc_MPSleepHP(int64_t ns) {
  if (ns <= 0)
    return;
  int *state = &g_core0_futex.state;
  if (__atomic_exchange_n(state, 1, __ATOMIC_ACQ_REL) != 2)
    mc_futex_wait(&g_core0_futex, 1, &g_waker_done);
  __atomic_exchange_n(state, 0, __ATOMIC_ACQ_REL);
}

/* Mirrors c/platform/multic_posix.inc MPAwake() */
static void mc_MPAwake(void) {
  int *state = &g_core0_futex.state;
  if (__atomic_exchange_n(state, 2, __ATOMIC_ACQ_REL) == 1)
    mc_futex_wake(&g_core0_futex);
}

static void *sleeper_thread(void *arg) {
  (void)arg;
  if (!__atomic_load_n(&g_work_ready, __ATOMIC_ACQUIRE))
    mc_MPSleepHP(1000);
  /* Wait until waker finishes (if still in flight) and verify visibility. */
  while (!__atomic_load_n(&g_waker_done, __ATOMIC_SEQ_CST)) {
    MC_ASSUME(__atomic_load_n(&g_waker_done, __ATOMIC_SEQ_CST) != 0);
    MC_PAUSE();
  }
  assert(__atomic_load_n(&g_work_ready, __ATOMIC_ACQUIRE) == 1);
  return NULL;
}

static void *waker_thread(void *arg) {
  (void)arg;
  __atomic_store_n(&g_work_ready, 1, __ATOMIC_RELEASE);
  mc_MPAwake();
  mc_mark_waker_done(&g_core0_futex, &g_waker_done);
  return NULL;
}

static void run_once(void) {
  mc_futex_init(&g_core0_futex);
  __atomic_store_n(&g_work_ready, 0, __ATOMIC_RELAXED);
  __atomic_store_n(&g_waker_done, 0, __ATOMIC_RELAXED);

  pthread_t t_sleep, t_wake;
  int rc1 = pthread_create(&t_sleep, NULL, sleeper_thread, NULL);
  int rc2 = pthread_create(&t_wake, NULL, waker_thread, NULL);
  assert(rc1 == 0 && rc2 == 0);
  pthread_join(t_sleep, NULL);
  pthread_join(t_wake, NULL);
  assert(__atomic_load_n(&g_core0_futex.state, __ATOMIC_SEQ_CST) == 0 ||
         __atomic_load_n(&g_core0_futex.state, __ATOMIC_SEQ_CST) == 2);
  mc_futex_destroy(&g_core0_futex);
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
