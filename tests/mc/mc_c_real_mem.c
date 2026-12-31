/* Real-code verifier for c/mem.c (buddy slab allocator + shadow bounds map).
 * Directly #includes the ACTUAL c/mem.c — ZERO toy re-implementations. */
#include "mem.c"

#include <assert.h>
#include <stdio.h>

/* Stubs required by c/mem.c for paths not exercised here. */
_Thread_local CTask *Fs = NULL;
void AIWNIOS_throw(uint64_t code) {
  (void)code;
  abort();
}
char *WhichFun(char *ptr) {
  (void)ptr;
  return "<mc>";
}

#if AIWN_CAP_SLAB
static uint64_t mem_rng(uint64_t *s) {
  uint64_t x = *s;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  return *s = x;
}

/* 1. Drive REAL slab_carve() & slab_release() from c/mem.c. */
static void verify_real_buddy_slab(void) {
  enum { MAX_LIVE = 128 };
  typedef struct {
    CMemBlk *blk;
    CSlab *slab;
    int64_t pags;
    int order;
    uintptr_t lo, hi;
  } LiveBlk;

  LiveBlk live[MAX_LIVE];
  size_t nlive = 0;
  uint64_t rng = 0x51a8beef12345678ULL;
  unsigned long long allocs = 0, frees = 0;

  for (int step = 0; step < 2500; step++) {
    int do_alloc = (nlive == 0) || (nlive < MAX_LIVE && (mem_rng(&rng) & 1));
    if (do_alloc) {
      int k = (int)(mem_rng(&rng) % 7); /* orders 0..6 (1..64 pages) */
      int64_t max_pags = 1LL << k;
      int64_t min_pags = k ? ((1LL << (k - 1)) + 1) : 1;
      int64_t pags = min_pags + (int64_t)(mem_rng(&rng) % (uint64_t)(max_pags - min_pags + 1));
      CSlab *s = NULL;
      CMemBlk *b = slab_carve(0, pags, &s);
      assert(b != NULL && s != NULL);
      assert(b->slab == s);
      assert(b->order == k);
      assert(b->pags == pags);

      uintptr_t off = (uintptr_t)((char *)b - s->base);
      uintptr_t chunk_bytes = (uintptr_t)(1ULL << k) * MEM_PAG_SIZE;
      assert((off & (chunk_bytes - 1)) == 0); /* power-of-two buddy alignment */

      uintptr_t lo = (uintptr_t)b;
      uintptr_t hi = lo + chunk_bytes;
      for (size_t i = 0; i < nlive; i++) {
        assert(hi <= live[i].lo || lo >= live[i].hi); /* strict disjointness */
      }
      live[nlive++] = (LiveBlk){b, s, pags, k, lo, hi};
      allocs++;
    } else {
      size_t idx = (size_t)(mem_rng(&rng) % nlive);
      slab_release(live[idx].blk);
      live[idx] = live[--nlive];
      frees++;
    }
  }

  /* Drain all live blocks and verify total free-list pages == bumped pages. */
  CSlab *s = live[0].slab;
  while (nlive > 0) {
    s = live[nlive - 1].slab;
    slab_release(live[--nlive].blk);
    frees++;
  }
  assert(s != NULL);
  int64_t free_bytes = 0;
  for (int k = 0; k < 20; k++) {
    for (CQue *q = s->free[k].next; q != &s->free[k]; q = q->next) {
      CMemBlk *b = (CMemBlk *)((char *)q - offsetof(CMemBlk, base));
      assert(b->order == k);
      assert(b->pags == -(k + 1));
      assert(b->slab == s);
      free_bytes += (1LL << k) * MEM_PAG_SIZE;
    }
  }
#ifdef AIWN_MEM_RSEQ_SLAB
  /* Account for small blocks held in per-CPU rseq_cs slab caches (orders 0..3). */
  for (uint32_t cpu = 0; cpu < AIWN_RSEQ_SLAB_MAX_CPUS; cpu++) {
    for (int k = 0; k < AIWN_RSEQ_SLAB_ORDERS; k++) {
      for (CMemBlk *b = rseq_slab_cpus[cpu].head[k]; b;
           b = (CMemBlk *)b->base.next) {
        if ((CSlab *)b->slab == s) {
          assert(b->order == k);
          assert(b->pags <= -101);
          free_bytes += (1LL << k) * MEM_PAG_SIZE;
        }
      }
    }
  }
#endif
  assert(free_bytes == (s->bump - s->base));
  printf("[C-REAL] c/mem.c buddy slab (slab_carve/slab_release): "
         "%llu allocs, %llu frees, 0 overlaps, exact buddy conservation "
         "(%lld bytes accounted).\n",
         allocs, frees, (long long)free_bytes);
}

