/*
 * Bounded checks of the production typed sort. Use an independent
 * stable bucket oracle, not another comparison sort or implementation
 * internals. Internal merge calls take only ordinary sorted runs.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c/aiwn_sort.h"

#define CHECK(expr) do {                                                       \
  if (!(expr)) {                                                               \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);               \
    abort();                                                                   \
  }                                                                            \
} while (0)

enum { KEYS = 3, MAX_RUN = 8, MAX_WORD = 9, OWNED_N = 600 };
typedef struct {
  int64_t key;
  uint32_t seq;
  uint8_t bytes[7];
} Record;

static const int64_t keys[KEYS] = {INT64_MIN, 0, INT64_MAX};

#define ASC(a, b) ((a).key < (b).key)
#define DESC(a, b) ((a).key > (b).key)
AIWN_DEFINE_SORT(sort_asc, Record, ASC)
AIWN_DEFINE_SORT(sort_desc, Record, DESC)

typedef void (*Sort)(Record *, size_t);
typedef void (*Merge)(Record *, size_t, size_t, Record *, size_t);

static Record record(int64_t key, uint32_t seq) {
  Record r = {.key = key, .seq = seq};
  for (size_t j = 0; j < sizeof(r.bytes); ++j)
    r.bytes[j] = (uint8_t)(seq * UINT32_C(131) + (uint32_t)j * 17u);
  return r;
}

static bool same_record(const Record *a, const Record *b) {
  return a->key == b->key && a->seq == b->seq &&
         memcmp(a->bytes, b->bytes, sizeof(a->bytes)) == 0;
}

/* Every key is one of three classes. Scan the original left-to-right
 * once per ascending/descending class. Equality with this exact record
 * stream implies ordering, permutation (including payload), and stability. */
static void reference_records(const Record *in, Record *out, size_t n,
                              bool reverse) {
  size_t produced = 0;
  for (size_t k = 0; k < KEYS; ++k)
    for (size_t j = 0; j < n; ++j)
      if (in[j].key == keys[reverse ? KEYS - 1 - k : k])
        out[produced++] = in[j];
  CHECK(produced == n);
}

static void check_record_span(const Record *expected, const Record *actual,
                              size_t n, size_t lo, size_t hi, bool reverse) {
  for (size_t i = 0; i < n; ++i) {
    if (!same_record(&expected[i], &actual[i])) {
      fprintf(stderr, "record oracle mismatch: descending=%d n=%zu "
                      "left=%zu scratch=%zu position=%zu\n",
              reverse, n, lo, hi, i);
      abort();
    }
  }
}

static size_t test_short_words(Sort sort, bool reverse) {
  size_t masks = 1, cases = 0;
  const Record guard = record(73, UINT32_MAX);
  for (size_t n = 1; n <= MAX_WORD; ++n) {
    masks *= KEYS;
    if (n <= 5) continue; /* Already covered by the original network test. */
    for (size_t mask = 0; mask < masks; ++mask) {
      Record actual[MAX_WORD + 2], expected[MAX_WORD];
      for (size_t j = 0; j < MAX_WORD + 2; ++j) actual[j] = guard;
      size_t word = mask;
      for (size_t j = 0; j < n; ++j) {
        actual[j + 1] = record(keys[word % KEYS], (uint32_t)j);
        word /= KEYS;
      }
      reference_records(actual + 1, expected, n, reverse);
      sort(actual + 1, n);
      check_record_span(expected, actual + 1, n, 0, 0, reverse);
      CHECK(same_record(actual, &guard));
      for (size_t j = n + 1; j < MAX_WORD + 2; ++j)
        CHECK(same_record(&actual[j], &guard));
      ++cases;
    }
  }
  return cases;
}

typedef struct {
  uint8_t counts[KEYS];
  uint8_t n;
} Run;

static size_t generate_runs(Run *runs) {
  size_t num = 0;
  for (uint8_t a = 0; a <= MAX_RUN; ++a)
    for (uint8_t b = 0; b <= MAX_RUN - a; ++b)
      for (uint8_t c = 0; c <= MAX_RUN - a - b; ++c)
        runs[num++] = (Run){{a, b, c}, a + b + c};
  return num;
}

static void append_run(Record *out, size_t pos, const Run *run, bool reverse) {
  for (size_t k = 0; k < KEYS; ++k) {
    size_t i = reverse ? KEYS - 1 - k : k;
    for (size_t j = 0; j < run->counts[i]; ++j) {
      out[pos] = record(keys[i], (uint32_t)pos);
      ++pos;
    }
  }
}

