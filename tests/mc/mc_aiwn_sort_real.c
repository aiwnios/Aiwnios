/* Real-code exhaustive & adversarial C11 verifier for Aiwnios' hybrid
 * Powersort + Fluxsort typed sort (c/aiwn_sort.h).
 *
 * This harness #includes the ACTUAL production header and instantiates the
 * ACTUAL AIWN_DEFINE_SORT macro; there is no transcribed copy of the
 * algorithm here. Compile with -I<repo root>.
 *
 * Verifies under ASan + UBSan:
 *   1. Exhaustive all-permutations N=1..8 (46,233) with duplicate keys and
 *      stability tags: sortedness, multiset/payload preservation, stability.
 *   2. Exhaustive 0-1 principle N=1..16 (131,070 binary arrays) with tags,
 *      exercising the N<=5 networks, insertion sort, 4-way Quadsort merge,
 *      Fluxsort partitioning, Powersort run detection and the merge tree.
 *   3. aiwn_sort_node_power() fast 32-bit path vs the portable shift loop AND
 *      an independent 128-bit bit-position reference, exhaustively for
 *      N=2..64 (720,720 intervals), around the 2^30 fast-path boundary, and
 *      on random intervals up to 2^62; plus the <=64-entry stack invariant.
 *   4. Adversarial patterns, direct Fluxsort/mergesort-fallback calls,
 *      in-place (OOM) merges, natural-run merging, and injected allocation
 *      failures across every scratch path, for 8/64/128-byte element types.
 *   5. The opt-in wide-record index gather (AIWN_SORT_WIDE_GATHER) on the
 *      real 64-byte-record path, including its allocation-failure return.
 */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Allocation fault injection is scoped to the header under test: capture the
 * real allocator first, then redirect malloc/free only while including it.
 * This drives the genuine heap-scratch and OOM in-place-merge paths. */
static void *(*mc_real_malloc)(size_t) = malloc;
static void (*mc_real_free)(void *) = free;
static long mc_fail_after = -1; /* -1 never, 0 next, k after k more calls */
static unsigned long long mc_alloc_calls = 0;
static unsigned long long mc_alloc_failures = 0;

static void *mc_malloc(size_t n) {
  if (mc_fail_after == 0) {
    mc_alloc_failures++;
    return NULL;
  }
  if (mc_fail_after > 0)
    mc_fail_after--;
  mc_alloc_calls++;
  return mc_real_malloc(n);
}
static void mc_free(void *p) {
  mc_real_free(p);
}

#define malloc(n) mc_malloc(n)
#define free(p)   mc_free(p)
#include "c/aiwn_sort.h"

/* ---- Tagged element with a payload the sort must carry intact ---- */
typedef struct {
  int32_t key;
  uint32_t orig_idx;
  uint32_t payload;
} TaggedItem;

#define TAGGED_LESS(a, b) ((a).key < (b).key)
AIWN_DEFINE_SORT(sort_tagged, TaggedItem, TAGGED_LESS)

/* ---- 64-byte record: stack scratch is 256 elements (16 KiB cap) ---- */
typedef struct {
  int64_t key;
  uint32_t orig_idx;
  uint8_t pad[52];
} Wide64;
#define WIDE64_LESS(a, b) ((a).key < (b).key)
AIWN_DEFINE_SORT(sort_wide64, Wide64, WIDE64_LESS)

/* ---- 128-byte record: stack scratch is 16 KiB / 128 == 128 elements ---- */
typedef struct {
  int64_t key;
  uint32_t orig_idx;
  uint8_t pad[116];
} Wide128;
#define WIDE128_LESS(a, b) ((a).key < (b).key)
AIWN_DEFINE_SORT(sort_wide128, Wide128, WIDE128_LESS)

/* The header has now been fully instantiated with the fault-injection
 * allocator in scope; the harness itself goes back to the real allocator. */
#undef malloc
#undef free

/* One checker shape works for every instantiated type: all of them carry a
 * comparable `key` and a unique-in-input `orig_idx`. */
