#include "aiwn_arch.h"
#include "aiwn_asm.h"
#include "aiwn_except.h"
#include "aiwn_mem.h"
#if AIWN_ARCH_E2K
#  include "e2k_encode.h"
#endif
#if AIWN_ARCH_WASM
#  include "aiwn_wasm.h"
#endif
#include <assert.h>
#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ERR         0x7fFFffFFffFFffFF
#define INVALID_PTR ERR
#if defined(_WIN64) || defined(_WIN32)
#  ifndef _WIN32_WINNT
#    define _WIN32_WINNT 0x0602 /* [2] (GetProcessMitigationPolicy) */
#  endif
#  include <windows.h>
#  include <memoryapi.h>
#  include <processthreadsapi.h>
#  include <sysinfoapi.h>
#else
#  include <fcntl.h>
#  include <sys/mman.h>
#  ifdef __linux__
#    include <sys/syscall.h>
#  endif
#  include <unistd.h>
#endif

/* These allocator locks use fixed low bits in aligned int64_t words.
 * Match the target's bit-op storage width: locked_flags is also shared
 * with HolyC. Keep x86's compiler-visible sequentially consistent RMW,
 * use acquire/release on ARM64's byte and RV64's low 32-bit word, and
 * retain the existing locked bit operations on the other targets. */
#if AIWN_ARCH_X86_64 || AIWN_ARCH_AARCH64 || AIWN_ARCH_RISCV64
#  if AIWN_ARCH_X86_64
typedef int64_t MemLockUnit;
#  elif AIWN_ARCH_AARCH64
typedef uint8_t MemLockUnit;
#  else
typedef uint32_t MemLockUnit __attribute__((__may_alias__));
#  endif
_Static_assert(__atomic_always_lock_free(sizeof(MemLockUnit), 0),
               "native allocator lock must be lock-free");
static inline int mem_lock_test_set(int64_t *word, unsigned bit) {
  const MemLockUnit mask = (MemLockUnit)(UINT64_C(1) << bit);
  return !!(__atomic_fetch_or((MemLockUnit *)word, mask,
                           AIWN_ARCH_X86_64 ? __ATOMIC_SEQ_CST : __ATOMIC_ACQUIRE)
            & mask);
}
static inline void mem_lock_clear(int64_t *word, unsigned bit) {
  const MemLockUnit mask = (MemLockUnit)(UINT64_C(1) << bit);
  (void)__atomic_fetch_and((MemLockUnit *)word, (MemLockUnit)~mask,
                          AIWN_ARCH_X86_64 ? __ATOMIC_SEQ_CST : __ATOMIC_RELEASE);
}
static inline int mem_lock_held(int64_t *word, unsigned bit) {
  const MemLockUnit mask = (MemLockUnit)(UINT64_C(1) << bit);
  return !!(__atomic_load_n((MemLockUnit *)word, __ATOMIC_ACQUIRE) & mask);
}
#else
#  define mem_lock_test_set(word, bit) LBts((word), (bit))
#  define mem_lock_clear(word, bit) LBtr((word), (bit))
/* Existing E2K, s390x and WASM LBt performs a sequentially consistent read. */
#  define mem_lock_held(word, bit) LBt((word), (bit))
#endif

// Bounds checker (native 64-bit targets, enabled via `-a`):
// Reserves a single contiguous relocatable virtual arena [aiwn_bc_base, +span)
// for data-heap allocations plus a 1-byte-per-8-byte shadow map `aiwn_bc_shadow`.
// Shadow byte encoding (matches demand-zero anonymous pages):
//   0    = unallocated / redzone (heap-buffer-overflow)
//   1..7 = first k bytes of this 8-byte granule are valid
//   8    = all 8 bytes of this 8-byte granule are valid
//   0xFD = freed memory (heap-use-after-free; -3 as int8_t)
// Inline JIT fast path:
//   off = (uintptr_t)ptr - aiwn_bc_base;
//   if (off < aiwn_bc_span && (int64_t)((off & 7) + width) > (int8_t)aiwn_bc_shadow[off >> 3])
//     AiwnBoundsFail(ptr, width);

static int64_t bc_enable = 0;
uintptr_t aiwn_bc_base = 0;
uintptr_t aiwn_bc_span = 0;
uint8_t *aiwn_bc_shadow = NULL;

#define BC_ARENA_SIZE  (1ull << 30) /* 1 GiB relocatable data arena */
#define BC_SHADOW_SIZE (BC_ARENA_SIZE >> 3) /* 128 MiB shadow map */
#define BC_POISON_REDZONE 0u
#define BC_POISON_FREED   0xFDu

static char *bc_arena_bump = NULL;
static int64_t bc_arena_lock = 0;
static int64_t bc_error_count = 0;
static int bc_abort_on_error = 0;

/* Self-referential sentinel terminating per-arena free lists so fast-path
 * pop checks can test `node == (CMemUnused *)&new_nul` without a NULL check. */
static void *new_nul = &new_nul;

static inline int bc_in_arena(const void *ptr) {
  return aiwn_bc_base != 0 &&
         ((uintptr_t)ptr - aiwn_bc_base) < aiwn_bc_span;
}

static void bc_mark_alloc(void *ptr, int64_t orig, int64_t total_usable) {
  if (!bc_in_arena(ptr))
    return;
  uintptr_t off = (uintptr_t)ptr - aiwn_bc_base;
  if (orig < 0)
    orig = 0;
  if (total_usable < orig)
    total_usable = orig;
  size_t full_granules = (size_t)(orig >> 3);
  size_t tail_bytes = (size_t)(orig & 7);
  size_t total_granules = (size_t)((total_usable + 7) >> 3);
  size_t s_off = off >> 3;
  if (s_off + total_granules > BC_SHADOW_SIZE)
    total_granules = BC_SHADOW_SIZE - s_off;
  if (full_granules > total_granules)
    full_granules = total_granules;
  if (full_granules)
    memset(aiwn_bc_shadow + s_off, 8, full_granules);
  size_t pos = full_granules;
  if (tail_bytes && pos < total_granules) {
    aiwn_bc_shadow[s_off + pos] = (uint8_t)tail_bytes;
    pos++;
  }
  if (pos < total_granules)
    memset(aiwn_bc_shadow + s_off + pos, BC_POISON_REDZONE,
           total_granules - pos);
}

static void bc_mark_freed(void *ptr, int64_t total_usable) {
  if (!bc_in_arena(ptr) || total_usable <= 0)
    return;
  uintptr_t off = (uintptr_t)ptr - aiwn_bc_base;
  size_t s_off = off >> 3;
  size_t granules = (size_t)((total_usable + 7) >> 3);
  if (s_off + granules > BC_SHADOW_SIZE)
    granules = BC_SHADOW_SIZE - s_off;
  memset(aiwn_bc_shadow + s_off, BC_POISON_FREED, granules);
}

