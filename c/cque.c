#include "aiwn_dsl.h"
#include "aiwn_mem.h"
#include "aiwn_que.h"
#include <stdint.h>

void QueInit(CQue *i) {
  i->next = i, i->last = i;
}

void QueIns(CQue *a, CQue *to) {
  a->next = to->next;
  a->last = to;
  a->last->next = a;
  a->next->last = a;
}

void QueRem(CQue *a) {
  PV(!a || !a->next || !a->last);
  CQue *next = a->next, *last = a->last;
  next->last = last;
  last->next = next;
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
