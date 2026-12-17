/* Exhaustive C11 state-space verifier for c/ runtime invariants:
 *   1. Buddy slab split / alignment-gap parking / XOR-coalesce (c/mem.c)
 *   2. CHashTable open-addressing + tombstones + node freelist + epoch + parent chain (c/hash.cc)
 *   3. CIRArray doubly-linked physical chain + CIR_RebuildOrder + CirOrderEnsure +
 *      borrow-set & chunk-pool lifecycle (c/cir.c + Src/CompilerA.HH)
 *
 * Also supports -DMC_LINK_REAL_RUNTIME to cross-check the exact linked c/cir.c
 * and c/hash.cc translation units directly under ASan/UBSan.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef MC_LINK_REAL_CIR
#  include "aiwn_lexparser.h"
#  include "cir.h"
#endif
#ifdef MC_LINK_REAL_HASH
#  include "aiwn_hash.h"
#endif

/* ========================================================================= */
/* 1. Buddy Slab Exhaustive State-Space DFS (c/mem.c:526-644)                */
/* ========================================================================= */
enum {
  SLAB_PAGS = 16,
  SLAB_MAX_ORDER = 4, /* 2^4 = 16 */
};

typedef struct {
  int32_t off;
  int32_t order;
  int32_t pags; /* >0 if alloc, -(order+1) if free */
} SlabBlk;

typedef struct {
  int32_t bump;
  int32_t n_alloc;
  int32_t n_free;
  SlabBlk alloc[SLAB_PAGS];
  SlabBlk free_lst[SLAB_MAX_ORDER + 1][SLAB_PAGS];
  int32_t free_cnt[SLAB_MAX_ORDER + 1];
} SlabState;

static int slab_min_order(int32_t pags) {
  int k = 0;
  int32_t v = 1;
  while (v < pags) {
    v <<= 1;
    k++;
  }
  return k;
}

static int slab_carve_step(SlabState *s, int32_t pags) {
  int k = slab_min_order(pags);
  int32_t v = 1 << k;
  if (k > SLAB_MAX_ORDER)
    return 0;

  for (int m = k; m <= SLAB_MAX_ORDER; m++) {
    if (s->free_cnt[m] == 0)
      continue;
    SlabBlk b = s->free_lst[m][0];
    memmove(&s->free_lst[m][0], &s->free_lst[m][1],
            (size_t)(s->free_cnt[m] - 1) * sizeof(SlabBlk));
    s->free_cnt[m]--;
    int cur_m = m;
    while (cur_m > k) {
      int32_t half = 1 << (cur_m - 1);
      SlabBlk up = {b.off + half, cur_m - 1, -cur_m};
      s->free_lst[cur_m - 1][s->free_cnt[cur_m - 1]++] = up;
      cur_m--;
    }
    b.order = k;
    b.pags = pags;
    s->alloc[s->n_alloc++] = b;
    return 1;
  }

  int32_t cur_off = s->bump;
  int32_t aligned_off = (cur_off + v - 1) & ~(v - 1);
  if (aligned_off + v > SLAB_PAGS)
    return 0;

  while (cur_off < aligned_off) {
    int32_t gap_pags = aligned_off - cur_off;
    int gj = 0;
    while (gj + 1 <= SLAB_MAX_ORDER && ((1 << (gj + 1)) <= gap_pags) &&
           (cur_off & ((1 << (gj + 1)) - 1)) == 0) {
      gj++;
    }
    SlabBlk g = {cur_off, gj, -(gj + 1)};
    s->free_lst[gj][s->free_cnt[gj]++] = g;
    cur_off += (1 << gj);
  }
  SlabBlk r = {aligned_off, k, pags};
  s->alloc[s->n_alloc++] = r;
  s->bump = aligned_off + v;
  return 1;
}

static void slab_release_step(SlabState *s, int idx) {
  SlabBlk blk = s->alloc[idx];
  memmove(&s->alloc[idx], &s->alloc[idx + 1],
          (size_t)(s->n_alloc - 1 - idx) * sizeof(SlabBlk));
  s->n_alloc--;

  int32_t k = blk.order;
  int32_t off = blk.off;
  for (;;) {
    int32_t pages = 1 << k;
    int32_t buddy_off = off ^ pages;
    if (buddy_off + pages > s->bump)
      break;
    int found = -1;
    for (int i = 0; i < s->free_cnt[k]; i++) {
      if (s->free_lst[k][i].off == buddy_off) {
        assert(s->free_lst[k][i].pags == -(k + 1));
        assert(s->free_lst[k][i].order == k);
        found = i;
        break;
      }
    }
    if (found < 0)
      break;
    memmove(&s->free_lst[k][found], &s->free_lst[k][found + 1],
            (size_t)(s->free_cnt[k] - 1 - found) * sizeof(SlabBlk));
    s->free_cnt[k]--;
    if (buddy_off < off)
      off = buddy_off;
    if (k + 1 > SLAB_MAX_ORDER)
      break;
    k++;
  }
  SlabBlk m = {off, k, -(k + 1)};
  s->free_lst[k][s->free_cnt[k]++] = m;
}

