#pragma once
/*
 * Minimal C11 / GenMC compatibility shims for model checking Aiwnios
 * synchronization, arena memory accounting, and WASM task ownership.
 *
 * Compiles both under GenMC (-D__GENMC__) and as native C11 pthread binaries
 * with Clang ASan/UBSan/TSan.
 */

#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef __GENMC__
void __VERIFIER_assume(int cond);
#  define MC_ASSUME(c) __VERIFIER_assume(c)
#else
#  define MC_ASSUME(c) ((void)0)
#endif

#define MC_PAUSE() __atomic_thread_fence(__ATOMIC_SEQ_CST)

static inline int mc_lbts(int64_t *val, int bit) {
  uint64_t mask = 1ull << (unsigned)bit;
  uint64_t old = __atomic_fetch_or((uint64_t *)val, mask, __ATOMIC_ACQ_REL);
  return (old & mask) != 0;
}

static inline int mc_lbtr(int64_t *val, int bit) {
  uint64_t mask = 1ull << (unsigned)bit;
  uint64_t old = __atomic_fetch_and((uint64_t *)val, ~mask, __ATOMIC_ACQ_REL);
  return (old & mask) != 0;
}

static inline int mc_bt(const int64_t *val, int bit) {
  uint64_t mask = 1ull << (unsigned)bit;
  uint64_t cur = __atomic_load_n((const uint64_t *)val, __ATOMIC_ACQUIRE);
  return (cur & mask) != 0;
}

/* Simulated futex word for proving absence of lost wakeups under GenMC and
 * native pthreads.  Under native pthreads, a mutex+condvar models kernel sleep
 * without spinning; waker_done notifications wake any stuck waiter so a lost
 * wakeup fails deterministically instead of hanging. */
typedef struct McFutex {
  int state;
  int woken;
#ifndef __GENMC__
  pthread_mutex_t mu;
  pthread_cond_t cv;
#endif
} McFutex;

static inline void mc_futex_init(McFutex *f) {
  f->state = 0;
  f->woken = 0;
#ifndef __GENMC__
  pthread_mutex_init(&f->mu, NULL);
  pthread_cond_init(&f->cv, NULL);
#endif
}

static inline void mc_futex_destroy(McFutex *f) {
#ifndef __GENMC__
  pthread_cond_destroy(&f->cv);
  pthread_mutex_destroy(&f->mu);
#else
  (void)f;
#endif
}

static inline void mc_futex_wait(McFutex *f, int expected,
                                 const int *waker_done) {
  if (__atomic_load_n(&f->state, __ATOMIC_SEQ_CST) != expected)
    return;
#ifdef __GENMC__
  __VERIFIER_assume(__atomic_load_n(&f->state, __ATOMIC_SEQ_CST) != expected ||
                    __atomic_load_n(&f->woken, __ATOMIC_SEQ_CST) != 0 ||
                    __atomic_load_n(waker_done, __ATOMIC_SEQ_CST) != 0);
  assert(__atomic_load_n(&f->state, __ATOMIC_SEQ_CST) != expected ||
         __atomic_load_n(&f->woken, __ATOMIC_SEQ_CST) != 0);
#else
  pthread_mutex_lock(&f->mu);
  while (__atomic_load_n(&f->state, __ATOMIC_SEQ_CST) == expected &&
         !__atomic_load_n(&f->woken, __ATOMIC_SEQ_CST)) {
    if (__atomic_load_n(waker_done, __ATOMIC_SEQ_CST)) {
      if (__atomic_load_n(&f->state, __ATOMIC_SEQ_CST) == expected &&
          !__atomic_load_n(&f->woken, __ATOMIC_SEQ_CST)) {
        pthread_mutex_unlock(&f->mu);
        assert(0 && "Lost wakeup: waiter remained blocked after waker exited");
      }
      break;
    }
    pthread_cond_wait(&f->cv, &f->mu);
  }
  pthread_mutex_unlock(&f->mu);
#endif
}

static inline void mc_futex_wake(McFutex *f) {
#ifdef __GENMC__
  __atomic_store_n(&f->woken, 1, __ATOMIC_SEQ_CST);
#else
  pthread_mutex_lock(&f->mu);
  __atomic_store_n(&f->woken, 1, __ATOMIC_SEQ_CST);
  pthread_cond_signal(&f->cv);
  pthread_mutex_unlock(&f->mu);
#endif
}

static inline void mc_mark_waker_done(McFutex *f, int *waker_done) {
#ifdef __GENMC__
  (void)f;
  __atomic_store_n(waker_done, 1, __ATOMIC_SEQ_CST);
#else
  pthread_mutex_lock(&f->mu);
  __atomic_store_n(waker_done, 1, __ATOMIC_SEQ_CST);
  pthread_cond_signal(&f->cv);
  pthread_mutex_unlock(&f->mu);
#endif
}
