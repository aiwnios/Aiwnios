/*
 * Ordinary allocations through the actual C runtime data-heap interface.
 * Valid alloc/free with exclusive payload ownership, concurrent heap use,
 * and cross-thread ownership transfer across a completed join. Data heaps only.
 */
#include "aiwn_mem.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do {                                                       \
  if (!(expr)) {                                                               \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);               \
    abort();                                                                   \
  }                                                                            \
} while (0)

/* The test passes explicit heap handles and never enters a guest task or
 * an exceptional path. */
_Thread_local CTask *Fs;
void AIWNIOS_throw(uint64_t code) {
  fprintf(stderr, "Unexpected runtime throw (%" PRIx64 ")\n", code);
  abort();
}
char *WhichFun(char *ptr) {
  (void)ptr;
  return "<heap ownership fixture>";
}

enum { HEAPS = 2, LIVE = 20, ARENAS = 16, ROUNDS = 8 };
typedef struct {
  CHeapCtrl *heap;
  uint8_t *ptr;
  size_t requested, charge;
  int64_t arena;
  unsigned generation;
} Allocation;
static CHeapCtrl *heaps[HEAPS];
static Allocation slots[LIVE];
static unsigned allocated, released, reused, handed_off, checkpoints, generation;

static size_t public_charge(size_t requested) {
  const size_t total = requested + sizeof(CMemUnused);
  if (total > MEM_HEAP_HASH_SIZE)
    return total;
  size_t charge = 64;
  while (charge < total)
    charge *= 2;
  return charge;
}
static size_t class_index(size_t charge) {
  size_t index = 0, cap = 64;
  while (cap < charge) {
    ++index;
    cap *= 2;
  }
  CHECK(index < 5 && cap == charge);
  return index;
}
static CMemUnused *header(const Allocation *a) {
  return (CMemUnused *)a->ptr - 1;
}

static uint8_t pattern(unsigned id, size_t i) {
  return (uint8_t)(id * 73u + (uint32_t)i * 37u + ((uint32_t)i >> 3));
}
static Allocation alloc(CHeapCtrl *heap, size_t bytes, bool zero) {
  Allocation a = {.heap = heap, .requested = bytes,
                  .charge = public_charge(bytes), .generation = ++generation};
  a.ptr = zero ? A_CALLOC((int64_t)bytes, heap) : A_MALLOC((int64_t)bytes, heap);
  CHECK(a.ptr && MSize(a.ptr) == (int64_t)(a.charge - sizeof(CMemUnused)));
  const CMemUnused *h = header(&a);
  CHECK(h->hc == heap && h->sz == (int64_t)a.charge);
  a.arena = h->which_bucket;
  CHECK(a.arena >= 0 && a.arena < ARENAS);
  for (size_t i = 0; i < bytes; ++i) {
    if (zero)
      CHECK(a.ptr[i] == 0);
    a.ptr[i] = pattern(a.generation, i);
  }
  ++allocated;
  return a;
}

static uintptr_t address(const Allocation *a) {
  return (uintptr_t)header(a);
}

