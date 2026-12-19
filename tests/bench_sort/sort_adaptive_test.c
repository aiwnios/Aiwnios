/* Always compile with assertions enabled. Capture only allocations from the
 * generated sort; the test's reference and input buffers use real malloc. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* This fixture intentionally exercises the opt-in wide-record gather. */
#define AIWN_SORT_WIDE_GATHER 1

static size_t alloc_calls, alloc_bytes;
static int deny_alloc;
static void *sort_malloc(size_t n) {
  alloc_calls++;
  alloc_bytes += n;
  return deny_alloc ? NULL : malloc(n);
}
#define malloc sort_malloc
#include "c/aiwn_sort.h"

typedef struct {
  int32_t key;
  uint32_t seq;
} Small;
typedef struct {
  int64_t key;
  size_t seq;
  uint64_t payload[6];
} Wide;
_Static_assert(sizeof(Small)==8 && sizeof(Wide)==64,"fixture widths");
#define KEY_LESS(a,b) (a.key < b.key)
AIWN_DEFINE_SORT(sort_small, Small, KEY_LESS)
AIWN_DEFINE_SORT(sort_wide, Wide, KEY_LESS)
#undef malloc

static uint64_t rng=0x9e3779b97f4a7c15ull;
static uint64_t next(void) {
  rng ^= rng >> 12; rng ^= rng << 25; rng ^= rng >> 27;
  return rng * 2685821657736338717ull;
}
static int ref_small(const void *p, const void *q) {
  const Small *a=p,*b=q;
  if (a->key!=b->key) return a->key < b->key ? -1 : 1;
  return (a->seq > b->seq) - (a->seq < b->seq);
}
static int ref_wide(const void *p, const void *q) {
  const Wide *a=p,*b=q;
  if (a->key!=b->key) return a->key < b->key ? -1 : 1;
  return (a->seq > b->seq) - (a->seq < b->seq);
}

// Compare the trimmed merge with an independent fully ordered reference for
// all 2^8 words over a two-key alphabet and every nonempty split.
static void exhaustive_merge(void) {
  Small items[8],ref[8],tmp[4];
  for (unsigned word=0;word<256;word++) for (size_t split=1;split<8;split++)
    for (size_t cap=0;cap<=4;cap++) {
      for (size_t i=0;i<8;i++) items[i]=(Small){(word>>i)&1,i};
      qsort(items,split,sizeof(*items),ref_small);
      qsort(items+split,8-split,sizeof(*items),ref_small);
      memcpy(ref,items,sizeof(ref));
      qsort(ref,8,sizeof(*ref),ref_small);
      sort_small__merge_natural(items,split,8-split,tmp,cap);
      assert(!memcmp(ref,items,sizeof(ref)));
    }
}

static void near_sort(void) {
  enum { MAX=4153 };
  Small *a=malloc(MAX*sizeof(*a)),*ref=malloc(MAX*sizeof(*ref));
  assert(a && ref);
  for (unsigned t=0;t<140;t++) {
    size_t n=(t<4)?2046+t:2048+next()%2105;
    for (size_t i=0;i<n;i++) {
      int32_t k=(int32_t)(i/3);
      if (t&1) k=-k;
      a[i]=(Small){k,0};
    }
    for (size_t i=0;i<n/97;i++) {
      size_t x=next()%n,y=next()%n;
      int32_t k=a[x].key;
      a[x].key=a[y].key; a[y].key=k;
    }
    for (size_t i=0;i<n;i++) a[i].seq=i;
    memcpy(ref,a,n*sizeof(*ref));
    qsort(ref,n,sizeof(*ref),ref_small);
    deny_alloc=(t%11==0);
    alloc_calls=alloc_bytes=0;
    sort_small(a,n);
    assert(!memcmp(ref,a,n*sizeof(*a)));
    assert(alloc_calls<=1 && alloc_bytes<=n*sizeof(*a));
  }
  for (unsigned down=0;down<2;down++) {
    for (size_t i=0;i<MAX;i++) a[i]=(Small){down ? -(int32_t)i:(int32_t)i,i};
    memcpy(ref,a,MAX*sizeof(*a));
    qsort(ref,MAX,sizeof(*ref),ref_small);
    alloc_calls=alloc_bytes=0;
    sort_small(a,MAX);
    assert(!memcmp(ref,a,MAX*sizeof(*a)) && !alloc_calls);
  }
  free(a); free(ref);
}

static void wide_sort(void) {
  enum { LIMIT=32768, MAX=65599 };
  Wide *a=malloc(MAX*sizeof(*a)), *ref=malloc(MAX*sizeof(*ref));
  assert(a && ref);
  for (unsigned t=0;t<24;t++) {
    size_t n=t<4 ? LIMIT-2+t : LIMIT+next()%(MAX-LIMIT);
    for (size_t i=0;i<n;i++) {
      int64_t k=t%3==0 ? (int64_t)(next()%8) : (int64_t)next();
      if (t<4 && i<8) k=(int64_t)(i%2); // Short initial runs at threshold.
      a[i]=(Wide){.key=k,.seq=i};
      for (unsigned j=0;j<6;j++) a[i].payload[j]=next();
    }
    memcpy(ref,a,n*sizeof(*ref));
    qsort(ref,n,sizeof(*ref),ref_wide);
    deny_alloc=t%5==2;
    alloc_calls=alloc_bytes=0;
    sort_wide(a,n);
    assert(!memcmp(ref,a,n*sizeof(*a)));
    assert(alloc_calls<=1 && alloc_bytes<=n*sizeof(*a));
    if (t==2) assert(alloc_calls==1 && alloc_bytes==2*n*sizeof(Wide *));
  }
  for (unsigned down=0;down<2;down++) {
    for (size_t i=0;i<MAX;i++) a[i]=(Wide){.key=down ? -(int64_t)i:(int64_t)i,.seq=i};
    memcpy(ref,a,MAX*sizeof(*a));
    qsort(ref,MAX,sizeof(*ref),ref_wide);
    alloc_calls=alloc_bytes=0;
    sort_wide(a,MAX);
    assert(!memcmp(ref,a,MAX*sizeof(*a)) && !alloc_calls);
  }
  free(a); free(ref);
}

int main(void) {
  exhaustive_merge();
  near_sort();
  wide_sort();
  puts("SORT_ADAPTIVE_PASS: 8960 merge cases, 164 randomized sorts and monotone controls");
}
