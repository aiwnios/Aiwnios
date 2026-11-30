/* AIWN: NetBSD/amd64 compile-emulation prelude (tests/bsd_emu.sh). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#define AIWN_OS_OPENBSD 0
#define AIWN_OS_NETBSD  1

/* NetBSD W^X allocator helpers / mmap flags. */
#define PROT_MPROTECT(p) 0
#define MAP_TRYFIXED     0
#define MAP_REMAPDUP     0

/* glibc spells these differently; map to the host ucontext names. */
#define __gregs gregs
#define _REG_RIP REG_RIP
#define _REG_RSP REG_RSP
#define _REG_RBP REG_RBP
#define _REG_RBX REG_RBX
#define _REG_R10 REG_R10
#define _REG_R11 REG_R11
#define _REG_R12 REG_R12
#define _REG_R13 REG_R13
#define _REG_R14 REG_R14
#define _REG_R15 REG_R15

#define PT_TRACE_ME   0
#define PT_ATTACH     1
#define PT_CONTINUE   7
#define PT_SETREGS    8
#define PT_GETREGS    9
#define PT_SETFPREGS  10
#define PT_GETFPREGS  11
#define PT_WRITE_D    5

#ifndef roundup2
#define roundup2(x, a) (((x) + ((a)-1)) & ~((a)-1))
#endif