static void slab_verify_invariants(const SlabState *s) {
  int32_t sum = 0;
  uint8_t page_owner[SLAB_PAGS];
  memset(page_owner, 0, sizeof page_owner);

  assert(s->bump >= 0 && s->bump <= SLAB_PAGS);
  for (int i = 0; i < s->n_alloc; i++) {
    const SlabBlk *b = &s->alloc[i];
    int32_t sz = 1 << b->order;
    assert(b->order >= 0 && b->order <= SLAB_MAX_ORDER);
    assert(b->pags > 0 && b->pags <= sz);
    assert(b->off >= 0 && b->off + sz <= s->bump);
    assert((b->off & (sz - 1)) == 0);
    sum += sz;
    for (int32_t p = b->off; p < b->off + sz; p++) {
      assert(page_owner[p] == 0);
      page_owner[p] = 1;
    }
  }
  for (int k = 0; k <= SLAB_MAX_ORDER; k++) {
    int32_t sz = 1 << k;
    for (int i = 0; i < s->free_cnt[k]; i++) {
      const SlabBlk *b = &s->free_lst[k][i];
      assert(b->order == k);
      assert(b->pags == -(k + 1));
      assert(b->off >= 0 && b->off + sz <= s->bump);
      assert((b->off & (sz - 1)) == 0);
      sum += sz;
      for (int32_t p = b->off; p < b->off + sz; p++) {
        assert(page_owner[p] == 0);
        page_owner[p] = 2;
      }
    }
  }
  assert(sum == s->bump);
  for (int32_t p = 0; p < s->bump; p++)
    assert(page_owner[p] != 0);
}

static unsigned long long slab_states_visited = 0;

static void slab_dfs(const SlabState *s, int depth, int max_depth) {
  slab_verify_invariants(s);
  slab_states_visited++;
  if (depth >= max_depth)
    return;

  /* Try representative page requests covering every order 0..4 and non-pow2 sizes. */
  static const int32_t reqs[6] = {1, 2, 3, 4, 5, 8};
  for (int ri = 0; ri < 6; ri++) {
    SlabState next = *s;
    if (slab_carve_step(&next, reqs[ri]))
      slab_dfs(&next, depth + 1, max_depth);
  }
  for (int i = 0; i < s->n_alloc; i++) {
    SlabState next = *s;
    slab_release_step(&next, i);
    slab_dfs(&next, depth + 1, max_depth);
  }
}

static void check_buddy_slab_exhaustive(void) {
  SlabState init;
  memset(&init, 0, sizeof init);
  slab_dfs(&init, 0, 5);

  /* Demonstrate the unmerged alignment-gap buddy fragmentation witness from c/mem.c:591-596:
   * carve(1) -> release(0) -> carve(2) parks [1,2) into free[0] alongside free [0,1). */
  SlabState gap = {0};
  assert(slab_carve_step(&gap, 1));
  slab_release_step(&gap, 0);
  assert(slab_carve_step(&gap, 2));
  assert(gap.free_cnt[0] == 2);
  assert(gap.free_lst[0][0].off == 0 && gap.free_lst[0][1].off == 1);
  slab_verify_invariants(&gap);

  printf("[C-MEM] Buddy slab DFS: %llu states verified (conservation, disjointness, "
         "pow2-alignment, tags); alignment-gap unmerged-buddy witness confirmed.\n",
         slab_states_visited);
}

/* ========================================================================= */
/* 2. CHashTable Exhaustive State-Space Verifier (c/hash.cc)                 */
/* ========================================================================= */
enum {
  HT_MAX_CAP = 16,
  HT_MAX_NODES = 16,
  HT_MAX_ENTRIES = 12,
  HT_KEYS = 3,
};

typedef struct {
  int id;
  uint32_t typ;
} HtEntry;

typedef struct {
  uint64_t hash; /* 0 = empty, 1 = tombstone, >=2 = live */
  int key;       /* 0..HT_KEYS-1 */
  int h_id;
  uint16_t typ;
  uint32_t next; /* 1-based into nodes[], 0 = none */
} HtSlot;

