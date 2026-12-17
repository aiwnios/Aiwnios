/* End-to-end Profile-Guided Optimization (AIWN_PGO) runtime & profile store.
 *
 * Why basic-block instrumentation instead of PC sampling?
 *   Aiwnios bootstrap (`-db`) completes in ~0.25s and many kernel helpers run
 *   in tight microsecond bursts. A 1 kHz PC sampler collects only ~250 samples
 *   per run, leaving >95% of HCRT functions and >99% of basic blocks at zero
 *   samples — which causes AIR's PGO consumers (`air_inline_pgo_budget` and
 *   `air_schedule`) to misclassify executed blocks as cold!
 *   Exact AIR-level basic-block counters cost ~5 instructions per block ONLY
 *   in the temporary instrumented HCRT2.BIN (`AIWN_PGO_INSTRUMENT=1`), produce
 *   100% deterministic counts across arbitrary short CLI + Xvfb GUI workloads,
 *   merge losslessly across runs in uint64_t, and add ZERO overhead and ZERO
 *   bytes to the final production PGO HCRT2.BIN (`AIWN_PGO_USE=<path>`).
 *
 * Binary profile format (AIPGO001, explicit little-endian):
 *   Header (24 bytes):
 *     [0..7]   magic        = "AIPGO001"
 *     [8..11]  version      = 1 (uint32_t)
 *     [12..15] nfuncs       (uint32_t)
 *     [16..23] total_execs  (uint64_t)
 *   Per-function record (sorted by (name, cfg_hash) for determinism):
 *     uint64_t cfg_hash
 *     uint32_t nb
 *     uint16_t name_len
 *     uint16_t flags (0)
 *     char     name[name_len]
 *     uint64_t raw_counts[nb]
 *     uint16_t branch_prob[nb]   (Q16 taken probability [0..65535])
 *
 * Instrumented HCRT2.BIN trailer format (AIRPGO01, explicit little-endian):
 *   Only appended when AIWN_PGO_INSTRUMENT=1 during `-db` so existing test
 *   harnesses that copy HCRT2.BIN carry the block map automatically.
 *   Payload: nfuncs records of:
 *     uint64_t cfg_hash, uint32_t base_idx, uint32_t nb, uint16_t name_len,
 *     uint16_t pad, char name[name_len], AiwnPgoBlockEdge edges[nb] (12B each).
 *   Footer (24 bytes at EOF):
 *     uint64_t magic = 0x31304F4750524941ULL ("AIRPGO01")
 *     uint32_t nfuncs
 *     uint32_t total_counters
 *     uint64_t payload_bytes
 */
#include "aiwn_pgo.h"

#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32) || defined(WIN32)
#  include <process.h>
#  define aiwn_pgo_getpid() ((unsigned long)_getpid())
#else
#  include <unistd.h>
#  define aiwn_pgo_getpid() ((unsigned long)getpid())
#endif

#define AIWN_PGO_PROF_MAGIC_LEN 8
static const unsigned char AIWN_PGO_PROF_MAGIC[8] = {
    'A', 'I', 'P', 'G', 'O', '0', '0', '1'};
#define AIWN_PGO_PROF_VERSION 1u
#define AIWN_PGO_MAP_FOOTER_MAGIC UINT64_C(0x31304F4750524941) /* AIRPGO01 */

/* Global runtime counter buffer exported as "__aiwn_pgo_counters". */
static uint64_t aiwn_pgo_counters[AIWN_PGO_MAX_COUNTERS];

uint64_t *AiwnPgoCounterArray(void) { return aiwn_pgo_counters; }

/* ---- Explicit little-endian serialization helpers ---- */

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

static uint64_t fnv1a_bytes(const void *data, size_t len, uint64_t seed) {
  const unsigned char *p = (const unsigned char *)data;
  uint64_t h = seed;
  for (size_t i = 0; i < len; i++) {
    h ^= (uint64_t)p[i];
    h *= UINT64_C(1099511628211);
  }
  return h;
}

