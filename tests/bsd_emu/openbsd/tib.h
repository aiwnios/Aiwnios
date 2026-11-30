#pragma once
/* AIWN: minimal OpenBSD struct tib for compile-emulation only. */
#include <sys/types.h>
struct tib {
  void *__tib_self;
  pid_t tib_tid;
  unsigned char pad[256];
};
#define TIB_EXTRA_ALIGN 16
#define TIB_TO_TIB(t)   ((struct tib *)(t))
#define TIB_TO_TCB(t)   ((void *)(t))
void *__get_tcb(void);
void __set_tcb(void *);
void *_dl_allocate_tib(size_t);
int thrkill(pid_t, int, void *);
