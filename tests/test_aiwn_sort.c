/*
 * tests/test_aiwn_sort.c — Exhaustive correctness, stability, adversarial,
 * and OOM-fallback tests for c/aiwn_sort.h.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c/aiwn_sort.h"

typedef struct {
  int64_t key;
  uint32_t orig_idx;
} StableItem;

#define ITEM_LESS(a, b) ((a).key < (b).key)
AIWN_DEFINE_SORT(sort_items, StableItem, ITEM_LESS)

#define U64_LESS(a, b) ((a) < (b))
AIWN_DEFINE_SORT(sort_u64, uint64_t, U64_LESS)

typedef struct {
  uint64_t key;
  uint32_t orig_idx;
  uint8_t pad[500];
} BigStruct;

#define BIG_LESS(a, b) ((a).key < (b).key)
AIWN_DEFINE_SORT(sort_big, BigStruct, BIG_LESS)

static uint64_t rng_state = UINT64_C(0x9e3779b97f4a7c15);
static uint64_t next_u64(void) {
  uint64_t x = rng_state;
  x ^= x >> 12;
  x ^= x << 25;
  x ^= x >> 27;
  rng_state = x;
  return x * UINT64_C(2685821657736338717);
}

static void check_sorted_stable(const StableItem *a, size_t n,
                                const StableItem *orig, const char *label) {
  for (size_t i = 1; i < n; i++) {
    if (a[i].key < a[i - 1].key) {
      fprintf(stderr, "FAIL [%s] n=%zu: unsorted at %zu (%lld > %lld)\n", label,
              n, i, (long long)a[i - 1].key, (long long)a[i].key);
      abort();
    }
    if (a[i].key == a[i - 1].key && a[i].orig_idx <= a[i - 1].orig_idx) {
      fprintf(stderr,
              "FAIL [%s] n=%zu: unstable at %zu (key=%lld idx %u before %u)\n",
              label, n, i, (long long)a[i].key, a[i - 1].orig_idx,
              a[i].orig_idx);
      abort();
    }
  }
  /* Verify exact permutation via orig_idx bitmap + key match. */
  if (n > 0 && orig) {
    uint8_t *seen = calloc(n, 1);
    assert(seen != NULL);
    for (size_t i = 0; i < n; i++) {
      uint32_t idx = a[i].orig_idx;
      if (idx >= n || seen[idx] || orig[idx].key != a[i].key) {
        fprintf(stderr, "FAIL [%s] n=%zu: corrupted element at %zu\n", label, n,
                i);
        abort();
      }
      seen[idx] = 1;
    }
    free(seen);
  }
}

static void run_pattern(size_t n, int pat) {
  StableItem *a = n ? malloc(n * sizeof(*a)) : NULL;
  StableItem *orig = n ? malloc(n * sizeof(*orig)) : NULL;
  const char *name = "unknown";
  for (size_t i = 0; i < n; i++) {
    int64_t k = 0;
    switch (pat) {
    case 0:
      name = "random";
      k = (int64_t)next_u64();
      break;
    case 1:
      name = "sorted";
      k = (int64_t)i;
      break;
    case 2:
      name = "reverse";
      k = (int64_t)(n - i);
      break;
    case 3:
      name = "1-append";
      k = (i + 1 == n) ? -1 : (int64_t)(i * 2);
      break;
    case 4:
      name = "all-equal";
      k = 42;
      break;
    case 5:
      name = "few-unique-5";
      k = (int64_t)(next_u64() % 5);
      break;
    case 6:
      name = "organ-pipe";
      k = (i < n / 2) ? (int64_t)i : (int64_t)(n - 1 - i);
      break;
    case 7:
      name = "sawtooth";
      k = (int64_t)(i % 37);
      break;
    case 8:
      name = "alternating-runs";
      k = ((i / 29) & 1) ? (int64_t)(29 - (i % 29)) : (int64_t)(i % 29);
      break;
    case 9:
      name = "two-val-90pct-pivot";
      k = (next_u64() % 10 == 0) ? 1 : 5;
      break;
    case 10:
      name = "two-val-90pct-low";
      k = (next_u64() % 10 == 0) ? 10 : 5;
      break;
    case 11:
      name = "anti-qsort-valley";
      k = (i & 1) ? (int64_t)(n - i) : (int64_t)i;
      break;
    default:
      abort();
    }
    a[i].key = k;
    a[i].orig_idx = (uint32_t)i;
  }
  if (n)
    memcpy(orig, a, n * sizeof(*a));
  sort_items(a, n);
  check_sorted_stable(a, n, orig, name);
  free(a);
  free(orig);
}

/* Exhaustively test all 5^5 = 3125 key tuples of length <= 5 for stability. */
static void test_small_exhaustive(void) {
  for (size_t n = 0; n <= 5; n++) {
    size_t total = 1;
    for (size_t k = 0; k < n; k++)
      total *= (n > 0 ? n : 1);
    for (size_t mask = 0; mask < total; mask++) {
      StableItem a[5], orig[5];
      size_t tmp = mask;
      for (size_t i = 0; i < n; i++) {
        a[i].key = (int64_t)(tmp % n);
        a[i].orig_idx = (uint32_t)i;
        orig[i] = a[i];
        tmp /= n;
      }
      sort_items(a, n);
      check_sorted_stable(a, n, orig, "exhaustive-small");
    }
  }
}

/* Explicitly test OOM in-place merge & mergesort fallback with scratch_cap=0. */
static void test_oom_fallback(void) {
  const size_t n = 513;
  StableItem *a = malloc(n * sizeof(*a));
  StableItem *orig = malloc(n * sizeof(*orig));
  assert(a && orig);
  for (size_t i = 0; i < n; i++) {
    a[i].key = (int64_t)(next_u64() % 19);
    a[i].orig_idx = (uint32_t)i;
    orig[i] = a[i];
  }
  sort_items__mergesort_fallback(a, n, NULL, 0);
  check_sorted_stable(a, n, orig, "oom-inplace");
  free(a);
  free(orig);
}

static void test_big_struct(void) {
  const size_t n = 300;
  BigStruct *a = calloc(n, sizeof(*a));
  assert(a != NULL);
  for (size_t i = 0; i < n; i++) {
    a[i].key = next_u64() % 17;
    a[i].orig_idx = (uint32_t)i;
  }
  sort_big(a, n);
  for (size_t i = 1; i < n; i++) {
    assert(a[i - 1].key <= a[i].key);
    if (a[i - 1].key == a[i].key)
      assert(a[i - 1].orig_idx < a[i].orig_idx);
  }
  free(a);
}

int main(void) {
  test_small_exhaustive();
  test_oom_fallback();
  test_big_struct();

  /* Dense coverage for N = 0..270 (crossing small-N, quad, and stack cap). */
  for (size_t n = 0; n <= 270; n++) {
    for (int pat = 0; pat < 12; pat++)
      run_pattern(n, pat);
  }

  /* Larger sizes up to N = 20000 across all 12 patterns. */
  const size_t sizes[] = {300, 511, 512, 1000, 4096, 10000, 20000};
  for (size_t si = 0; si < sizeof(sizes) / sizeof(sizes[0]); si++) {
    for (int pat = 0; pat < 12; pat++)
      run_pattern(sizes[si], pat);
  }

  /* Primitive u64 sort smoke check. */
  uint64_t u[64];
  for (size_t i = 0; i < 64; i++)
    u[i] = 63 - i;
  sort_u64(u, 64);
  for (size_t i = 0; i < 64; i++)
    assert(u[i] == i);

  printf("test_aiwn_sort: ALL PASSED\n");
  return 0;
}
