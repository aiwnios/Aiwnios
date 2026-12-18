/* End-to-end Profile-Guided Optimization (AIWN_PGO) runtime & HCRT map glue.
 *
 * Why this splits responsibility with AIR (`air/pgo.h`):
 *   - AIR owns `AIPGO001` profile loading, lossless saturating accumulation,
 *     structural `air_pgo_cfg_hash()`, Q16 `branch_prob` derivation
 *     (`air_pgo_derive_hints`), atomic merge-save (`air_pgo_profile_merge_save`),
 *     and IR-level counter splicing (`air_pgo_instrument_cb`).
 *   - Aiwnios owns only what is specific to the HCRT2.BIN AOT/boot format:
 *     the 2 MiB BSS `__aiwn_pgo_counters` symbol, the temporary `AIRPGO01`
 *     trailer embedded in `AIWN_PGO_INSTRUMENT=1` HCRT2.BIN images, and the
 *     `AIWN_PGO_*` environment variable plumbing. */
#include "aiwn_pgo.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AIWN_PGO_MAP_FOOTER_MAGIC UINT64_C(0x31304F4750524941) /* AIRPGO01 */

/* Global runtime counter buffer exported as "__aiwn_pgo_counters". */
static uint64_t aiwn_pgo_counters[AIWN_PGO_MAX_COUNTERS];

uint64_t *AiwnPgoCounterArray(void) { return aiwn_pgo_counters; }

/* ---- Explicit little-endian serialization for AIRPGO01 trailer ---- */

