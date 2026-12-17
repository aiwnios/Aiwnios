#ifndef AIWN_PGO_H
#define AIWN_PGO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum number of basic-block execution counters in an instrumented HCRT.
 * 262,144 uint64_t entries = 2 MiB BSS (zero binary size cost, zero cost when
 * PGO instrumentation is not active). */
#define AIWN_PGO_MAX_COUNTERS 262144u

/* Normalized exit kinds stored in the PGO block map (decoupled from AirExit
 * enum numbering so profile/map files stay stable across AIR revisions). */
#define AIWN_PGO_EXIT_OTHER 0u
#define AIWN_PGO_EXIT_JMP   1u
#define AIWN_PGO_EXIT_JNZ   2u

/* Per-block CFG exit metadata recorded during AIWN_PGO_INSTRUMENT=1 bootstrap
 * so branch_prob[k] (Q16 taken probability [0..65535]) can be derived directly
 * from exact per-block execution counts at profile-flush / merge time. */
typedef struct {
  uint8_t exit;     /* AIWN_PGO_EXIT_* */
  uint8_t pad[3];
  uint32_t target;  /* Taken target block index (for JMP / JNZ) */
  uint32_t fall;    /* Fallthrough block index (k + 1 for JNZ) */
} AiwnPgoBlockEdge;

/* Resolved read-only profile arrays for one function during AIWN_PGO_USE. */
typedef struct {
  const uint32_t *block_counts;
  const uint16_t *branch_prob;
  uint32_t nb;
  uint64_t entry_raw;
} AiwnPgoFnData;

/* Global counter storage exported as C symbol "__aiwn_pgo_counters" so
 * instrumented HCRT2.BIN AOT relocations bind directly into this array. */
uint64_t *AiwnPgoCounterArray(void);

/* Environment mode queries (cached once per process). */
int AiwnPgoInstrumentEnabled(void);
int AiwnPgoGenEnabled(void);
int AiwnPgoUseEnabled(void);
int AiwnPgoTraceEnabled(void);

/* Compute a deterministic 64-bit structural CFG hash for (nb, edges[]). */
uint64_t AiwnPgoCfgHash(uint32_t nb, const AiwnPgoBlockEdge *edges);

/* Phase 1 (AIWN_PGO_INSTRUMENT=1 during -db bootstrap):
 * Reserve nb contiguous counters for AOT function `name` and record its CFG
 * metadata. Returns 1 on success and writes the starting counter index to
 * *base_idx_out; returns 0 if capacity is exhausted or name is empty. */
int AiwnPgoAllocCounters(const char *name, uint32_t nb, uint64_t cfg_hash,
                         const AiwnPgoBlockEdge *edges,
                         uint32_t *base_idx_out);

/* Append the AIRPGO01 block-map trailer to <drive>/HCRT2.BIN after bootstrap. */
void AiwnPgoSaveMap(const char *drive);

/* Phase 2 (AIWN_PGO_GEN=<path> during training runs):
 * Bind the AIRPGO01 block-map trailer embedded in a loaded HCRT2.BIN image. */
void AiwnPgoBindHcrt(const void *image, size_t size);

/* Flush and merge recorded counters from AiwnPgoCounterArray() into the file
 * named by AIWN_PGO_GEN. Safe to call from AiwniosBye() before _Exit(). */
void AiwnPgoFlushProfile(void);

/* Phase 3 (AIWN_PGO_USE=<path> during optimized HCRT regeneration):
 * Look up a function by name + (nb, cfg_hash). Returns 1 and fills *out on an
 * exact structural match, or 0 if not present or mismatched. */
int AiwnPgoLookup(const char *name, uint32_t nb, uint64_t cfg_hash,
                  AiwnPgoFnData *out);

/* Print PGO-use summary statistics if AIWN_PGO_TRACE=1 is set. */
void AiwnPgoReportUseStats(void);

#ifdef __cplusplus
}
#endif

#endif /* AIWN_PGO_H */