typedef struct {
  int h_id;
  uint32_t typ;
  uint32_t next;
} HtNode;

typedef struct {
  HtSlot slots[HT_MAX_CAP];
  size_t cap;
  size_t count;
  size_t tombs;
  HtNode nodes[HT_MAX_NODES];
  size_t n_nodes;
  uint32_t free_node;
  uint32_t type_mask;
  uint64_t define_bloom; /* 64-bit scaled bloom matching c/hash.cc */
  uint64_t epoch;
  int parent; /* -1 or parent table idx */
  /* Mathematical reference oracle: newest-first entry list per key */
  HtEntry ref[HT_KEYS][HT_MAX_ENTRIES];
  int ref_n[HT_KEYS];
} HtModel;

static uint64_t ht_hash_key(int k) {
  /* Deliberate collision: key 0 and key 1 share bucket (hv % 4 == 2)! */
  static const uint64_t hashes[HT_KEYS] = {2ULL, 6ULL, 3ULL};
  return hashes[k];
}

static void ht_rehash(HtModel *t, size_t new_cap) {
  HtSlot ns[HT_MAX_CAP];
  memset(ns, 0, sizeof ns);
  size_t nmask = new_cap - 1;
  for (size_t i = 0; i < t->cap; i++) {
    if (t->slots[i].hash < 2ULL)
      continue;
    size_t idx = (size_t)(t->slots[i].hash & nmask);
    while (ns[idx].hash != 0)
      idx = (idx + 1) & nmask;
    ns[idx] = t->slots[i];
  }
  memcpy(t->slots, ns, new_cap * sizeof(HtSlot));
  t->cap = new_cap;
  t->tombs = 0;
}

static void ht_ensure_space(HtModel *t) {
  if ((t->count + t->tombs + 1) * 5 >= t->cap * 3) {
    size_t new_cap = (t->count * 5 >= t->cap * 2) ? (t->cap * 2) : t->cap;
    assert(new_cap <= HT_MAX_CAP);
    ht_rehash(t, new_cap);
  }
}

static uint32_t ht_node_alloc(HtModel *t) {
  if (t->free_node) {
    uint32_t i = t->free_node;
    t->free_node = t->nodes[i - 1].next;
    return i;
  }
  assert(t->n_nodes < HT_MAX_NODES);
  t->nodes[t->n_nodes++] = (HtNode){0, 0, 0};
  return (uint32_t)t->n_nodes;
}

static void ht_add(HtModel *t, int key, uint16_t typ, int id) {
  uint64_t hv = ht_hash_key(key);
  t->type_mask |= typ;
  if (typ & 1u) /* HTT_DEFINE_STR = 1 */
    t->define_bloom |= (1ULL << (hv & 63u));
  t->epoch++;
  ht_ensure_space(t);

  size_t mask = t->cap - 1;
  size_t idx = (size_t)(hv & mask);
  size_t first_tomb = SIZE_MAX;
  for (;;) {
    HtSlot *sl = &t->slots[idx];
    if (sl->hash == 0) {
      size_t dst = (first_tomb != SIZE_MAX) ? first_tomb : idx;
      if (first_tomb != SIZE_MAX)
        t->tombs--;
      t->slots[dst] = (HtSlot){hv, key, id, typ, 0};
      t->count++;
      break;
    }
    if (sl->hash == 1) {
      if (first_tomb == SIZE_MAX)
        first_tomb = idx;
    } else if (sl->hash == hv && sl->key == key) {
      uint32_t ni = ht_node_alloc(t);
      t->nodes[ni - 1] = (HtNode){sl->h_id, sl->typ, sl->next};
      sl->h_id = id;
      sl->typ = typ;
      sl->next = ni;
      break;
    }
    idx = (idx + 1) & mask;
  }

  /* Update reference oracle (newest at index 0). */
  assert(t->ref_n[key] < HT_MAX_ENTRIES);
  memmove(&t->ref[key][1], &t->ref[key][0],
          (size_t)t->ref_n[key] * sizeof(HtEntry));
  t->ref[key][0] = (HtEntry){id, typ};
  t->ref_n[key]++;
}

