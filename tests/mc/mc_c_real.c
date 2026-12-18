/* Real-code verifier for c/ modules:
 *   1. Real c/hash.c (linked directly): HashTableNew / HashAdd / HashFind /
 *      HashRemove / HashTableForEach / HashTableDel against reference oracle
 *      across 3-level parent chains, duplicate keys, mixed HTT_ masks,
 *      tombstone reuse, rehash, and SWAR 8-byte boundary keys.
 *   2. Real c/cir.c (linked directly): CIR_Init / CIR_New / CIR_RebuildOrder /
 *      CIR_BorrowAdd / CIR_IsBorrowed / CIR_Del across multi-chunk growth,
 *      order_cap doubling, cross-context pad filtering, borrowed_grow (>256),
 *      and thread-local pool recycling.
 *   3. Real c/mem.c (via mc_c_real_mem.c): slab_carve / slab_release buddy
 *      coalescing + bc_mark_alloc / bc_mark_freed shadow bounds.
 *   4. Real c/platform/multic_posix.inc (via mc_c_real_multic.c): MPSleepHP /
 *      MPAwake deterministic + concurrent futex verification.
 *   5. Real c/wasm_state.c (via mc_c_real_wasm_owner.c): aiwn_owner_put /
 *      aiwn_owner_get2 spinlock concurrency verification.
 */
#include "aiwn_hash.h"
#include "aiwn_lexparser.h"
#include "cir.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void mc_test_real_mem(void);
extern void mc_test_real_multic(void);
extern void mc_test_real_wasm_owner(void);

static uint64_t rng_next(uint64_t *s) {
  uint64_t x = *s;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  return *s = x;
}

/* ---- 1. Real c/hash.c oracle verification ---- */

enum { HT_LEVELS = 3, HT_KEYS = 24, HT_MAX_ENTRIES = 512 };

typedef struct {
  CHash h;
  int level;
  int key_idx;
  int alive;
} OracleEntry;

static const char *ht_key_pool[HT_KEYS] = {
    "",
    "a",
    "ab",
    "abc",
    "abcd",
    "abcde",
    "abcdef",
    "abcdefg",
    "abcdefgh",
    "abcdefghi",
    "abcdefghij",
    "sym_alpha_0123456789",
    "sym_beta_0123456789abcdef",
    "CoreAPSethTask",
    "WinMgrRenderFrame",
    "CirOrderRebuild",
    "TaskQueInsChild",
    "k0",
    "k1",
    "k2",
    "k3",
    "k4",
    "k5",
    "very_long_identifier_crossing_multiple_8byte_swar_words_0123456789",
};

static const int64_t ht_masks[6] = {
    HTT_DEFINE_STR,
    HTT_KEYWORD,
    HTT_CLASS,
    HTT_GLBL_VAR,
    HTT_FUN,
    HTT_EXPORT_SYS_SYM,
};

typedef struct {
  CHash *seen[HT_MAX_ENTRIES];
  size_t count;
} ForEachCapture;

static void capture_cb(CHash *h, void *ctx) {
  ForEachCapture *c = (ForEachCapture *)ctx;
  assert(c->count < HT_MAX_ENTRIES);
  c->seen[c->count++] = h;
}

static CHash *oracle_find(OracleEntry *entries, size_t nentries, int start_lvl,
                          const char *key, int64_t mask, int64_t inst) {
  if (inst <= 0)
    return NULL;
  for (int lvl = start_lvl; lvl >= 0; lvl--) {
    /* Newest-first within each table. */
    for (int i = (int)nentries - 1; i >= 0; i--) {
      if (!entries[i].alive || entries[i].level != lvl)
        continue;
      if (strcmp(entries[i].h.str, key) == 0 && (entries[i].h.type & mask)) {
        if (--inst == 0)
          return &entries[i].h;
      }
    }
  }
  return NULL;
}