static void validate_all(void) {
  bool seen[LIVE] = {0};
  for (size_t h = 0; h < HEAPS; ++h) {
    size_t expected_used = 0, mem_bytes = 0, list_bytes = 0;
    for (size_t i = 0; i < LIVE; ++i) {
      Allocation *a = &slots[i];
      if (!a->ptr || a->heap != heaps[h]) continue;
      expected_used += a->charge;
      CHECK(header(a)->hc == a->heap && header(a)->which_bucket == a->arena);
      for (size_t j = 0; j < a->requested; ++j)
        CHECK(a->ptr[j] == pattern(a->generation, j));
      const uintptr_t start = address(a);
      for (size_t j = 0; j < LIVE; ++j) {
        const Allocation *other = &slots[j];
        if (j == i || !other->ptr) continue;
        const uintptr_t neighbor = address(other);
        CHECK(start + a->charge <= neighbor || neighbor + other->charge <= start);
      }
    }
    const CHeapCtrl *hc = heaps[h];
    CHECK(hc->used_u8s == (int64_t)expected_used);
    CHECK(hc->locked_flags == 0 && hc->arena_lock == 0);

    const CQue *backing = &hc->mem_blks, *last = backing;
    size_t bound = 0;
    for (const CQue *q = backing->next; q != backing; q = q->next) {
      CHECK(q && q->last == last && ++bound < 512);
      const CMemBlk *blk = (const CMemBlk *)q;
      CHECK(blk->pags > 0);
      mem_bytes += (size_t)blk->pags * MEM_PAG_SIZE;
      last = q;
    }
    CHECK(backing->last == last && hc->alloced_u8s == (int64_t)mem_bytes);
    CHECK(expected_used <= mem_bytes);
    for (size_t a = 0; a < ARENAS; ++a) {
      const CQue *list = (const CQue *)&hc->arenas[a].used_next;
      const CQue *prev = list;
      for (const CQue *q = list->next; q != list; q = q->next) {
        CHECK(q && q->last == prev);
        size_t i;
        for (i = 0; i < LIVE; ++i)
          if (slots[i].ptr && (uintptr_t)q == address(&slots[i]))
            break;
        CHECK(i < LIVE && !seen[i] && slots[i].heap == hc &&
              slots[i].arena == (int64_t)a);
        seen[i] = true;
        list_bytes += slots[i].charge;
        prev = q;
      }
      CHECK(list->last == prev);
    }
    CHECK(list_bytes == expected_used);
  }
  for (size_t i = 0; i < LIVE; ++i)
    CHECK(seen[i] == (slots[i].ptr != NULL));
  ++checkpoints;
}

static void recycle(size_t i) {
  Allocation a = slots[i];
  CHECK(a.ptr);
  const uintptr_t key = address(&a);
  slots[i] = (Allocation){0};
  A_FREE(a.ptr);
  ++released;
  if (a.charge <= MEM_HEAP_HASH_SIZE) {
    /* Observe the owning arena's free-list head. Never dereference a
     * formerly live user pointer after releasing it. */
    CHECK((uintptr_t)a.heap->arenas[a.arena].heap_hash[class_index(a.charge)] == key);
  }
  validate_all();
}

static void expect_exact_reuse(CHeapCtrl *heap, size_t requested) {
  CHECK(!slots[0].ptr && public_charge(requested) <= MEM_HEAP_HASH_SIZE);
  slots[0] = alloc(heap, requested, false);
  validate_all();
  const uintptr_t key = address(&slots[0]);
  recycle(0);
  slots[0] = alloc(heap, requested, true);
  CHECK(address(&slots[0]) == key);
  ++reused;
  validate_all();
  recycle(0);
}

static void ordinary_rounds(void) {
  /* Sizes immediately before/after the small-class boundaries and two
   * ordinary separately backed blocks. No unowned bytes are accessed. */
  static const size_t classes[] = {7, 9, 72, 73, 200, 201, 456, 457,
                                   968, 969, 1500, 5111};
  for (size_t round = 0; round < ROUNDS; ++round) {
    for (size_t i = 0; i < LIVE; ++i) {
      slots[i] = alloc(heaps[(i + round) % HEAPS],
                       classes[(i + 3 * round) % (sizeof(classes) / sizeof(*classes))],
                       (i + round) % 3 == 0);
      validate_all();
    }
    for (size_t i = 0; i < LIVE; ++i)
      recycle((7 * i + 3 * round) % LIVE);
    for (size_t k = 0; k < HEAPS; ++k)
      expect_exact_reuse(heaps[k], classes[(round + k) % 8]);
  }
}

static void *producer(void *unused) {
  (void)unused;
  for (size_t i = 0; i < LIVE; ++i)
    slots[i] = alloc(heaps[i % HEAPS], 73 + i, true);
  return NULL;
}
static void joined_handoff(void) {
  pthread_t t;
  CHECK(pthread_create(&t, NULL, producer, NULL) == 0);
  CHECK(pthread_join(t, NULL) == 0);
  validate_all();
  for (size_t i = LIVE; i > 0; --i) {
    recycle(i - 1);
    ++handed_off;
  }
}

enum { WORKERS = 4, THREAD_SLOTS = 12, THREAD_ROUNDS = 64 };
static Allocation concurrent[WORKERS][THREAD_SLOTS];
static atomic_uint ready;
static atomic_bool start;
static const size_t thread_sizes[] = {1, 16, 17, 79, 257, 975, 1024, 4097};
typedef struct { size_t id; bool release; } WorkerArgs;