uint64_t AiwnPgoCfgHash(uint32_t nb, const AiwnPgoBlockEdge *edges) {
  uint64_t h = UINT64_C(14695981039346656037);
  unsigned char tmp[12];
  put_le32(tmp, nb);
  h = fnv1a_bytes(tmp, 4, h);
  for (uint32_t k = 0; k < nb; k++) {
    tmp[0] = edges[k].exit;
    tmp[1] = 0;
    tmp[2] = 0;
    tmp[3] = 0;
    put_le32(tmp + 4, edges[k].target);
    put_le32(tmp + 8, edges[k].fall);
    h = fnv1a_bytes(tmp, 12, h);
  }
  return h;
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
    /* AIWN_PGO_USE and AIWN_PGO_INSTRUMENT are mutually exclusive: USE wins
     * only if explicitly requested without INSTRUMENT, or INSTRUMENT wins
     * during Phase 1. Keep them strictly disjoint. */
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
  AiwnPgoBlockEdge *edges;
} PgoMapFn;

static PgoMapFn *pgo_map_fns;
static uint32_t pgo_map_n;
static uint32_t pgo_map_cap;
static uint32_t pgo_next_counter;

int AiwnPgoAllocCounters(const char *name, uint32_t nb, uint64_t cfg_hash,
                         const AiwnPgoBlockEdge *edges,
                         uint32_t *base_idx_out) {
  if (!name || !*name || !nb || !edges || !base_idx_out) return 0;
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

  char *ncopy = (char *)malloc(nlen + 1);
  AiwnPgoBlockEdge *ecopy = (AiwnPgoBlockEdge *)malloc((size_t)nb * sizeof *ecopy);
  if (!ncopy || !ecopy) {
    free(ncopy);
    free(ecopy);
    return 0;
  }
  memcpy(ncopy, name, nlen + 1);
  memcpy(ecopy, edges, (size_t)nb * sizeof *ecopy);

  uint32_t base = pgo_next_counter;
  pgo_next_counter += nb;
  pgo_map_fns[pgo_map_n++] = (PgoMapFn){
      .name = ncopy,
      .cfg_hash = cfg_hash,
      .base_idx = base,
      .nb = nb,
      .edges = ecopy,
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
    for (uint32_t k = 0; k < fn->nb; k++) {
      unsigned char eb[12];
      eb[0] = fn->edges[k].exit;
      eb[1] = 0;
      eb[2] = 0;
      eb[3] = 0;
      put_le32(eb + 4, fn->edges[k].target);
      put_le32(eb + 8, fn->edges[k].fall);
      if (fwrite(eb, 1, sizeof eb, fp) != sizeof eb) {
        fclose(fp);
        return;
      }
      payload_bytes += sizeof eb;
    }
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
    if (!nb || !nlen || base_idx > AIWN_PGO_MAX_COUNTERS ||
        nb > AIWN_PGO_MAX_COUNTERS - base_idx)
      goto fail;
    size_t need = (size_t)nlen + (size_t)nb * 12u;
    if ((size_t)(end - p) < need) goto fail;

    char *name = (char *)malloc((size_t)nlen + 1u);
    AiwnPgoBlockEdge *edges = (AiwnPgoBlockEdge *)malloc((size_t)nb * sizeof *edges);
    if (!name || !edges) {
      free(name);
      free(edges);
      goto fail;
    }
    memcpy(name, p, nlen);
    name[nlen] = '\0';
    p += nlen;
    for (uint32_t k = 0; k < nb; k++) {
      edges[k].exit = p[0];
      edges[k].pad[0] = edges[k].pad[1] = edges[k].pad[2] = 0;
      edges[k].target = get_le32(p + 4);
      edges[k].fall = get_le32(p + 8);
      p += 12u;
    }
    fns[loaded++] = (PgoMapFn){
        .name = name,
        .cfg_hash = cfg_hash,
        .base_idx = base_idx,
        .nb = nb,
        .edges = edges,
    };
  }

  pgo_map_fns = fns;
  pgo_map_n = loaded;
  pgo_map_cap = nfuncs;
  pgo_next_counter = total_cnt;
  return;

fail:
  for (uint32_t i = 0; i < loaded; i++) {
    free(fns[i].name);
    free(fns[i].edges);
  }
  free(fns);
}

/* ---- Branch probability derivation (Q16 fixed point [0..65535]) ---- */

