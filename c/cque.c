#include "aiwn_dsl.h"
#include "aiwn_mem.h"
#include "aiwn_que.h"
#include <stdint.h>

void QueInit(CQue *i) {
  i->next = i, i->last = i;
}

#if defined(__s390x__)
static uint64_t aiwn_cque_plo_token;

static inline int aiwn_plo_cssg(uint64_t *cmp_ptr, uint64_t expected,
                                uint64_t rep_val, uint64_t *st_ptr,
                                uint64_t st_val) {
  struct __attribute__((aligned(8))) {
    uint64_t rsv0, cmp_val, rsv1, rep_val;
    uint64_t rsv2, rsv3, rsv4, op3_val;
    uint32_t rsv5, op4_alet;
    uint64_t op4_addr;
  } pl = {0};
  pl.cmp_val  = expected;
  pl.rep_val  = rep_val;
  pl.op3_val  = st_val;
  pl.op4_addr = (uint64_t)(uintptr_t)st_ptr;
  register uint64_t r0 __asm__("0") = 13u; /* PLO CSSG: Compare-and-Swap-and-Store 64b */
  register void *r1 __asm__("1") = &aiwn_cque_plo_token;
  int cc = 3;
  __asm__ __volatile__("plo 0,0(%[cp]),0,0(%[pl])\n\tipm %[cc]\n\tsrl %[cc],28"
                       : [cc] "=&d"(cc)
                       : "d"(r0), "a"(r1), [cp] "a"(cmp_ptr), [pl] "a"(&pl)
                       : "cc", "memory");
  return cc == 0;
}
#endif

void QueIns(CQue *a, CQue *to) {
#if defined(__s390x__)
  if (((uintptr_t)to & 7u) == 0) {
    for (;;) {
      CQue *n = to->next;
      if (((uintptr_t)n & 7u) != 0) break;
      a->next = n;
      a->last = to;
      if (aiwn_plo_cssg((uint64_t *)&to->next, (uint64_t)(uintptr_t)n,
                        (uint64_t)(uintptr_t)a, (uint64_t *)&n->last,
                        (uint64_t)(uintptr_t)a))
        return;
    }
  }
#endif
  a->next = to->next;
  a->last = to;
  a->last->next = a;
  a->next->last = a;
}

void QueRem(CQue *a) {
  PV(!a || !a->next || !a->last);
#if defined(__s390x__)
  for (;;) {
    CQue *next = a->next, *last = a->last;
    if ((((uintptr_t)next | (uintptr_t)last) & 7u) != 0) {
      next->last = last;
      last->next = next;
      break;
    }
    if (aiwn_plo_cssg((uint64_t *)&last->next, (uint64_t)(uintptr_t)a,
                      (uint64_t)(uintptr_t)next, (uint64_t *)&next->last,
                      (uint64_t)(uintptr_t)last))
      break;
  }
#else
  CQue *next = a->next, *last = a->last;
  next->last = last;
  last->next = next;
#endif
  QueInit(a);
}

int64_t QueCnt(CQue *head) {
  int64_t r = 0;
  FOREACH_QUE(CQue, q, head, (void)q; r++);
  return r;
}

void QueDel(CQue *f) {
  CQue *next = f->next, *next2;
  while (next != f) {
    next2 = next->next;
    A_FREE(next);
    next = next2;
  }
  A_FREE(f);
}