static void verify_payload(const Allocation *a) {
  CHECK(a->ptr && (uintptr_t)a->ptr % 16 == 0);
  CHECK(MSize(a->ptr) == (int64_t)(a->charge - sizeof(CMemUnused)));
  for (size_t i = 0; i < a->requested; ++i)
    CHECK(a->ptr[i] == pattern(a->generation, i));
}

static void *concurrent_worker(void *arg) {
  const WorkerArgs *w = arg;
  atomic_fetch_add_explicit(&ready, 1, memory_order_release);
  while (!atomic_load_explicit(&start, memory_order_acquire)) {}
  if (w->release) {
    // All producers joined; this thread now exclusively owns a different row.
    const size_t producer = (w->id + 1) % WORKERS;
    for (size_t i = THREAD_SLOTS; i > 0; --i) {
      Allocation *a = &concurrent[producer][i - 1];
      verify_payload(a);
      A_FREE(a->ptr);
      a->ptr = NULL;
    }
    return NULL;
  }
  for (size_t r = 0; r < THREAD_ROUNDS; ++r) {
    for (size_t i = 0; i < THREAD_SLOTS; ++i) {
      Allocation *a = &concurrent[w->id][i];
      const bool zero = ((r + i) % 3 == 0);
      a->heap = heaps[(r + i) % HEAPS];  // All workers contend on both heaps.
      a->requested = thread_sizes[(w->id + i + r) % 8];
      a->charge = public_charge(a->requested);
      a->generation = (unsigned)((w->id * THREAD_ROUNDS + r) * THREAD_SLOTS + i);
      a->ptr = zero ? A_CALLOC((int64_t)a->requested, a->heap)
                    : A_MALLOC((int64_t)a->requested, a->heap);
      CHECK(a->ptr && header(a)->hc == a->heap);
      for (size_t j = 0; j < a->requested; ++j) {
        if (zero)
          CHECK(a->ptr[j] == 0);
        a->ptr[j] = pattern(a->generation, j);
      }
    }
    if (r + 1 == THREAD_ROUNDS)
      break;  // Retain a simultaneously live set for the independent ledger.
    for (size_t i = THREAD_SLOTS; i > 0; --i) {
      Allocation *a = &concurrent[w->id][i - 1];
      verify_payload(a);
      A_FREE(a->ptr);
      a->ptr = NULL;
    }
  }
  return NULL;
}

static void concurrent_wave(bool release) {
  pthread_t threads[WORKERS];
  WorkerArgs args[WORKERS];
  atomic_store(&ready, 0);
  atomic_store(&start, false);
  for (size_t w = 0; w < WORKERS; ++w) {
    args[w] = (WorkerArgs){w, release};
    CHECK(pthread_create(&threads[w], NULL, concurrent_worker, &args[w]) == 0);
  }
  while (atomic_load_explicit(&ready, memory_order_acquire) != WORKERS) {}
  atomic_store_explicit(&start, true, memory_order_release);
  for (size_t w = 0; w < WORKERS; ++w)
    CHECK(pthread_join(threads[w], NULL) == 0);
}

static void concurrent_owners(void) {
  concurrent_wave(false);
  size_t used[HEAPS] = {0};
  for (size_t w = 0; w < WORKERS; ++w) {
    for (size_t i = 0; i < THREAD_SLOTS; ++i) {
      const Allocation *a = &concurrent[w][i];
      const uintptr_t start_addr = address(a);
      verify_payload(a);
      used[a->heap == heaps[1]] += a->charge;
      for (size_t v = 0; v <= w; ++v) {
        for (size_t j = 0; j < (v == w ? i : THREAD_SLOTS); ++j) {
          const Allocation *b = &concurrent[v][j];
          const uintptr_t other = address(b);
          CHECK(start_addr + a->charge <= other || other + b->charge <= start_addr);
        }
      }
    }
  }
  for (size_t h = 0; h < HEAPS; ++h)
    CHECK(heaps[h]->used_u8s == (int64_t)used[h]);
  concurrent_wave(true);
  validate_all();  // Join precedes ledger inspection and heap destruction.
  printf("concurrent heap ownership: %d allocs/frees, %d transferred live blocks\n",
         WORKERS * THREAD_ROUNDS * THREAD_SLOTS, WORKERS * THREAD_SLOTS);
}