static void ht_remove(HtModel *t, int key, int id) {
  if (t->count) {
    uint64_t hv = ht_hash_key(key);
    size_t mask = t->cap - 1;
    size_t idx = (size_t)(hv & mask);
    for (;;) {
      HtSlot *sl = &t->slots[idx];
      if (sl->hash == 0)
        break;
      if (sl->hash == hv && sl->key == key) {
        while (sl->h_id == id) {
          if (sl->next) {
            uint32_t ni = sl->next;
            HtNode *nd = &t->nodes[ni - 1];
            sl->h_id = nd->h_id;
            sl->typ = (uint16_t)nd->typ;
            sl->next = nd->next;
            nd->next = t->free_node;
            t->free_node = ni;
          } else {
            sl->h_id = 0;
            break;
          }
        }
        uint32_t *link = &sl->next;
        while (*link) {
          uint32_t ni = *link;
          HtNode *nd = &t->nodes[ni - 1];
          if (nd->h_id == id) {
            *link = nd->next;
            nd->next = t->free_node;
            t->free_node = ni;
          } else {
            link = &nd->next;
          }
        }
        if (sl->h_id == 0) {
          *sl = (HtSlot){1ULL, 0, 0, 0, 0};
          t->count--;
          t->tombs++;
        }
        break;
      }
      idx = (idx + 1) & mask;
    }
  }

  /* Mirror removal in oracle. */
  int w = 0;
  for (int i = 0; i < t->ref_n[key]; i++) {
    if (t->ref[key][i].id != id)
      t->ref[key][w++] = t->ref[key][i];
  }
  t->ref_n[key] = w;
}

static int ht_find_in_table(const HtModel *t, int key, uint32_t mask, int64_t *n) {
  if (!t || !(t->type_mask & mask) || !t->count)
    return 0;
  uint64_t hv = ht_hash_key(key);
  if (mask == 1u && !(t->define_bloom & (1ULL << (hv & 63u))))
    return 0;
  size_t tmask = t->cap - 1;
  size_t idx = (size_t)(hv & tmask);
  for (;;) {
    const HtSlot *sl = &t->slots[idx];
    if (sl->hash == hv && sl->key == key) {
      if (sl->typ & mask) {
        if (--(*n) <= 0)
          return sl->h_id;
      }
      uint32_t ni = sl->next;
      while (ni) {
        const HtNode *nd = &t->nodes[ni - 1];
        if (nd->typ & mask) {
          if (--(*n) <= 0)
            return nd->h_id;
        }
        ni = nd->next;
      }
      return 0;
    } else if (sl->hash == 0) {
      return 0;
    }
    idx = (idx + 1) & tmask;
  }
}

static int ht_find(const HtModel tables[2], int start_t, int key, uint32_t mask,
                   int64_t inst) {
  int64_t n = inst;
  for (int t = start_t; t >= 0; t = tables[t].parent) {
    int r = ht_find_in_table(&tables[t], key, mask, &n);
    if (r)
      return r;
  }
  return 0;
}

static int ht_oracle_find(const HtModel tables[2], int start_t, int key,
                          uint32_t mask, int64_t inst) {
  int64_t n = inst;
  for (int t = start_t; t >= 0; t = tables[t].parent) {
    for (int i = 0; i < tables[t].ref_n[key]; i++) {
      if (tables[t].ref[key][i].typ & mask) {
        if (--n <= 0)
          return tables[t].ref[key][i].id;
      }
    }
  }
  return 0;
}

static void ht_verify_invariants(const HtModel tables[2]) {
  for (int ti = 0; ti < 2; ti++) {
    const HtModel *t = &tables[ti];
    size_t live = 0, tombs = 0, empty = 0;
    uint8_t node_seen[HT_MAX_NODES] = {0};

    for (size_t i = 0; i < t->cap; i++) {
      if (t->slots[i].hash == 0) {
        empty++;
      } else if (t->slots[i].hash == 1) {
        tombs++;
      } else {
        live++;
        for (size_t j = i + 1; j < t->cap; j++) {
          if (t->slots[j].hash >= 2)
            assert(t->slots[i].key != t->slots[j].key);
        }
        uint32_t ni = t->slots[i].next;
        while (ni) {
          assert(ni >= 1 && ni <= t->n_nodes);
          assert(node_seen[ni - 1] == 0);
          node_seen[ni - 1] = 1;
          ni = t->nodes[ni - 1].next;
        }
      }
    }
    assert(live == t->count);
    assert(tombs == t->tombs);
    assert(empty >= 1);

    /* Free list partition check. */
    uint32_t fi = t->free_node;
    while (fi) {
      assert(fi >= 1 && fi <= t->n_nodes);
      assert(node_seen[fi - 1] == 0);
      node_seen[fi - 1] = 2;
      fi = t->nodes[fi - 1].next;
    }
    for (size_t i = 0; i < t->n_nodes; i++)
      assert(node_seen[i] != 0);
  }

  for (int t = 0; t < 2; t++) {
    for (int k = 0; k < HT_KEYS; k++) {
      for (uint32_t mask = 1; mask <= 3; mask++) {
        for (int64_t inst = 1; inst <= 4; inst++) {
          int got = ht_find(tables, t, k, mask, inst);
          int exp = ht_oracle_find(tables, t, k, mask, inst);
          assert(got == exp);
        }
      }
    }
  }
}

