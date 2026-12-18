#pragma once

/*
 * c/aiwn_sort.h — Zero-dependency, deterministic, stable SoTA typed sort.
 *
 * Hybrid architecture (Powersort + Driftsort + E2K-prioritized branchless
 * Fluxsort/Quadsort):
 *   1. N <= 5:   Branchless odd-even stable sorting networks (zero branches,
 *                strictly adjacent compare-and-swap preserves stability).
 *   2. 6..24:    Adaptive insertion sort for top-level small inputs (O(n) on
 *                sorted/nearly-sorted arrays) and branchless 4-way Quadsort
 *                merge inside unsorted partitions.
 *   3. Adaptive: Single linear scan detects ascending and strictly-descending
 *                (in-place reversed) runs; sorted, reverse-sorted, and
 *                1-element-appended inputs finish in O(n) with zero mallocs.
 *                Adjacent runs merge via Munro & Wild's Powersort policy
 *                (__builtin_clzll, stack depth <= 64).
 *   4. Unsorted: Branchless Fluxsort stable partitioning with branchless
 *                median-of-3 / Tukey ninther pivot selection (zero
 *                data-dependent branches — packs cleanly into Elbrus E2K
 *                6-wide VLIW bundles and eliminates branch mispredictions on
 *                all ISAs), falling back to branchless merge sort if balance
 *                degrades for guaranteed O(n log n) worst case.
 *   5. Scratch:  Stack buffer (256 elements when sizeof(T) <= 64, capped at
 *                ~16 KiB for large structs) -> heap fallback -> in-place
 *                stable symmerge rotation fallback on OOM.
 *
 * Usage:
 *   #define MY_LESS(a, b) ((a).key < (b).key)
 *   AIWN_DEFINE_SORT(my_sort, MyType, MY_LESS)
 *   // defines: static void my_sort(MyType *a, size_t n);
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Munro & Wild (2018) Powersort node power for adjacent runs [s1, s1+n1) and
 * [s1+n1, s1+n1+n2) inside an array of length n.  Returns a power in [1, 63],
 * bounding the merge stack to <= 64 entries. */