static size_t test_merge_pairs(Merge merge, bool reverse, size_t *branches) {
  enum { RUN_COUNT = (MAX_RUN + 1) * (MAX_RUN + 2) * (MAX_RUN + 3) / 6 };
  const Record guard = record(73, UINT32_MAX);
  Run runs[RUN_COUNT];
  size_t count = generate_runs(runs), cases = 0;
  CHECK(count == RUN_COUNT);
  for (size_t l = 0; l < count; ++l) {
    for (size_t r = 0; r < count; ++r) {
      const size_t nl = runs[l].n, nr = runs[r].n, n = nl + nr;
      const size_t shortest = nl < nr ? nl : nr;
      const size_t capacities[] = {0, shortest ? shortest - 1 : 0, shortest};
      Record original[2 * MAX_RUN], expected[2 * MAX_RUN];
      append_run(original, 0, &runs[l], reverse);
      append_run(original, nl, &runs[r], reverse);
      reference_records(original, expected, n, reverse);
      for (size_t t = 0; t < sizeof(capacities) / sizeof(*capacities); ++t) {
        const size_t cap = capacities[t];
        if (t && cap == capacities[t - 1]) continue;
        Record actual[2 * MAX_RUN + 2], scratch[MAX_RUN + 2];
        for (size_t j = 0; j < 2 * MAX_RUN + 2; ++j) actual[j] = guard;
        for (size_t j = 0; j < MAX_RUN + 2; ++j) scratch[j] = guard;
        memcpy(actual + 1, original, n * sizeof(*actual));
        merge(actual + 1, nl, nr, cap ? scratch + 1 : NULL, cap);
        check_record_span(expected, actual + 1, n, nl, cap, reverse);
        CHECK(same_record(actual, &guard));
        CHECK(same_record(scratch, &guard));
        for (size_t j = n + 1; j < 2 * MAX_RUN + 2; ++j)
          CHECK(same_record(&actual[j], &guard));
        for (size_t j = cap + 1; j < MAX_RUN + 2; ++j)
          CHECK(same_record(&scratch[j], &guard));
        const bool crosses = nl && nr &&
            (reverse ? DESC(original[nl], original[nl - 1])
                     : ASC(original[nl], original[nl - 1]));
        if (crosses && shortest <= cap) {
          CHECK(!same_record(&scratch[1], &guard)); /* Buffered path ran. */
          ++branches[nl <= nr ? 1 : 2];
        } else {
          CHECK(same_record(&scratch[1], &guard));
          if (crosses) ++branches[0];
        }
        ++cases;
      }
    }
  }
  return cases;
}

typedef struct {
  Record head;
  uint8_t payload[96];
} WideRecord;
static struct {
  bool fail;
  size_t calls, frees, wanted;
  void *owned;
} heap;

static void *sort_malloc(size_t size) {
  CHECK(size == heap.wanted && !heap.owned);
  ++heap.calls;
  if (heap.fail) return NULL;
  heap.owned = malloc(size);
  CHECK(heap.owned);
  return heap.owned;
}

static void sort_free(void *ptr) {
  if (!ptr) {
    CHECK(!heap.owned);
    return;
  }
  CHECK(ptr == heap.owned);
  ++heap.frees;
  free(ptr);
  heap.owned = NULL;
}

#define WIDE_ASC(a, b) ASC((a).head, (b).head)
/* Only this instantiation sees the synthetic allocation policy. A failed
 * scratch request is an ordinary error return, not a process memory limit. */
#define malloc sort_malloc
#define free sort_free
AIWN_DEFINE_SORT(sort_owned, WideRecord, WIDE_ASC)
#undef malloc
#undef free

static bool same_wide(const WideRecord *a, const WideRecord *b) {
  return same_record(&a->head, &b->head) &&
         memcmp(a->payload, b->payload, sizeof(a->payload)) == 0;
}

static void test_owned_scratch(void) {
  static WideRecord original[OWNED_N], actual[OWNED_N + 2], expected[OWNED_N];
  WideRecord guard = {.head = record(73, UINT32_MAX)};
  memset(guard.payload, 0x7d, sizeof(guard.payload));
  for (size_t mode = 0; mode < 4; ++mode) {
    const bool sorted = mode == 0, fail = mode == 2;
    for (size_t j = 0; j < OWNED_N; ++j) {
      WideRecord *q = &original[j];
      q->head = record(keys[sorted ? j / (OWNED_N / KEYS)
                                   : (2 * j + j / 17) % KEYS], (uint32_t)j);
      for (size_t i = 0; i < sizeof(q->payload); ++i)
        q->payload[i] = (uint8_t)(j * 91 + i * 19);
    }
    size_t put = 0;
    for (size_t b = 0; b < KEYS; ++b)
      for (size_t j = 0; j < OWNED_N; ++j)
        if (original[j].head.key == keys[b]) expected[put++] = original[j];
    CHECK(put == OWNED_N);
    actual[0] = actual[OWNED_N + 1] = guard;
    memcpy(actual + 1, original, sizeof(original));
    CHECK(!heap.owned);
    heap.fail = fail;
    heap.calls = heap.frees = 0;
    heap.wanted = sizeof(original);
    sort_owned(actual + 1, OWNED_N);
    CHECK(!heap.owned);
    CHECK(heap.calls == (sorted ? 0u : 1u));
    CHECK(heap.frees == (sorted || fail ? 0u : 1u));
    CHECK(same_wide(actual, &guard) && same_wide(&actual[OWNED_N + 1], &guard));
    for (size_t j = 0; j < OWNED_N; ++j)
      CHECK(same_wide(&expected[j], &actual[j + 1]));
  }
}

int main(void) {
  size_t branches[3] = {0};
  size_t words = test_short_words(sort_asc, false);
  words += test_short_words(sort_desc, true);
  size_t merges = test_merge_pairs(sort_asc__merge_runs, false, branches);
  merges += test_merge_pairs(sort_desc__merge_runs, true, branches);
  for (size_t i = 0; i < sizeof(branches) / sizeof(*branches); ++i) CHECK(branches[i] > 0);
  test_owned_scratch();
  printf("sort invariants: %zu exhaustive words, %zu guarded merges "
         "(%zu in-place/%zu left-scratch/%zu right-scratch active), "
         "4 owned-scratch paths\n",
         words, merges, branches[0], branches[1], branches[2]);
  return 0;
}