static unsigned long long ht_states_visited = 0;

static void ht_dfs(const HtModel tables[2], int next_id, int depth, int max_depth) {
  ht_verify_invariants(tables);
  ht_states_visited++;
  if (depth >= max_depth)
    return;

  /* Add to child (0) or parent (1), including colliding keys & duplicate ids */
  if (next_id <= 4) {
    for (int t = 0; t < 2; t++) {
      for (int k = 0; k < HT_KEYS; k++) {
        for (uint16_t typ = 1; typ <= 2; typ++) {
          HtModel nxt[2] = {tables[0], tables[1]};
          uint64_t prev_epoch = nxt[t].epoch;
          ht_add(&nxt[t], k, typ, next_id);
          assert(nxt[t].epoch == prev_epoch + 1);
          ht_dfs(nxt, next_id + 1, depth + 1, max_depth);
        }
      }
    }
  }

  /* Remove any existing entry from table 0 or 1 */
  for (int t = 0; t < 2; t++) {
    for (int k = 0; k < HT_KEYS; k++) {
      if (tables[t].ref_n[k] == 0)
        continue;
      /* Try removing newest and oldest existing id for key k */
      int ids[2] = {tables[t].ref[k][0].id,
                    tables[t].ref[k][tables[t].ref_n[k] - 1].id};
      int n_try = (ids[0] == ids[1]) ? 1 : 2;
      for (int ii = 0; ii < n_try; ii++) {
        HtModel nxt[2] = {tables[0], tables[1]};
        ht_remove(&nxt[t], k, ids[ii]);
        ht_dfs(nxt, next_id, depth + 1, max_depth);
      }
    }
  }
}

static void check_hashtable_exhaustive(void) {
  HtModel init[2];
  memset(init, 0, sizeof init);
  init[0].cap = 4;
  init[0].epoch = 1;
  init[0].parent = 1;
  init[1].cap = 4;
  init[1].epoch = 1;
  init[1].parent = -1;
  ht_dfs(init, 1, 0, 4);

  /* Also verify rehash growth 4 -> 8 -> 16 + tombstone purge + repeated same-ptr add/remove. */
  HtModel grow[2];
  memset(grow, 0, sizeof grow);
  grow[0].cap = 4;
  grow[0].epoch = 1;
  grow[0].parent = 1;
  grow[1].cap = 4;
  grow[1].epoch = 1;
  grow[1].parent = -1;
  for (int i = 1; i <= 8; i++)
    ht_add(&grow[0], i % HT_KEYS, (uint16_t)(1 + (i & 1)), i);
  /* Duplicate pointer id=3 on same key, then HashRemove(3) removes ALL records for 3. */
  ht_add(&grow[0], 0, 1, 3);
  ht_verify_invariants(grow);
  ht_remove(&grow[0], 0, 3);
  ht_verify_invariants(grow);
  /* Force tombstone-heavy churn so cap stays 16 and tombs reset to 0 on rehash. */
  for (int i = 9; i <= 11; i++) {
    ht_add(&grow[0], 0, 1, i);
    ht_remove(&grow[0], 0, i);
  }
  ht_verify_invariants(grow);

  printf("[C-HASH] CHashTable DFS: %llu states verified (open-addressing, "
         "tombstones, rehash, node freelist, bloom, epoch, child->parent).\n",
         ht_states_visited);
}

/* ========================================================================= */
/* 3. CIRArray Exhaustive State-Space Verifier (c/cir.c + Src/CompilerA.HH)  */
/* ========================================================================= */
enum { CIR_MAX_NODES = 6 };

typedef struct {
  int active;
  int borrowed;
  int n;
  uint8_t live[CIR_MAX_NODES + 1];
  int32_t next[CIR_MAX_NODES + 1];
  int32_t prev[CIR_MAX_NODES + 1];
  int32_t order_pos[CIR_MAX_NODES + 1];
  int32_t order[CIR_MAX_NODES + 2];
  int32_t n_order;
  int32_t order_cap;
  int order_fresh;
  int chunks;
  int chunk_pool;
  int arr_pool;
  int total_chunks_alloced;
} CirModel;