static void put_le16(unsigned char *p, uint16_t v) {
  p[0] = (unsigned char)(v & 0xffu);
  p[1] = (unsigned char)((v >> 8) & 0xffu);
}
static void put_le32(unsigned char *p, uint32_t v) {
  p[0] = (unsigned char)(v & 0xffu);
  p[1] = (unsigned char)((v >> 8) & 0xffu);
  p[2] = (unsigned char)((v >> 16) & 0xffu);
  p[3] = (unsigned char)((v >> 24) & 0xffu);
}
static void put_le64(unsigned char *p, uint64_t v) {
  for (unsigned i = 0; i < 8; i++) p[i] = (unsigned char)((v >> (i * 8)) & 0xffu);
}
static uint16_t get_le16(const unsigned char *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static uint32_t get_le32(const unsigned char *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}
static uint64_t get_le64(const unsigned char *p) {
  uint64_t v = 0;
  for (unsigned i = 0; i < 8; i++) v |= ((uint64_t)p[i] << (i * 8));
  return v;
}

/* ---- Cached environment state ---- */

typedef struct {
  int inited;
  int instrument;
  int trace;
  const char *gen_path;
  const char *use_path;
} PgoEnv;

static PgoEnv pgo_env_get(void) {
  static PgoEnv env;
  if (!env.inited) {
    const char *inst = getenv("AIWN_PGO_INSTRUMENT");
    env.instrument = (inst && *inst && strcmp(inst, "0") != 0) ? 1 : 0;
    const char *tr = getenv("AIWN_PGO_TRACE");
    env.trace = (tr && *tr && strcmp(tr, "0") != 0) ? 1 : 0;
    const char *gp = getenv("AIWN_PGO_GEN");
    env.gen_path = (gp && *gp) ? gp : NULL;
    const char *up = getenv("AIWN_PGO_USE");
    env.use_path = (up && *up) ? up : NULL;
    /* AIWN_PGO_USE and AIWN_PGO_INSTRUMENT are mutually exclusive: INSTRUMENT
     * produces raw counts while USE consumes a finished profile. */
    if (env.instrument) env.use_path = NULL;
    env.inited = 1;
  }
  return env;
}

int AiwnPgoInstrumentEnabled(void) { return pgo_env_get().instrument; }
int AiwnPgoGenEnabled(void) { return pgo_env_get().gen_path != NULL; }
int AiwnPgoUseEnabled(void) { return pgo_env_get().use_path != NULL; }
int AiwnPgoTraceEnabled(void) { return pgo_env_get().trace; }

/* ---- Phase 1 & 2: Block-map state (instrumentation & HCRT binding) ---- */

typedef struct {
  char *name;
  uint64_t cfg_hash;
  uint32_t base_idx;
  uint32_t nb;
} PgoMapFn;

static PgoMapFn *pgo_map_fns;
static uint32_t pgo_map_n;
static uint32_t pgo_map_cap;
static uint32_t pgo_next_counter;

int AiwnPgoAllocCounters(const char *name, uint32_t nb, uint64_t cfg_hash,
                         uint32_t *base_idx_out) {
  if (!name || !*name || !nb || nb > AIR_MAX_BLOCKS || !base_idx_out) return 0;
  size_t nlen = strlen(name);
  if (nlen == 0 || nlen > 65535u) return 0;
  if (nb > AIWN_PGO_MAX_COUNTERS ||
      pgo_next_counter > AIWN_PGO_MAX_COUNTERS - nb)
    return 0;

  if (pgo_map_n == pgo_map_cap) {
    uint32_t ncap = pgo_map_cap ? pgo_map_cap * 2u : 256u;
    PgoMapFn *grown = (PgoMapFn *)realloc(pgo_map_fns, (size_t)ncap * sizeof *grown);
    if (!grown) return 0;
    pgo_map_fns = grown;
    pgo_map_cap = ncap;
  }

  char *ncopy = (char *)malloc(nlen + 1u);
  if (!ncopy) return 0;
  memcpy(ncopy, name, nlen + 1u);

  uint32_t base = pgo_next_counter;
  pgo_next_counter += nb;
  pgo_map_fns[pgo_map_n++] = (PgoMapFn){
      .name = ncopy,
      .cfg_hash = cfg_hash,
      .base_idx = base,
      .nb = nb,
  };
  *base_idx_out = base;
  return 1;
}

void AiwnPgoSaveMap(const char *drive) {
  if (!AiwnPgoInstrumentEnabled() || !pgo_map_n || !drive) return;
  size_t plen = strlen(drive) + sizeof "/HCRT2.BIN";
  char *path = (char *)malloc(plen);
  if (!path) return;
  snprintf(path, plen, "%s/HCRT2.BIN", drive);

  FILE *fp = fopen(path, "ab");
  free(path);
  if (!fp) return;

  uint64_t payload_bytes = 0;
  for (uint32_t i = 0; i < pgo_map_n; i++) {
    const PgoMapFn *fn = &pgo_map_fns[i];
    uint16_t nlen = (uint16_t)strlen(fn->name);
    unsigned char hdr[20];
    put_le64(hdr + 0, fn->cfg_hash);
    put_le32(hdr + 8, fn->base_idx);
    put_le32(hdr + 12, fn->nb);
    put_le16(hdr + 16, nlen);
    put_le16(hdr + 18, 0);
    if (fwrite(hdr, 1, sizeof hdr, fp) != sizeof hdr ||
        fwrite(fn->name, 1, nlen, fp) != nlen) {
      fclose(fp);
      return;
    }
    payload_bytes += sizeof hdr + nlen;
  }

  unsigned char footer[24];
  put_le64(footer + 0, AIWN_PGO_MAP_FOOTER_MAGIC);
  put_le32(footer + 8, pgo_map_n);
  put_le32(footer + 12, pgo_next_counter);
  put_le64(footer + 16, payload_bytes);
  (void)fwrite(footer, 1, sizeof footer, fp);
  fclose(fp);

  if (AiwnPgoTraceEnabled()) {
    fprintf(stderr,
            "[AIWN_PGO] instrumented %u AOT functions (%u basic blocks, %llu B map trailer)\n",
            pgo_map_n, pgo_next_counter, (unsigned long long)(payload_bytes + sizeof footer));
  }
}

void AiwnPgoBindHcrt(const void *image, size_t size) {
  if (!image || size < 24u || pgo_map_n != 0) return;
  const unsigned char *base = (const unsigned char *)image;
  const unsigned char *f = base + (size - 24u);
  if (get_le64(f + 0) != AIWN_PGO_MAP_FOOTER_MAGIC) return;

  uint32_t nfuncs = get_le32(f + 8);
  uint32_t total_cnt = get_le32(f + 12);
  uint64_t payload_bytes = get_le64(f + 16);
  if (!nfuncs || total_cnt > AIWN_PGO_MAX_COUNTERS ||
      payload_bytes > (uint64_t)(size - 24u))
    return;

  const unsigned char *p = f - (size_t)payload_bytes;
  const unsigned char *end = f;

  PgoMapFn *fns = (PgoMapFn *)calloc(nfuncs, sizeof *fns);
  if (!fns) return;

  uint32_t loaded = 0;
  for (uint32_t i = 0; i < nfuncs; i++) {
    if ((size_t)(end - p) < 20u) goto fail;
    uint64_t cfg_hash = get_le64(p + 0);
    uint32_t base_idx = get_le32(p + 8);
    uint32_t nb = get_le32(p + 12);
    uint16_t nlen = get_le16(p + 16);
    p += 20u;
    if (!nb || nb > AIR_MAX_BLOCKS || !nlen ||
        base_idx > AIWN_PGO_MAX_COUNTERS ||
        nb > AIWN_PGO_MAX_COUNTERS - base_idx ||
        (size_t)(end - p) < nlen || memchr(p, '\0', nlen) != NULL)
      goto fail;

    char *name = (char *)malloc((size_t)nlen + 1u);
    if (!name) goto fail;
    memcpy(name, p, nlen);
    name[nlen] = '\0';
    p += nlen;

    fns[loaded++] = (PgoMapFn){
        .name = name,
        .cfg_hash = cfg_hash,
        .base_idx = base_idx,
        .nb = nb,
    };
  }

  pgo_map_fns = fns;
  pgo_map_n = loaded;
  pgo_map_cap = nfuncs;
  pgo_next_counter = total_cnt;
  return;

fail:
  for (uint32_t i = 0; i < loaded; i++) free(fns[i].name);
  free(fns);
}

static atomic_int pgo_flushed;

void AiwnPgoFlushProfile(void) {
  const char *path = pgo_env_get().gen_path;
  if (!path || !pgo_map_n) return;
  if (atomic_exchange(&pgo_flushed, 1) != 0) return;

  AirPgoProfile run_prof;
  air_pgo_profile_init(&run_prof);

  uint32_t executed_fns = 0;
  uint64_t run_execs = 0;

  for (uint32_t i = 0; i < pgo_map_n; i++) {
    const PgoMapFn *mf = &pgo_map_fns[i];
    uint64_t fn_sum = 0;
    for (uint32_t k = 0; k < mf->nb; k++) {
      uint64_t c = aiwn_pgo_counters[mf->base_idx + k];
      fn_sum = (c > UINT64_MAX - fn_sum) ? UINT64_MAX : fn_sum + c;
    }
    if (fn_sum > 0) executed_fns++;
    run_execs = (fn_sum > UINT64_MAX - run_execs) ? UINT64_MAX : run_execs + fn_sum;

    (void)air_pgo_profile_add_ex(&run_prof, mf->name, mf->cfg_hash,
                                 &aiwn_pgo_counters[mf->base_idx], mf->nb,
                                 NULL);
  }

  int ok = air_pgo_profile_merge_save(&run_prof, path);
  if (AiwnPgoTraceEnabled()) {
    fprintf(stderr,
            "[AIWN_PGO] %s profile '%s': %u/%u functions executed this run (%llu block execs)\n",
            ok ? "flushed" : "FAILED to flush", path, executed_fns, pgo_map_n,
            (unsigned long long)run_execs);
  }
  air_pgo_profile_free(&run_prof);
}

/* ---- Phase 3: AIWN_PGO_USE attachment backed by AirPgoProfile ---- */

static AirPgoProfile pgo_use_prof;
static uint32_t pgo_use_init_lock;
static int pgo_use_loaded;
static int pgo_use_has_data;

static uint32_t pgo_stat_matched;
static uint32_t pgo_stat_hot;
static uint32_t pgo_stat_cold;
static uint32_t pgo_stat_missed;

static void pgo_use_ensure_loaded(void) {
  if (__atomic_load_n(&pgo_use_loaded, __ATOMIC_ACQUIRE)) return;
  while (__atomic_exchange_n(&pgo_use_init_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
  }
  if (!pgo_use_loaded) {
    air_pgo_profile_init(&pgo_use_prof);
    const char *path = pgo_env_get().use_path;
    if (path) {
      if (air_pgo_profile_load(&pgo_use_prof, path)) {
        pgo_use_has_data = 1;
      } else if (AiwnPgoTraceEnabled()) {
        fprintf(stderr, "[AIWN_PGO] warning: could not load profile '%s'\n", path);
      }
    }
    __atomic_store_n(&pgo_use_loaded, 1, __ATOMIC_RELEASE);
  }
  __atomic_store_n(&pgo_use_init_lock, 0u, __ATOMIC_RELEASE);
}

int AiwnPgoAttach(AirFunction *f, const char *name, AirPgoHints *hints_out) {
  if (!AiwnPgoUseEnabled() || !f || !name || !*name || !f->nb || !hints_out)
    return 0;
  pgo_use_ensure_loaded();
  if (!pgo_use_has_data) {
    __atomic_fetch_add(&pgo_stat_missed, 1, __ATOMIC_RELAXED);
    return 0;
  }
  if (air_pgo_attach(f, &pgo_use_prof, name, hints_out)) {
    __atomic_fetch_add(&pgo_stat_matched, 1, __ATOMIC_RELAXED);
    if (hints_out->block_counts && hints_out->block_counts[0] > 0)
      __atomic_fetch_add(&pgo_stat_hot, 1, __ATOMIC_RELAXED);
    else
      __atomic_fetch_add(&pgo_stat_cold, 1, __ATOMIC_RELAXED);
    return 1;
  }
  __atomic_fetch_add(&pgo_stat_missed, 1, __ATOMIC_RELAXED);
  return 0;
}

AirPgoProfile *AiwnPgoUseProfile(void) {
  if (!AiwnPgoUseEnabled()) return NULL;
  pgo_use_ensure_loaded();
  return pgo_use_has_data ? &pgo_use_prof : NULL;
}

void AiwnPgoReportUseStats(void) {
  if (!AiwnPgoUseEnabled() || !AiwnPgoTraceEnabled()) return;
  uint32_t matched = __atomic_load_n(&pgo_stat_matched, __ATOMIC_RELAXED);
  uint32_t hot = __atomic_load_n(&pgo_stat_hot, __ATOMIC_RELAXED);
  uint32_t cold = __atomic_load_n(&pgo_stat_cold, __ATOMIC_RELAXED);
  uint32_t missed = __atomic_load_n(&pgo_stat_missed, __ATOMIC_RELAXED);
  fprintf(stderr,
          "[AIWN_PGO] applied profile '%s': matched %u/%u AOT functions (%u hot, %u cold, %u unmatched, %llu cumulative execs)\n",
          pgo_env_get().use_path, matched, matched + missed, hot, cold,
          missed, (unsigned long long)pgo_use_prof.total_execs);
}