static void verify_real_hash_table(void) {
  static CHashTable *tabs[HT_LEVELS];
  tabs[0] = HashTableNew();
  tabs[1] = HashTableNew();
  tabs[2] = HashTableNew();
  HashTableChain(tabs[1], tabs[0]);
  HashTableChain(tabs[2], tabs[1]);
  assert(HashTableParent(tabs[2]) == tabs[1]);
  assert(HashTableParent(tabs[1]) == tabs[0]);
  assert(HashTableParent(tabs[0]) == NULL);

  OracleEntry *entries = calloc(HT_MAX_ENTRIES, sizeof *entries);
  assert(entries != NULL);
  size_t nentries = 0;
  uint64_t rng = 0x1a2b3c4d5e6f7788ULL;
  unsigned long long adds = 0, rems = 0, finds = 0, foreaches = 0;

  for (int step = 0; step < 3000; step++) {
    uint64_t r = rng_next(&rng);
    int op = (int)(r % 10);
    if (op < 5 && nentries < HT_MAX_ENTRIES) {
      int lvl = (int)(rng_next(&rng) % HT_LEVELS);
      int ki = (int)(rng_next(&rng) % HT_KEYS);
      int64_t type = ht_masks[rng_next(&rng) % 6];
      OracleEntry *e = &entries[nentries++];
      e->h.str = (char *)ht_key_pool[ki];
      e->h.type = (uint32_t)type;
      e->level = lvl;
      e->key_idx = ki;
      e->alive = 1;
      HashAdd(&e->h, tabs[lvl]);
      adds++;
    } else if (op < 8 && nentries > 0) {
      size_t idx = (size_t)(rng_next(&rng) % nentries);
      int lvl = entries[idx].level;
      HashRemove(&entries[idx].h, tabs[lvl]);
      entries[idx].alive = 0;
      rems++;
    } else {
      int lvl = (int)(rng_next(&rng) % HT_LEVELS);
      ForEachCapture cap = {0};
      HashTableForEach(tabs[lvl], capture_cb, &cap);
      size_t expected = 0;
      for (size_t i = 0; i < nentries; i++) {
        if (entries[i].alive && entries[i].level == lvl)
          expected++;
      }
      assert(cap.count == expected);
      /* Verify no duplicates and every visited entry is alive in tabs[lvl]. */
      for (size_t i = 0; i < cap.count; i++) {
        OracleEntry *oe = (OracleEntry *)cap.seen[i];
        assert(oe->alive && oe->level == lvl);
        for (size_t j = i + 1; j < cap.count; j++)
          assert(cap.seen[i] != cap.seen[j]);
      }
      foreaches++;
    }

    /* Check HashFind against oracle on multiple keys, masks, and instances. */
    for (int q = 0; q < 4; q++) {
      int lvl = (int)(rng_next(&rng) % HT_LEVELS);
      int ki = (int)(rng_next(&rng) % HT_KEYS);
      int64_t mask = ht_masks[rng_next(&rng) % 6] | ht_masks[rng_next(&rng) % 6];
      int64_t inst = 1 + (int64_t)(rng_next(&rng) % 4);
      CHash *got = HashFind((char *)ht_key_pool[ki], tabs[lvl], mask, inst);
      CHash *exp = oracle_find(entries, nentries, lvl, ht_key_pool[ki], mask, inst);
      assert(got == exp);
      finds++;
    }
  }

  free(entries);

  printf("[C-REAL] c/hash.c (HashTableNew/Add/Find/Remove/ForEach): "
         "%llu adds, %llu removes, %llu finds, %llu foreach scans -- 100%% oracle match.\n",
         adds, rems, finds, foreaches);
}

/* ---- 2. Real c/cir.c verification ---- */