static void compute_branch_probs(uint32_t nb, const AiwnPgoBlockEdge *edges,
                                 const uint64_t *counts, uint16_t *probs_out) {
  if (!nb) return;
  uint32_t *preds = (uint32_t *)calloc(nb, sizeof *preds);
  if (preds) {
    if (nb > 0) preds[0] = 1; /* Function entry has an implicit incoming edge. */
    for (uint32_t k = 0; k < nb; k++) {
      if (edges[k].exit == AIWN_PGO_EXIT_JMP) {
        if (edges[k].target < nb) preds[edges[k].target]++;
      } else if (edges[k].exit == AIWN_PGO_EXIT_JNZ) {
        if (edges[k].target < nb) preds[edges[k].target]++;
        if (edges[k].fall < nb) preds[edges[k].fall]++;
      }
    }
  }

  for (uint32_t k = 0; k < nb; k++) {
    probs_out[k] = 32768u; /* Neutral 50% default for non-JNZ or unexecuted blocks. */
    if (edges[k].exit != AIWN_PGO_EXIT_JNZ) continue;
    uint64_t c = counts[k];
    if (c == 0) continue;
    uint32_t t = edges[k].target;
    uint32_t fl = edges[k].fall;
    uint64_t ct = (t < nb) ? counts[t] : 0;
    uint64_t cf = (fl < nb) ? counts[fl] : 0;
    uint64_t taken = 0, total = c;

    if (preds && t < nb && preds[t] == 1) {
      taken = ct > c ? c : ct;
    } else if (preds && fl < nb && preds[fl] == 1) {
      uint64_t nt = cf > c ? c : cf;
      taken = c - nt;
    } else if (ct + cf > 0) {
      taken = ct;
      total = ct + cf;
    } else {
      continue;
    }

    uint64_t q16;
    if (taken >= total) {
      q16 = 65535u;
    } else if (total > (UINT64_MAX / 65535u)) {
      q16 = (uint64_t)(((double)taken / (double)total) * 65535.0);
    } else {
      q16 = (taken * 65535u) / total;
    }
    if (q16 > 65535u) q16 = 65535u;
    probs_out[k] = (uint16_t)q16;
  }
  free(preds);
}

/* ---- Profile file record representation (used for merge + USE) ---- */

typedef struct {
  char *name;
  uint64_t cfg_hash;
  uint32_t nb;
  uint64_t *raw_counts;
  uint32_t *block_counts; /* Scaled uint32_t view for AirFunction.block_counts */
  uint16_t *branch_prob;
} PgoProfFn;

typedef struct {
  PgoProfFn *fns;
  uint32_t n;
  uint32_t cap;
  uint64_t total_execs;
} PgoProfStore;

static void prof_store_free(PgoProfStore *st) {
  for (uint32_t i = 0; i < st->n; i++) {
    free(st->fns[i].name);
    free(st->fns[i].raw_counts);
    free(st->fns[i].block_counts);
    free(st->fns[i].branch_prob);
  }
  free(st->fns);
  memset(st, 0, sizeof *st);
}

static int prof_fn_cmp(const void *a, const void *b) {
  const PgoProfFn *x = (const PgoProfFn *)a;
  const PgoProfFn *y = (const PgoProfFn *)b;
  int c = strcmp(x->name, y->name);
  if (c != 0) return c;
  if (x->cfg_hash < y->cfg_hash) return -1;
  if (x->cfg_hash > y->cfg_hash) return 1;
  if (x->nb < y->nb) return -1;
  if (x->nb > y->nb) return 1;
  return 0;
}

static void scale_raw_to_u32(uint32_t nb, const uint64_t *raw, uint32_t *out) {
  uint64_t mx = 0;
  for (uint32_t k = 0; k < nb; k++)
    if (raw[k] > mx) mx = raw[k];
  if (mx <= (uint64_t)UINT32_MAX) {
    for (uint32_t k = 0; k < nb; k++) out[k] = (uint32_t)raw[k];
    return;
  }
  /* Preserve ratios while keeping any non-zero executed block >= 1. */
  double scale = (double)UINT32_MAX / (double)mx;
  for (uint32_t k = 0; k < nb; k++) {
    if (raw[k] == 0) {
      out[k] = 0;
    } else {
      uint64_t v = (uint64_t)((double)raw[k] * scale);
      if (v == 0) v = 1;
      if (v > (uint64_t)UINT32_MAX) v = (uint64_t)UINT32_MAX;
      out[k] = (uint32_t)v;
    }
  }
}

