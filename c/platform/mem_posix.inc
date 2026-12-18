// Platform memory helpers for POSIX (Linux, FreeBSD, Darwin, OpenBSD/NetBSD).
#  if defined(__APPLE__)
#    include <pthread.h>
// Start as unknown (-1) so the first SetWriteNP() on any thread (including
// worker pthreads) always synchronizes the hardware APRR/JIT write-protect
// state instead of assuming the OS initialized it to 1.
static _Thread_local int is_write_protected = -1;
int SetWriteNP(int st) {
  int old = is_write_protected < 0 ? 1 : is_write_protected;
  if (st != is_write_protected) {
    pthread_jit_write_protect_np(st);
    is_write_protected = st;
  }
  return old;
}
#  else
int SetWriteNP(int st) {
  return st;
}
#  endif

static void *Str2Ptr(char *ptr, char **end) {
  uintptr_t v = 0;
  for (;; ptr++) {
    unsigned char c = (unsigned char)*ptr;
    unsigned digit;
    if (c >= '0' && c <= '9')
      digit = (unsigned)(c - '0');
    else if (c >= 'a' && c <= 'f')
      digit = (unsigned)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F')
      digit = (unsigned)(c - 'A' + 10);
    else
      break;
    v = (v << 4) | digit;
  }
  if (end)
    *end = ptr;
  return (void *)v;
}
#  ifdef __FreeBSD__
// clang-format off
#include <sys/param.h>
#include <sys/queue.h>
#include <sys/socket.h>
#include <libprocstat.h>
#include <kvm.h>
#include <sys/sysctl.h>
#include <sys/user.h>
// clang-format on
typedef struct CRange {
  uint64_t s;
  uint64_t e;
} CRange;
#include "../aiwn_sort.h"
#define AIWN_CRANGE_LESS(a, b) ((a).s < (b).s)
AIWN_DEFINE_SORT(RangeSort, CRange, AIWN_CRANGE_LESS)
static void *GetAvailRegion32(int64_t len) {
  int64_t poop_ant;
  // https://forums.freebsd.org/threads/how-to-get-virtual-memory-size-of-current-process-in-c-c.87022/
  // Thank God
  struct procstat *ps = procstat_open_sysctl();
  void *ret = NULL;
  unsigned int proc_cnt, vm_cnt, i;
  // man kvm_getprocs
  struct kinfo_proc *kproc =
      procstat_getprocs(ps, KERN_PROC_PID, getpid(), &proc_cnt);
  struct kinfo_vmentry *vments = procstat_getvmmap(ps, kproc, &vm_cnt);
  CRange ranges[vm_cnt + 2];
  for (i = 0; i != vm_cnt; i++) {
    ranges[i].s = vments[i].kve_start;
    ranges[i].e = vments[i].kve_end;
  }
  // Start range
  ranges[vm_cnt].s = 0x10000;
  ranges[vm_cnt].e = 0x10000;
  ranges[vm_cnt + 1].s = 0x100000000ull / 2; // 32bits(31 forward,31 backwards)
  ranges[vm_cnt + 1].e = 0x100000000ull / 2;
  RangeSort(ranges, (size_t)vm_cnt + 2);
  for (poop_ant = 0; poop_ant != vm_cnt + 1; poop_ant++) {
    if (ranges[poop_ant + 1].s > ranges[poop_ant].e &&
        ranges[poop_ant + 1].s - ranges[poop_ant].e >= (uint64_t)len &&
        ranges[poop_ant].e < 0x80000000ull) {
      ret = (void *)(uintptr_t)ranges[poop_ant].e;
      break;
    }
  }
  procstat_freeprocs(ps, kproc);
  procstat_freevmmap(ps, vments);
  procstat_close(ps);
  return ret;
}
#  elif defined(__linux__)
static void *GetAvailRegion32(int64_t len) {
  static int64_t ps;
  if (!ps)
    ps = sysconf(_SC_PAGESIZE);
  if (len <= 0)
    return NULL;
  uintptr_t last_gap_end = 0x10000;
  uintptr_t retv = 0;
  FILE *fp = fopen("/proc/self/maps", "r");
  if (!fp)
    return NULL;
  char line[1024];
  int eof = 0;
  while (!eof && fgets(line, (int)sizeof(line), fp)) {
    int has_nl = (strchr(line, '\n') != NULL);
    char *ptr = line;
    uintptr_t start = (uintptr_t)Str2Ptr(ptr, &ptr);
    if (*ptr == '-') {
      ++ptr;
      uintptr_t end = (uintptr_t)Str2Ptr(ptr, &ptr);
      if (last_gap_end && start > last_gap_end &&
          start - last_gap_end >= (uintptr_t)len &&
          last_gap_end < 0x80000000ull) {
        retv = last_gap_end;
        break;
      }
      if (end > last_gap_end)
        last_gap_end = end;
    }
    /* Drain remainder of long pathname lines so next fgets starts at column 0. */
    while (!has_nl) {
      if (!fgets(line, (int)sizeof(line), fp)) {
        eof = 1;
        break;
      }
      has_nl = (strchr(line, '\n') != NULL);
    }
  }
  fclose(fp);
  if (!retv)
    return NULL;
  return (void *)((retv + (uintptr_t)ps - 1) & ~((uintptr_t)ps - 1));
}

#  endif // Linux
// libnuma's get_mempolicy() is a Linux/x86_64 fast path only.  AArch64
// uses the native msync() fallback below, so cross builds need no numa
// headers, no libnuma and no stub library.
#  if defined(__linux__) && AIWN_ARCH_X86_64
#    include <numa.h>
#    include <numaif.h>
#  elif defined(__linux__) && AIWN_ARCH_E2K
#    include <sys/syscall.h>
#  endif
int64_t IsValidPtr(char *chk) {
#  if AIWN_ARCH_E2K
  // TaskValidate and stack walks are hot; reserve syscalls for non-slab
  // addresses (including large allocations that took the mmap fallback).
  if (slab_contains(chk))
    return 1;
#    if defined(__linux__) && defined(SYS_get_mempolicy)
  // NUMA-aware VMA validity probe via raw get_mempolicy(MPOL_F_ADDR=2),
  // matching the x86_64 fast path without a libnuma link dependency.
  int mode = 0;
  return syscall(SYS_get_mempolicy, &mode, NULL, 0UL, (unsigned long)chk, 2UL) == 0;
#    endif
#  endif
#  if AIWN_OS_BSD_WX || !defined(__linux__) || !AIWN_ARCH_X86_64
  static uintptr_t ps;
  uintptr_t mptr = (uintptr_t)chk;
  if (!ps)
    ps = (uintptr_t)sysconf(_SC_PAGESIZE);
  mptr &= ~(ps - 1);
  // https://renatocunha.com/2015/12/msync-pointer-validity/
  return -1 != msync((void *)mptr, ps, MS_ASYNC);
#  else
  // 10%p faster
  return !get_mempolicy(0, 0, 0, chk, MPOL_F_ADDR);
#  endif
}
