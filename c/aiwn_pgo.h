#ifndef AIWN_PGO_H
#define AIWN_PGO_H

#include "air/pgo.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum number of basic-block execution counters in an instrumented HCRT.
 * 262,144 uint64_t entries = 2 MiB BSS (zero binary size cost, zero cost when
 * PGO instrumentation is not active). */
#define AIWN_PGO_MAX_COUNTERS 262144u

/* Global counter storage exported as C symbol "__aiwn_pgo_counters" so
 * instrumented HCRT2.BIN AOT relocations bind directly into this array. */
uint64_t *AiwnPgoCounterArray(void);

/* Environment mode queries (cached once per process). */
int AiwnPgoInstrumentEnabled(void);
int AiwnPgoGenEnabled(void);
int AiwnPgoUseEnabled(void);
int AiwnPgoTraceEnabled(void);

/* Return the shared AIR AOT block map (lazily initialized). */
AirPgoMap *AiwnPgoBlockMap(void);

/* Phase 1 (AIWN_PGO_INSTRUMENT=1 during -db bootstrap):
 * Reserve nb contiguous counters for AOT function `name` and record its
 * structural cfg_hash. Returns 1 on success and writes the starting counter
 * index to *base_idx_out; returns 0 if capacity is exhausted or name is empty. */
int AiwnPgoAllocCounters(const char *name, uint32_t nb, uint64_t cfg_hash,
                         uint32_t *base_idx_out);

/* Append the AIRPGO02 block-map trailer to <drive>/HCRT2.BIN after bootstrap. */
void AiwnPgoSaveMap(const char *drive);

/* Phase 2 (AIWN_PGO_GEN=<path> during training runs):
 * Bind the AIRPGO02 block-map trailer embedded in a loaded HCRT2.BIN image. */
void AiwnPgoBindHcrt(const void *image, size_t size);

/* Flush and merge recorded counters from AiwnPgoCounterArray() into the file
 * named by AIWN_PGO_GEN via AIR's AIPGO001 store. Safe from AiwniosBye(). */
void AiwnPgoFlushProfile(void);

/* Phase 3 (AIWN_PGO_USE=<path> during optimized compilation):
 * Derive and attach CFG-aware PGO hints to `f` via AIR's air_pgo_attach().
 * Returns 1 on match; caller must clear f pointers and air_pgo_hints_free()
 * `hints_out` after codegen completes. */
int AiwnPgoAttach(AirFunction *f, const char *name, AirPgoHints *hints_out);

/* Return the loaded AIWN_PGO_USE AirPgoProfile (or NULL if inactive/unloaded)
 * so tiered JIT compilation can share pre-seeded profile data cleanly. */
AirPgoProfile *AiwnPgoUseProfile(void);

/* Print PGO-use summary statistics if AIWN_PGO_TRACE=1 is set. */
void AiwnPgoReportUseStats(void);

#ifdef __cplusplus
}
#endif

#endif /* AIWN_PGO_H */