static int prof_store_load(const char *path, PgoProfStore *st, int build_u32) {
  memset(st, 0, sizeof *st);
  FILE *fp = fopen(path, "rb");
  if (!fp) return 0;

  unsigned char hdr[24];
  if (fread(hdr, 1, sizeof hdr, fp) != sizeof hdr ||
      memcmp(hdr, AIWN_PGO_PROF_MAGIC, AIWN_PGO_PROF_MAGIC_LEN) != 0 ||
      get_le32(hdr + 8) != AIWN_PGO_PROF_VERSION) {
    fclose(fp);
    return 0;
  }
  uint32_t nfuncs = get_le32(hdr + 12);
  st->total_execs = get_le64(hdr + 16);
  if (nfuncs == 0) {
    fclose(fp);
    return 1;
  }

  st->fns = (PgoProfFn *)calloc(nfuncs, sizeof *st->fns);
  if (!st->fns) {
    fclose(fp);
    return 0;
  }
  st->cap = nfuncs;

  for (uint32_t i = 0; i < nfuncs; i++) {
    unsigned char rh[16];
    if (fread(rh, 1, sizeof rh, fp) != sizeof rh) goto fail;
    uint64_t cfg_hash = get_le64(rh + 0);
    uint32_t nb = get_le32(rh + 8);
    uint16_t nlen = get_le16(rh + 12);
    if (!nb || !nlen || nb > AIWN_PGO_MAX_COUNTERS) goto fail;

    char *name = (char *)malloc((size_t)nlen + 1u);
    uint64_t *raw = (uint64_t *)malloc((size_t)nb * sizeof *raw);
    uint16_t *bp = (uint16_t *)malloc((size_t)nb * sizeof *bp);
    uint32_t *bc = build_u32 ? (uint32_t *)malloc((size_t)nb * sizeof *bc) : NULL;
    if (!name || !raw || !bp || (build_u32 && !bc)) {
      free(name);
      free(raw);
      free(bp);
      free(bc);
      goto fail;
    }
    if (fread(name, 1, nlen, fp) != nlen) {
      free(name);
      free(raw);
      free(bp);
      free(bc);
      goto fail;
    }
    name[nlen] = '\0';

    for (uint32_t k = 0; k < nb; k++) {
      unsigned char b8[8];
      if (fread(b8, 1, 8, fp) != 8) {
        free(name);
        free(raw);
        free(bp);
        free(bc);
        goto fail;
      }
      raw[k] = get_le64(b8);
    }
    for (uint32_t k = 0; k < nb; k++) {
      unsigned char b2[2];
      if (fread(b2, 1, 2, fp) != 2) {
        free(name);
        free(raw);
        free(bp);
        free(bc);
        goto fail;
      }
      bp[k] = get_le16(b2);
    }
    if (build_u32) scale_raw_to_u32(nb, raw, bc);

    st->fns[st->n++] = (PgoProfFn){
        .name = name,
        .cfg_hash = cfg_hash,
        .nb = nb,
        .raw_counts = raw,
        .block_counts = bc,
        .branch_prob = bp,
    };
  }
  fclose(fp);
  return 1;

fail:
  fclose(fp);
  prof_store_free(st);
  return 0;
}

static int prof_store_find(const PgoProfStore *st, const char *name,
                           uint32_t nb, uint64_t cfg_hash) {
  for (uint32_t i = 0; i < st->n; i++) {
    if (st->fns[i].cfg_hash == cfg_hash && st->fns[i].nb == nb &&
        strcmp(st->fns[i].name, name) == 0)
      return (int)i;
  }
  return -1;
}

