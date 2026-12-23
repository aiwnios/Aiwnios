/* End-to-end Profile-Guided Optimization (AIWN_PGO) runtime & HCRT map glue.
 *
 * Why this splits responsibility with AIR (`air/pgo.h`):
 *   - AIR owns `AIPGO001` v2 profile loading, lossless saturating accumulation,
 *     `air_pgo_fn_fingerprint()`, Q16 `branch_prob` derivation
 *     (`air_pgo_derive_hints`), atomic merge-save (`air_pgo_profile_merge_save`),
 *     `AirPgoMap` / `AirPgoSession` / `AIRPGO02` LE serialization, and generic
 *     AOT IR counter splicing (`air_pgo_instrument_fn` / `air_pgo_emit_counter_ptr`).
 *   - Aiwnios owns only what is specific to the HCRT2.BIN AOT/boot format:
 *     the 2 MiB BSS `__aiwn_pgo_counters` symbol, appending/binding the
 *     temporary `AIRPGO02` trailer in `HCRT2.BIN`, and the `AIWN_PGO_*`
 *     environment variable plumbing. */
#include "aiwn_pgo.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Global runtime counter buffer exported as "__aiwn_pgo_counters". */
static uint64_t aiwn_pgo_counters[AIWN_PGO_MAX_COUNTERS];

uint64_t *AiwnPgoCounterArray(void) { return aiwn_pgo_counters; }

/* ---- Environment queries (cached once per process) ---- */

typedef struct {
  int instrument;
  int trace;
  const char *gen_path;
  const char *use_path;
} PgoEnv;

static PgoEnv pgo_env_get(void) {
  /* 0 = unread, 1 = being read, 2 = published. One thread fills `cached`;
   * others wait so no reader observes a half-written struct. */
  static _Atomic int inited = 0;
  static PgoEnv cached;
  int st = atomic_load_explicit(&inited, memory_order_acquire);
  if (st != 2) {
    int expect = 0;
    if (!atomic_compare_exchange_strong_explicit(&inited, &expect, 1,
                                                 memory_order_acquire,
                                                 memory_order_acquire)) {
      while (atomic_load_explicit(&inited, memory_order_acquire) != 2)
        ;
      return cached;
    }
    const char *inst = getenv("AIWN_PGO_INSTRUMENT");
    int instrument = (inst && *inst && strcmp(inst, "0") != 0);
    const char *tr = getenv("AIWN_PGO_TRACE");
    int trace = (tr && *tr && strcmp(tr, "0") != 0);
    const char *gp = getenv("AIWN_PGO_GEN");
    const char *gen_path = (gp && *gp) ? gp : NULL;
    const char *up = getenv("AIWN_PGO_USE");
    const char *use_path = (up && *up) ? up : NULL;
    /* AIWN_PGO_USE and AIWN_PGO_INSTRUMENT are mutually exclusive: INSTRUMENT
     * produces unprofiled training images, USE consumes collected profiles. */
    if (instrument) use_path = NULL;
    cached = (PgoEnv){instrument, trace, gen_path, use_path};
    atomic_store_explicit(&inited, 2, memory_order_release);
  }
  return cached;
}

int AiwnPgoInstrumentEnabled(void) { return pgo_env_get().instrument; }
int AiwnPgoGenEnabled(void) { return pgo_env_get().gen_path != NULL; }
int AiwnPgoUseEnabled(void) { return pgo_env_get().use_path != NULL; }
int AiwnPgoTraceEnabled(void) { return pgo_env_get().trace; }

/* ---- Shared AIR PGO session (block-map + flush + lazy profile load) ---- */

static AirPgoSession pgo_session;
static uint32_t pgo_session_lock;
static int pgo_session_inited;
static atomic_int pgo_use_warned;

