#pragma once
#include <stdint.h>
// AIWN: Stage 3 authorized C-contract adjustment — field order matches HolyC's
// CQue (Src/KernelA.HH) so CCodeMisc's embedded queue is layout-compatible.
typedef struct CQue {
  struct CQue *next, *last;
} CQue;
void QueDel(CQue *f);
int64_t QueCnt(CQue *head);
void QueRem(CQue *a);
void QueIns(CQue *a, CQue *to);
void QueInit(CQue *i);