/* Finite API-boundary scheduler, not a proof of all instruction interleavings.
 * Two real worker threads each make two allocations and then free them. The
 * scheduler enumerates all 70 legal shuffles of the two four-call programs
 * for each workload. The uncontrolled stress above covers inside-call overlap.
 */
static pthread_mutex_t turn_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t turn_cv = PTHREAD_COND_INITIALIZER;
static int turn = -1;
static unsigned call_no, profile, split;
static const size_t bounded_sizes[4][2] = {
    {7, 9}, {968, 969}, {257, 4097}, {4097, 5111},
};

static void *scheduled_worker(void *arg) {
  const int actor = *(const int *)arg;
  for (;;) {
    CHECK(pthread_mutex_lock(&turn_mu) == 0);
    while (turn != actor && turn != -2)
      CHECK(pthread_cond_wait(&turn_cv, &turn_mu) == 0);
    if (turn == -2) {
      CHECK(pthread_mutex_unlock(&turn_mu) == 0);
      return NULL;
    }
    const unsigned op = call_no;
    const size_t slot = 2 * (size_t)actor + (op & 1);
    CHeapCtrl *const heap = heaps[split ? actor : 0];
    const size_t n = bounded_sizes[profile][op & 1];
    CHECK(pthread_mutex_unlock(&turn_mu) == 0);
    if (op < 2) {
      slots[slot] = alloc(heap, n, op != 0);
      validate_all();
    } else {
      recycle(slot);  /* Includes a complete independent live-ledger check. */
    }
    CHECK(pthread_mutex_lock(&turn_mu) == 0);
    turn = -1;
    CHECK(pthread_cond_broadcast(&turn_cv) == 0);
    CHECK(pthread_mutex_unlock(&turn_mu) == 0);
  }
}

static void bounded_schedules(void) {
  int ids[] = {0, 1};
  pthread_t workers[2];
  unsigned traces = 0;
  for (int i = 0; i < 2; ++i)
    CHECK(pthread_create(&workers[i], NULL, scheduled_worker, &ids[i]) == 0);
  for (unsigned layout = 0; layout < 2; ++layout)
    for (unsigned p = 0; p < 4; ++p)
      for (unsigned mask = 0; mask < 256; ++mask) {
        if (__builtin_popcount(mask) != 4) continue;
        unsigned position[] = {0, 0};
        for (unsigned step = 0; step < 8; ++step) {
          const int actor = (int)((mask >> step) & 1u);
          CHECK(pthread_mutex_lock(&turn_mu) == 0);
          split = layout;
          profile = p;
          call_no = position[actor]++;
          turn = actor;
          CHECK(pthread_cond_broadcast(&turn_cv) == 0);
          while (turn != -1)
            CHECK(pthread_cond_wait(&turn_cv, &turn_mu) == 0);
          CHECK(pthread_mutex_unlock(&turn_mu) == 0);
        }
        CHECK(heaps[0]->used_u8s == 0 && heaps[1]->used_u8s == 0);
        ++traces;
      }
  CHECK(pthread_mutex_lock(&turn_mu) == 0);
  turn = -2;
  CHECK(pthread_cond_broadcast(&turn_cv) == 0);
  CHECK(pthread_mutex_unlock(&turn_mu) == 0);
  for (int i = 0; i < 2; ++i) CHECK(pthread_join(workers[i], NULL) == 0);
  CHECK(traces == 560);
  printf("bounded real heap: %u traces, %u checked API transitions\n", traces, 8 * traces);
}

int main(void) {
  for (size_t h = 0; h < HEAPS; ++h) {
    heaps[h] = HeapCtrlInit(NULL, NULL, 0);
    CHECK(heaps[h]);
  }
  validate_all();
  ordinary_rounds();
  AiwnMemEnableMultithreaded();
  ordinary_rounds();
  joined_handoff();
  CHECK(allocated == released && reused == 32 && handed_off == LIVE);
  concurrent_owners();
  printf("heap ownership: %u allocs/%u frees, %u exact reuse, "
         "%u joined handoffs, %u ledger checkpoints\n",
         allocated, released, reused, handed_off, checkpoints);
  bounded_schedules();
  for (size_t h = 0; h < HEAPS; ++h)
    HeapCtrlDel(heaps[h]);
  return 0;
}