static inline unsigned aiwn_sort_node_power(size_t n, size_t s1, size_t n1,
                                            size_t n2) {
  uint64_t a = ((uint64_t)s1 << 1) + (uint64_t)n1;
  uint64_t b = ((uint64_t)(s1 + n1) << 1) + (uint64_t)n2;
  if (n <= (UINT64_C(1) << 30)) {
    uint64_t two_n = (uint64_t)n << 1;
    uint64_t l = (a << 32) / two_n;
    uint64_t r = (b << 32) / two_n;
    uint64_t x = l ^ r;
    return x ? ((unsigned)__builtin_clzll(x) - 31u) : 32u;
  }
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

static inline unsigned aiwn_sort_log2_floor(size_t n) {
  return n > 1 ? (unsigned)(63 - __builtin_clzll((unsigned long long)n)) : 0u;
}

#define AIWN_SORT_CSWAP(T, LESS, X, Y)                                         \
  do {                                                                         \
    T _aiwn_a = (X);                                                           \
    T _aiwn_b = (Y);                                                           \
    int _aiwn_sw = !!(LESS(_aiwn_b, _aiwn_a));                                 \
    (X) = _aiwn_sw ? _aiwn_b : _aiwn_a;                                        \
    (Y) = _aiwn_sw ? _aiwn_a : _aiwn_b;                                        \
  } while (0)

#define AIWN_DEFINE_SORT(NAME, T, LESS)                                        \
  static inline void NAME##__reverse(T *a, size_t n) {                         \
    size_t i = 0, j = n;                                                       \
    while (i + 1 < j) {                                                        \
      --j;                                                                     \
      T tmp = a[i];                                                            \
      a[i] = a[j];                                                             \
      a[j] = tmp;                                                              \
      ++i;                                                                     \
    }                                                                          \
  }                                                                            \
                                                                               \
  /* Branchless stable sorting networks for N <= 5 (adjacent comparators). */  \
  static inline void NAME##__net(T *a, size_t n) {                             \
    switch (n) {                                                               \
    case 0:                                                                    \
    case 1:                                                                    \
      return;                                                                  \
    case 2:                                                                    \
      AIWN_SORT_CSWAP(T, LESS, a[0], a[1]);                                    \
      return;                                                                  \
    case 3:                                                                    \
      AIWN_SORT_CSWAP(T, LESS, a[0], a[1]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[1], a[2]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[0], a[1]);                                    \
      return;                                                                  \
    case 4:                                                                    \
      AIWN_SORT_CSWAP(T, LESS, a[0], a[1]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[2], a[3]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[1], a[2]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[0], a[1]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[2], a[3]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[1], a[2]);                                    \
      return;                                                                  \
    case 5:                                                                    \
      AIWN_SORT_CSWAP(T, LESS, a[0], a[1]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[2], a[3]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[1], a[2]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[3], a[4]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[0], a[1]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[2], a[3]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[1], a[2]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[3], a[4]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[0], a[1]);                                    \
      AIWN_SORT_CSWAP(T, LESS, a[2], a[3]);                                    \
      return;                                                                  \
    default:                                                                   \
      return;                                                                  \
    }                                                                          \
  }                                                                            \
                                                                               \
  /* Adaptive stable insertion sort for small N <= 24 (O(n) on sorted). */     \
  static inline void NAME##__insertion(T *a, size_t n) {                       \
    for (size_t i = 1; i < n; i++) {                                           \
      T v = a[i];                                                              \
      if (!LESS(v, a[i - 1]))                                                  \
        continue;                                                              \
      size_t j = i;                                                            \
      do {                                                                     \
        a[j] = a[j - 1];                                                       \
        --j;                                                                   \
      } while (j > 0 && LESS(v, a[j - 1]));                                    \
      a[j] = v;                                                                \
    }                                                                          \
  }                                                                            \
                                                                               \
  /* Branchless stable merge of L[0..n1) and R[0..n2) into dst[0..n1+n2). */   \
  static inline void NAME##__merge_into(const T *l, size_t n1, const T *r,     \
                                        size_t n2, T *dst) {                   \
    size_t i = 0, j = 0, k = 0;                                                \
    while (i < n1 && j < n2) {                                                 \
      int take_r = !!(LESS(r[j], l[i]));                                       \
      dst[k++] = take_r ? r[j] : l[i];                                         \
      i += (size_t)(!take_r);                                                  \
      j += (size_t)take_r;                                                     \
    }                                                                          \
    if (i < n1)                                                                \
      memcpy(dst + k, l + i, (n1 - i) * sizeof(T));                            \
    if (j < n2)                                                                \
      memcpy(dst + k, r + j, (n2 - j) * sizeof(T));                            \
  }                                                                            \
                                                                               \
  /* Branchless 4-way Quadsort merge for unsorted small segments (6..24). */   \
  static inline void NAME##__quad_small(T *a, size_t n, T *scratch) {          \
    if (n <= 5) {                                                              \
      NAME##__net(a, n);                                                       \
      return;                                                                  \
    }                                                                          \
    for (size_t i = 0; i < n; i += 4) {                                        \
      size_t rem = n - i;                                                      \
      NAME##__net(a + i, rem < 4 ? rem : 4);                                   \
    }                                                                          \
    T *src = a;                                                                \
    T *dst = scratch;                                                          \
    for (size_t w = 4; w < n; w <<= 1) {                                       \
      size_t i = 0;                                                            \
      while (i < n) {                                                          \
        size_t n1 = (n - i < w) ? (n - i) : w;                                 \
        size_t n2 = (i + n1 < n)                                               \
                        ? ((n - i - n1 < w) ? (n - i - n1) : w)                \
                        : 0;                                                   \
        if (n2) {                                                              \
          NAME##__merge_into(src + i, n1, src + i + n1, n2, dst + i);          \
        } else {                                                               \
          memcpy(dst + i, src + i, n1 * sizeof(T));                            \
        }                                                                      \
        i += n1 + n2;                                                          \
      }                                                                        \
      T *tmp = src;                                                            \
      src = dst;                                                               \
      dst = tmp;                                                               \
    }                                                                          \
    if (src != a)                                                              \
      memcpy(a, src, n * sizeof(T));                                           \
  }                                                                            \
                                                                               \
  /* In-place stable merge (symmerge via 3-reversal rotation) for OOM. */      \
  static inline void NAME##__rotate(T *a, size_t mid, size_t n) {              \
    if (mid == 0 || mid == n)                                                  \
      return;                                                                  \
    NAME##__reverse(a, mid);                                                   \
    NAME##__reverse(a + mid, n - mid);                                         \
    NAME##__reverse(a, n);                                                     \
  }                                                                            \
                                                                               \
  static inline size_t NAME##__lower_bound(const T *a, size_t n, T key) {      \
    size_t lo = 0, hi = n;                                                     \
    while (lo < hi) {                                                          \
      size_t mid = lo + ((hi - lo) >> 1);                                      \
      if (LESS(a[mid], key))                                                   \
        lo = mid + 1;                                                          \
      else                                                                     \
        hi = mid;                                                              \
    }                                                                          \
    return lo;                                                                 \
  }                                                                            \
                                                                               \
  static inline size_t NAME##__upper_bound(const T *a, size_t n, T key) {      \
    size_t lo = 0, hi = n;                                                     \
    while (lo < hi) {                                                          \
      size_t mid = lo + ((hi - lo) >> 1);                                      \
      if (!LESS(key, a[mid]))                                                  \
        lo = mid + 1;                                                          \
      else                                                                     \
        hi = mid;                                                              \
    }                                                                          \
    return lo;                                                                 \
  }                                                                            \
                                                                               \
  static void NAME##__merge_inplace(T *a, size_t mid, size_t n) {              \
    while (mid > 0 && mid < n) {                                               \
      if (!LESS(a[mid], a[mid - 1]))                                           \
        return;                                                                \
      if (mid == 1) {                                                          \
        size_t pos = NAME##__lower_bound(a + 1, n - 1, a[0]);                  \
        T v = a[0];                                                            \
        memmove(a, a + 1, pos * sizeof(T));                                    \
        a[pos] = v;                                                            \
        return;                                                                \
      }                                                                        \
      if (n - mid == 1) {                                                      \
        size_t pos = NAME##__upper_bound(a, mid, a[mid]);                      \
        T v = a[mid];                                                          \
        memmove(a + pos + 1, a + pos, (mid - pos) * sizeof(T));                \
        a[pos] = v;                                                            \
        return;                                                                \
      }                                                                        \
      size_t cut1, cut2;                                                       \
      if (mid >= n - mid) {                                                    \
        cut1 = mid >> 1;                                                       \
        cut2 = NAME##__lower_bound(a + mid, n - mid, a[cut1]);                 \
      } else {                                                                 \
        cut2 = (n - mid) >> 1;                                                 \
        cut1 = NAME##__upper_bound(a, mid, a[mid + cut2]);                     \
      }                                                                        \
      NAME##__rotate(a + cut1, mid - cut1, (mid - cut1) + cut2);               \
      size_t new_mid = cut1 + cut2;                                            \
      if (new_mid < n - new_mid) {                                             \
        NAME##__merge_inplace(a, cut1, new_mid);                               \
        a += new_mid;                                                          \
        mid = (mid - cut1);                                                    \
        n -= new_mid;                                                          \
      } else {                                                                 \
        NAME##__merge_inplace(a + new_mid, mid - cut1, n - new_mid);           \
        mid = cut1;                                                            \
        n = new_mid;                                                           \
      }                                                                        \
    }                                                                          \
  }                                                                            \
                                                                               \
  /* Merge two adjacent sorted runs a[0..n1) and a[n1..n1+n2) stably. */       \
  static inline void NAME##__merge_runs(T *a, size_t n1, size_t n2,            \
                                        T *scratch, size_t scratch_cap) {      \
    if (n1 == 0 || n2 == 0 || !LESS(a[n1], a[n1 - 1]))                         \
      return;                                                                  \
    if (n1 <= n2 && n1 <= scratch_cap) {                                       \
      memcpy(scratch, a, n1 * sizeof(T));                                      \
      size_t i = 0, j = n1, k = 0, end = n1 + n2;                              \
      while (i < n1 && j < end) {                                              \
        int take_r = !!(LESS(a[j], scratch[i]));                               \
        a[k++] = take_r ? a[j] : scratch[i];                                   \
        i += (size_t)(!take_r);                                                \
        j += (size_t)take_r;                                                   \
      }                                                                        \
      if (i < n1)                                                              \
        memcpy(a + k, scratch + i, (n1 - i) * sizeof(T));                      \
      return;                                                                  \
    }                                                                          \
    if (n2 <= scratch_cap) {                                                   \
      memcpy(scratch, a + n1, n2 * sizeof(T));                                 \
      size_t i = n1, j = n2, k = n1 + n2;                                      \
      while (i > 0 && j > 0) {                                                 \
        int take_l = !!(LESS(scratch[j - 1], a[i - 1]));                       \
        a[--k] = take_l ? a[i - 1] : scratch[j - 1];                           \
        i -= (size_t)take_l;                                                   \
        j -= (size_t)(!take_l);                                                \
      }                                                                        \
      if (j > 0)                                                               \
        memcpy(a, scratch, j * sizeof(T));                                     \
      return;                                                                  \
    }                                                                          \
    NAME##__merge_inplace(a, n1, n1 + n2);                                     \
  }                                                                            \
                                                                               \
  /* Guaranteed O(n log n) bottom-up branchless merge sort fallback. */        \
  static void NAME##__mergesort_fallback(T *a, size_t n, T *scratch,           \
                                         size_t scratch_cap) {                 \
    for (size_t i = 0; i < n; i += 4) {                                        \
      size_t rem = n - i;                                                      \
      NAME##__net(a + i, rem < 4 ? rem : 4);                                   \
    }                                                                          \
    if (scratch_cap >= n) {                                                    \
      T *src = a, *dst = scratch;                                              \
      for (size_t w = 4; w < n; w <<= 1) {                                     \
        size_t i = 0;                                                          \
        while (i < n) {                                                        \
          size_t n1 = (n - i < w) ? (n - i) : w;                               \
          size_t n2 = (i + n1 < n)                                             \
                          ? ((n - i - n1 < w) ? (n - i - n1) : w)              \
                          : 0;                                                 \
          if (n2)                                                              \
            NAME##__merge_into(src + i, n1, src + i + n1, n2, dst + i);        \
          else                                                                 \
            memcpy(dst + i, src + i, n1 * sizeof(T));                          \
          i += n1 + n2;                                                        \
        }                                                                      \
        T *tmp = src;                                                          \
        src = dst;                                                             \
        dst = tmp;                                                             \
      }                                                                        \
      if (src != a)                                                            \
        memcpy(a, src, n * sizeof(T));                                         \
      return;                                                                  \
    }                                                                          \
    for (size_t w = 4; w < n; w <<= 1) {                                       \
      size_t i = 0;                                                            \
      while (i + w < n) {                                                      \
        size_t n2 = (n - i - w < w) ? (n - i - w) : w;                         \
        NAME##__merge_runs(a + i, w, n2, scratch, scratch_cap);                \
        i += w + n2;                                                           \
      }                                                                        \
    }                                                                          \
  }                                                                            \
                                                                               \
  /* Branchless median of 3 values. */                                         \
  static inline T NAME##__med3(T x, T y, T z) {                                \
    AIWN_SORT_CSWAP(T, LESS, x, y);                                            \
    AIWN_SORT_CSWAP(T, LESS, y, z);                                            \
    AIWN_SORT_CSWAP(T, LESS, x, y);                                            \
    return y;                                                                  \
  }                                                                            \
                                                                               \
  /* Branchless median-of-3 / Tukey ninther (median-of-9) pivot selector. */   \
  static inline T NAME##__pivot(const T *a, size_t n) {                        \
    size_t half = n >> 1;                                                      \
    if (n < 128)                                                               \
      return NAME##__med3(a[0], a[half], a[n - 1]);                            \
    size_t step = n >> 3;                                                      \
    T m0 = NAME##__med3(a[0], a[step], a[step * 2]);                           \
    T m1 = NAME##__med3(a[half - step], a[half], a[half + step]);              \
    T m2 = NAME##__med3(a[n - 1 - step * 2], a[n - 1 - step], a[n - 1]);       \
    return NAME##__med3(m0, m1, m2);                                           \
  }                                                                            \
                                                                               \
  /* Branchless Fluxsort stable partitioning with guaranteed O(n log n)        \
   * Powersort/merge fallback on bad partitions and O(log n) stack depth. */   \
  static void NAME##__flux_sort(T *a, size_t n, T *scratch, size_t scratch_cap,\
                                unsigned bad_limit) {                          \
    while (n > 24) {                                                           \
      if (bad_limit == 0 || scratch_cap < n) {                                 \
        NAME##__mergesort_fallback(a, n, scratch, scratch_cap);                \
        return;                                                                \
      }                                                                        \
      T pivot = NAME##__pivot(a, n);                                           \
      T *pl = a;                                                               \
      T *pr = scratch;                                                         \
      for (size_t i = 0; i < n; i++) {                                         \
        T v = a[i];                                                            \
        int le = !LESS(pivot, v);                                              \
        *pl = v;                                                               \
        pl += le;                                                              \
        *pr = v;                                                               \
        pr += !le;                                                             \
      }                                                                        \
      size_t left_n = (size_t)(pl - a);                                        \
      size_t right_n = (size_t)(pr - scratch);                                 \
      if (right_n == 0) {                                                      \
        /* Pivot was maximum (or all-equal): strip elements == pivot. */       \
        pl = a;                                                                \
        pr = scratch;                                                          \
        for (size_t i = 0; i < n; i++) {                                       \
          T v = a[i];                                                          \
          int lt = !!(LESS(v, pivot));                                         \
          *pl = v;                                                             \
          pl += lt;                                                            \
          *pr = v;                                                             \
          pr += !lt;                                                           \
        }                                                                      \
        size_t lt_n = (size_t)(pl - a);                                        \
        size_t eq_n = (size_t)(pr - scratch);                                  \
        if (eq_n > 0)                                                          \
          memcpy(a + lt_n, scratch, eq_n * sizeof(T));                         \
        if (lt_n <= 1)                                                         \
          return;                                                              \
        if (lt_n > n - (n >> 3))                                               \
          --bad_limit;                                                         \
        n = lt_n;                                                              \
        continue;                                                              \
      }                                                                        \
      memcpy(a + left_n, scratch, right_n * sizeof(T));                        \
      size_t min_side = left_n < right_n ? left_n : right_n;                   \
      if (min_side < (n >> 3))                                                 \
        --bad_limit;                                                           \
      if (left_n < right_n) {                                                  \
        NAME##__flux_sort(a, left_n, scratch, scratch_cap, bad_limit);         \
        a += left_n;                                                           \
        n = right_n;                                                           \
      } else {                                                                 \
        NAME##__flux_sort(a + left_n, right_n, scratch, scratch_cap,           \
                          bad_limit);                                          \
        n = left_n;                                                            \
      }                                                                        \
    }                                                                          \
    if (n <= 5)                                                                \
      NAME##__net(a, n);                                                       \
    else if (scratch_cap >= n)                                                 \
      NAME##__quad_small(a, n, scratch);                                       \
    else                                                                       \
      NAME##__insertion(a, n);                                                 \
  }                                                                            \
                                                                               \
  /* Public entry point: static void NAME(T *a, size_t n) */                   \
  __attribute__((unused)) static void NAME(T *a, size_t n) {                   \
    if (n < 2)                                                                 \
      return;                                                                  \
    if (n <= 5) {                                                              \
      NAME##__net(a, n);                                                       \
      return;                                                                  \
    }                                                                          \
    if (n <= 24) {                                                             \
      NAME##__insertion(a, n);                                                 \
      return;                                                                  \
    }                                                                          \
    enum {                                                                     \
      AIWN_STACK_CAP = (sizeof(T) <= 64                                        \
                            ? 256                                              \
                            : (16384 / sizeof(T) > 0 ? 16384 / sizeof(T) : 1)) \
    };                                                                         \
    T stack_buf[AIWN_STACK_CAP];                                               \
    T *heap_buf = NULL;                                                        \
    T *scratch = stack_buf;                                                    \
    size_t scratch_cap = (size_t)AIWN_STACK_CAP;                               \
    int oom = 0;                                                               \
                                                                               \
    /* Powersort run stack (node_power in [1, 63] => depth <= 64). */          \
    size_t run_start[66];                                                      \
    size_t run_len[66];                                                        \
    unsigned run_pow[66];                                                      \
    size_t sp = 0;                                                             \
    size_t pos = 0;                                                            \
    size_t unsorted_start = 0;                                                 \
    int has_unsorted = 0;                                                      \
                                                                               \
    while (pos < n) {                                                          \
      size_t start = pos;                                                      \
      size_t end = start + 1;                                                  \
      if (end < n) {                                                           \
        if (LESS(a[end], a[start])) {                                          \
          /* Strictly descending run: safe to reverse stably in-place. */      \
          ++end;                                                               \
          while (end < n && LESS(a[end], a[end - 1]))                          \
            ++end;                                                             \
          if (end - start >= 24 || (start == 0 && end == n)) {                 \
            NAME##__reverse(a + start, end - start);                           \
          } else {                                                             \
            if (!has_unsorted) {                                               \
              unsorted_start = start;                                          \
              has_unsorted = 1;                                                \
            }                                                                  \
            pos = end;                                                         \
            continue;                                                          \
          }                                                                    \
        } else {                                                               \
          ++end;                                                               \
          while (end < n && !LESS(a[end], a[end - 1]))                         \
            ++end;                                                             \
          if (end - start < 24 && !(start == 0 && end == n)) {                 \
            if (!has_unsorted) {                                               \
              unsorted_start = start;                                          \
              has_unsorted = 1;                                                \
            }                                                                  \
            pos = end;                                                         \
            continue;                                                          \
          }                                                                    \
        }                                                                      \
      } else if (has_unsorted) {                                               \
        pos = end;                                                             \
        continue;                                                              \
      }                                                                        \
      /* Single full run => O(n) fast path, zero allocations! */               \
      if (start == 0 && end == n)                                              \
        return;                                                                \
      /* Flush accumulated unsorted span before pushing this natural run. */   \
      if (has_unsorted) {                                                      \
        size_t ulen = start - unsorted_start;                                  \
        if (ulen > scratch_cap && !oom && n <= SIZE_MAX / sizeof(T)) {         \
          heap_buf = (T *)malloc(n * sizeof(T));                               \
          if (heap_buf) {                                                      \
            scratch = heap_buf;                                                \
            scratch_cap = n;                                                   \
          } else {                                                             \
            oom = 1;                                                           \
          }                                                                    \
        }                                                                      \
        unsigned limit = aiwn_sort_log2_floor(ulen) + 2u;                      \
        NAME##__flux_sort(a + unsorted_start, ulen, scratch, scratch_cap,      \
                          limit);                                              \
        has_unsorted = 0;                                                      \
        unsigned p = sp ? aiwn_sort_node_power(n, run_start[sp - 1],           \
                                               run_len[sp - 1], ulen)          \
                        : 0u;                                                  \
        while (sp > 1 && run_pow[sp - 1] > p) {                                \
          size_t mneed = run_len[sp - 2] < run_len[sp - 1] ? run_len[sp - 2]   \
                                                           : run_len[sp - 1];  \
          if (mneed > scratch_cap && !oom && n <= SIZE_MAX / sizeof(T)) {      \
            heap_buf = (T *)malloc(n * sizeof(T));                             \
            if (heap_buf) {                                                    \
              scratch = heap_buf;                                              \
              scratch_cap = n;                                                 \
            } else {                                                           \
              oom = 1;                                                         \
            }                                                                  \
          }                                                                    \
          NAME##__merge_runs(a + run_start[sp - 2], run_len[sp - 2],           \
                             run_len[sp - 1], scratch, scratch_cap);           \
          run_len[sp - 2] += run_len[sp - 1];                                  \
          --sp;                                                                \
        }                                                                      \
        run_start[sp] = unsorted_start;                                        \
        run_len[sp] = ulen;                                                    \
        run_pow[sp] = p;                                                       \
        ++sp;                                                                  \
      }                                                                        \
      size_t rlen = end - start;                                               \
      unsigned p = sp ? aiwn_sort_node_power(n, run_start[sp - 1],             \
                                             run_len[sp - 1], rlen)            \
                      : 0u;                                                    \
      while (sp > 1 && run_pow[sp - 1] > p) {                                  \
        size_t mneed = run_len[sp - 2] < run_len[sp - 1] ? run_len[sp - 2]     \
                                                         : run_len[sp - 1];    \
        if (mneed > scratch_cap && !oom && n <= SIZE_MAX / sizeof(T)) {        \
          heap_buf = (T *)malloc(n * sizeof(T));                               \
          if (heap_buf) {                                                      \
            scratch = heap_buf;                                                \
            scratch_cap = n;                                                   \
          } else {                                                             \
            oom = 1;                                                           \
          }                                                                    \
        }                                                                      \
        NAME##__merge_runs(a + run_start[sp - 2], run_len[sp - 2],             \
                           run_len[sp - 1], scratch, scratch_cap);             \
        run_len[sp - 2] += run_len[sp - 1];                                    \
        --sp;                                                                  \
      }                                                                        \
      run_start[sp] = start;                                                   \
      run_len[sp] = rlen;                                                      \
      run_pow[sp] = p;                                                         \
      ++sp;                                                                    \
      pos = end;                                                               \
    }                                                                          \
    if (has_unsorted) {                                                        \
      size_t ulen = n - unsorted_start;                                        \
      if (ulen > scratch_cap && !oom && n <= SIZE_MAX / sizeof(T)) {           \
        heap_buf = (T *)malloc(n * sizeof(T));                                 \
        if (heap_buf) {                                                        \
          scratch = heap_buf;                                                  \
          scratch_cap = n;                                                     \
        } else {                                                               \
          oom = 1;                                                             \
        }                                                                      \
      }                                                                        \
      unsigned limit = aiwn_sort_log2_floor(ulen) + 2u;                        \
      NAME##__flux_sort(a + unsorted_start, ulen, scratch, scratch_cap, limit);\
      unsigned p = sp ? aiwn_sort_node_power(n, run_start[sp - 1],             \
                                             run_len[sp - 1], ulen)            \
                      : 0u;                                                    \
      while (sp > 1 && run_pow[sp - 1] > p) {                                  \
        size_t mneed = run_len[sp - 2] < run_len[sp - 1] ? run_len[sp - 2]     \
                                                         : run_len[sp - 1];    \
        if (mneed > scratch_cap && !oom && n <= SIZE_MAX / sizeof(T)) {        \
          heap_buf = (T *)malloc(n * sizeof(T));                               \
          if (heap_buf) {                                                      \
            scratch = heap_buf;                                                \
            scratch_cap = n;                                                   \
          } else {                                                             \
            oom = 1;                                                           \
          }                                                                    \
        }                                                                      \
        NAME##__merge_runs(a + run_start[sp - 2], run_len[sp - 2],             \
                           run_len[sp - 1], scratch, scratch_cap);             \
        run_len[sp - 2] += run_len[sp - 1];                                    \
        --sp;                                                                  \
      }                                                                        \
      run_start[sp] = unsorted_start;                                          \
      run_len[sp] = ulen;                                                      \
      run_pow[sp] = p;                                                         \
      ++sp;                                                                    \
    }                                                                          \
    while (sp > 1) {                                                           \
      size_t mneed = run_len[sp - 2] < run_len[sp - 1] ? run_len[sp - 2]       \
                                                       : run_len[sp - 1];      \
      if (mneed > scratch_cap && !oom && n <= SIZE_MAX / sizeof(T)) {          \
        heap_buf = (T *)malloc(n * sizeof(T));                                 \
        if (heap_buf) {                                                        \
          scratch = heap_buf;                                                  \
          scratch_cap = n;                                                     \
        } else {                                                               \
          oom = 1;                                                             \
        }                                                                      \
      }                                                                        \
      NAME##__merge_runs(a + run_start[sp - 2], run_len[sp - 2],               \
                         run_len[sp - 1], scratch, scratch_cap);               \
      run_len[sp - 2] += run_len[sp - 1];                                      \
      --sp;                                                                    \
    }                                                                          \
    free(heap_buf);                                                            \
  }