#define DEFINE_CHECKER(NAME, T)                                                \
  static void NAME(const T *got, const T *orig, size_t n) {                    \
    uint8_t seen_stack[4096];                                                  \
    uint8_t *seen =                                                            \
        (n <= sizeof seen_stack) ? seen_stack : (uint8_t *)malloc(n);          \
    assert(seen != NULL);                                                      \
    memset(seen, 0, n);                                                        \
    for (size_t i = 0; i < n; i++) {                                           \
      uint32_t oi = got[i].orig_idx;                                           \
      assert(oi < n);                                                          \
      assert(seen[oi] == 0);                                                   \
      seen[oi] = 1;                                                            \
      assert(got[i].key == orig[oi].key);                                      \
      if (i > 0u) {                                                            \
        assert(got[i - 1u].key <= got[i].key);                                 \
        if (got[i - 1u].key == got[i].key)                                     \
          assert(got[i - 1u].orig_idx < got[i].orig_idx);                      \
      }                                                                        \
    }                                                                          \
    if (seen != seen_stack)                                                    \
      free(seen);                                                              \
  }

DEFINE_CHECKER(check_tagged, TaggedItem)
DEFINE_CHECKER(check_wide64, Wide64)
DEFINE_CHECKER(check_wide128, Wide128)

/* ---- 1. Exhaustive all-permutations for N = 1..8 ---- */
static void perm_recurse(TaggedItem *cur, size_t n, size_t k,
                         unsigned long long *count) {
  if (k == n) {
    TaggedItem orig[8], work[8];
    for (size_t i = 0; i < n; i++) {
      /* Halve the keys so half the positions are duplicates. */
      orig[i] = (TaggedItem){.key = cur[i].key / 2,
                             .orig_idx = (uint32_t)i,
                             .payload = (uint32_t)(i * 2654435761u + 7u)};
      work[i] = orig[i];
    }
    sort_tagged(work, n);
    check_tagged(work, orig, n);
    (*count)++;
    return;
  }
  for (size_t i = k; i < n; i++) {
    TaggedItem tmp = cur[k];
    cur[k] = cur[i];
    cur[i] = tmp;
    perm_recurse(cur, n, k + 1u, count);
    tmp = cur[k];
    cur[k] = cur[i];
    cur[i] = tmp;
  }
}

static void verify_exhaustive_permutations(void) {
  unsigned long long total = 0;
  for (size_t n = 1; n <= 8; n++) {
    TaggedItem base[8];
    for (size_t i = 0; i < n; i++)
      base[i] = (TaggedItem){.key = (int32_t)i, .orig_idx = (uint32_t)i};
    perm_recurse(base, n, 0u, &total);
  }
  assert(total == 1u + 2u + 6u + 24u + 120u + 720u + 5040u + 40320u);
  printf("[AIWN-SORT] Exhaustive permutations N=1..8 (%llu, duplicate keys + "
         "stability + payload): PASS.\n",
         total);
}

/* ---- 2. Exhaustive 0-1 principle for N = 1..16 ---- */
static void verify_zero_one_principle(void) {
  unsigned long long total = 0;
  for (size_t n = 1; n <= 16; n++) {
    uint32_t limit = 1u << n;
    for (uint32_t mask = 0; mask < limit; mask++) {
      TaggedItem orig[16], work[16];
      for (size_t i = 0; i < n; i++) {
        orig[i] = (TaggedItem){.key = (int32_t)((mask >> i) & 1u),
                               .orig_idx = (uint32_t)i,
                               .payload = mask};
        work[i] = orig[i];
      }
      sort_tagged(work, n);
      check_tagged(work, orig, n);
      total++;
    }
  }
  assert(total == 131070ULL);
  printf("[AIWN-SORT] Exhaustive 0-1 principle N=1..16 (%llu tagged binary "
         "arrays): PASS.\n",
         total);
}

/* Portable restatement of the documented Munro & Wild step loop. */
static unsigned ref_node_power_loop(size_t n, size_t s1, size_t n1, size_t n2) {
  uint64_t a = ((uint64_t)s1 << 1) + (uint64_t)n1;
  uint64_t b = ((uint64_t)(s1 + n1) << 1) + (uint64_t)n2;
  unsigned power = 0;
  uint64_t un = (uint64_t)n;
  for (;;) {
    ++power;
    if (a >= un) {
      a -= un;
      b -= un;
    } else if (b >= un) {
      break;
    }
    a <<= 1;
    b <<= 1;
  }
  return power;
}

/* Independent reference: the first binary fractional bit where the two
 * rationals a/n and b/n differ, computed with exact 128-bit integer
 * division. Returns k in 1..64 (64 when no bit differs). */