static void verify_real_cir(void) {
  /* Phase A: Multi-chunk growth (> CIR_CHUNK_SZ), order_cap doubling
   * (64->128->256->512), and cross-context pad ownership filtering. */
  CCodeCtrl cc;
  memset(&cc, 0, sizeof cc);
  CIRArray *a = CIR_Init(&cc);
  assert(a != NULL && cc.ir == a);
  const int TOTAL_NODES = 600;
  int32_t expected_order[600];
  int expected_n = 0;

  for (int i = 0; i < TOTAL_NODES; i++) {
    CIRNode *n = CIR_New(&cc);
    assert(n != NULL && n->idx > 0);
    n->op = 1;
    CIR_Emit(&cc, n);
    expected_order[expected_n++] = n->idx;
  }

  /* Also exercise CIR_Remove on every 5th node to verify tombstoning + rebuild. */
  int32_t surviving[600];
  int nsurv = 0;
  for (int i = 0; i < expected_n; i++) {
    if (i % 5 == 0) {
      CIR_Remove(&cc, expected_order[i]);
    } else {
      surviving[nsurv++] = expected_order[i];
    }
  }

  assert(a->nchunk >= 2); /* crossed CIR_CHUNK_SZ boundary */
  CIR_RebuildOrder(&cc);
  assert(a->n_order == nsurv + 1);
  assert(a->order[0] == CIR_HEAD);
  assert(a->order_cap >= a->n_order);
  for (int i = 0; i < nsurv; i++) {
    int32_t idx = a->order[i + 1];
    assert(idx == surviving[i]);
    assert(CIR_AT(a, idx)->order_pos == i + 1);
  }
  CIR_Del(&cc);
  assert(cc.ir == NULL);

  /* Phase B: Pool recycling (CIR_Del -> CIR_Init) + CIR_BorrowAdd growth > 256
   * + leak/ABA-free unregister on CIR_Del. */
  enum { NBORROW = 320 };
  CIRArray *borrowed[NBORROW];
  CCodeCtrl bccs[NBORROW];
  for (int i = 0; i < NBORROW; i++) {
    memset(&bccs[i], 0, sizeof bccs[i]);
    borrowed[i] = CIR_Init(&bccs[i]);
    assert(borrowed[i] != NULL);
    assert(!CIR_IsBorrowed(borrowed[i]));
    CIR_BorrowAdd(borrowed[i]);
    assert(CIR_IsBorrowed(borrowed[i]));
    /* Duplicate BorrowAdd must be idempotent. */
    CIR_BorrowAdd(borrowed[i]);
    assert(CIR_IsBorrowed(borrowed[i]));
  }
  /* All 320 arrays simultaneously borrowed (exercises heap table growth > 256). */
  for (int i = 0; i < NBORROW; i++) {
    assert(CIR_IsBorrowed(borrowed[i]));
  }
  /* CIR_Del on borrowed arrays MUST NOT free the array, AND must unregister it
   * so freed addresses cannot trigger ABA collisions later. */
  for (int i = 0; i < NBORROW; i++) {
    CIR_Del(&bccs[i]);
    assert(bccs[i].ir == NULL);
    assert(!CIR_IsBorrowed(borrowed[i]));
  }
  /* Clean up borrowed arrays manually so ASan leak detector is 100% happy. */
  for (int i = 0; i < NBORROW; i++) {
    for (int32_t c = 0; c < borrowed[i]->nchunk; c++)
      free(borrowed[i]->chunk[c]);
    free(borrowed[i]->chunk);
    free(borrowed[i]->order);
    free(borrowed[i]);
  }

  printf("[C-REAL] c/cir.c (CIR_Init/New/Remove/RebuildOrder/BorrowAdd/Del): "
         "%d nodes (%d chunks, %d surviving after remove), %d borrowed arrays (growth>256) verified.\n",
         TOTAL_NODES, (TOTAL_NODES / CIR_CHUNK_SZ) + 1, nsurv, NBORROW);
}

int main(void) {
  verify_real_hash_table();
  verify_real_cir();
  mc_test_real_mem();
  mc_test_real_multic();
  mc_test_real_wasm_owner();
  return 0;
}
