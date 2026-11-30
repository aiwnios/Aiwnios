/* AIWN: OpenBSD/amd64 compile-emulation prelude (tests/bsd_emu.sh).
   Not part of the shipped runtime: it supplies only the BSD-only libc pieces
   the host Linux headers lack so -fsyntax-only can check every C TU. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#define AIWN_OS_OPENBSD 1
#define AIWN_OS_NETBSD  0

/* OpenBSD's low-32 W^X allocator helpers. */
void *mquery(void *, size_t, int, int, int, off_t);
int shm_mkstemp(char *);

/* ptrace/SigHandler structures (machine/reg.h shim adds the types). */
#define PT_TRACE_ME   0
#define PT_ATTACH     1
#define PT_CONTINUE   7
#define PT_SETREGS    8
#define PT_GETREGS    9
#define PT_SETFPREGS  10
#define PT_GETFPREGS  11
#define PT_WRITE_D    5
