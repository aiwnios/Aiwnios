#pragma once
#include "generated.h"
#include <stdbool.h>

// Enabled by default on all native Linux targets (runtime falls back to
// standard POSIX syscalls if the host kernel disables io_uring).
#ifndef AIWN_USE_IO_URING
#  if defined(__linux__) && !defined(__EMSCRIPTEN__)
#    define AIWN_USE_IO_URING 1
#  else
#    define AIWN_USE_IO_URING 0
#  endif
#endif

#ifndef AIWN_USE_RING_SOCKETS
#  define AIWN_USE_RING_SOCKETS 0
#endif

#if AIWN_USE_IO_URING
struct io_uring_sqe;
// Synchronous, one CQE per SQE. False means *nothing* was accepted, so a
// POSIX fallback is safe. Run returns raw CQE results in submission order;
// One translates a negative CQE to the POSIX -1 / errno convention.
bool AiwnRingRun(const struct io_uring_sqe *ops, unsigned count, int *results);
bool AiwnRingOne(const struct io_uring_sqe *op, int *result);
#endif
