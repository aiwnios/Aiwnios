#pragma once
/* Once-per-process environment reads (getenv hoisting).
 *
 * getenv() is neither cheap nor async-signal-safe, so runtime code never calls
 * it on a hot path or inside a signal handler. Each knob owns a static slot;
 * the first reader publishes the answer with relaxed atomics. Concurrent first
 * readers may both call getenv(), but they store the same value and readers
 * never observe a torn slot. Backend compile knobs belong in
 * aiwn_env_snapshot() (c/backend/options.inc); these helpers are for the
 * platform/runtime layer and one-off diagnostics. */
#include <stdlib.h>

/* Slot must start at -1. Returns 1 when the variable is set (any value). */
static inline int aiwn_env_once_set(int *slot, const char *name) {
  int v = __atomic_load_n(slot, __ATOMIC_RELAXED);
  if (v < 0) {
    v = getenv(name) != NULL;
    __atomic_store_n(slot, v, __ATOMIC_RELAXED);
  }
  return v;
}

/* Slot must start at AIWN_ENV_UNREAD. Returns the value or NULL if unset. */
#define AIWN_ENV_UNREAD ((const char *)1)
static inline const char *aiwn_env_once_str(const char **slot, const char *name) {
  const char *v = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (v == AIWN_ENV_UNREAD) {
    v = getenv(name);
    __atomic_store_n(slot, v, __ATOMIC_RELEASE);
  }
  return v;
}