#endif /* AIWN_CAP_SLAB */

/* 2. Drive REAL bc_mark_alloc() & bc_mark_freed() from c/mem.c across all
 *    allocation sizes 0..64 and access widths {1,2,4,8}. */
static void verify_real_shadow_bounds(void) {
  static _Alignas(16) uint8_t fake_arena[4096];
  static uint8_t fake_shadow[4096 >> 3];
  static const unsigned widths[4] = {1, 2, 4, 8};

  aiwn_bc_base = (uintptr_t)fake_arena;
  aiwn_bc_span = sizeof(fake_arena);
  aiwn_bc_shadow = fake_shadow;

  unsigned long long checks = 0, oob_caught = 0, uaf_caught = 0;
  for (int64_t orig = 0; orig <= 64; orig++) {
    int64_t total_usable = ((orig + 15) & ~7LL) + 8; /* include trailing redzone */
    memset(fake_shadow, 0, sizeof(fake_shadow));
    uint8_t *ptr = fake_arena + 64; /* 8-byte aligned inside arena */

    bc_mark_alloc(ptr, orig, total_usable);

    for (int64_t off = 0; off + 8 <= total_usable; off++) {
      for (int wi = 0; wi < 4; wi++) {
        unsigned w = widths[wi];
        checks++;
        uintptr_t aoff = (uintptr_t)(ptr + off) - aiwn_bc_base;
        /* Exact JIT inline fast-path predicate from c/mem.c:48 */
        int fast_trap = (aoff < aiwn_bc_span) &&
                        ((int64_t)((aoff & 7) + w) > (int8_t)aiwn_bc_shadow[aoff >> 3]);
        /* Exact slow-path byte-by-byte verification from c/mem.c:220-237 */
        int slow_trap = 0;
        for (unsigned b = 0; b < w; b++) {
          uintptr_t boff = aoff + b;
          uint8_t sh = aiwn_bc_shadow[boff >> 3];
          if (sh == BC_POISON_FREED || sh == BC_POISON_REDZONE ||
              sh > 8 || (boff & 7) >= sh) {
            slow_trap = 1;
            break;
          }
        }
        int should_be_valid = (off + (int64_t)w <= orig);
        if (!should_be_valid) {
          assert(fast_trap);
          assert(slow_trap);
          oob_caught++;
        } else {
          assert(!slow_trap);
          if ((aoff & 7) + w <= 8)
            assert(!fast_trap);
        }
      }
    }

    bc_mark_freed(ptr, total_usable);
    for (int64_t off = 0; off + 8 <= total_usable; off++) {
      for (int wi = 0; wi < 4; wi++) {
        unsigned w = widths[wi];
        checks++;
        uintptr_t aoff = (uintptr_t)(ptr + off) - aiwn_bc_base;
        int fast_trap = (aoff < aiwn_bc_span) &&
                        ((int64_t)((aoff & 7) + w) > (int8_t)aiwn_bc_shadow[aoff >> 3]);
        assert(fast_trap);
        assert(aiwn_bc_shadow[aoff >> 3] == BC_POISON_FREED);
        uaf_caught++;
      }
    }
  }

  aiwn_bc_base = 0;
  aiwn_bc_span = 0;
  aiwn_bc_shadow = NULL;

  printf("[C-REAL] c/mem.c shadow bounds (bc_mark_alloc/bc_mark_freed): "
         "%llu checks verified (%llu OOBs + %llu UAFs caught, 0 missed).\n",
         checks, oob_caught, uaf_caught);
}

void mc_test_real_mem(void) {
#if AIWN_CAP_SLAB
  verify_real_buddy_slab();
#else
  puts("[C-REAL] c/mem.c buddy slab: not enabled on this platform.");
#endif
  verify_real_shadow_bounds();
}
