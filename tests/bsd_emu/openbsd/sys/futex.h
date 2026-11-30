#pragma once
/* AIWN: minimal OpenBSD futex(2) declarations for compile-emulation only. */
#include <time.h>
#define FUTEX_WAIT 1
#define FUTEX_WAKE 2
int futex(volatile void *, int, int, const struct timespec *, void *);