static int prof_store_save_atomic(const char *path, PgoProfStore *st) {
  if (st->n > 1) qsort(st->fns, st->n, sizeof *st->fns, prof_fn_cmp);

  size_t tlen = strlen(path) + 32u;
  char *tmp = (char *)malloc(tlen);
  if (!tmp) return 0;
  snprintf(tmp, tlen, "%s.tmp.%lu", path, aiwn_pgo_getpid());

  FILE *fp = fopen(tmp, "wb");
  if (!fp) {
    free(tmp);
    return 0;
  }

  unsigned char hdr[24];
  memcpy(hdr, AIWN_PGO_PROF_MAGIC, AIWN_PGO_PROF_MAGIC_LEN);
  put_le32(hdr + 8, AIWN_PGO_PROF_VERSION);
  put_le32(hdr + 12, st->n);
  put_le64(hdr + 16, st->total_execs);
  if (fwrite(hdr, 1, sizeof hdr, fp) != sizeof hdr) goto fail;

  for (uint32_t i = 0; i < st->n; i++) {
    const PgoProfFn *fn = &st->fns[i];
    uint16_t nlen = (uint16_t)strlen(fn->name);
    unsigned char rh[16];
    put_le64(rh + 0, fn->cfg_hash);
    put_le32(rh + 8, fn->nb);
    put_le16(rh + 12, nlen);
    put_le16(rh + 14, 0);
    if (fwrite(rh, 1, sizeof rh, fp) != sizeof rh ||
        fwrite(fn->name, 1, nlen, fp) != nlen)
      goto fail;
    for (uint32_t k = 0; k < fn->nb; k++) {
      unsigned char b8[8];
      put_le64(b8, fn->raw_counts[k]);
      if (fwrite(b8, 1, 8, fp) != 8) goto fail;
    }
    for (uint32_t k = 0; k < fn->nb; k++) {
      unsigned char b2[2];
      put_le16(b2, fn->branch_prob[k]);
      if (fwrite(b2, 1, 2, fp) != 2) goto fail;
    }
  }
  if (fclose(fp) != 0) {
    remove(tmp);
    free(tmp);
    return 0;
  }
#if defined(_WIN32) || defined(WIN32)
  /* Windows rename() fails if destination already exists. */
  remove(path);
#endif
  if (rename(tmp, path) != 0) {
    remove(tmp);
    free(tmp);
    return 0;
  }
  free(tmp);
  return 1;

fail:
  fclose(fp);
  remove(tmp);
  free(tmp);
  return 0;
}

static atomic_int pgo_flushed;

void AiwnPgoFlushProfile(void) {
  const char *path = pgo_env_get().gen_path;
  if (!path || !pgo_map_n) return;
  if (atomic_exchange(&pgo_flushed, 1) != 0) return;

  PgoProfStore st;
  (void)prof_store_load(path, &st, 0);

  uint32_t executed_fns = 0;
  uint64_t run_execs = 0;

  for (uint32_t i = 0; i < pgo_map_n; i++) {
    const PgoMapFn *mf = &pgo_map_fns[i];
    uint64_t fn_sum = 0;
    for (uint32_t k = 0; k < mf->nb; k++) {
      uint64_t c = aiwn_pgo_counters[mf->base_idx + k];
      if (c > UINT64_MAX - fn_sum) fn_sum = UINT64_MAX;
      else fn_sum += c;
    }
    if (fn_sum > 0) executed_fns++;
    if (fn_sum > UINT64_MAX - run_execs) run_execs = UINT64_MAX;
    else run_execs += fn_sum;

    int idx = prof_store_find(&st, mf->name, mf->nb, mf->cfg_hash);
    if (idx >= 0) {
      PgoProfFn *dst = &st.fns[idx];
      for (uint32_t k = 0; k < mf->nb; k++) {
        uint64_t c = aiwn_pgo_counters[mf->base_idx + k];
        dst->raw_counts[k] = (c > UINT64_MAX - dst->raw_counts[k])
                                 ? UINT64_MAX
                                 : dst->raw_counts[k] + c;
      }
      compute_branch_probs(mf->nb, mf->edges, dst->raw_counts, dst->branch_prob);
    } else {
      if (st.n == st.cap) {
        uint32_t ncap = st.cap ? st.cap * 2u : (pgo_map_n < 256u ? 256u : pgo_map_n);
        PgoProfFn *grown = (PgoProfFn *)realloc(st.fns, (size_t)ncap * sizeof *grown);
        if (!grown) break;
        st.fns = grown;
        st.cap = ncap;
      }
      if (!mf->nb) continue;
      size_t nlen = strlen(mf->name);
      char *name = (char *)malloc(nlen + 1u);
      uint64_t *raw = (uint64_t *)malloc((size_t)mf->nb * sizeof *raw);
      uint16_t *bp = (uint16_t *)malloc((size_t)mf->nb * sizeof *bp);
      if (!name || !raw || !bp) {
        free(name);
        free(raw);
        free(bp);
        break;
      }
      memcpy(name, mf->name, nlen + 1u);
      memcpy(raw, &aiwn_pgo_counters[mf->base_idx], (size_t)mf->nb * sizeof *raw);
      compute_branch_probs(mf->nb, mf->edges, raw, bp);
      st.fns[st.n++] = (PgoProfFn){
          .name = name,
          .cfg_hash = mf->cfg_hash,
          .nb = mf->nb,
          .raw_counts = raw,
          .block_counts = NULL,
          .branch_prob = bp,
      };
    }
  }

  if (run_execs > UINT64_MAX - st.total_execs) st.total_execs = UINT64_MAX;
  else st.total_execs += run_execs;

  int ok = prof_store_save_atomic(path, &st);
  if (AiwnPgoTraceEnabled()) {
    fprintf(stderr,
            "[AIWN_PGO] %s profile '%s': %u/%u functions executed this run (%llu block execs, %llu cumulative)\n",
            ok ? "flushed" : "FAILED to flush", path, executed_fns, pgo_map_n,
            (unsigned long long)run_execs, (unsigned long long)st.total_execs);
  }
  prof_store_free(&st);
}