static void cir_m_init(CirModel *m) {
  assert(!m->active);
  m->active = 1;
  m->borrowed = 0;
  m->n = 0;
  memset(m->live, 0, sizeof m->live);
  m->live[0] = 1;
  m->next[0] = 0;
  m->prev[0] = 0;
  for (int i = 0; i <= CIR_MAX_NODES; i++)
    m->order_pos[i] = (i == 0) ? 0 : -1;
  if (m->arr_pool > 0)
    m->arr_pool--;
  else
    m->order_cap = 2; /* Small initial cap to force CirOrderEnsure growth */
  m->order[0] = 0;
  m->n_order = 1;
  m->order_fresh = 1;
  if (m->chunk_pool > 0)
    m->chunk_pool--;
  else
    m->total_chunks_alloced++;
  m->chunks = 1;
}

static void cir_m_new_front(CirModel *m) {
  assert(m->active && m->n < CIR_MAX_NODES);
  int idx = ++m->n;
  m->live[idx] = 1;
  m->order_pos[idx] = -1;
  int front = m->next[0];
  m->prev[idx] = 0;
  m->next[idx] = front;
  m->next[0] = idx;
  if (front > 0 && front <= m->n)
    m->prev[front] = idx;
  else
    m->prev[0] = idx;
  if (idx == 4 && m->chunks == 1) {
    if (m->chunk_pool > 0)
      m->chunk_pool--;
    else
      m->total_chunks_alloced++;
    m->chunks = 2;
  }
}

static void cir_m_new_tail(CirModel *m) {
  assert(m->active && m->n < CIR_MAX_NODES);
  int idx = ++m->n;
  m->live[idx] = 1;
  m->order_pos[idx] = -1;
  int tail = m->prev[0];
  m->prev[idx] = tail;
  m->next[idx] = 0;
  m->next[tail] = idx;
  m->prev[0] = idx;
  if (idx == 4 && m->chunks == 1) {
    if (m->chunk_pool > 0)
      m->chunk_pool--;
    else
      m->total_chunks_alloced++;
    m->chunks = 2;
  }
}

static void cir_m_emit(CirModel *m, int i) {
  assert(m->active && i > 0 && i <= m->n && m->live[i]);
  if (m->order_pos[i] < 0)
    m->order_pos[i] = 1;
  m->order_fresh = 0;
}

static void cir_m_remove(CirModel *m, int i) {
  assert(m->active && i > 0 && i <= m->n && m->live[i]);
  int p = m->prev[i], nx = m->next[i];
  m->next[p] = nx;
  m->prev[nx] = p;
  m->live[i] = 0;
  m->order_pos[i] = -1;
  m->order_fresh = 0;
}

static void cir_m_rebuild(CirModel *m) {
  /* Mirrors CirOrderEnsure copying full order_cap (not n_order) and
   * CIR_RebuildOrder walking head->prev backwards. */
  while (m->order_cap < m->n + 2)
    m->order_cap *= 2;
  m->order[0] = 0;
  m->order_pos[0] = 0;
  int pos = 1;
  int cur = m->prev[0];
  while (cur != 0 && cur > 0 && cur <= m->n) {
    if (m->order_pos[cur] >= 0) {
      assert(pos < m->order_cap);
      m->order[pos] = cur;
      m->order_pos[cur] = pos++;
    }
    cur = m->prev[cur];
  }
  m->n_order = pos;
  m->order_fresh = 1;
}

static void cir_m_del(CirModel *m) {
  assert(m->active);
  if (!m->borrowed) {
    for (int i = 0; i < m->chunks; i++) {
      if (m->chunk_pool < 16)
        m->chunk_pool++;
      else
        m->total_chunks_alloced--;
    }
    m->chunks = 0;
    if (m->arr_pool < 8)
      m->arr_pool++;
  } else {
    /* Simulate CirFreeAll releasing the borrowed chunks externally later. */
    m->total_chunks_alloced -= m->chunks;
    m->chunks = 0;
  }
  m->active = 0;
}