static unsigned ref_node_power_bits(size_t n, size_t s1, size_t n1, size_t n2) {
  __int128 a = (__int128)(((uint64_t)s1 << 1) + (uint64_t)n1);
  __int128 b = (__int128)(((uint64_t)(s1 + n1) << 1) + (uint64_t)n2);
  __int128 un = (__int128)(uint64_t)n;
  assert(a < b);
  for (unsigned k = 1; k <= 64; k++) {
    if ((a << (k - 1)) / un != (b << (k - 1)) / un)
      return k;
  }
  return 64;
}

static void verify_node_power(void) {
  unsigned long long checks = 0;
  for (size_t n = 2; n <= 64; n++) {
    for (size_t s1 = 0; s1 < n; s1++) {
      for (size_t n1 = 1; s1 + n1 < n; n1++) {
        for (size_t n2 = 1; s1 + n1 + n2 <= n; n2++) {
          unsigned p = aiwn_sort_node_power(n, s1, n1, n2);
          assert(p == ref_node_power_loop(n, s1, n1, n2));
          assert(p == ref_node_power_bits(n, s1, n1, n2));
          assert(p >= 1u && p <= 64u);
          checks++;
        }
      }
    }
  }
  assert(checks == 720720ULL);

  /* Boundary around the n <= 2^30 32-bit-scaled fast path, plus large
   * intervals where the portable loop is selected. */
  const size_t boundary[] = {
      (size_t)((1u << 30) - 1), (size_t)(1u << 30),
      (size_t)((1u << 30) + 1), (size_t)((1u << 30) + 12345),
      (size_t)(1ull << 31),     (size_t)(1ull << 40),
      (size_t)(1ull << 62)};
  uint64_t rng = 0x0123456789abcdefULL;
  unsigned long long random_checks = 0;
  for (unsigned t = 0; t < 300000; t++) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    size_t n = boundary[rng % (sizeof boundary / sizeof boundary[0])];
    size_t s1 = (size_t)(rng % n);
    if (s1 + 2 > n)
      continue;
    size_t n1 = 1 + (size_t)((rng >> 17) % (n - s1 - 1));
    size_t n2 = 1 + (size_t)((rng >> 33) % (n - s1 - n1));
    unsigned p = aiwn_sort_node_power(n, s1, n1, n2);
    assert(p == ref_node_power_loop(n, s1, n1, n2));
    assert(p == ref_node_power_bits(n, s1, n1, n2));
    assert(p >= 1u && p <= 64u);
    random_checks++;
  }

  /* Powersort stack depth invariant over a long virtual run stream. */
  const size_t N_VIRT = (size_t)1 << 40;
  typedef struct {
    size_t start, len;
    unsigned power;
  } SimRun;
  SimRun stk[66];
  unsigned top = 0u, max_top = 0u;
  size_t pos = 0u, run_len = 16u;
  for (int step = 0; step < 50000 && pos < N_VIRT; step++) {
    size_t len = (step & 1) ? run_len : (run_len + 1u);
    if (pos + len > N_VIRT)
      len = N_VIRT - pos;
    if (top == 0u) {
      stk[top++] = (SimRun){pos, len, 0u};
    } else {
      unsigned p = aiwn_sort_node_power(N_VIRT, stk[top - 1u].start,
                                        stk[top - 1u].len, len);
      assert(p >= 1u && p <= 64u);
      while (top > 1u && stk[top - 1u].power >= p) {
        stk[top - 2u].len += stk[top - 1u].len;
        top--;
      }
      assert(top < 65u);
      stk[top++] = (SimRun){pos, len, p};
    }
    if (top > max_top)
      max_top = top;
    pos += len;
    if ((step % 17) == 0 && run_len < ((size_t)1 << 30))
      run_len = (run_len * 3u) / 2u;
  }
  assert(max_top <= 64u);
  printf("[AIWN-SORT] node_power fast/loop/128-bit-bit reference: %llu "
         "exhaustive + %llu random intervals; stack depth %u<=64: PASS.\n",
         checks, random_checks, max_top);
}

/* ---- 4. Adversarial patterns, direct fallbacks and injected OOM ---- */
static uint64_t rng_next(uint64_t *s) {
  uint64_t x = *s;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  return *s = x;
}

