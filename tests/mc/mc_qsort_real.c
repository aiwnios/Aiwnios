/* Focused real-code verifier for Src/QSort.HC (iterative stable Powersort).
 *
 * tests/mc/hc_to_c.py extracts QSortI64, QSort2a, QSort2b and QSort VERBATIM
 * from the real HolyC source at test time and mechanically translates them to
 * C11; there is no hand-transcribed copy here. This file supplies the HolyC
 * runtime shims (I64/U8/TRUE/MAlloc/Free/MemCpy) with allocation fault
 * injection, then checks every result against an independent stable bucket
 * oracle.
 *
 * HolyC is dynamically typed: QSort passes one comparator to both the
 * width-8 worker (which calls it with U8**) and the arbitrary-width worker
 * (which calls it with U8*). The C translation keeps that pun verbatim, so
 * this harness disables only clang's incompatible-pointer diagnostics and
 * UBSan's function-type check; all address/undefined checks stay enabled.
 */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int64_t I64;
typedef uint64_t U64;
typedef int32_t I32;
typedef uint32_t U32;
typedef uint8_t U8;
typedef double F64;
typedef int64_t Bool;

#define TRUE  1
#define FALSE 0

/* ---- Fault-injecting HolyC runtime shims ---- */
static I64 g_fail_after = -1; /* -1 never, 0 next, k after k more calls */
static unsigned long long g_alloc_calls = 0;
static unsigned long long g_alloc_failures = 0;

static void *MAlloc(I64 sz) {
  if (g_fail_after == 0) {
    g_alloc_failures++;
    return NULL;
  }
  if (g_fail_after > 0)
    g_fail_after--;
  g_alloc_calls++;
  return malloc((size_t)sz);
}
static void Free(void *p) {
  free(p);
}
static void MemCpy(void *dst, const void *src, I64 n) {
  if (n > 0)
    memmove(dst, src, (size_t)n);
}

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wincompatible-pointer-types"
#  pragma clang diagnostic ignored "-Wincompatible-function-pointer-types"
#elif defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wincompatible-pointer-types"
#endif
#include "qsort_translated.h"
#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(__GNUC__)
#  pragma GCC diagnostic pop
#endif

/* ---- Comparators ---- */
static I64 cmp_i64_val(I64 a, I64 b) {
  if (a < b)
    return -1;
  if (a > b)
    return 1;
  return 0;
}
static I64 cmp_i64_key(I64 a, I64 b) {
  I64 ka = a >> 32, kb = b >> 32;
  if (ka < kb)
    return -1;
  if (ka > kb)
    return 1;
  return 0;
}

/* Works for both workers: U8* points at the 8-byte element slot in QSort2b
 * and at the slot holding it in QSort2a (whose base is U8**). Compare only
 * the packed upper-32-bit key so stability on equal keys is genuinely tested! */
static I64 cmp_i64_ref(U8 *a, U8 *b) {
  I64 ka = (*(I64 *)a) >> 32, kb = (*(I64 *)b) >> 32;
  if (ka < kb)
    return -1;
  if (ka > kb)
    return 1;
  return 0;
}

typedef struct {
  I64 key;
  I64 seq;
  I64 payload;
} QRec;

static I64 cmp_rec(U8 *a, U8 *b) {
  const QRec *x = (const QRec *)a, *y = (const QRec *)b;
  if (x->key < y->key)
    return -1;
  if (x->key > y->key)
    return 1;
  return 0;
}

/* ---- Independent stable bucket oracle + checkers ---- */
static void oracle_packed(const I64 *in, I64 *out, size_t n) {
  size_t produced = 0;
  I64 min_key = 0, max_key = 0;
  if (n) {
    min_key = max_key = in[0] >> 32;
    for (size_t i = 1; i < n; i++) {
      I64 k = in[i] >> 32;
      if (k < min_key)
        min_key = k;
      if (k > max_key)
        max_key = k;
    }
  }
  for (I64 key = min_key;; key++) {
    for (size_t i = 0; i < n; i++)
      if ((in[i] >> 32) == key)
        out[produced++] = in[i];
    if (key == max_key)
      break;
  }
  assert(produced == n);
}