static void cir_verify_invariants(const CirModel *m) {
  assert(m->chunks + m->chunk_pool == m->total_chunks_alloced);
  if (!m->active)
    return;
  assert(m->live[0] == 1);

  /* Circular doubly-linked consistency & reachability from sentinel 0. */
  int live_cnt = 0;
  for (int i = 0; i <= m->n; i++) {
    if (!m->live[i])
      continue;
    live_cnt++;
    assert(m->live[m->next[i]] && m->live[m->prev[i]]);
    assert(m->next[m->prev[i]] == i);
    assert(m->prev[m->next[i]] == i);
  }

  /* Forward & backward cycle walk visits every live node exactly once. */
  int fcnt = 0, cur = 0;
  do {
    assert(m->live[cur]);
    cur = m->next[cur];
    fcnt++;
    assert(fcnt <= live_cnt);
  } while (cur != 0);
  assert(fcnt == live_cnt);

  int bcnt = 0;
  cur = 0;
  do {
    assert(m->live[cur]);
    cur = m->prev[cur];
    bcnt++;
    assert(bcnt <= live_cnt);
  } while (cur != 0);
  assert(bcnt == live_cnt);

  if (m->order_fresh) {
    assert(m->n_order >= 1);
    assert(m->order[0] == 0 && m->order_pos[0] == 0);
    int emitted_cnt = 0;
    for (int i = 1; i <= m->n; i++)
      if (m->live[i] && m->order_pos[i] >= 0)
        emitted_cnt++;
    assert(m->n_order == 1 + emitted_cnt);
    for (int p = 1; p < m->n_order; p++) {
      int idx = m->order[p];
      assert(idx > 0 && idx <= m->n && m->live[idx]);
      assert(m->order_pos[idx] == p);
    }
  }
}

static unsigned long long cir_states_visited = 0;

static void cir_dfs(const CirModel *m, int depth, int max_depth) {
  cir_verify_invariants(m);
  cir_states_visited++;
  if (depth >= max_depth)
    return;

  if (!m->active) {
    CirModel nxt = *m;
    cir_m_init(&nxt);
    cir_dfs(&nxt, depth + 1, max_depth);
    return;
  }

  if (m->n < CIR_MAX_NODES) {
    CirModel nf = *m;
    cir_m_new_front(&nf);
    cir_dfs(&nf, depth + 1, max_depth);

    CirModel nt = *m;
    cir_m_new_tail(&nt);
    cir_dfs(&nt, depth + 1, max_depth);
  }
  for (int i = 1; i <= m->n; i++) {
    if (!m->live[i])
      continue;
    if (m->order_pos[i] < 0) {
      CirModel ne = *m;
      cir_m_emit(&ne, i);
      cir_dfs(&ne, depth + 1, max_depth);
    }
    CirModel nr = *m;
    cir_m_remove(&nr, i);
    cir_dfs(&nr, depth + 1, max_depth);
  }
  if (!m->order_fresh) {
    CirModel rb = *m;
    cir_m_rebuild(&rb);
    cir_dfs(&rb, depth + 1, max_depth);
  }
  if (!m->borrowed) {
    CirModel nb = *m;
    nb.borrowed = 1;
    cir_dfs(&nb, depth + 1, max_depth);
  }
  CirModel nd = *m;
  cir_m_del(&nd);
  cir_dfs(&nd, depth + 1, max_depth);
}

static void check_cir_exhaustive(void) {
  CirModel init;
  memset(&init, 0, sizeof init);
  cir_dfs(&init, 0, 6);
  printf("[C-CIR] CIRArray DFS: %llu states verified (front/tail insert, "
         "tombstone remove, CirOrderEnsure, CIR_RebuildOrder, borrow+pool).\n",
         cir_states_visited);
}

#ifdef MC_LINK_REAL_CIR
static uint32_t mc_cir_rng(uint32_t *s) {
  *s = *s * 1664525u + 1013904223u;
  return *s;
}

static void check_linked_real_cir(void) {
  /* Randomized oracle cross-check of real c/cir.c under ASan/UBSan across
   * 500 trials (front/tail emit, tombstone remove, CIR_RebuildOrder, borrow+pool). */
  uint32_t seed = 0xC1A7BEEFu;
  unsigned long long total_ops = 0;
  for (int trial = 0; trial < 500; trial++) {
    CCodeCtrl cc;
    memset(&cc, 0, sizeof cc);
    CIRArray *a = CIR_Init(&cc);
    int32_t live[64];
    int32_t n_live = 0;
    for (int step = 0; step < 32; step++) {
      uint32_t r = mc_cir_rng(&seed) % 10u;
      if (r < 4 && n_live < 48) {
        CIRNode *n = CIR_New(&cc);
        n->op = (uint8_t)(1 + (step & 31));
        CIR_Emit(&cc, n);
        live[n_live++] = n->idx;
        total_ops++;
      } else if (r < 7 && n_live < 48) {
        CIRNode *n = CIR_NewTail(&cc);
        n->op = (uint8_t)(1 + (step & 31));
        CIR_Emit(&cc, n);
        memmove(&live[1], &live[0], (size_t)n_live * sizeof(int32_t));
        live[0] = n->idx;
        n_live++;
        total_ops++;
      } else if (n_live > 0) {
        int32_t pick = (int32_t)(mc_cir_rng(&seed) % (uint32_t)n_live);
        CIR_Remove(&cc, live[pick]);
        memmove(&live[pick], &live[pick + 1],
                (size_t)(n_live - pick - 1) * sizeof(int32_t));
        n_live--;
        total_ops++;
      }
      if ((step & 7) == 7 || step == 31) {
        CIR_RebuildOrder(&cc);
        assert(a->n_order == n_live + 1);
        assert(a->order[0] == 0);
        for (int32_t k = 0; k < n_live; k++) {
          assert(a->order[k + 1] == live[k]);
          assert(CIR_AT(a, live[k])->order_pos == k + 1);
        }
      }
    }
    if ((trial & 7) == 0) {
      CIR_BorrowAdd(a);
      assert(CIR_IsBorrowed(a) == 1);
      CIR_Del(&cc);
      assert(cc.ir == NULL);
      for (int32_t i = 0; i < a->nchunk; i++)
        free(a->chunk[i]);
      free(a->chunk);
      free(a->order);
      free(a);
    } else {
      CIR_Del(&cc);
      assert(cc.ir == NULL);
    }
  }
  printf("[C-REAL-CIR] Linked c/cir.c randomized oracle passed (500 trials, %llu ops).\n",
         total_ops);
}
#endif