void InitBoundsChecker(void) {
#if AIWN_ARCH_WASM
  fprintf(stderr, "AIWN: -a bounds checker is not supported on WebAssembly; ignoring.\n");
  return;
#else
  if (bc_enable)
    return;
  const char *abort_env = getenv("AIWN_BC_ABORT");
  bc_abort_on_error = (abort_env && abort_env[0] != '\0' && abort_env[0] != '0');
#  if defined(_WIN64) || defined(_WIN32)
  void *arena = VirtualAlloc(NULL, BC_ARENA_SIZE, MEM_RESERVE, PAGE_NOACCESS);
  void *shadow = VirtualAlloc(NULL, BC_SHADOW_SIZE, MEM_RESERVE, PAGE_NOACCESS);
  if (!arena || !shadow) {
    if (arena)
      VirtualFree(arena, 0, MEM_RELEASE);
    if (shadow)
      VirtualFree(shadow, 0, MEM_RELEASE);
    fprintf(stderr, "AIWN: InitBoundsChecker failed to reserve virtual arena\n");
    return;
  }
#  else
#    if defined(__OpenBSD__)
  void *arena = mmap(NULL, BC_ARENA_SIZE, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
#    else
  void *arena = mmap(NULL, BC_ARENA_SIZE, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#    endif
  void *shadow = mmap(NULL, BC_SHADOW_SIZE, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (arena == MAP_FAILED || shadow == MAP_FAILED) {
    if (arena != MAP_FAILED)
      munmap(arena, BC_ARENA_SIZE);
    if (shadow != MAP_FAILED)
      munmap(shadow, BC_SHADOW_SIZE);
    fprintf(stderr, "AIWN: InitBoundsChecker failed to map virtual arena\n");
    return;
  }
#  endif
  aiwn_bc_base = (uintptr_t)arena;
  aiwn_bc_span = BC_ARENA_SIZE;
  aiwn_bc_shadow = (uint8_t *)shadow;
  bc_arena_bump = (char *)arena;
  bc_enable = 1;
#endif
}

#if !AIWN_ARCH_WASM
static CMemBlk *bc_arena_alloc(int64_t pags, CHeapCtrl *hc) {
  if (!bc_enable || hc->is_code_heap || !aiwn_bc_base)
    return NULL;
  size_t bytes = (size_t)pags * MEM_PAG_SIZE;
#  if defined(_WIN64) || defined(_WIN32)
  size_t ps = 4096u;
#  else
  static size_t ps = 0;
  if (!ps)
    ps = (size_t)sysconf(_SC_PAGESIZE);
  if (ps < 4096u)
    ps = 4096u;
#  endif
  /* Round up to the OS page size (16 KiB on Apple Silicon, 4 KiB elsewhere). */
  size_t stride = (bytes + ps - 1u) & ~(ps - 1u);
  while (mem_lock_test_set(&bc_arena_lock, 0))
    PAUSE;
  char *p = bc_arena_bump;
  if ((uintptr_t)(p - (char *)aiwn_bc_base) + stride > aiwn_bc_span) {
    mem_lock_clear(&bc_arena_lock, 0);
    return NULL;
  }
  bc_arena_bump = p + stride;
  mem_lock_clear(&bc_arena_lock, 0);
#  if defined(_WIN64) || defined(_WIN32)
  if (!VirtualAlloc(p, stride, MEM_COMMIT, PAGE_READWRITE))
    return NULL;
  uintptr_t s_start = ((uintptr_t)p - aiwn_bc_base) >> 3;
  size_t s_len = stride >> 3;
  if (!VirtualAlloc(aiwn_bc_shadow + s_start, s_len, MEM_COMMIT, PAGE_READWRITE))
    return NULL;
#  endif
  CMemBlk *blk = (CMemBlk *)p;
  QueIns(&blk->base, hc->mem_blks.last);
  blk->pags = pags;
#  if AIWN_CAP_DUAL_CODE_MAP
  blk->rx = blk;
  blk->rw = blk;
#  endif
  hc->alloced_u8s += pags * MEM_PAG_SIZE;
  return blk;
}

static void bc_arena_free(CMemBlk *blk, CHeapCtrl *hc) {
  size_t bytes = (size_t)blk->pags * MEM_PAG_SIZE;
  QueRem(&blk->base);
  hc->alloced_u8s -= blk->pags * MEM_PAG_SIZE;
  /* Poison the released block as freed (never unmapped so shadow stays valid). */
  bc_mark_freed(blk, (int64_t)bytes);
}
#endif

void AiwnBoundsFail(void *ptr, int64_t width) {
  if (!bc_in_arena(ptr))
    return;
  if (width <= 0)
    width = 1;
  /* Slow-path exact byte verification: handles valid unaligned accesses that
     straddle two adjacent valid 8-byte granules without false positives. */
  uintptr_t base_off = (uintptr_t)ptr - aiwn_bc_base;
  int bad = 0;
  uint8_t bad_shadow = 0;
  int64_t bad_byte = 0;
  for (int64_t i = 0; i < width; i++) {
    uintptr_t off = base_off + (uintptr_t)i;
    if (off >= aiwn_bc_span) {
      bad = 1;
      bad_shadow = BC_POISON_REDZONE;
      bad_byte = i;
      break;
    }
    uint8_t s = aiwn_bc_shadow[off >> 3];
    uint8_t lane = (uint8_t)(off & 7);
    if (s == BC_POISON_FREED || s == BC_POISON_REDZONE || s > 8 || lane >= s) {
      bad = 1;
      bad_shadow = s;
      bad_byte = i;
      break;
    }
  }
  if (!bad)
    return;
  int64_t count = __atomic_add_fetch(&bc_error_count, 1, __ATOMIC_RELAXED);
  if (count <= 64) {
    extern char *WhichFun(char *fptr);
    const char *kind =
        (bad_shadow == BC_POISON_FREED) ? "heap-use-after-free" : "heap-buffer-overflow";
#if AIWN_ARCH_E2K
    void *ra = Misc_Caller(0);
#else
    void *ra = __builtin_return_address(0);
#endif
    char *caller = WhichFun((char *)ra);
    fprintf(stderr,
            "AIWN BOUNDS: %s at %p (width=%lld, bad_off=+%lld, shadow=0x%02x) in %s (%p)\n",
            kind, ptr, (long long)width, (long long)bad_byte, (unsigned)bad_shadow,
            caller ? caller : "?", ra);
#if defined(__aarch64__) || defined(__x86_64__) || defined(_M_X64) || defined(_M_ARM64)
    void **fp = (void **)__builtin_frame_address(0);
    for (int d = 0; d < 8 && fp && ((uintptr_t)fp & 7) == 0 && IsValidPtr((char *)fp); d++) {
      void *pc = fp[1];
      void **next_fp = (void **)fp[0];
      if (!pc)
        break;
      char *fn = WhichFun((char *)pc);
      fprintf(stderr, "  #%d %p (%s)\n", d, pc, fn ? fn : "?");
      if (next_fp <= fp || (uintptr_t)next_fp - (uintptr_t)fp > 0x100000)
        break;
      fp = next_fp;
    }
#elif defined(__riscv) || defined(__riscv__)
    void **fp = (void **)__builtin_frame_address(0);
    for (int d = 0; d < 8 && fp && ((uintptr_t)fp & 7) == 0 && IsValidPtr((char *)(fp - 2)); d++) {
      void *pc = fp[-1];
      void **next_fp = (void **)fp[-2];
      if (!pc)
        break;
      char *fn = WhichFun((char *)pc);
      fprintf(stderr, "  #%d %p (%s)\n", d, pc, fn ? fn : "?");
      if (next_fp <= fp || (uintptr_t)next_fp - (uintptr_t)fp > 0x100000)
        break;
      fp = next_fp;
    }
#elif AIWN_ARCH_E2K || defined(__e2k__) || defined(__e2k)
    // E2K guest frames live on the software stack rather than the Linux chain
    // stack; walk up to 8 return PCs via Misc_Caller(0..7).
    for (int d = 0; d < 8; d++) {
      void *pc = Misc_Caller(d);
      if (!pc)
        break;
      char *fn = WhichFun((char *)pc);
      fprintf(stderr, "  #%d %p (%s)\n", d, pc, fn ? fn : "?");
    }
#endif
  }
  if (bc_abort_on_error)
    abort();
}

#if AIWN_ARCH_WASM
#  include "platform/mem_wasm.inc"
#else
#  if defined(_WIN64) || defined(_WIN32)
#    include "platform/mem_win32.inc"
#    define AIWN_MEM_WIN32 1
int SetWriteNP(int st) { return st; }
#  elif AIWN_OS_HAIKU
#    include "platform/mem_haiku.inc"
#  else
#    if AIWN_ARCH_E2K
static int slab_contains(const void *p);
#    endif
#    include "platform/mem_posix.inc"
#  endif
#  if AIWN_OS_BSD_WX
#    define AIWN_IN_MEM_C 1
#    include "platform/mem_bsd_wx.inc"
#  endif
#  if AIWN_CAP_SLAB
static void slab_release(CMemBlk *blk);
#  endif
_Static_assert((sizeof(CMemBlk) + sizeof(CMemUnused)) % 16 == 0,
               "CMemBlk + CMemUnused must stay 16-byte aligned");
static void MemPagTaskFree(CMemBlk *blk, CHeapCtrl *hc) {
  if (bc_in_arena(blk)) {
    bc_arena_free(blk, hc);
    return;
  }
#  if AIWN_CAP_DUAL_CODE_MAP
  /* Dual-mapped blocks store their RW alias in blk->rw; normalize before
   * mutating queue links or slab headers so W^X never writes to RX memory. */
  blk = blk->rw ? (CMemBlk *)blk->rw : blk;
#  endif
  QueRem(&blk->base);
  hc->alloced_u8s -= blk->pags * MEM_PAG_SIZE;
#  if AIWN_CAP_SLAB
  if (blk->slab) {
    slab_release(blk);
    return;
  }
#  endif
#  ifndef _WIN64
  static int64_t ps;
  int64_t b;
  if (!ps)
    ps = sysconf(_SC_PAGE_SIZE);
  b = (blk->pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
#  endif
#  if AIWN_OS_OPENBSD
  CMemBlk *rw = blk, *rx = blk->rx;
  if (hc->is_code_heap && rx)
    OBSD_SexyDelShm(hc, rx);
  munmap(rw, b);
  if (rx && rx != rw)
    munmap(rx, b);
#  elif AIWN_OS_NETBSD
  CMemBlk *rw = blk, *rx = blk->rx;
  if (hc->is_code_heap && rx) {
    CMemPair mp;
    if (!RemoveMemPairByRX(rx, &mp))
      return;
  }
  munmap(rw, b);
  if (rx && rx != rw)
    munmap(rx, b);
#  elif AIWN_OS_HAIKU
  if (hc->is_code_heap) {
    CMemBlk *rx = blk->rx ? (CMemBlk *)blk->rx : blk;
    AiwnHaikuUnmapCodePair(rx, (size_t)b);
  } else {
    AiwnHaikuFreeArea(blk, (size_t)b);
  }
#  elif AIWN_ARCH_AARCH64
  // JIT code and its import slots stay referenced after the compile
  // context is gone.  With no slab allocator on aarch64, keep the RWX page
  // mapped instead of unmapping it (x86 takes the slab_release path above).
  if (hc->is_code_heap)
    return;
  munmap(blk, b);
#  elif defined(_WIN64)
  VirtualFree(blk, 0, MEM_RELEASE);
#  else
  munmap(blk, b);
#  endif
}

#  if AIWN_CAP_SLAB
/* ---- two-slab backing allocator ----
 * Two large slabs are reserved lazily on first use: a code slab
 * (low 32 bits only on x86-64; twin RW+RX aliases on W^X hosts) and a plain
 * RW slab for data.  Chunks are page-aligned powers of two handed out by a
 * bump cursor; freed chunks are recycled through per-order free lists and
 * coalesced with their buddy.  Slab storage is never unmapped, so every
 * pointer into it stays stable for the life of the process and W^X hosts
 * register only one pair-tree entry per multi-MiB slab instead of one per
 * function.  If no slab can be reserved the caller falls through to the
 * original per-allocation mmap/VirtualAlloc/area path.
 *
 * On Win64 the slabs are reserved AND committed up front when the machine
 * has at least 8GiB total and 4GiB available RAM (win_mem_init()); on
 * smaller machines the slabs are skipped and the legacy per-allocation
 * VirtualAlloc path is used.  A reserve-only slab was measured several times
 * slower because slab_release() needs a VirtualQuery guard for uncommitted
 * buddies.  Linux keeps its demand-paged anonymous mmap.
 */
struct CSlab {
  CSlab *next;
  char *base, *bump, *end;
#    if AIWN_CAP_DUAL_CODE_MAP
  char *rx_base; // RX alias for base (equal to base on data slabs)
#    endif
  int64_t is_code;
  int64_t lock;
  CQue free[20];
};
/* Partition data slabs by NUMA node so worker threads on remote sockets
 * carve and recycle local-node pages without polluting Node 0 or contending
 * on one shared global slab lock. Code stays in a shared slab (bounded size,
 * shared read-only instruction fetch). */
#    if defined(__linux__)
#      define AIWN_MAX_NUMA_NODES 16
static _Thread_local int mem_numa_node = -1;
static _Thread_local uint32_t mem_numa_cpu = 0;

static inline int mem_current_numa_node(void) {
  if (__builtin_expect(mem_numa_node >= 0, 1))
    return mem_numa_node;
  int node = 0;
  unsigned cpu = 0;
#      if AIWN_ARCH_E2K
  int e2k_node = AiwnE2kCurrentNumaNode();
  int e2k_core = AiwnE2kCurrentCore();
  if (e2k_node >= 0) {
    node = e2k_node;
    cpu = e2k_core >= 0 ? (unsigned)e2k_core : 0u;
  } else
#      endif
  {
#      ifdef SYS_getcpu
    unsigned g_node = 0;
    if (syscall(SYS_getcpu, &cpu, &g_node, NULL) == 0)
      node = (int)g_node;
#      endif
  }
  if (node < 0)
    node = 0;
  else if (node >= AIWN_MAX_NUMA_NODES)
    node %= AIWN_MAX_NUMA_NODES;
  mem_numa_cpu = cpu;
  mem_numa_node = node;
  return node;
}
#    else
#      define AIWN_MAX_NUMA_NODES 1
static inline int mem_current_numa_node(void) { return 0; }
#    endif

static CSlab *slab_code, *slab_data_node[AIWN_MAX_NUMA_NODES];
static int64_t slab_init_lock;

#      if AIWN_ARCH_E2K
// Slabs are never unmapped. A published address range proves only that
// the page is mapped (as msync would), not that an allocation is live.
static int slab_contains(const void *p) {
  uintptr_t a = (uintptr_t)p;
  for (CSlab *s = __atomic_load_n(&slab_code, __ATOMIC_ACQUIRE); s; s = s->next)
    if (a >= (uintptr_t)s->base && a < (uintptr_t)s->end)
      return 1;
  for (int n = 0; n < AIWN_MAX_NUMA_NODES; n++) {
    for (CSlab *s = __atomic_load_n(&slab_data_node[n], __ATOMIC_ACQUIRE); s;
         s = s->next)
      if (a >= (uintptr_t)s->base && a < (uintptr_t)s->end)
        return 1;
  }
  return 0;
}
#      endif

static CSlab *slab_reserve(int is_code, int node) {
#    if AIWN_CAP_DUAL_CODE_MAP
  /* Keep W^X backing regions compact so OpenBSD shm/low-2G and Haiku
   * area limits comfortably fit HCRT2 + JIT in 1-2 slabs (bisecting down to
   * 1 MiB code / 4 MiB data). */
  int64_t want = is_code ? (8ll << 20) : (32ll << 20), i;
  int max_tries = 4;
  void *rx = NULL;
#    else
  int64_t want = is_code ? (128ll << 20) : (512ll << 20), i;
  int max_tries = 6;
#    endif
  void *p = NULL;
  for (i = 0; i < max_tries; i++, want >>= 1) {
#      if defined(_WIN64)
    // NewVirtualChunk(low32, exec) mirrors the Linux MAP_32BIT|PROT_EXEC code
    // slab: RWX below 2GiB for rel32 code, plain RW anywhere for data.
    // win_mem_init() (called by MemPagTaskAlloc) already disabled ACG.
    p = NewVirtualChunk((uint64_t)want, is_code, is_code);
    if (p)
      break;
#      elif AIWN_OS_BSD_WX
    if (is_code) {
      void *rw = NULL;
      rx = AiwnBsdMapCodeSlab((size_t)want, &rw);
      if (rx && rw) {
        p = rw;
        break;
      }
      rx = NULL;
      p = NULL;
    } else {
      int dflags = MAP_PRIVATE | MAP_ANONYMOUS;
#        if AIWN_OS_OPENBSD
      dflags |= MAP_STACK;
      while (LBts(&obsd_shm_lock, 0))
        PAUSE;
#        endif
      p = mmap(NULL, (size_t)want, PROT_READ | PROT_WRITE, dflags, -1, 0);
#        if AIWN_OS_OPENBSD
      LBtr(&obsd_shm_lock, 0);
#        endif
      if (p != MAP_FAILED) {
        rx = p;
        break;
      }
      p = NULL;
    }
#      elif AIWN_OS_HAIKU
    if (is_code) {
      void *rw = NULL;
      rx = AiwnHaikuMapCodePair((size_t)want, &rw);
      if (rx && rw) {
        p = rw;
        break;
      }
      rx = NULL;
      p = NULL;
    } else {
      p = AiwnHaikuAllocDataArea((size_t)want);
      if (p) {
        rx = p;
        break;
      }
    }
#      else
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#        if AIWN_ARCH_X86_64
    if (is_code)
      flags |= MAP_32BIT;
#        endif
    p = mmap(NULL, (size_t)want,
             PROT_READ | PROT_WRITE | (is_code ? PROT_EXEC : 0), flags, -1, 0);
    if (p != MAP_FAILED)
      break;
    p = NULL;
#      endif
  }
  if (!p)
    return NULL;
#      if defined(__linux__) && defined(SYS_mbind)
  /* Best-effort MPOL_PREFERRED (1) binding before any page is faulted so the
   * demand-paged anonymous slab backs onto the caller's NUMA node even under
   * shared arenas/containers where thread mempolicy might not yet be set. */
  if (!is_code && node >= 0 && node < 64) {
    unsigned long mask = 1UL << (unsigned)node;
    (void)syscall(SYS_mbind, p, (unsigned long)want, 1, &mask,
                  (unsigned long)(node + 2), 0UL);
  }
#      endif
  CSlab *s = calloc(1, sizeof(CSlab));
  if (!s) {
#      if defined(_WIN64)
    VirtualFree(p, 0, MEM_RELEASE);
#      elif AIWN_CAP_DUAL_CODE_MAP
    if (is_code)
      AiwnUnmapCodePair(rx, (size_t)want);
#        if AIWN_OS_HAIKU
    else
      AiwnHaikuFreeArea(p, (size_t)want);
#        else
    else
      munmap(p, (size_t)want);
#        endif
#      else
    munmap(p, (size_t)want);
#      endif
    return NULL;
  }
  s->base = s->bump = (char *)p;
  s->end = (char *)p + want;
#      if AIWN_CAP_DUAL_CODE_MAP
  s->rx_base = (char *)rx;
#      endif
  s->is_code = is_code;
  for (i = 0; i < 20; i++)
    QueInit(&s->free[i]);
  while (mem_lock_test_set(&slab_init_lock, 0))
    PAUSE;
  CSlab **head = is_code ? &slab_code : &slab_data_node[node];
  s->next = __atomic_load_n(head, __ATOMIC_RELAXED);
  __atomic_store_n(head, s, __ATOMIC_RELEASE);
  mem_lock_clear(&slab_init_lock, 0);
  return s;
}

static CMemBlk *slab_carve(int is_code, int64_t pags, CSlab **out_s) {
#      if defined(_WIN64)
  // low-RAM hosts use the legacy per-allocation allocator.
  if (win_skip_slab)
    return NULL;
#      endif
  int k = 0;
  int64_t v = 1;
  while (v < pags) {
    v <<= 1;
    if (++k >= 20)
      return NULL; // Larger than any slab: use the legacy path.
  }
  // The bounds checker demands that every allocation live below 2GiB, but
  // the data slab is a full 64-bit mapping.  Let legacy handle that mode.
  if (bc_enable && !is_code)
    return NULL;

  int node = is_code ? 0 : mem_current_numa_node();
  CMemBlk *r = NULL;
  for (int attempt = 0; attempt < 2 && !r; attempt++) {
    CSlab **head = is_code ? &slab_code : &slab_data_node[node];
    CSlab *first = __atomic_load_n(head, __ATOMIC_ACQUIRE);
    if (!first)
      first = slab_reserve(is_code, node);
    for (CSlab *s = first; s && !r; s = s->next) {
      while (mem_lock_test_set(&s->lock, 0))
        PAUSE;
      // Recycle the smallest free chunk that can hold this order, splitting
      // it down and parking the upper halves on the smaller free lists.
      for (int m = k; m < 20 && !r; m++) {
        if (s->free[m].next == &s->free[m])
          continue;
        CMemBlk *b =
            (CMemBlk *)((char *)s->free[m].next - offsetof(CMemBlk, base));
        QueRem(&b->base);
        while (m > k) {
          int64_t half = 1ll << (m - 1);
          CMemBlk *up = (CMemBlk *)((char *)b + half * MEM_PAG_SIZE);
          up->slab = s;
          up->order = m - 1;
          up->pags = -m; // -(order+1) marks a free chunk
          QueIns(&up->base, &s->free[m - 1]);
          m--;
        }
        b->slab = s;
        b->order = k;
        b->pags = pags;
        r = b;
      }
      // No free chunk fit: carve a fresh power-of-two chunk off the bump,
      // aligned to its own size so buddy XOR addresses are always disjoint.
      if (!r) {
        int64_t chunk_bytes = v * MEM_PAG_SIZE;
        int64_t cur_off = s->bump - s->base;
        int64_t aligned_off = (cur_off + chunk_bytes - 1) & ~(chunk_bytes - 1);
        if (s->base + aligned_off + chunk_bytes <= s->end) {
          // Park any alignment-gap pages on the free lists as aligned buddies.
          while (cur_off < aligned_off) {
            int64_t gap_pags = (aligned_off - cur_off) >> MEM_PAG_BITS;
            int64_t cur_pags = cur_off >> MEM_PAG_BITS;
            int gj = 0;
            while (gj + 1 < 20 && ((1ll << (gj + 1)) <= gap_pags) &&
                   (cur_pags & ((1ll << (gj + 1)) - 1)) == 0)
              gj++;
            CMemBlk *g = (CMemBlk *)(s->base + cur_off);
            g->slab = s;
            g->order = gj;
            g->pags = -(gj + 1);
            QueIns(&g->base, &s->free[gj]);
            cur_off += (1ll << gj) * MEM_PAG_SIZE;
          }
          r = (CMemBlk *)(s->base + aligned_off);
          s->bump = s->base + aligned_off + chunk_bytes;
          r->slab = s;
          r->order = k;
          r->pags = pags;
        }
      }
      mem_lock_clear(&s->lock, 0);
    }
    if (!r && attempt == 0)
      slab_reserve(is_code, node); // Nothing fit: try one more fresh slab.
  }
  if (r)
    *out_s = r->slab;
  return r;
}

static void slab_release(CMemBlk *blk) {
  CSlab *s = (CSlab *)blk->slab;
  int64_t k = blk->order, off = (char *)blk - s->base;
  if (k < 0 || k >= 20)
    return;
  while (mem_lock_test_set(&s->lock, 0))
    PAUSE;
  int64_t bumped = s->bump - s->base;
  /* Never merge past the top order (19): a merged order-20 run has no free
   * list, and the old code removed the buddy before noticing, then filed the
   * combined 2^20-page run as a single order-19 block (losing half of it). */
  for (; k + 1 < 20;) {
    int64_t bytes = 1ll << k;
    int64_t buddy_off = off ^ (bytes * MEM_PAG_SIZE);
    if (buddy_off + bytes * MEM_PAG_SIZE > bumped)
      break;
    CMemBlk *buddy = (CMemBlk *)(s->base + buddy_off);
    if (buddy->pags != -(k + 1) || buddy->order != k || buddy->slab != s)
      break;
    QueRem(&buddy->base);
    if (buddy_off < off)
      off = buddy_off;
    ++k;
  }
  CMemBlk *m = (CMemBlk *)(s->base + off);
  m->pags = -(k + 1);
  m->order = k;
  m->slab = s;
  QueIns(&m->base, &s->free[k]);
  mem_lock_clear(&s->lock, 0);
}
#    endif

static CMemBlk *MemPagTaskAlloc(int64_t pags, CHeapCtrl *hc) {
  if (!hc)
    hc = Fs->heap;
#    if defined(_WIN64)
  win_mem_init(); // ACG must be off before the RWX code slab is reserved.
#    endif
  if (bc_enable && !hc->is_code_heap) {
    CMemBlk *bc_blk = bc_arena_alloc(pags, hc);
    if (bc_blk)
      return bc_blk;
  }
#    if AIWN_CAP_SLAB
  {
    CSlab *s = NULL;
    CMemBlk *p = slab_carve(hc->is_code_heap, pags, &s);
    if (p) {
      QueIns(&p->base, hc->mem_blks.last);
      /* slab_carve already initialized these fields under the slab lock.
       * Other heaps sharing this slab inspect buddy metadata during release;
       * the per-heap lock does not protect redundant rewrites here. */
#      if AIWN_CAP_DUAL_CODE_MAP
      p->rw = p;
      p->rx = (hc->is_code_heap && s->rx_base)
                  ? (void *)((char *)s->rx_base + ((char *)p - s->base))
                  : p;
      p->shm_pag = -1;
#      endif
      hc->alloced_u8s += pags * MEM_PAG_SIZE;
      return p;
    }
  }
#    endif
#    if AIWN_OS_BSD_WX
  return BsdWxLegacyAlloc(pags, hc);
#    else
  void *at = NULL;
#    ifdef _WIN64
  int64_t b = (pags * MEM_PAG_SIZE) / win_ag * win_ag, _try, addr;
  CMemBlk *ret = NULL;
  if ((pags * MEM_PAG_SIZE) % win_ag)
    b += win_ag;
  ret = NewVirtualChunk(b, hc->is_code_heap, hc->is_code_heap);
  if (!ret)
    return NULL;
#    else
#      if defined(__x86_64__) && defined(MAP_32BIT)
  int64_t add_flags = hc->is_code_heap ? MAP_32BIT : 0;
#      else
  int64_t add_flags = 0;
  (void)add_flags;
#      endif
  static int64_t ps;
  int64_t b;
  if (!ps)
    ps = sysconf(_SC_PAGESIZE);
  b = (pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
#      if defined(__riscv__) || defined(__riscv)
  if (hc->is_code_heap)
    at = GetAvailRegion32(b);
#      endif
#      if defined(__APPLE__)
  CMemBlk *ret =
      mmap(at, b, PROT_READ | PROT_WRITE | (hc->is_code_heap ? PROT_EXEC : 0),
           MAP_PRIVATE | MAP_ANONYMOUS | (hc->is_code_heap ? MAP_JIT : 0),
           -1, 0);
#      elif AIWN_OS_HAIKU
  void *haiku_rw = NULL;
  void *haiku_rx = NULL;
  CMemBlk *ret = NULL;
  if (hc->is_code_heap) {
    haiku_rx = AiwnHaikuMapCodePair((size_t)b, &haiku_rw);
    if (!haiku_rx)
      return NULL;
    ret = (CMemBlk *)haiku_rw;
  } else {
    ret = (CMemBlk *)AiwnHaikuAllocDataArea((size_t)b);
    if (!ret)
      return NULL;
    haiku_rx = ret;
    haiku_rw = ret;
  }
#      else
  // anonymous mmap is already zero-filled lazily by the kernel;
  // calloc(b,1) forced the pages to be touched up front.  Free() uses
  // munmap for this path on every non-Apple POSIX target.
  CMemBlk *ret = mmap(at, b,
                      hc->is_code_heap ? PROT_EXEC | PROT_READ | PROT_WRITE
                                       : PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | add_flags, -1, 0);
#      endif
#      if defined(__x86_64__) && !AIWN_OS_HAIKU
  if (ret == MAP_FAILED && (add_flags & MAP_32BIT))
    ret = mmap(GetAvailRegion32(b), b,
               (hc->is_code_heap ? PROT_EXEC : 0) | PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS | add_flags, -1, 0);

  // Just give it a 64bit address and hope for the best
  // same lazy-zero mmap fallback for the 32-bit-address retry.
  if (ret == MAP_FAILED && (add_flags & MAP_32BIT))
    ret = mmap(NULL, b,
               hc->is_code_heap ? PROT_EXEC | PROT_READ | PROT_WRITE
                                : PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS | (add_flags & ~MAP_32BIT), -1, 0);
#      endif
  if (ret == MAP_FAILED)
    return NULL;
#    endif
  QueIns(&ret->base, hc->mem_blks.last);
  ret->pags = pags;
#    if AIWN_OS_HAIKU
  ret->rx = haiku_rx;
  ret->rw = haiku_rw;
#    endif
  hc->alloced_u8s += pags * MEM_PAG_SIZE;
  return ret;
#    endif /* !AIWN_OS_BSD_WX */
}
#endif /* !AIWN_ARCH_WASM */
/* Single-thread fast path: Aiwnios boots single-threaded (including all
 * HCRT AOT compilation) until SpawnCore() flips aiwn_mem_multithreaded=1.
 * While single-threaded, skip all per-alloc/free atomic arena_lock and
 * locked_flags bus ops; when multithreaded, partition threads across the 16
 * CHeapCtrl arenas by NUMA node + CPU id to minimize lock contention and keep
 * arena_lock held over used_next so HeapWho() stays race-free. */
static int aiwn_mem_multithreaded = 0;

void AiwnMemEnableMultithreaded(void) {
  __atomic_store_n(&aiwn_mem_multithreaded, 1, __ATOMIC_RELEASE);
}

int AiwnMemIsMultithreaded(void) {
  return __atomic_load_n(&aiwn_mem_multithreaded, __ATOMIC_ACQUIRE);
}

#if defined(__APPLE__) || AIWN_OS_HAIKU
static inline int mem_set_wnp(int st) {
  return SetWriteNP(st);
}
#else
static inline int mem_set_wnp(int st) {
  (void)st;
  return 0;
}
#endif

__attribute__((always_inline)) static inline void mem_que_ins(CQue *a, CQue *to) {
  CQue *next = to->next;
  a->next = next;
  a->last = to;
  to->next = a;
  next->last = a;
}

__attribute__((always_inline)) static inline void mem_que_rem(CQue *a) {
  CQue *next = a->next;
  CQue *last = a->last;
  next->last = last;
  last->next = next;
}

static _Thread_local uint32_t mem_arena_hint = 0;
static _Thread_local uint8_t mem_arena_hint_inited = 0;

static inline uint32_t mem_init_arena_hint(void) {
#if AIWN_CAP_SLAB && defined(__linux__)
  int node = mem_current_numa_node();
  mem_arena_hint = ((uint32_t)node * 4u + (mem_numa_cpu & 3u)) & 15u;
#else
  mem_arena_hint = 0;
#endif
  mem_arena_hint_inited = 1;
  return mem_arena_hint;
}

/* Acquire one of the 16 per-heap arenas using a 64-bit acquire bit-lock on
 * hc->arena_lock (avoiding byte-width SEQ_CST CAS loops on E2K/RISC targets
 * and partitioning initial hints by NUMA node to avoid cross-socket ping-pong). */
__attribute__((always_inline)) static inline CHeapCtrlArena *
PickArenaMT(CHeapCtrl *hc, int64_t *out_idx) {
  uint32_t h = (__builtin_expect(mem_arena_hint_inited, 1)
                    ? mem_arena_hint
                    : mem_init_arena_hint()) &
               15u;
  uint64_t bit = 1ull << h;
  if (!(__atomic_fetch_or((uint64_t *)&hc->arena_lock, bit, __ATOMIC_ACQUIRE) & bit)) {
    *out_idx = (int64_t)h;
    return &hc->arenas[h];
  }
  for (;;) {
    for (uint32_t i = 1; i < 16; i++) {
      uint32_t a = (h + i) & 15u;
      uint64_t m = 1ull << a;
      if (!(__atomic_fetch_or((uint64_t *)&hc->arena_lock, m, __ATOMIC_ACQUIRE) & m)) {
        mem_arena_hint = a;
        *out_idx = (int64_t)a;
        return &hc->arenas[a];
      }
    }
    PAUSE;
    if (!(__atomic_fetch_or((uint64_t *)&hc->arena_lock, bit, __ATOMIC_ACQUIRE) & bit)) {
      *out_idx = (int64_t)h;
      return &hc->arenas[h];
    }
  }
}

__attribute__((always_inline)) static inline void
mem_arena_lock(CHeapCtrl *hc, int64_t idx) {
  uint64_t mask = 1ull << (unsigned)idx;
  while (__atomic_fetch_or((uint64_t *)&hc->arena_lock, mask, __ATOMIC_ACQUIRE) & mask)
    PAUSE;
}

__attribute__((always_inline)) static inline void
mem_arena_unlock(CHeapCtrl *hc, int64_t idx) {
  uint64_t mask = 1ull << (unsigned)idx;
  __atomic_fetch_and((uint64_t *)&hc->arena_lock, ~mask, __ATOMIC_RELEASE);
}

/* mimalloc-style direct size-class LUT: maps raw block size (including header,
 * in [1..1024], indexed by (cnt - 1) >> 6) to {rounded_power2_sz, bucket}
 * in one L1d lookup, eliminating NextPower2() clz + WhichBucket() ctz + clamp
 * on both __AIWNIOS_MAlloc and __AIWNIOS_Free. */
typedef struct {
  uint16_t sz;
  uint8_t bucket;
} MemSizeClass;

static const MemSizeClass mem_size_class[16] = {
    {64, 0},   {128, 1},  {256, 2},  {256, 2},  {512, 3},  {512, 3},
    {512, 3},  {512, 3},  {1024, 4}, {1024, 4}, {1024, 4}, {1024, 4},
    {1024, 4}, {1024, 4}, {1024, 4}, {1024, 4},
};

void *__AIWNIOS_MAlloc(int64_t cnt, void *t) {
  if (cnt <= 0 || cnt > INT64_MAX - (int64_t)sizeof(CMemUnused) - 64)
    return NULL;
  int old_wnp = mem_set_wnp(0);
#if AIWN_ARCH_WASM
  /* wasm64: valid linear-memory addresses are far below 4 GiB in this port.
     A pointer with bit 32+ set is a stale build-process value; treat it like
     NULL (default heap) instead of dereferencing it. */
  if (t && ((uintptr_t)t >> 32)) {
    static int bad_heap_prints;
    if (bad_heap_prints++ < 8)
      fprintf(stderr, "AIWN bad heap ptr %p; using Fs->heap\n", t);
    t = NULL;
  }
#endif
  if (!t)
    t = Fs->heap;
  int64_t orig = cnt;
  cnt += sizeof(CMemUnused);
  CHeapCtrl *hc = t;
  int64_t pags;
  int64_t which_bucket = 0;
  CMemUnused *ret;
  if (hc->hc_signature != 'H')
    hc = ((CTask *)hc)->heap;
  if (__builtin_expect(hc->hc_signature != 'H', 0))
    throw(*(int64_t *)"BadMAll");
  if (__builtin_expect(bc_enable && !hc->is_code_heap, 0))
    cnt += 16;
  const int mt = __atomic_load_n(&aiwn_mem_multithreaded, __ATOMIC_ACQUIRE);
  int64_t arena_idx = 0;
  CHeapCtrlArena *arena = mt ? PickArenaMT(hc, &arena_idx) : &hc->arenas[0];
  // When mt != 0, PickArenaMT() acquired arena_lock[arena_idx]; every exit
  // path must release it, including both OOM returns below.
  // XXX TODO arm64 OpenBSD optpassfinal
#if AIWN_OS_OPENBSD && !defined(__x86_64__)
  if (hc->is_code_heap)
    goto big;
#endif
  if (cnt > MEM_HEAP_HASH_SIZE)
    goto big;
  {
    MemSizeClass sc = mem_size_class[(uint64_t)(cnt - 1) >> 6];
    cnt = sc.sz;
    which_bucket = sc.bucket;
  }
  ret = arena->heap_hash[which_bucket];
  if (__builtin_expect(ret != (CMemUnused *)&new_nul, 1)) {
    arena->heap_hash[which_bucket] = ret->next;
    goto almost_done;
  } else {
    ret = arena->malloc_free_lst;
  }
  if (ret == (CMemUnused *)&new_nul) {
  new_lunk:
    if (mt) {
      while (mem_lock_test_set(&hc->locked_flags, 1))
        PAUSE;
    }
    // One backing region for 256 pages (~1MB) instead of 17 (~68KB): the
    // bump region is carved into size-class buckets, and each fresh region
    // costs an mmap plus 17 demand-zero page faults.  Fewer, larger regions
    // cut both VMA churn and kernel zeroing substantially.
    ret = (CMemUnused *)MemPagTaskAlloc(
        (pags = ((cnt + 256 * MEM_PAG_SIZE - 1) >> MEM_PAG_BITS)) + 1, hc);
#if AIWN_CAP_DUAL_CODE_MAP
    if (ret)
      ret = ((CMemBlk *)ret)->rw;
#endif
    if (!ret) {
#if AIWN_ARCH_WASM
      {
        static int oom_prints;
        if (oom_prints++ < 8)
          fprintf(stderr, "AIWN MALLOC-OOM req=%lld pags=%lld mempages=%zu\n",
                  (long long)orig, (long long)pags,
                  (size_t)__builtin_wasm_memory_size(0));
      }
#endif
      // Fix: bit 1 was locked above, not bit 2 -- unlocking the wrong bit
      // left every later allocation spinning forever on OOM.
      if (mt) {
        mem_lock_clear(&hc->locked_flags, 1);
        mem_arena_unlock(hc, arena_idx);
      }
      mem_set_wnp(old_wnp);
      return NULL;
    }
    ret = (CMemUnused *)((char *)ret + sizeof(CMemBlk));
    ret->sz = (pags << MEM_PAG_BITS) - sizeof(CMemBlk);
    arena->malloc_free_lst = ret;
    if (mt)
      mem_lock_clear(&hc->locked_flags, 1);
  }
  // Chip off
  //
  // We must make sure there is room for another CMemUnused
  //
  ret = arena->malloc_free_lst;
#if AIWN_ARCH_E2K
  // E2K CODE_PLACEMENT applies even to the first bundle of a tiny FFI
  // thunk. Skip forbidden page offsets once, when carving a slot: a
  // free-list retry would just hand back the same unusable entry.
  if (hc->is_code_heap) {
    const int64_t pad = air_e2k_target_padding((uintptr_t)(ret + 1));
    if (pad) {
      const int64_t remaining = ret->sz - pad;
      if (remaining < cnt)
        goto new_lunk;
      ret = (CMemUnused *)((char *)ret + pad);
      ret->sz = remaining;
      arena->malloc_free_lst = ret;
    }
  }
#endif
  if (__builtin_expect(ret->sz >= cnt, 1)) {
    CMemUnused *new_head = (CMemUnused *)((char *)ret + cnt);
    new_head->sz = ret->sz - cnt;
    ret->sz = cnt;
    arena->malloc_free_lst = new_head;
    goto almost_done;
  } else {
    goto new_lunk;
  }
big:
  if (mt) {
    while (mem_lock_test_set(&hc->locked_flags, 1))
      PAUSE;
  }
  ret = (CMemUnused *)MemPagTaskAlloc(1 + ((cnt + sizeof(CMemBlk)) >> MEM_PAG_BITS), hc);
#if AIWN_CAP_DUAL_CODE_MAP
  if (ret)
    ret = ((CMemBlk *)ret)->rw;
#endif
  if (mt)
    mem_lock_clear(&hc->locked_flags, 1);
  if (!ret) {
#if AIWN_ARCH_WASM
    {
      static int big_oom_prints;
      if (big_oom_prints++ < 8)
        fprintf(stderr, "AIWN MALLOC-BIG-OOM req=%lld mempages=%zu\n",
                (long long)orig, (size_t)__builtin_wasm_memory_size(0));
    }
#endif
    if (mt)
      mem_arena_unlock(hc, arena_idx);
    mem_set_wnp(old_wnp);
    return NULL;
  }
  ret = (CMemUnused *)((char *)ret + sizeof(CMemBlk));
  ret->sz = cnt;
almost_done:
  mem_que_ins((CQue *)(void *)ret, (CQue *)&arena->used_next);
  ret->which_bucket = arena_idx;
  /* Multiple arenas within the same heap share this counter without a common
   * arena lock, so update it atomically only once multithreading is active. */
  if (mt)
    __atomic_fetch_add(&hc->used_u8s, cnt, __ATOMIC_RELAXED);
  else
    hc->used_u8s += cnt;
  ret->hc = hc;
  ret++;
  if (__builtin_expect(bc_enable && !hc->is_code_heap, 0))
    bc_mark_alloc(ret, orig, cnt - (int64_t)sizeof(CMemUnused));
  if (mt)
    mem_arena_unlock(hc, arena_idx);
  mem_set_wnp(old_wnp);
#if AIWN_CAP_DUAL_CODE_MAP
  if (hc->is_code_heap)
    ret = MemGetExecPtr(ret);
#endif
  return ret;
}

void __AIWNIOS_Free(void *ptr) {
  CMemUnused *un = ptr;
  CHeapCtrl *hc;
  int64_t cnt, which_bucket, which_bucket2;
  if (!ptr)
    return;
#if AIWN_ARCH_WASM
  /* Late-linked functions are table entries owned by the module registry, not
     linear-memory allocations.  Their MIR byte buffers are reclaimed by the
     next compile; freeing a table index as a heap pointer corrupts memory. */
  if (AiwnWasmIsCodePtr(ptr))
    return;
#endif
  int oldwnp = mem_set_wnp(0);
  un--;           // Area before ptr is CMemUnused*
  if (un->sz < 0) // Aligned chunks are negative and point to start
    un = (CMemUnused *)(un->sz + (char *)un);
  hc = un->hc;
  if (__builtin_expect(!hc || hc->hc_signature != 'H', 0)) {
    static int bf_n;
    if (bf_n++ < 12) {
      extern char *WhichFun(char *fptr);
#if AIWN_ARCH_E2K
      void *ret_addr = Misc_Caller(0);
#else
      void *ret_addr = __builtin_return_address(0);
#endif
      char *caller = WhichFun((char *)ret_addr);
      fprintf(stderr, "BADFREE ptr=%p hdr=%p sz=%lld hc=%p Fs=%p ra=%p (%s)\n",
              ptr, (void *)un, (long long)un->sz, (void *)un->hc,
              (void *)Fs, ret_addr, caller ? caller : "?");
#if defined(__aarch64__) || defined(__x86_64__)
      uint64_t *q = (uint64_t *)((uintptr_t)ptr & ~(uintptr_t)7);
      fprintf(stderr, "  *ptr=[%llx %llx %llx %llx]\n",
              (unsigned long long)q[0], (unsigned long long)q[1],
              (unsigned long long)q[2], (unsigned long long)q[3]);
      void **fp = (void **)__builtin_frame_address(0);
      for (int d = 0; d < 8 && fp && ((uintptr_t)fp & 7) == 0; d++) {
        void *pc = fp[1];
        void **next_fp = (void **)fp[0];
        if (!pc)
          break;
        char *fn = WhichFun((char *)pc);
        fprintf(stderr, "  frame[%d] pc=%p (%s)\n", d, pc, fn ? fn : "?");
        if (next_fp <= fp || (uintptr_t)next_fp - (uintptr_t)fp > 0x100000)
          break;
        fp = next_fp;
      }
#endif
    }
    throw(*(int64_t *)"BadFree");
  }
  cnt = un->sz;
  const int mt = __atomic_load_n(&aiwn_mem_multithreaded, __ATOMIC_ACQUIRE);
  /* Concurrent frees on different arenas share this heap-wide byte counter. */
  if (mt)
    __atomic_fetch_sub(&hc->used_u8s, cnt, __ATOMIC_RELAXED);
  else
    hc->used_u8s -= cnt;
  which_bucket = un->which_bucket;
#if AIWN_CAP_DUAL_CODE_MAP
  if (hc->is_code_heap) {
    // Translate back to rw before mutating CMemUnused metadata
    un = (CMemUnused *)MemGetWritePtr(un);
  }
#endif
  if (mt)
    mem_arena_lock(hc, which_bucket);
  if (__builtin_expect(bc_enable && !hc->is_code_heap, 0))
    bc_mark_freed(ptr, cnt - (int64_t)sizeof(CMemUnused));
  un->hc = NULL;
  mem_que_rem((CQue *)(void *)un);
  if (__builtin_expect(cnt > 0 && cnt <= MEM_HEAP_HASH_SIZE, 1)) {
    which_bucket2 = mem_size_class[(uint64_t)(cnt - 1) >> 6].bucket;
    CHeapCtrlArena *arena = &hc->arenas[which_bucket];
    un->next = arena->heap_hash[which_bucket2];
    arena->heap_hash[which_bucket2] = un;
  } else {
    // CMemUnused
    // CMemBlk
    // page start
    if (mt) {
      while (mem_lock_test_set(&hc->locked_flags, 1))
        PAUSE;
    }
    MemPagTaskFree((CMemBlk *)((char *)(un) - sizeof(CMemBlk)), hc);
    if (mt)
      mem_lock_clear(&hc->locked_flags, 1);
  }
  if (mt)
    mem_arena_unlock(hc, which_bucket);
  mem_set_wnp(oldwnp);
}

int64_t MSize(void *ptr) {
  CMemUnused *un = ptr;
  int64_t cnt;
  if (!ptr)
    return 0;
  int oldwnp = mem_set_wnp(0);
  un--;
  if (un->sz < 0) // Aligned chunks are negative and point to start
    un = (CMemUnused *)(un->sz + (char *)un);
  // Do not dereference un->hc: stock's MSize() only reads the size field, so a
  // non-heap pointer (e.g. &Function, whose "header" is just code bytes)
  // yields a garbage size instead of faulting.
  cnt = un->sz - sizeof(CMemUnused);
  mem_set_wnp(oldwnp);
  return cnt;
}

void *__AIWNIOS_CAlloc(int64_t cnt, void *t) {
  if (cnt <= 0)
    return NULL;
  void *ret = __AIWNIOS_MAlloc(cnt, t);
  if (!ret)
    return NULL;
  int oldwnp = mem_set_wnp(0);
#if AIWN_CAP_DUAL_CODE_MAP
  memset(MemGetWritePtr(ret), 0, (size_t)cnt);
#else
  memset(ret, 0, (size_t)cnt);
#endif
  mem_set_wnp(oldwnp);
  return ret;
}

CHeapCtrl *HeapCtrlInit(CHeapCtrl *ct, CTask *task, int64_t is_code_heap) {
  if (!ct)
    ct = calloc(sizeof(CHeapCtrl), 1);
  if (!task)
    task = Fs;
  ct->is_code_heap = is_code_heap;
  ct->hc_signature = 'H';
  ct->mem_task = task;
  QueInit(&ct->mem_blks);
  int64_t a, b;
  for (a = 0; a != 16; a++) {
    for (b = 0; b < 5; b++)
      ct->arenas[a].heap_hash[b] = (CMemUnused *)&new_nul;
    ct->arenas[a].malloc_free_lst = (CMemUnused *)&new_nul;
    QueInit((CQue *)&ct->arenas[a].used_next);
  }
#if AIWN_OS_OPENBSD
  ct->buddies = calloc(1, sizeof(CBuddyPair));
  ct->buddies->offset_r = (1ul << 31) / 2;
#endif
  return ct;
}

void (*aiwn_tier_release_heap_hook)(CHeapCtrl *ct) = NULL;

void HeapCtrlDel(CHeapCtrl *ct) {
  CMemBlk *next, *m;
  if (ct->is_code_heap) {
    void (*hook)(CHeapCtrl *) =
        __atomic_load_n(&aiwn_tier_release_heap_hook, __ATOMIC_ACQUIRE);
    if (hook)
      hook(ct);
  }
  int old = SetWriteNP(0);
  /* The caller must prevent new heap users before destruction. This
     acquire pairs with release of an already-held backing-list lock. */
  while (mem_lock_held(&ct->locked_flags, 1))
    PAUSE;
  for (m = (CMemBlk *)ct->mem_blks.next; &m->base != &ct->mem_blks; m = next) {
    next = (CMemBlk *)m->base.next;
#if !AIWN_ARCH_WASM
    if (bc_in_arena(m)) {
      /* Never munmap/VirtualFree individual blocks carved from bc_arena:
         on 16 KiB-page hosts (macOS Apple Silicon) rounding `b` up to the
         OS page size unmaps past the block right over bc_arena_bump, and
         keeping the pages mapped lets UAF checks inspect poisoned shadow. */
      bc_arena_free(m, ct);
      continue;
    }
#endif
#if AIWN_CAP_SLAB
    if (m->slab) {
      // Slab storage outlives individual heaps: recycle the chunk instead of
      // unmapping it so pointers handed to other heaps stay valid.
      QueRem(&m->base);
      slab_release(m);
      continue;
    }
#endif
#if AIWN_ARCH_AARCH64
    // aarch64 has no slab allocator, so a code-heap block must stay
    // mapped after the temporary compile heap is deleted: JIT code and its
    // import slots are still referenced by the HolyC hash table (see
    // SysSymImportsResolve).  Leaking the RWX page is the intended behaviour,
    // matching the x86 slab path above.
    if (ct->is_code_heap) {
      QueRem(&m->base);
      continue;
    }
#endif
#if (defined(_WIN32) || defined(WIN32))
    VirtualFree(m, 0, MEM_RELEASE);
#elif AIWN_OS_HAIKU
    static int64_t ps;
    int64_t b;
    if (!ps)
      ps = sysconf(_SC_PAGE_SIZE);
    b = (m->pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
    if (m->base2.next)
      QueRem(&m->base2);
    if (ct->is_code_heap)
      AiwnHaikuUnmapCodePair(m->rx ? m->rx : m, (size_t)b);
    else
      AiwnHaikuFreeArea(m, (size_t)b);
#elif AIWN_OS_OPENBSD || AIWN_OS_NETBSD
    static int64_t ps;
    int64_t b;
    if (!ps)
      ps = sysconf(_SC_PAGE_SIZE);
    b = (m->pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
    CMemBlk *rw = m->rw ? (CMemBlk *)m->rw : m;
    CMemBlk *rx = m->rx ? (CMemBlk *)m->rx : rw;
    if (rw->base2.next)
      QueRem(&rw->base2);
    if (ct->is_code_heap && rx) {
#  if AIWN_OS_OPENBSD
      OBSD_SexyDelShm(ct, rx);
#  else
      CMemPair mp;
      (void)RemoveMemPairByRX(rx, &mp);
#  endif
    }
    munmap(rw, b);
    if (rx && rx != rw)
      munmap(rx, b);
#elif !(defined(_WIN32) || defined(WIN32))
    static int64_t ps;
    int64_t b;
    if (!ps)
      ps = sysconf(_SC_PAGE_SIZE);
    b = (m->pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
    if (m->base2.next)
      QueRem(&m->base2);
    munmap(m, b);
#else
    free(m);
#endif
  }
#if AIWN_OS_OPENBSD
  if (ct->code_shm_fd)
    close(ct->code_shm_fd);
  OBSD_SexyBuddyDel0(ct->buddies);
#endif
  free(ct);
  SetWriteNP(old);
}

char *__AIWNIOS_StrDup(const char *str, void *t) {
  if (!str)
    return NULL;
  int64_t cnt = strlen(str);
  char *ret = A_MALLOC(cnt + 1, t);
  if (!ret)
    return NULL;
  memcpy(ret, str, cnt + 1);
  return ret;
}


// Returns good region if good, else NULL and after is set how many bytes OOB.
// Returns INVALID_PTR if bounds checking is disabled.
void *BoundsCheck(void *ptr, int64_t *after) {
  if (!bc_enable)
    return (void *)(uintptr_t)INVALID_PTR;
  if (after)
    *after = 0;
  if (!bc_in_arena(ptr))
    return ptr;
  uintptr_t off = (uintptr_t)ptr - aiwn_bc_base;
  uint8_t s = aiwn_bc_shadow[off >> 3];
  uint8_t lane = (uint8_t)(off & 7);
  if (s >= 1 && s <= 8 && lane < s)
    return (void *)((uintptr_t)ptr & ~7ull);
  /* Scan backwards at most 4 KiB to estimate OOB distance from nearest valid granule. */
  uintptr_t g = off >> 3;
  uintptr_t limit = g > 512 ? g - 512 : 0;
  while (g > limit) {
    g--;
    uint8_t prev = aiwn_bc_shadow[g];
    if (prev >= 1 && prev <= 8) {
      uintptr_t valid_end = (g << 3) + prev;
      if (after)
        *after = (int64_t)(off - valid_end);
      return NULL;
    }
  }
  return NULL;
}

int64_t WriteProtectMemCpy(char *dst, char *src, int64_t len) {
#if AIWN_OS_BSD_WX
  CMemPair mp;
  if (FindMemPairForPtrRX(dst, &mp)) {
    return (int64_t)memcpy(mp.rw + (dst - mp.rx), src, len);
  }
  return (int64_t)memcpy(dst, src, len);
#elif defined(__APPLE__)
  int old = SetWriteNP(0);
  int64_t r = (int64_t)memcpy(dst, src, len);
  SetWriteNP(old);
  return r;
#elif AIWN_OS_HAIKU
  int old = SetWriteNP(0);
  int64_t r = (int64_t)memcpy(AiwnHaikuGetWritePtr(dst), src, len);
  SetWriteNP(old);
  return r;
#else
  return (int64_t)memcpy(dst, src, len);
#endif
}

void *(MemGetWritePtr)(void *ptr) {
#if AIWN_OS_BSD_WX
  CMemPair mp;
  if (!FindMemPairForPtrRX(ptr, &mp))
    return ptr;
  size_t off = (char *)ptr - mp.rx;
  return mp.rw + off;
#elif AIWN_OS_HAIKU
  return AiwnHaikuGetWritePtr(ptr);
#endif
  return ptr;
}
void *(MemGetExecPtr)(void *ptr) {
#if AIWN_OS_BSD_WX
  CMemPair mp;
  if (!FindMemPairForPtrRW(ptr, &mp))
    return ptr;
  size_t off = (char *)ptr - mp.rw;
  return mp.rx + off;
#elif AIWN_OS_HAIKU
  return AiwnHaikuGetExecPtr(ptr);
#endif
  return ptr;
}