/* ---- Phase 3: AIWN_PGO_USE lookup table ---- */

static PgoProfStore pgo_use_store;
static int *pgo_use_ht;
static uint32_t pgo_use_ht_mask;
static int pgo_use_loaded;

static uint32_t pgo_stat_matched;
static uint32_t pgo_stat_hot;
static uint32_t pgo_stat_cold;
static uint32_t pgo_stat_missed;

static void pgo_use_ensure_loaded(void) {
  if (pgo_use_loaded) return;
  pgo_use_loaded = 1;
  const char *path = pgo_env_get().use_path;
  if (!path) return;
  if (!prof_store_load(path, &pgo_use_store, 1)) {
    if (AiwnPgoTraceEnabled())
      fprintf(stderr, "[AIWN_PGO] warning: could not load profile '%s'\n", path);
    return;
  }
  if (!pgo_use_store.n) return;

  uint32_t cap = 64u;
  while (cap < pgo_use_store.n * 2u) cap <<= 1;
  pgo_use_ht = (int *)malloc((size_t)cap * sizeof *pgo_use_ht);
  if (!pgo_use_ht) return;
  for (uint32_t i = 0; i < cap; i++) pgo_use_ht[i] = -1;
  pgo_use_ht_mask = cap - 1u;

  for (uint32_t i = 0; i < pgo_use_store.n; i++) {
    const PgoProfFn *fn = &pgo_use_store.fns[i];
    uint64_t h = fnv1a_bytes(fn->name, strlen(fn->name), UINT64_C(14695981039346656037));
    uint32_t slot = (uint32_t)h & pgo_use_ht_mask;
    while (pgo_use_ht[slot] != -1) slot = (slot + 1u) & pgo_use_ht_mask;
    pgo_use_ht[slot] = (int)i;
  }
}

int AiwnPgoLookup(const char *name, uint32_t nb, uint64_t cfg_hash,
                  AiwnPgoFnData *out) {
  if (!AiwnPgoUseEnabled() || !name || !*name || !nb || !out) return 0;
  pgo_use_ensure_loaded();
  if (!pgo_use_ht) {
    pgo_stat_missed++;
    return 0;
  }

  uint64_t h = fnv1a_bytes(name, strlen(name), UINT64_C(14695981039346656037));
  uint32_t slot = (uint32_t)h & pgo_use_ht_mask;
  while (pgo_use_ht[slot] != -1) {
    const PgoProfFn *fn = &pgo_use_store.fns[pgo_use_ht[slot]];
    if (fn->nb == nb && fn->cfg_hash == cfg_hash && strcmp(fn->name, name) == 0) {
      out->block_counts = fn->block_counts;
      out->branch_prob = fn->branch_prob;
      out->nb = fn->nb;
      out->entry_raw = fn->raw_counts[0];
      pgo_stat_matched++;
      if (fn->raw_counts[0] > 0) pgo_stat_hot++;
      else pgo_stat_cold++;
      return 1;
    }
    slot = (slot + 1u) & pgo_use_ht_mask;
  }
  pgo_stat_missed++;
  return 0;
}

void AiwnPgoReportUseStats(void) {
  if (!AiwnPgoUseEnabled() || !AiwnPgoTraceEnabled()) return;
  fprintf(stderr,
          "[AIWN_PGO] applied profile '%s': matched %u/%u AOT functions (%u hot, %u cold, %u unmatched, %llu cumulative execs)\n",
          pgo_env_get().use_path, pgo_stat_matched,
          pgo_stat_matched + pgo_stat_missed, pgo_stat_hot, pgo_stat_cold,
          pgo_stat_missed, (unsigned long long)pgo_use_store.total_execs);
}