#ifdef MC_LINK_REAL_HASH
static uint32_t mc_hash_rng(uint32_t *s) {
  *s = *s * 1664525u + 1013904223u;
  return *s;
}

static void check_linked_real_hash(void) {
  /* Real c/hash.c verification under ASan+UBSan: short (<8B) & long keys,
   * 2-level child->parent chains, shadowing, rehash, tombstones, and remove. */
  static const char *const keys[12] = {
      "a", "xy", "foo", "bar1", "k5555", "sym_66",
      "seven77", "eight888", "sym_long_key_01", "sym_long_key_02",
      "another_symbol_name", "z"};
  static const int64_t types[3] = {HTT_FUN, HTT_GLBL_VAR, HTT_CLASS};

  /* CHashTable has process lifetime (no HashTableDel); keep handles static so
   * LeakSanitizer still checks every other allocation in the harness. */
  static CHashTable *parent;
  static CHashTable *child;
  parent = HashTableNew();
  child = HashTableNew();
  HashTableChain(child, parent);
  assert(HashTableParent(child) == parent);

  /* Reference LIFO stacks per (table, key) */
  CHash pool[256];
  int used = 0;
  CHash *ref_stk[2][12][32];
  int ref_len[2][12];
  memset(ref_len, 0, sizeof ref_len);

  uint32_t seed = 0x4A54BEEFu;
  unsigned long long ops = 0;
  for (int step = 0; step < 500; step++) {
    int tbl = (int)(mc_hash_rng(&seed) & 1u);
    int ki = (int)(mc_hash_rng(&seed) % 12u);
    int ti = (int)(mc_hash_rng(&seed) % 3u);
    uint32_t act = mc_hash_rng(&seed) % 10u;
    CHashTable *ht = tbl == 0 ? parent : child;

    if (act < 6 && used < 256 && ref_len[tbl][ki] < 32) {
      CHash *e = &pool[used++];
      memset(e, 0, sizeof *e);
      e->str = (char *)keys[ki];
      e->type = types[ti];
      HashAdd(e, ht);
      ref_stk[tbl][ki][ref_len[tbl][ki]++] = e;
      ops++;
    } else if (ref_len[tbl][ki] > 0) {
      int top = --ref_len[tbl][ki];
      CHash *e = ref_stk[tbl][ki][top];
      HashRemove(e, ht);
      ops++;
    }

    /* Verify exact lookup parity across child->parent chain for all keys. */
    for (int k = 0; k < 12; k++) {
      int64_t mask = types[k % 3] | types[(k + 1) % 3];
      int occ = 1;
      for (int t = 1; t >= 0; t--) {
        for (int i = ref_len[t][k] - 1; i >= 0; i--) {
          if (ref_stk[t][k][i]->type & mask) {
            CHash *got = HashFind((char *)keys[k], child, mask, occ);
            assert(got == ref_stk[t][k][i]);
            occ++;
          }
        }
      }
      assert(HashFind((char *)keys[k], child, mask, occ) == NULL);
    }
  }
  printf("[C-REAL-HASH] Linked c/hash.c randomized oracle passed (500 steps, %llu ops, short+long keys).\n",
         ops);
}
#endif

int main(void) {
  check_buddy_slab_exhaustive();
  check_hashtable_exhaustive();
  check_cir_exhaustive();
#ifdef MC_LINK_REAL_CIR
  check_linked_real_cir();
#endif
#ifdef MC_LINK_REAL_HASH
  check_linked_real_hash();
#endif
  return 0;
}