static void pgo_session_ensure_init(void) {
  if (__atomic_load_n(&pgo_session_inited, __ATOMIC_ACQUIRE)) return;
  while (__atomic_exchange_n(&pgo_session_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
  }
  if (!pgo_session_inited) {
    air_pgo_session_init(&pgo_session, aiwn_pgo_counters, AIWN_PGO_MAX_COUNTERS);
    const char *up = pgo_env_get().use_path;
    if (up) (void)air_pgo_session_set_use_path(&pgo_session, up);
    __atomic_store_n(&pgo_session_inited, 1, __ATOMIC_RELEASE);
  }
  __atomic_store_n(&pgo_session_lock, 0u, __ATOMIC_RELEASE);
}

AirPgoMap *AiwnPgoBlockMap(void) {
  pgo_session_ensure_init();
  return &pgo_session.map;
}

int AiwnPgoAllocCounters(const char *name, uint32_t nb, uint64_t cfg_hash,
                         uint32_t *base_idx_out) {
  pgo_session_ensure_init();
  return air_pgo_map_alloc(&pgo_session.map, name, nb, cfg_hash, base_idx_out);
}

void AiwnPgoSaveMap(const char *drive) {
  if (!AiwnPgoInstrumentEnabled() || !drive) return;
  pgo_session_ensure_init();
  if (!pgo_session.map.count) return;

  size_t plen = strlen(drive) + sizeof "/HCRT2.BIN";
  char *path = (char *)malloc(plen);
  if (!path) return;
  snprintf(path, plen, "%s/HCRT2.BIN", drive);

  size_t trailer_bytes = 0;
  int ok = air_pgo_map_append_file(&pgo_session.map, path, &trailer_bytes);
  free(path);
  if (ok && AiwnPgoTraceEnabled()) {
    fprintf(stderr,
            "[AIWN_PGO] instrumented %u AOT functions (%u basic blocks, %llu B map trailer)\n",
            pgo_session.map.count, pgo_session.map.total_counters,
            (unsigned long long)trailer_bytes);
  }
}

void AiwnPgoBindHcrt(const void *image, size_t size) {
  if (!image || size < AIR_PGO_MAP_FOOTER_SIZE) return;
  pgo_session_ensure_init();
  if (pgo_session.map.count != 0) return;
  (void)air_pgo_map_deserialize(&pgo_session.map, image, size);
}

void AiwnPgoFlushProfile(void) {
  const char *path = pgo_env_get().gen_path;
  if (!path) return;
  pgo_session_ensure_init();
  if (!pgo_session.map.count) return;

  AirPgoFlushStats st = {0};
  int ok = air_pgo_session_flush(&pgo_session, path, &st);
  if (st.total_fns && AiwnPgoTraceEnabled()) {
    fprintf(stderr,
            "[AIWN_PGO] %s profile '%s': %u/%u functions executed this run (%llu block execs)\n",
            ok ? "flushed" : "FAILED to flush", path,
            st.executed_fns, st.total_fns, (unsigned long long)st.run_execs);
  }
}

static AirPgoProfile *pgo_use_ensure_loaded(void) {
  pgo_session_ensure_init();
  AirPgoProfile *prof = air_pgo_session_use_profile(&pgo_session);
  if (!prof && AiwnPgoTraceEnabled() && pgo_env_get().use_path &&
      atomic_exchange(&pgo_use_warned, 1) == 0) {
    fprintf(stderr, "[AIWN_PGO] warning: could not load profile '%s'\n",
            pgo_env_get().use_path);
  }
  return prof;
}

int AiwnPgoAttach(AirFunction *f, const char *name, AirPgoHints *hints_out) {
  if (!AiwnPgoUseEnabled() || !f || !name || !*name || !f->nb || !hints_out)
    return 0;
  (void)pgo_use_ensure_loaded();
  return air_pgo_session_attach(&pgo_session, f, name, hints_out);
}

AirPgoProfile *AiwnPgoUseProfile(void) {
  if (!AiwnPgoUseEnabled()) return NULL;
  return pgo_use_ensure_loaded();
}

void AiwnPgoReportUseStats(void) {
  if (!AiwnPgoUseEnabled() || !AiwnPgoTraceEnabled()) return;
  pgo_session_ensure_init();
  AirPgoUseStats st = {0};
  air_pgo_session_use_stats(&pgo_session, &st);
  fprintf(stderr,
          "[AIWN_PGO] applied profile '%s': matched %u/%u AOT functions (%u hot, %u cold, %u unmatched, %llu cumulative execs)\n",
          pgo_env_get().use_path, st.matched, st.matched + st.missed,
          st.hot, st.cold, st.missed, (unsigned long long)st.total_execs);
}