static void check_packed_stable(const I64 *got, const I64 *orig, size_t n) {
  I64 *want = n ? (I64 *)malloc(n * sizeof *want) : NULL;
  uint8_t *seen = n ? (uint8_t *)calloc(n, 1) : NULL;
  oracle_packed(orig, want, n);
  for (size_t i = 0; i < n; i++) {
    if (got[i] != want[i]) {
      fprintf(stderr, "packed stable mismatch n=%zu i=%zu got=%lld want=%lld\n",
              n, i, (long long)got[i], (long long)want[i]);
      for (size_t j = 0; j < n && j < 16; j++)
        fprintf(stderr, " orig[%zu]=%lld", j, (long long)orig[j]);
      if (n > 16)
        fprintf(stderr, " ... (%zu more)", n - 16);
      fprintf(stderr, "\n");
      abort();
    }
    uint32_t seq = (uint32_t)(got[i] & 0xffffffffu);
    assert(seq < n && !seen[seq]);
    seen[seq] = 1;
  }
  free(want);
  free(seen);
}

static void check_packed_permuted(const I64 *got, const I64 *orig, size_t n) {
  uint8_t *seen = n ? (uint8_t *)calloc(n, 1) : NULL;
  for (size_t i = 0; i < n; i++) {
    if (i > 0)
      assert((got[i - 1] >> 32) <= (got[i] >> 32));
    uint32_t seq = (uint32_t)(got[i] & 0xffffffffu);
    assert(seq < n && !seen[seq]);
    seen[seq] = 1;
  }
  (void)orig;
  free(seen);
}

static void oracle_rec(const QRec *in, QRec *out, size_t n) {
  size_t produced = 0;
  I64 min_key = 0, max_key = 0;
  if (n) {
    min_key = max_key = in[0].key;
    for (size_t i = 1; i < n; i++) {
      if (in[i].key < min_key)
        min_key = in[i].key;
      if (in[i].key > max_key)
        max_key = in[i].key;
    }
  }
  for (I64 key = min_key;; key++) {
    for (size_t i = 0; i < n; i++)
      if (in[i].key == key)
        out[produced++] = in[i];
    if (key == max_key)
      break;
  }
  assert(produced == n);
}

static void check_rec_stable(const QRec *got, const QRec *orig, size_t n) {
  QRec *want = n ? (QRec *)malloc(n * sizeof *want) : NULL;
  uint8_t *seen = n ? (uint8_t *)calloc(n, 1) : NULL;
  oracle_rec(orig, want, n);
  for (size_t i = 0; i < n; i++) {
    assert(got[i].key == want[i].key);
    assert(got[i].seq == want[i].seq);
    assert(got[i].payload == want[i].payload);
    assert(got[i].seq < (I64)n && !seen[got[i].seq]);
    seen[got[i].seq] = 1;
  }
  free(want);
  free(seen);
}

static void check_rec_permuted(const QRec *got, size_t n) {
  uint8_t *seen = n ? (uint8_t *)calloc(n, 1) : NULL;
  for (size_t i = 0; i < n; i++) {
    if (i > 0)
      assert(got[i - 1].key <= got[i].key);
    assert(got[i].seq >= 0 && got[i].seq < (I64)n && !seen[got[i].seq]);
    seen[got[i].seq] = 1;
    assert(got[i].payload == got[i].seq * 1000 + got[i].key);
  }
  free(seen);
}

/* ---- Exhaustive permutations / binary arrays through QSortI64 & QSort2a ----
 */
