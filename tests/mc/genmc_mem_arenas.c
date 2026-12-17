/*
 * GenMC / C11 verification harness for concurrent per-arena allocation/free
 * and atomic heap byte accounting (c/mem.c: PickArenaMT, mem_arena_lock,
 * mem_arena_unlock, and hc->used_u8s atomic RMW).
 *
 * Run with GenMC:
 *   genmc -- tests/mc/genmc_mem_arenas.c
 * Or natively:
 *   clang -std=c11 -O1 -fsanitize=address,undefined -pthread \
 *     tests/mc/genmc_mem_arenas.c -o /tmp/genmc_mem_arenas
 */

#include "mc_shims.h"

#define MC_NUM_ARENAS 4

typedef struct McQue {
  struct McQue *next, *last;
} McQue;

typedef struct McMemUnused {
  struct McMemUnused *next;
  struct McMemUnused *last;
  struct McHeapCtrl *hc;
  int64_t which_bucket;
  int64_t sz;
} McMemUnused;

typedef struct McHeapCtrlArena {
  McMemUnused *heap_hash[2];
  McQue used_head;
} McHeapCtrlArena;

typedef struct McHeapCtrl {
  int32_t hc_signature;
  int64_t used_u8s;
  int64_t arena_lock;
  McHeapCtrlArena arenas[MC_NUM_ARENAS];
} McHeapCtrl;

static inline void mc_que_init(McQue *q) {
  q->next = q;
  q->last = q;
}

static inline void mc_que_ins(McQue *a, McQue *to) {
  McQue *next = to->next;
  a->next = next;
  a->last = to;
  to->next = a;
  next->last = a;
}

static inline void mc_que_rem(McQue *a) {
  McQue *next = a->next;
  McQue *last = a->last;
  next->last = last;
  last->next = next;
}

/* Mirrors c/mem.c PickArenaMT / mem_arena_lock / mem_arena_unlock */
static McHeapCtrlArena *mc_pick_arena(McHeapCtrl *hc, uint32_t hint,
                                      int64_t *out_idx) {
  uint32_t h = hint & (MC_NUM_ARENAS - 1);
  uint64_t bit = 1ull << h;
  if (!(__atomic_fetch_or((uint64_t *)&hc->arena_lock, bit, __ATOMIC_ACQUIRE) &
        bit)) {
    *out_idx = (int64_t)h;
    return &hc->arenas[h];
  }
  for (;;) {
    for (uint32_t i = 1; i < MC_NUM_ARENAS; i++) {
      uint32_t a = (h + i) & (MC_NUM_ARENAS - 1);
      uint64_t m = 1ull << a;
      if (!(__atomic_fetch_or((uint64_t *)&hc->arena_lock, m,
                              __ATOMIC_ACQUIRE) &
            m)) {
        *out_idx = (int64_t)a;
        return &hc->arenas[a];
      }
    }
    MC_PAUSE();
  }
}

static inline void mc_arena_lock(McHeapCtrl *hc, int64_t idx) {
  uint64_t mask = 1ull << (unsigned)idx;
  while (__atomic_fetch_or((uint64_t *)&hc->arena_lock, mask,
                           __ATOMIC_ACQUIRE) &
         mask)
    MC_PAUSE();
}

static inline void mc_arena_unlock(McHeapCtrl *hc, int64_t idx) {
  uint64_t mask = 1ull << (unsigned)idx;
  __atomic_fetch_and((uint64_t *)&hc->arena_lock, ~mask, __ATOMIC_RELEASE);
}

static McHeapCtrl g_hc;
static McMemUnused g_nodes[4];
static void *g_handoff_ptr;

static void *mc_alloc_node(McHeapCtrl *hc, McMemUnused *node, int64_t sz,
                           uint32_t hint) {
  int64_t arena_idx = 0;
  McHeapCtrlArena *arena = mc_pick_arena(hc, hint, &arena_idx);
  node->sz = sz;
  node->which_bucket = arena_idx;
  node->hc = hc;
  mc_que_ins((McQue *)node, &arena->used_head);
  __atomic_fetch_add(&hc->used_u8s, sz, __ATOMIC_RELAXED);
  mc_arena_unlock(hc, arena_idx);
  return node + 1;
}

static void mc_free_node(void *ptr) {
  McMemUnused *un = (McMemUnused *)ptr - 1;
  McHeapCtrl *hc = un->hc;
  assert(hc && hc->hc_signature == 'H');
  int64_t cnt = un->sz;
  int64_t which_bucket = un->which_bucket;
  __atomic_fetch_sub(&hc->used_u8s, cnt, __ATOMIC_RELAXED);
  mc_arena_lock(hc, which_bucket);
  un->hc = NULL;
  mc_que_rem((McQue *)un);
  McHeapCtrlArena *arena = &hc->arenas[which_bucket];
  un->next = arena->heap_hash[0];
  arena->heap_hash[0] = un;
  mc_arena_unlock(hc, which_bucket);
}

static void *worker0(void *arg) {
  (void)arg;
  void *p0 = mc_alloc_node(&g_hc, &g_nodes[0], 64, 0);
  void *p1 = mc_alloc_node(&g_hc, &g_nodes[1], 128, 0);
  /* Hand off p1 for cross-thread free on its owning arena. */
  __atomic_store_n(&g_handoff_ptr, p1, __ATOMIC_RELEASE);
  mc_free_node(p0);
  return NULL;
}

static void *worker1(void *arg) {
  (void)arg;
  void *p2 = mc_alloc_node(&g_hc, &g_nodes[2], 64, 1);
  void *p3 = mc_alloc_node(&g_hc, &g_nodes[3], 256, 0);
  void *handoff = NULL;
  while (!(handoff = __atomic_load_n(&g_handoff_ptr, __ATOMIC_ACQUIRE))) {
    MC_ASSUME(__atomic_load_n(&g_handoff_ptr, __ATOMIC_ACQUIRE) != NULL);
    MC_PAUSE();
  }
  mc_free_node(handoff);
  mc_free_node(p2);
  mc_free_node(p3);
  return NULL;
}

static void run_once(void) {
  g_hc.hc_signature = 'H';
  g_hc.used_u8s = 0;
  g_hc.arena_lock = 0;
  __atomic_store_n(&g_handoff_ptr, NULL, __ATOMIC_RELAXED);
  for (int i = 0; i < MC_NUM_ARENAS; i++) {
    g_hc.arenas[i].heap_hash[0] = NULL;
    g_hc.arenas[i].heap_hash[1] = NULL;
    mc_que_init(&g_hc.arenas[i].used_head);
  }

  pthread_t t0, t1;
  int rc0 = pthread_create(&t0, NULL, worker0, NULL);
  int rc1 = pthread_create(&t1, NULL, worker1, NULL);
  assert(rc0 == 0 && rc1 == 0);
  pthread_join(t0, NULL);
  pthread_join(t1, NULL);

  assert(__atomic_load_n(&g_hc.used_u8s, __ATOMIC_SEQ_CST) == 0);
  assert(__atomic_load_n(&g_hc.arena_lock, __ATOMIC_SEQ_CST) == 0);
  for (int i = 0; i < MC_NUM_ARENAS; i++)
    assert(g_hc.arenas[i].used_head.next == &g_hc.arenas[i].used_head);
}

int main(void) {
#ifdef __GENMC__
  run_once();
#else
  for (int i = 0; i < 1000; i++)
    run_once();
#endif
  return 0;
}