static void fill_pattern(TaggedItem *a, size_t n, int pat, uint64_t *rng) {
  for (size_t i = 0; i < n; i++) {
    int32_t k = 0;
    switch (pat) {
    case 0:
      k = (int32_t)i;
      break; /* sorted */
    case 1:
      k = (int32_t)(n - i);
      break; /* reverse */
    case 2:
      k = 42;
      break; /* all equal */
    case 3:
      k = (int32_t)(i & 1u);
      break; /* 2-unique */
    case 4:
      k = (int32_t)(i < n / 2u ? i : n - i);
      break; /* organ pipe */
    case 5:
      k = (int32_t)((i % 29u) - 14);
      break; /* sawtooth */
    case 6:  /* nearly sorted */
      k = (int32_t)i;
      if (n > 8 && (i % 97u) == 0)
        k = (int32_t)(i / 2u);
      break;
    default:
      k = (int32_t)(rng_next(rng) % 37u) - 18;
      break;
    }
    a[i] = (TaggedItem){.key = k,
                        .orig_idx = (uint32_t)i,
                        .payload = (uint32_t)(i * 2654435761u)};
  }
}

static void verify_adversarial_and_fallbacks(void) {
  enum { NMAX = 2048 };
  static TaggedItem orig[NMAX], work[NMAX], scratch[NMAX];
  uint64_t rng = 0xfeedfacecafebeefULL;
  const size_t sizes[] = {0,  1,  2,   3,   4,   5,   6,   15,  16,   24,  25,
                          63, 64, 127, 255, 256, 257, 511, 512, 1024, 2048};
  for (size_t si = 0; si < sizeof sizes / sizeof sizes[0]; si++) {
    size_t n = sizes[si];
    for (int pat = 0; pat < 8; pat++) {
      fill_pattern(orig, n, pat, &rng);
      memcpy(work, orig, n * sizeof *work);
      sort_tagged(work, n);
      check_tagged(work, orig, n);

      /* Direct Fluxsort with a tiny scratch capacity forces the guaranteed
       * O(n log n) mergesort fallback. */
      memcpy(work, orig, n * sizeof *work);
      sort_tagged__flux_sort(work, n, scratch, 2u, 10u);
      check_tagged(work, orig, n);

      /* NULL scratch + zero bad-limit forces the same fallback and the
       * in-place stable merge path. */
      memcpy(work, orig, n * sizeof *work);
      sort_tagged__flux_sort(work, n, NULL, 0u, 0u);
      check_tagged(work, orig, n);

      /* Direct in-place merge on two adjacent sorted runs. */
      if (n >= 2) {
        size_t mid = n / 2;
        fill_pattern(orig, n, pat, &rng);
        sort_tagged(orig, mid);
        sort_tagged(orig + mid, n - mid);
        for (size_t i = 0; i < n; i++)
          orig[i].orig_idx = (uint32_t)i;
        memcpy(work, orig, n * sizeof *work);
        sort_tagged__merge_runs(work, mid, n - mid, NULL, 0u);
        check_tagged(work, orig, n);
      }

      /* Natural-run merge with no scratch: every merge rotates in place. */
      if (n >= 2) {
        TaggedItem tmp[8];
        fill_pattern(orig, n, pat, &rng);
        memcpy(work, orig, n * sizeof *work);
        sort_tagged__natural(work, n, tmp, 0u);
        check_tagged(work, orig, n);
      }
    }
  }

  /* Inject allocation failure at every early allocation point. The stack
   * scratch is 256 elements, so N=1000 must reach heap/OOM logic. */
  unsigned long long oom_cases = 0;
  for (long fail_after = 0; fail_after <= 6; fail_after++) {
    for (int pat = 0; pat < 8; pat++) {
      size_t n = 1000;
      fill_pattern(orig, n, pat, &rng);
      memcpy(work, orig, n * sizeof *work);
      mc_fail_after = fail_after;
      sort_tagged(work, n);
      mc_fail_after = -1;
      check_tagged(work, orig, n);
      oom_cases++;
    }
  }
  printf("[AIWN-SORT] Adversarial + direct Fluxsort/mergesort-fallback + "
         "in-place merge + natural runs + %llu injected-OOM cases "
         "(N<=2048): PASS.\n",
         oom_cases);
}