static void perm_i64(I64 *cur, size_t n, size_t k, unsigned long long *count) {
  if (k == n) {
    I64 orig[8], work[8];
    for (size_t i = 0; i < n; i++) {
      orig[i] = ((cur[i] / 2) << 32) | (I64)i;
      work[i] = orig[i];
    }
    QSortI64(work, (I64)n, cmp_i64_key);
    check_packed_stable(work, orig, n); /* QSortI64 is stable */

    for (size_t i = 0; i < n; i++)
      work[i] = orig[i];
    QSort((U8 *)work, (I64)n, 8, cmp_i64_ref);
    check_packed_stable(work, orig, n); /* QSort2a is stable */
    (*count)++;
    return;
  }
  for (size_t i = k; i < n; i++) {
    I64 t = cur[k];
    cur[k] = cur[i];
    cur[i] = t;
    perm_i64(cur, n, k + 1, count);
    t = cur[k];
    cur[k] = cur[i];
    cur[i] = t;
  }
}

static void verify_small_exhaustive(void) {
  I64 plain[5] = {5, -3, 0, -3, 9};
  QSortI64(plain, 5, cmp_i64_val);
  for (size_t i = 1; i < 5; i++)
    assert(plain[i - 1] <= plain[i]);

  unsigned long long perms = 0;
  for (size_t n = 1; n <= 8; n++) {
    I64 base[8];
    for (size_t i = 0; i < n; i++)
      base[i] = (I64)i;
    perm_i64(base, n, 0, &perms);
  }
  assert(perms == 46233ULL);

  unsigned long long bits = 0;
  for (size_t n = 1; n <= 16; n++) {
    for (uint32_t mask = 0; mask < (1u << n); mask++) {
      I64 orig[16], work[16];
      for (size_t i = 0; i < n; i++)
        orig[i] = (((I64)((mask >> i) & 1u)) << 32) | (I64)i;
      memcpy(work, orig, n * sizeof *work);
      QSortI64(work, (I64)n, cmp_i64_key);
      check_packed_stable(work, orig, n);
      memcpy(work, orig, n * sizeof *work);
      QSort((U8 *)work, (I64)n, 8, cmp_i64_ref);
      check_packed_stable(work, orig, n);
      bits++;
    }
  }
  assert(bits == 131070ULL);
  printf("[QSORT-REAL] Exhaustive QSortI64 + QSort2a: %llu permutations N<=8, "
         "%llu binary arrays N<=16 (duplicate keys + stability): PASS.\n",
         perms, bits);
}

/* ---- Exhaustive QSort2b (24-byte records) ---- */
static void perm_rec(QRec *cur, size_t n, size_t k, unsigned long long *count) {
  if (k == n) {
    QRec orig[7], work[7];
    for (size_t i = 0; i < n; i++) {
      orig[i].key = cur[i].key / 2;
      orig[i].seq = (I64)i;
      orig[i].payload = orig[i].seq * 1000 + orig[i].key;
      work[i] = orig[i];
    }
    QSort((U8 *)work, (I64)n, (I64)sizeof(QRec), cmp_rec);
    check_rec_stable(work, orig, n);
    (*count)++;
    return;
  }
  for (size_t i = k; i < n; i++) {
    QRec t = cur[k];
    cur[k] = cur[i];
    cur[i] = t;
    perm_rec(cur, n, k + 1, count);
    t = cur[k];
    cur[k] = cur[i];
    cur[i] = t;
  }
}

static void verify_qsort2b_exhaustive(void) {
  unsigned long long perms = 0;
  for (size_t n = 1; n <= 7; n++) {
    QRec base[7];
    for (size_t i = 0; i < n; i++)
      base[i].key = (I64)i;
    perm_rec(base, n, 0, &perms);
  }
  assert(perms == 5913ULL); /* sum_{k=1}^7 k! */
  printf("[QSORT-REAL] Exhaustive QSort2b 24-byte records: %llu permutations "
         "N<=7 (duplicate keys + payload + stability): PASS.\n",
         perms);
}

