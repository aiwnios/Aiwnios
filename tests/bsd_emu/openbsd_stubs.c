/* AIWN: Linux-host stand-ins for OpenBSD's W^X allocator syscalls, used only
   by tests/bsd_emu_runtime.sh to run the suite with AIWN_OS=OPENBSD. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

void *mquery(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
  (void)prot;
  (void)flags;
  (void)fd;
  (void)off;
  // Reserve (without MAP_FIXED) at the hint; mem.c then maps the shm file
  // there with MAP_FIXED, which replaces this reservation.
  return mmap(addr, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}

int shm_mkstemp(char *template) { return mkstemp(template); }