/* ---- 5. 64/128-byte records and the wide-record gather ---- */
static void fill_wide64(Wide64 *a, size_t n, uint64_t seed) {
  for (size_t i = 0; i < n; i++) {
    uint64_t x = seed + i * UINT64_C(0x9e3779b97f4a7c15);
    x ^= x >> 30;
    x *= UINT64_C(0xbf58476d1ce4e5b9);
    x ^= x >> 27;
    a[i].key = (int64_t)(x % 1000003u);
    a[i].orig_idx = (uint32_t)i;
    for (size_t j = 0; j < sizeof a[i].pad; j++)
      a[i].pad[j] = (uint8_t)(x >> (j % 8));
  }
}

static void fill_wide128(Wide128 *a, size_t n, uint64_t seed) {
  for (size_t i = 0; i < n; i++) {
    uint64_t x = seed + i * UINT64_C(0x9e3779b97f4a7c15);
    x ^= x >> 30;
    x *= UINT64_C(0xbf58476d1ce4e5b9);
    x ^= x >> 27;
    a[i].key = (int64_t)(x % 1000003u);
    a[i].orig_idx = (uint32_t)i;
    for (size_t j = 0; j < sizeof a[i].pad; j++)
      a[i].pad[j] = (uint8_t)(x >> (j % 8));
  }
}

static void verify_wide_records(void) {
  enum { N64 = 700, N128 = 600 };
  static Wide64 o64[N64], w64[N64];
  static Wide128 o128[N128], w128[N128];

  fill_wide64(o64, N64, 1);
  memcpy(w64, o64, sizeof o64);
  sort_wide64(w64, N64);
  check_wide64(w64, o64, N64);

  /* 128-byte elements have only a 128-element stack scratch, so N=600
   * exercises heap scratch; with all allocations failing it must use the
   * in-place stable merge instead. */
  fill_wide128(o128, N128, 2);
  memcpy(w128, o128, sizeof o128);
  sort_wide128(w128, N128);
  check_wide128(w128, o128, N128);

  memcpy(w128, o128, sizeof o128);
  mc_fail_after = 0;
  sort_wide128(w128, N128);
  mc_fail_after = -1;
  check_wide128(w128, o128, N128);

  /* Wide-record index gather: unique keys make the sampling heuristic take
   * the path; rc==1 means the gather ran, rc==-1 its allocation failed. */
  enum { NW = 32768 };
  Wide64 *big = mc_real_malloc(NW * sizeof *big);
  Wide64 *big_orig = mc_real_malloc(NW * sizeof *big_orig);
  assert(big && big_orig);
  {
    /* Random permutation of unique keys: the half-sampling heuristic sees
     * roughly 50% descents per half with no equals and takes the path. */
    uint64_t rs = UINT64_C(0x123456789abcdef);
    for (size_t i = 0; i < NW; i++)
      big[i].key = (int64_t)i;
    for (size_t i = NW - 1; i > 0; i--) {
      size_t j = (size_t)(rng_next(&rs) % (i + 1));
      int64_t t = big[i].key;
      big[i].key = big[j].key;
      big[j].key = t;
    }
    for (size_t i = 0; i < NW; i++) {
      big[i].orig_idx = (uint32_t)i;
      memset(big[i].pad, 0, sizeof big[i].pad);
    }
  }
  memcpy(big_orig, big, NW * sizeof *big);
  assert(sort_wide64__try_wide(big, NW) == 1);
  check_wide64(big, big_orig, NW);

  memcpy(big, big_orig, NW * sizeof *big);
  mc_fail_after = 0;
  assert(sort_wide64__try_wide(big, NW) == -1);
  mc_fail_after = -1;
  assert(memcmp(big, big_orig, NW * sizeof *big) == 0);

  mc_real_free(big);
  mc_real_free(big_orig);
  printf("[AIWN-SORT] 64/128-byte records (heap + forced-OOM in-place) + "
         "wide gather (N=32768, success and allocation failure): PASS.\n");
}

int main(void) {
  verify_exhaustive_permutations();
  verify_zero_one_principle();
  verify_node_power();
  verify_adversarial_and_fallbacks();
  verify_wide_records();
  printf("[AIWN-SORT] all real-header checks passed (%llu allocations, "
         "%llu injected failures).\n",
         mc_alloc_calls, mc_alloc_failures);
  return 0;
}