/* ---- Large adversarial inputs ---- */
static void verify_adversarial(void) {
  enum { N = 10000 };
  I64 *a = (I64 *)malloc(N * sizeof *a);
  I64 *orig = (I64 *)malloc(N * sizeof *orig);
  QRec *r = (QRec *)malloc(N * sizeof *r);
  QRec *rorig = (QRec *)malloc(N * sizeof *rorig);
  assert(a && orig && r && rorig);

  for (int pat = 0; pat < 7; pat++) {
    for (size_t i = 0; i < N; i++) {
      I64 key;
      switch (pat) {
      case 0:
        key = (I64)i;
        break;
      case 1:
        key = (I64)(N - i);
        break;
      case 2:
        key = 42;
        break;
      case 3:
        key = (I64)(i & 1u);
        break;
      case 4:
        key = (I64)(i < N / 2 ? i : N - i);
        break;
      case 5:
        key = (I64)((i % 29u) - 14);
        break;
      default:
        key = (I64)((i * 2654435761u) % 53u);
        break;
      }
      orig[i] = (I64)(((U64)key << 32) | (U64)i);
      a[i] = orig[i];
      rorig[i].key = key % 17;
      rorig[i].seq = (I64)i;
      rorig[i].payload = rorig[i].seq * 1000 + rorig[i].key;
      r[i] = rorig[i];
    }
    QSortI64(a, N, cmp_i64_key);
    check_packed_stable(a, orig, N);
    for (size_t i = 0; i < N; i++)
      a[i] = orig[i];
    QSort((U8 *)a, N, 8, cmp_i64_ref);
    check_packed_stable(a, orig, N);
    QSort((U8 *)r, N, (I64)sizeof(QRec), cmp_rec);
    check_rec_stable(r, rorig, N);
  }
  free(a);
  free(orig);
  free(r);
  free(rorig);
  printf("[QSORT-REAL] Adversarial sorted/reverse/equal/2-unique/organ-pipe/"
         "sawtooth/random N=10000 across QSortI64, QSort2a, QSort2b: PASS.\n");
}

/* ---- OOM: heapsort fallback is ordered but not stable ---- */
static void verify_oom_fallback(void) {
  enum { N = 1000 };
  I64 *a = (I64 *)malloc(N * sizeof *a);
  I64 *orig = (I64 *)malloc(N * sizeof *orig);
  QRec *r = (QRec *)malloc(N * sizeof *r);
  QRec tmp;
  assert(a && orig && r);

  for (size_t i = 0; i < N; i++) {
    orig[i] = (((I64)((i * 37u) % 19u)) << 32) | (I64)i;
    a[i] = orig[i];
  }
  g_fail_after = 0;
  QSortI64(a, N, cmp_i64_key);
  g_fail_after = -1;
  check_packed_permuted(a, orig, N);

  for (size_t i = 0; i < N; i++)
    a[i] = orig[i];
  g_fail_after = 0;
  QSort((U8 *)a, N, 8, cmp_i64_ref);
  g_fail_after = -1;
  check_packed_permuted(a, orig, N);

  for (size_t i = 0; i < N; i++) {
    r[i].key = (I64)((i * 37u) % 19u);
    r[i].seq = (I64)i;
    r[i].payload = r[i].seq * 1000 + r[i].key;
  }
  g_fail_after = 0;
  QSort2b((U8 *)r, N, (I64)sizeof(QRec), cmp_rec, (U8 *)&tmp);
  g_fail_after = -1;
  check_rec_permuted(r, N);

  printf("[QSORT-REAL] OOM heapsort fallbacks (QSortI64/QSort2a/QSort2b) are "
         "ordered permutations: PASS.\n");
  free(a);
  free(orig);
  free(r);
}

int main(void) {
  verify_small_exhaustive();
  verify_qsort2b_exhaustive();
  verify_adversarial();
  verify_oom_fallback();
  printf("[QSORT-REAL] all real Src/QSort.HC checks passed (%llu allocations, "
         "%llu injected failures).\n",
         g_alloc_calls, g_alloc_failures);
  return 0;
}
