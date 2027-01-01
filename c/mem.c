#include "aiwn_arch.h"
#include "aiwn_asm.h"
#include "aiwn_dsl.h"
#include "aiwn.h"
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

/* ---- 1. Platform headers & grouped OS/arch shims ------------------------ */
#if defined(_WIN64) || defined(_WIN32)
#  define AIWN_MEM_IS_WIN 1
#  ifndef _WIN32_WINNT
#    define _WIN32_WINNT 0x0602 /* [2] (GetProcessMitigationPolicy) */
#  endif
#  include <windows.h>
#  include <memoryapi.h>
#  include <processthreadsapi.h>
#  include <sysinfoapi.h>

static inline size_t mem_os_page_size(void) { return 4096u; }
static void *bc_os_reserve(size_t size, int is_arena) {
  (void)is_arena;
  return VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_NOACCESS);
}
static void bc_os_release(void *p, size_t size) {
  (void)size;
  if (p) VirtualFree(p, 0, MEM_RELEASE);
}
static int bc_os_commit(void *p, size_t stride, uint8_t *shadow,
                        uintptr_t s_start, size_t s_len) {
  P(!VirtualAlloc(p, stride, MEM_COMMIT, PAGE_READWRITE), 0);
  P(!VirtualAlloc(shadow + s_start, s_len, MEM_COMMIT, PAGE_READWRITE), 0);
  return 1;
}
#else
#  define AIWN_MEM_IS_WIN 0
#  include <fcntl.h>
#  include <sys/mman.h>
#  ifdef __linux__
#    include <sys/syscall.h>
#  endif
#  include <unistd.h>

static inline size_t mem_os_page_size(void) {
  static size_t ps;
  if (!ps) {
    long p = sysconf(_SC_PAGESIZE);
    ps = p > 0 ? (size_t)p : 4096u;
  }
  return ps;
}
static inline int64_t mem_rounded_bytes(int64_t pags) {
  int64_t ps = (int64_t)mem_os_page_size();
  return (pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
}
static void *bc_os_reserve(size_t size, int is_arena) {
  int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#  if defined(__OpenBSD__)
  if (is_arena) flags |= MAP_STACK;
#  elif defined(__s390x__) && defined(__linux__)
  if (is_arena && (size & (size - 1u)) == 0u) {
    /* Align the 1 GiB arena to 1 GiB so IBM Z Guarded Storage (GSC=30) can
     * cover all 64 x 16 MiB sections directly with a single GSD/GSSM pair. */
    void *raw = mmap(NULL, size * 2u, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (raw != MAP_FAILED) {
      uintptr_t a = ((uintptr_t)raw + size - 1u) & ~(uintptr_t)(size - 1u);
      size_t head = (size_t)(a - (uintptr_t)raw);
      size_t tail = size - head;
      if (head) munmap(raw, head);
      if (tail) munmap((void *)(a + size), tail);
      return (void *)a;
    }
  }
#  else
  (void)is_arena;
#  endif
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, flags, -1, 0);
  return p == MAP_FAILED ? NULL : p;
}
static void bc_os_release(void *p, size_t size) {
  if (p) munmap(p, size);
}
#  define bc_os_commit(p, stride, shadow, s_start, s_len) (1)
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
                              AIWN_ARCH_X86_64 ? __ATOMIC_SEQ_CST
                                               : __ATOMIC_ACQUIRE) & mask);
}
static inline void mem_lock_clear(int64_t *word, unsigned bit) {
  const MemLockUnit mask = (MemLockUnit)(UINT64_C(1) << bit);
  (void)__atomic_fetch_and((MemLockUnit *)word, (MemLockUnit)~mask,
                           AIWN_ARCH_X86_64 ? __ATOMIC_SEQ_CST
                                            : __ATOMIC_RELEASE);
}
static inline int mem_lock_held(int64_t *word, unsigned bit) {
  const MemLockUnit mask = (MemLockUnit)(UINT64_C(1) << bit);
  return !!(__atomic_load_n((MemLockUnit *)word, __ATOMIC_ACQUIRE) & mask);
}
#else
#  define mem_lock_test_set(word, bit) LBts((word), (bit))
#  define mem_lock_clear(word, bit)    LBtr((word), (bit))
/* Existing E2K, s390x and WASM LBt performs a sequentially consistent read. */
#  define mem_lock_held(word, bit)     LBt((word), (bit))
#endif

/* Grouped arch-specific hooks (one block per arch, no scattered #ifdefs). */
#if AIWN_ARCH_E2K
#  define MEM_CALLER_RA() Misc_Caller(0)
static inline int mem_e2k_pad_code_slot(CMemUnused **ret_p, CHeapCtrl *hc,
                                        CHeapCtrlArena *arena, int64_t cnt) {
  // E2K CODE_PLACEMENT applies even to the first bundle of a tiny FFI
  // thunk. Skip forbidden page offsets once, when carving a slot: a
  // free-list retry would just hand back the same unusable entry.
  if (hc->is_code_heap) {
    CMemUnused *ret = *ret_p;
    const int64_t pad = air_e2k_target_padding((uintptr_t)(ret + 1));
    if (pad) {
      const int64_t remaining = ret->sz - pad;
      P(remaining < cnt, 0);
      ret = (CMemUnused *)((char *)ret + pad);
      ret->sz = remaining;
      arena->malloc_free_lst = ret;
      *ret_p = ret;
    }
  }
  return 1;
}
#else
#  define MEM_CALLER_RA() __builtin_return_address(0)
#  define mem_e2k_pad_code_slot(ret_p, hc, arena, cnt) (1)
#endif

#if AIWN_ARCH_WASM
static inline void *mem_wasm_fix_heap_ptr(void *t) {
  /* wasm64: valid linear-memory addresses are far below 4 GiB in this port.
     A pointer with bit 32+ set is a stale build-process value; treat it like
     NULL (default heap) instead of dereferencing it. */
  if (t && ((uintptr_t)t >> 32)) {
    static int bad_heap_prints;
    if (bad_heap_prints++ < 8)
      fprintf(stderr, "AIWN bad heap ptr %p; using Fs->heap\n", t);
    return NULL;
  }
  return t;
}
static inline void mem_wasm_oom_log(const char *tag, int64_t orig, int64_t pags) {
  static int oom_prints;
  if (oom_prints++ < 8)
    fprintf(stderr, "AIWN %s req=%lld pags=%lld mempages=%zu\n", tag,
            (long long)orig, (long long)pags,
            (size_t)__builtin_wasm_memory_size(0));
}
/* Late-linked functions are table entries owned by the module registry, not
   linear-memory allocations.  Their MIR byte buffers are reclaimed by the
   next compile; freeing a table index as a heap pointer corrupts memory. */
#  define mem_is_wasm_code_ptr(ptr) AiwnWasmIsCodePtr((void *)(ptr))
#else
#  define mem_wasm_fix_heap_ptr(t)            (t)
#  define mem_wasm_oom_log(tag, orig, pags)   ((void)0)
#  define mem_is_wasm_code_ptr(ptr)           (0)
#endif

#if AIWN_OS_OPENBSD && !defined(__x86_64__)
/* XXX TODO arm64 OpenBSD optpassfinal */
#  define mem_code_heap_big_only(hc) ((hc)->is_code_heap != 0)
#else
#  define mem_code_heap_big_only(hc) (0)
#endif

#if AIWN_ARCH_AARCH64
/* aarch64 has no slab allocator, so a code-heap block must stay mapped after
 * the temporary compile heap is deleted: JIT code and its import slots stay
 * referenced by the HolyC hash table (see SysSymImportsResolve).  Leaking the
 * RWX page is the intended behaviour, matching the x86 slab path. */
#  define mem_keep_code_blk_on_del(hc) ((hc)->is_code_heap != 0)
#else
#  define mem_keep_code_blk_on_del(hc) (0)
#endif

#if AIWN_CAP_DUAL_CODE_MAP
#  define mem_blk_rw(blk) ((blk)->rw ? (CMemBlk *)(blk)->rw : (blk))
#else
#  define mem_blk_rw(blk) (blk)
#endif

/* Partition data slabs by NUMA node so worker threads on remote sockets
 * carve and recycle local-node pages without polluting Node 0 or contending
 * on one shared global slab lock. Code stays in a shared slab (bounded size,
 * shared read-only instruction fetch). */
#if AIWN_CAP_SLAB && defined(__linux__)
#  define AIWN_MAX_NUMA_NODES 16
#  if defined(__GLIBC__) && defined(__has_include)
#    if __has_include(<sys/rseq.h>)
#      include <sys/rseq.h>
#      define AIWN_MEM_HAVE_RSEQ 1
#    endif
#  endif
static _Thread_local int mem_numa_node = -1;
static _Thread_local uint32_t mem_numa_cpu = 0;

#  if defined(AIWN_MEM_HAVE_RSEQ)
static inline const char *mem_rseq_base(void) {
  if (__rseq_size < 32u) return NULL;
#    if defined(__x86_64__)
  char *tp;
  __asm__("movq %%fs:0, %0" : "=r"(tp));
#    elif defined(__e2k__)
  char *tp;
  __asm__("addd 0, %%g13, %0" : "=r"(tp));
#    else
  char *tp = (char *)__builtin_thread_pointer();
#    endif
  return tp + __rseq_offset;
}
#  endif

static inline int mem_current_numa_node(void) {
#  if defined(AIWN_MEM_HAVE_RSEQ)
  /* Zero-syscall live kernel rseq node_id (offset 24) & cpu_id (offset 4). */
  const char *rs = mem_rseq_base();
  if (LIKELY(rs != NULL)) {
    uint32_t rnode = 0, rcpu = 0;
    memcpy(&rcpu, rs + 4, sizeof rcpu);
    memcpy(&rnode, rs + 24, sizeof rnode);
    if ((int32_t)rcpu >= 0) {
      int node = (int)(rnode % AIWN_MAX_NUMA_NODES);
      mem_numa_cpu = rcpu;
      mem_numa_node = node;
      return node;
    }
  }
#  endif
  P(LIKELY(mem_numa_node >= 0), mem_numa_node);
  int node = 0;
  unsigned cpu = 0;
#  if AIWN_ARCH_E2K
  int e2k_node = AiwnE2kCurrentNumaNode();
  int e2k_core = AiwnE2kCurrentCore();
  if (e2k_node >= 0) {
    node = e2k_node;
    cpu = e2k_core >= 0 ? (unsigned)e2k_core : 0u;
  } else
#  endif
  {
#  ifdef SYS_getcpu
    unsigned g_node = 0;
    if (syscall(SYS_getcpu, &cpu, &g_node, NULL) == 0)
      node = (int)g_node;
#  endif
  }
  node = node < 0 ? 0 : (node >= AIWN_MAX_NUMA_NODES ? node % AIWN_MAX_NUMA_NODES : node);
  mem_numa_cpu = cpu;
  mem_numa_node = node;
  return node;
}

static inline void mem_os_bind_numa(void *p, int64_t want, int node) {
#  ifdef SYS_mbind
  /* Best-effort MPOL_PREFERRED (1) binding before any page is faulted so the
   * demand-paged anonymous slab backs onto the caller's NUMA node even under
   * shared arenas/containers where thread mempolicy might not yet be set. */
  if (node >= 0 && node < 64) {
    unsigned long mask = 1UL << (unsigned)node;
    (void)syscall(SYS_mbind, p, (unsigned long)want, 1, &mask,
                  (unsigned long)(node + 2), 0UL);
  }
#  else
  (void)p; (void)want; (void)node;
#  endif
}
#else
#  define AIWN_MAX_NUMA_NODES 1
#  define mem_current_numa_node() (0)
#  define mem_os_bind_numa(p, want, node) ((void)0)
#endif

static void mem_dump_frames(int skip_top) {
  extern char *WhichFun(char *fptr);
  (void)skip_top;
#if defined(__aarch64__) || defined(__x86_64__) || defined(_M_X64) ||          \
    defined(_M_ARM64) || defined(__riscv) || defined(__riscv__)
  void **fp = (void **)__builtin_frame_address(0);
#  if defined(__riscv) || defined(__riscv__)
  const int is_rv = 1;
#  else
  const int is_rv = 0;
#  endif
  for (int d = 0; d < 8 && fp && ((uintptr_t)fp & 7) == 0 &&
                  IsValidPtr((char *)(is_rv ? (fp - 2) : fp));
       d++) {
    void *pc = is_rv ? fp[-1] : fp[1];
    void **next_fp = (void **)(is_rv ? fp[-2] : fp[0]);
    if (!pc) break;
    char *fn = WhichFun((char *)pc);
    fprintf(stderr, "  frame[%d] pc=%p (%s)\n", d, pc, fn ? fn : "?");
    if (next_fp <= fp || (uintptr_t)next_fp - (uintptr_t)fp > 0x100000) break;
    fp = next_fp;
  }
#elif AIWN_ARCH_E2K || defined(__e2k__) || defined(__e2k)
  DO(8, {
    void *pc = Misc_Caller((int)i);
    if (!pc) break;
    char *fn = WhichFun((char *)pc);
    fprintf(stderr, "  #%d %p (%s)\n", (int)i, pc, fn ? fn : "?");
  });
#endif
}

/* ---- 2. Bounds checker state & shadow map ------------------------------- */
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

#define BC_ARENA_SIZE     (1ull << 30) /* 1 GiB relocatable data arena */
#define BC_SHADOW_SIZE    (BC_ARENA_SIZE >> 3) /* 128 MiB shadow map */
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
  return aiwn_bc_base != 0 && ((uintptr_t)ptr - aiwn_bc_base) < aiwn_bc_span;
}

static void bc_mark_alloc(void *ptr, int64_t orig, int64_t total_usable) {
  PV(!bc_in_arena(ptr));
  uintptr_t off = (uintptr_t)ptr - aiwn_bc_base;
  if (orig < 0) orig = 0;
  if (total_usable < orig) total_usable = orig;
  size_t full_granules = (size_t)(orig >> 3);
  size_t tail_bytes = (size_t)(orig & 7);
  size_t total_granules = (size_t)((total_usable + 7) >> 3);
  size_t s_off = off >> 3;
  if (s_off + total_granules > BC_SHADOW_SIZE)
    total_granules = BC_SHADOW_SIZE - s_off;
  full_granules = AIWN_MIN(full_granules, total_granules);
  if (full_granules)
    memset(aiwn_bc_shadow + s_off, 8, full_granules);
  size_t pos = full_granules;
  if (tail_bytes && pos < total_granules)
    aiwn_bc_shadow[s_off + pos++] = (uint8_t)tail_bytes;
  if (pos < total_granules)
    memset(aiwn_bc_shadow + s_off + pos, BC_POISON_REDZONE,
           total_granules - pos);
}

static void bc_mark_freed(void *ptr, int64_t total_usable) {
  PV(!bc_in_arena(ptr) || total_usable <= 0);
  uintptr_t off = (uintptr_t)ptr - aiwn_bc_base;
  size_t s_off = off >> 3;
  size_t granules = (size_t)((total_usable + 7) >> 3);
  if (s_off + granules > BC_SHADOW_SIZE)
    granules = BC_SHADOW_SIZE - s_off;
  memset(aiwn_bc_shadow + s_off, BC_POISON_FREED, granules);
}

#if defined(__s390x__) && defined(__linux__) && !AIWN_ARCH_WASM
#  include <asm/guarded_storage.h>
#  include <sys/syscall.h>
#  if defined(__NR_s390_guarded_storage)
#    define AIWN_S390X_GS 1
extern unsigned long getauxval(unsigned long);
static struct gs_cb aiwn_gs_cb __attribute__((aligned(32)));
static struct gs_epl aiwn_gs_epl __attribute__((aligned(64)));
static int aiwn_gs_active = 0;

_Static_assert(offsetof(struct gs_epl, gs_eia) == 16, "gs_epl.gs_eia offset");
_Static_assert(offsetof(struct gs_epl, gs_eir) == 32, "gs_epl.gs_eir offset");

/* Hardware Guarded-Storage Event Handler (gs_eha):
 * IBM Z enters gs_eha with ALL 16 GPRs untouched. Save r0..r14 onto a fresh
 * stack frame, report the exact guarded pointer (epl.gs_eir) via AiwnBoundsFail,
 * and if non-aborting advance past the 6-byte LGG (gs_eia + 6) into %r1
 * (LGG's scratch target register) before branching back. */
__attribute__((naked, noinline, used)) static void aiwn_gs_tramp(void) {
  __asm__ __volatile__(
      "aghi %%r15, -320\n\t"
      "stmg %%r0, %%r14, 160(%%r15)\n\t"
      "larl %%r1, aiwn_gs_epl\n\t"
      "lg   %%r2, 32(%%r1)\n\t"
      "lghi %%r3, 8\n\t"
      "brasl %%r14, AiwnBoundsFail\n\t"
      "larl %%r1, aiwn_gs_epl\n\t"
      "lg   %%r1, 16(%%r1)\n\t"
      "aghi %%r1, 6\n\t"
      "stg  %%r1, 288(%%r15)\n\t"
      "lmg  %%r2, %%r14, 176(%%r15)\n\t"
      "lg   %%r0, 160(%%r15)\n\t"
      "lg   %%r1, 288(%%r15)\n\t"
      "aghi %%r15, 320\n\t"
      "br   %%r1\n\t"
      : : : "memory");
}

static inline void aiwn_gs_load_cb(void) {
  __asm__ __volatile__(".insn rxy,0xe3000000004d,0,%0" : : "Q"(aiwn_gs_cb) : "memory");
}

static void aiwn_gs_init_main(uintptr_t base) {
  if (!(getauxval(16 /* AT_HWCAP */) & (1ul << 14))) return;
  if ((base & ((UINT64_C(1) << 30) - 1u)) != 0u) return;
  if (syscall(__NR_s390_guarded_storage, GS_ENABLE, NULL) != 0) return;
  memset(&aiwn_gs_cb, 0, sizeof aiwn_gs_cb);
  memset(&aiwn_gs_epl, 0, sizeof aiwn_gs_epl);
  aiwn_gs_epl.gs_eha = (uint64_t)(uintptr_t)&aiwn_gs_tramp;
  aiwn_gs_cb.gsd = (uint64_t)base | 30ULL; /* GSC=30 -> 1 GiB / 64 x 16 MiB */
  aiwn_gs_cb.gssm = ~UINT64_C(0);          /* guard all 64 sections initially */
  aiwn_gs_cb.gs_epl_a = (uint64_t)(uintptr_t)&aiwn_gs_epl;
  aiwn_gs_load_cb();
  (void)syscall(__NR_s390_guarded_storage, GS_SET_BC_CB, &aiwn_gs_cb);
  (void)syscall(__NR_s390_guarded_storage, GS_BROADCAST, NULL);
  aiwn_gs_active = 1;
}

static void aiwn_gs_unguard_range(uintptr_t base_off, size_t len) {
  if (!aiwn_gs_active || !len) return;
  unsigned s0 = (unsigned)(base_off >> 24);
  unsigned s1 = (unsigned)((base_off + len - 1u) >> 24);
  if (s1 > 63u) s1 = 63u;
  uint64_t clr = 0;
  for (unsigned s = s0; s <= s1; s++) clr |= UINT64_C(1) << (63u - s);
  uint64_t prev = __atomic_fetch_and(&aiwn_gs_cb.gssm, ~clr, __ATOMIC_ACQ_REL);
  if (prev & clr) {
    aiwn_gs_load_cb();
    (void)syscall(__NR_s390_guarded_storage, GS_SET_BC_CB, &aiwn_gs_cb);
    (void)syscall(__NR_s390_guarded_storage, GS_BROADCAST, NULL);
  }
}
#  endif
#endif

int AiwnGsEnabled(void) {
#if defined(AIWN_S390X_GS)
  return aiwn_gs_active;
#else
  return 0;
#endif
}

void AiwnGsInitThread(void) {
#if defined(AIWN_S390X_GS)
  if (!aiwn_gs_active) return;
  if (syscall(__NR_s390_guarded_storage, GS_ENABLE, NULL) == 0)
    aiwn_gs_load_cb();
#endif
}

void InitBoundsChecker(void) {
#if AIWN_ARCH_WASM
  fprintf(stderr, "AIWN: -a bounds checker is not supported on WebAssembly; ignoring.\n");
#else
  PV(bc_enable);
  const char *abort_env = getenv("AIWN_BC_ABORT");
  bc_abort_on_error = (abort_env && abort_env[0] != '\0' && abort_env[0] != '0');
  void *arena = bc_os_reserve(BC_ARENA_SIZE, 1);
  void *shadow = bc_os_reserve(BC_SHADOW_SIZE, 0);
  if (!arena || !shadow) {
    bc_os_release(arena, BC_ARENA_SIZE);
    bc_os_release(shadow, BC_SHADOW_SIZE);
    fprintf(stderr, "AIWN: InitBoundsChecker failed to reserve virtual arena\n");
    return;
  }
  aiwn_bc_base = (uintptr_t)arena;
  aiwn_bc_span = BC_ARENA_SIZE;
  aiwn_bc_shadow = (uint8_t *)shadow;
  bc_arena_bump = (char *)arena;
  bc_enable = 1;
#if defined(AIWN_S390X_GS)
  aiwn_gs_init_main(aiwn_bc_base);
#endif
#endif
}

#if !AIWN_ARCH_WASM
static CMemBlk *bc_arena_alloc(int64_t pags, CHeapCtrl *hc) {
  P(!bc_enable || hc->is_code_heap || !aiwn_bc_base, NULL);
  size_t bytes = (size_t)pags * MEM_PAG_SIZE;
  /* Round up to the OS page size (16 KiB on Apple Silicon, 4 KiB elsewhere). */
  size_t ps = AIWN_MAX(mem_os_page_size(), (size_t)4096u);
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
  P(!bc_os_commit(p, stride, aiwn_bc_shadow,
                  ((uintptr_t)p - aiwn_bc_base) >> 3, stride >> 3),
    NULL);
#  if defined(AIWN_S390X_GS)
  aiwn_gs_unguard_range((uintptr_t)p - aiwn_bc_base, stride);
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
  PV(!bc_in_arena(ptr));
  if (width <= 0) width = 1;
  /* Slow-path exact byte verification: handles valid unaligned accesses that
     straddle two adjacent valid 8-byte granules without false positives. */
  uintptr_t base_off = (uintptr_t)ptr - aiwn_bc_base;
  int bad = 0;
  uint8_t bad_shadow = 0;
  int64_t bad_byte = 0;
  DO(width, {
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
  });
  PV(!bad);
  int64_t count = __atomic_add_fetch(&bc_error_count, 1, __ATOMIC_RELAXED);
  if (count <= 64) {
    extern char *WhichFun(char *fptr);
    const char *kind =
        (bad_shadow == BC_POISON_FREED) ? "heap-use-after-free" : "heap-buffer-overflow";
    void *ra = MEM_CALLER_RA();
    char *caller = WhichFun((char *)ra);
    fprintf(stderr,
            "AIWN BOUNDS: %s at %p (width=%lld, bad_off=+%lld, shadow=0x%02x) in %s (%p)\n",
            kind, ptr, (long long)width, (long long)bad_byte, (unsigned)bad_shadow,
            caller ? caller : "?", ra);
    mem_dump_frames(0);
  }
  if (bc_abort_on_error) abort();
}

/* ---- 3. Platform memory backends & unified OS block/slab shims ---------- */
#if AIWN_ARCH_WASM
#  include "platform/mem_unix.inc"
#else
#  if AIWN_MEM_IS_WIN
#    include "platform/mem_win32.inc"
#    define AIWN_MEM_WIN32 1
int SetWriteNP(int st) { return st; }
#  elif AIWN_OS_HAIKU
#    include "platform/mem_unix.inc"
#  else
#    if AIWN_ARCH_E2K
static int slab_contains(const void *p);
#    endif
#    include "platform/mem_unix.inc"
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

/* Grouped per-OS backing allocator primitives: keeps slab_reserve(),
 * MemPagTaskAlloc(), MemPagTaskFree(), and HeapCtrlDel() straight-line. */
#  if AIWN_MEM_IS_WIN
#    define mem_os_init()      win_mem_init()
#    define mem_os_skip_slab() (win_skip_slab != 0)
static void mem_os_free_blk(CHeapCtrl *hc, CMemBlk *m, int remove_base2) {
  (void)hc; (void)remove_base2;
  VirtualFree(m, 0, MEM_RELEASE);
}
static void *mem_os_alloc_slab_region(int is_code, int64_t want, void **out_rx) {
  // NewVirtualChunk(low32, exec) mirrors the Linux MAP_32BIT|PROT_EXEC code
  // slab: RWX below 2GiB for rel32 code, plain RW anywhere for data.
  // win_mem_init() (called by MemPagTaskAlloc) already disabled ACG.
  *out_rx = NULL;
  return NewVirtualChunk((uint64_t)want, is_code, is_code);
}
static void mem_os_free_slab_region(int is_code, void *p, void *rx, int64_t want) {
  (void)is_code; (void)rx; (void)want;
  VirtualFree(p, 0, MEM_RELEASE);
}
static CMemBlk *mem_os_alloc_legacy_blk(int64_t pags, CHeapCtrl *hc) {
  int64_t b = (pags * MEM_PAG_SIZE) / win_ag * win_ag;
  if ((pags * MEM_PAG_SIZE) % win_ag) b += win_ag;
  CMemBlk *ret = NewVirtualChunk(b, hc->is_code_heap, hc->is_code_heap);
  P(!ret, NULL);
  QueIns(&ret->base, hc->mem_blks.last);
  ret->pags = pags;
  hc->alloced_u8s += pags * MEM_PAG_SIZE;
  return ret;
}
#  else
#    define mem_os_init()      ((void)0)
#    define mem_os_skip_slab() (0)
static void mem_os_free_blk(CHeapCtrl *hc, CMemBlk *m, int remove_base2) {
  int64_t b = mem_rounded_bytes(m->pags);
#    if AIWN_OS_OPENBSD || AIWN_OS_NETBSD
  CMemBlk *rw = m->rw ? (CMemBlk *)m->rw : m;
  CMemBlk *rx = m->rx ? (CMemBlk *)m->rx : rw;
  if (remove_base2 && rw->base2.next) QueRem(&rw->base2);
  if (hc->is_code_heap && rx) {
#      if AIWN_OS_OPENBSD
    OBSD_SexyDelShm(hc, rx);
#      else
    CMemPair mp;
    PV(!RemoveMemPairByRX(rx, &mp));
#      endif
  }
  munmap(rw, b);
  if (rx && rx != rw) munmap(rx, b);
#    elif AIWN_OS_HAIKU
  if (remove_base2 && m->base2.next) QueRem(&m->base2);
  if (hc->is_code_heap)
    AiwnHaikuUnmapCodePair(m->rx ? m->rx : m, (size_t)b);
  else
    AiwnHaikuFreeArea(m, (size_t)b);
#    else
  (void)hc;
  if (remove_base2 && m->base2.next) QueRem(&m->base2);
  munmap(m, b);
#    endif
}
#    if AIWN_CAP_SLAB
static void *mem_os_alloc_slab_region(int is_code, int64_t want, void **out_rx) {
  *out_rx = NULL;
#      if AIWN_OS_BSD_WX
  if (is_code) {
    void *rw = NULL, *rx = AiwnBsdMapCodeSlab((size_t)want, &rw);
    P(!rx || !rw, NULL);
    *out_rx = rx;
    return rw;
  }
  int dflags = MAP_PRIVATE | MAP_ANONYMOUS;
#        if AIWN_OS_OPENBSD
  dflags |= MAP_STACK;
  while (LBts(&obsd_shm_lock, 0)) PAUSE;
#        endif
  void *p = mmap(NULL, (size_t)want, PROT_READ | PROT_WRITE, dflags, -1, 0);
#        if AIWN_OS_OPENBSD
  LBtr(&obsd_shm_lock, 0);
#        endif
  P(p == MAP_FAILED, NULL);
  *out_rx = p;
  return p;
#      elif AIWN_OS_HAIKU
  if (is_code) {
    void *rw = NULL, *rx = AiwnHaikuMapCodePair((size_t)want, &rw);
    P(!rx || !rw, NULL);
    *out_rx = rx;
    return rw;
  }
  void *p = AiwnHaikuAllocDataArea((size_t)want);
  P(!p, NULL);
  *out_rx = p;
  return p;
#      else
  int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#        if AIWN_ARCH_X86_64
  if (is_code) flags |= MAP_32BIT;
#        endif
  void *p = mmap(NULL, (size_t)want,
                 PROT_READ | PROT_WRITE | (is_code ? PROT_EXEC : 0), flags, -1, 0);
  return p == MAP_FAILED ? NULL : p;
#      endif
}
static void mem_os_free_slab_region(int is_code, void *p, void *rx, int64_t want) {
#      if AIWN_CAP_DUAL_CODE_MAP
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
  (void)is_code; (void)rx;
  munmap(p, (size_t)want);
#      endif
}
#    endif /* AIWN_CAP_SLAB */
#    if !AIWN_OS_BSD_WX
static CMemBlk *mem_os_alloc_legacy_blk(int64_t pags, CHeapCtrl *hc) {
  int64_t b = mem_rounded_bytes(pags);
#      if AIWN_OS_HAIKU
  void *haiku_rw = NULL, *haiku_rx = NULL;
  CMemBlk *ret = NULL;
  if (hc->is_code_heap) {
    haiku_rx = AiwnHaikuMapCodePair((size_t)b, &haiku_rw);
    P(!haiku_rx, NULL);
    ret = (CMemBlk *)haiku_rw;
  } else {
    ret = (CMemBlk *)AiwnHaikuAllocDataArea((size_t)b);
    P(!ret, NULL);
    haiku_rx = haiku_rw = ret;
  }
  ret->rx = haiku_rx;
  ret->rw = haiku_rw;
#      else
  void *at = NULL;
  int prot = PROT_READ | PROT_WRITE | (hc->is_code_heap ? PROT_EXEC : 0);
  int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#        if defined(__APPLE__)
  if (hc->is_code_heap) flags |= MAP_JIT;
#        elif defined(__x86_64__) && defined(MAP_32BIT)
  if (hc->is_code_heap) flags |= MAP_32BIT;
#        elif defined(__riscv__) || defined(__riscv)
  if (hc->is_code_heap) at = GetAvailRegion32(b);
#        endif
  // anonymous mmap is already zero-filled lazily by the kernel;
  // calloc(b,1) forced the pages to be touched up front.  Free() uses
  // munmap for this path on every non-Apple POSIX target.
  CMemBlk *ret = mmap(at, b, prot, flags, -1, 0);
#        if defined(__x86_64__)
  if (ret == MAP_FAILED && (flags & MAP_32BIT))
    ret = mmap(GetAvailRegion32(b), b, prot, flags, -1, 0);
  // Just give it a 64bit address and hope for the best
  // same lazy-zero mmap fallback for the 32-bit-address retry.
  if (ret == MAP_FAILED && (flags & MAP_32BIT))
    ret = mmap(NULL, b, prot, flags & ~MAP_32BIT, -1, 0);
#        endif
  P(ret == MAP_FAILED, NULL);
#      endif
  QueIns(&ret->base, hc->mem_blks.last);
  ret->pags = pags;
  hc->alloced_u8s += pags * MEM_PAG_SIZE;
  return ret;
}
#    endif /* !AIWN_OS_BSD_WX */
#  endif /* !AIWN_MEM_IS_WIN */

static void MemPagTaskFree(CMemBlk *blk, CHeapCtrl *hc) {
  if (bc_in_arena(blk)) {
    bc_arena_free(blk, hc);
    return;
  }
  blk = mem_blk_rw(blk);
  QueRem(&blk->base);
  hc->alloced_u8s -= blk->pags * MEM_PAG_SIZE;
#  if AIWN_CAP_SLAB
  if (blk->slab) {
    slab_release(blk);
    return;
  }
#  endif
  PV(mem_keep_code_blk_on_del(hc));
  mem_os_free_blk(hc, blk, 0);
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

static CSlab *slab_code, *slab_data_node[AIWN_MAX_NUMA_NODES];
static int64_t slab_init_lock;

/* ---- Linux rseq_cs lock-free per-CPU slab freelist cache ----
 * Small data slab blocks (orders 0..3: 512B..4KiB) bounce through a per-CPU
 * singly-linked cache using kernel-assisted restartable sequences (rseq_cs):
 * ZERO spinlocks, ZERO atomic RMWs, ONE plain store to commit pop or push.
 * Cached blocks carry pags = -(100 + depth) <= -101 so slab_release() buddy
 * coalescing (which checks buddy->pags == -(k+1) in [-20..-1]) never touches
 * them, and depth stays strictly bounded to <= 16 blocks per (CPU, order). */
#    if defined(__linux__) && defined(__GLIBC__) && !AIWN_ARCH_WASM &&         \
        (defined(__x86_64__) || defined(__s390x__) || defined(__aarch64__)) && \
        __has_include(<sys/rseq.h>)
#      include <sys/rseq.h>
#      define AIWN_MEM_RSEQ_SLAB 1
#      define AIWN_RSEQ_SLAB_MAX_CPUS 256u
#      define AIWN_RSEQ_SLAB_ORDERS   4
#      define AIWN_RSEQ_SLAB_CAP      16
_Static_assert(offsetof(CMemBlk, base) == 0, "rseq slab assumes base.next at off 0");
_Static_assert(offsetof(struct rseq, cpu_id) == 4, "rseq cpu_id ABI offset");
_Static_assert(offsetof(struct rseq, rseq_cs) == 8, "rseq rseq_cs ABI offset");
#      if defined(__aarch64__)
_Static_assert((uint32_t)RSEQ_SIG == 0xd428bc00u, "AArch64 RSEQ_SIG");
#      else
_Static_assert((uint32_t)RSEQ_SIG == 0x53053053u, "x64/s390x RSEQ_SIG");
#      endif

#      if defined(__s390x__)
/* IBM Z cache line is 256 bytes (Primer v5 p. 68/70): eliminate false sharing. */
typedef struct __attribute__((aligned(256))) {
  CMemBlk *head[AIWN_RSEQ_SLAB_ORDERS];
} RseqSlabCpu;
/* IBM PoP Appendix A-50 Free-Pool Manipulation (LUNLK/FUNLK via CDSG 0xEB..3E):
 * 16-byte ABA-safe lock-free fallback when rseq is unavailable. */
typedef struct __attribute__((aligned(16))) {
  CMemBlk *head;
  uint64_t aba;
} S390xCdsgHead;
static S390xCdsgHead s390x_cdsg_pool[AIWN_RSEQ_SLAB_ORDERS] __attribute__((aligned(256)));
static inline CMemBlk *aiwn_s390x_cdsg_pop(int k, int64_t pags) {
  S390xCdsgHead *pool = &s390x_cdsg_pool[k];
  for (int tries = 0; tries < 8; tries++) {
    uint64_t old_h = (uint64_t)(uintptr_t)__atomic_load_n(&pool->head, __ATOMIC_ACQUIRE);
    uint64_t old_a = __atomic_load_n(&pool->aba, __ATOMIC_RELAXED);
    if (!old_h) return NULL;
    CMemBlk *b = (CMemBlk *)(uintptr_t)old_h;
    uint64_t new_h = (uint64_t)(uintptr_t)b->base.next;
    uint64_t new_a = old_a + 1u;
    register uint64_t r2 __asm__("r2") = old_h;
    register uint64_t r3 __asm__("r3") = old_a;
    register uint64_t r4 __asm__("r4") = new_h;
    register uint64_t r5 __asm__("r5") = new_a;
    int cc;
    __asm__ __volatile__("cdsg %%r2, %%r4, %[p]\n\tipm %[cc]\n\tsrl %[cc], 28"
        : "+d"(r2), "+d"(r3), [cc] "=d"(cc), [p] "+Q"(*pool)
        : "d"(r4), "d"(r5) : "cc", "memory");
    if (cc == 0) { b->pags = pags; b->order = k; return b; }
  }
  return NULL;
}
static inline int aiwn_s390x_cdsg_push(CMemBlk *blk, int k) {
  S390xCdsgHead *pool = &s390x_cdsg_pool[k];
  for (int tries = 0; tries < 8; tries++) {
    uint64_t old_h = (uint64_t)(uintptr_t)__atomic_load_n(&pool->head, __ATOMIC_ACQUIRE);
    uint64_t old_a = __atomic_load_n(&pool->aba, __ATOMIC_RELAXED);
    CMemBlk *cur = (CMemBlk *)(uintptr_t)old_h;
    int64_t depth = cur ? -(cur->pags + 100) : 0;
    if (depth >= AIWN_RSEQ_SLAB_CAP) return 0;
    blk->pags = -(100 + depth + 1);
    blk->order = k;
    blk->base.next = (CQue *)cur;
    uint64_t new_h = (uint64_t)(uintptr_t)blk;
    uint64_t new_a = old_a + 1u;
    register uint64_t r2 __asm__("r2") = old_h;
    register uint64_t r3 __asm__("r3") = old_a;
    register uint64_t r4 __asm__("r4") = new_h;
    register uint64_t r5 __asm__("r5") = new_a;
    int cc;
    __asm__ __volatile__("cdsg %%r2, %%r4, %[p]\n\tipm %[cc]\n\tsrl %[cc], 28"
        : "+d"(r2), "+d"(r3), [cc] "=d"(cc), [p] "+Q"(*pool)
        : "d"(r4), "d"(r5) : "cc", "memory");
    if (cc == 0) return 1;
  }
  return 0;
}
#      else
typedef struct __attribute__((aligned(64))) {
  CMemBlk *head[AIWN_RSEQ_SLAB_ORDERS];
} RseqSlabCpu;
#      endif
static RseqSlabCpu rseq_slab_cpus[AIWN_RSEQ_SLAB_MAX_CPUS];

static inline CMemBlk *aiwn_rseq_slab_pop_once(CMemBlk **slot, struct rseq *rs,
                                               uint32_t cpu) {
  CMemBlk *head;
  uint64_t tmp;
#      if defined(__x86_64__)
  __asm__ __volatile__(
      ".pushsection __rseq_cs, \"aw\"\n\t"
      ".balign 32\n\t"
      "1:\n\t"
      ".long 0, 0\n\t"
      ".quad 2f, 3f - 2f, 4f\n\t"
      ".popsection\n\t"
      "leaq 1b(%%rip), %[tmp]\n\t"
      "movq %[tmp], 8(%[rs])\n\t"
      "2:\n\t"
      "cmpl %[cpu], 4(%[rs])\n\t"
      "jne 4f\n\t"
      "movq (%[slot]), %[head]\n\t"
      "testq %[head], %[head]\n\t"
      "jz 3f\n\t"
      "movq (%[head]), %[tmp]\n\t"
      "movq %[tmp], (%[slot])\n\t"
      "3:\n\t"
      ".pushsection .text.rseq_abort, \"ax\"\n\t"
      ".balign 4\n\t"
      ".long 0x53053053\n\t"
      "4:\n\t"
      "movq $-1, %[head]\n\t"
      "jmp 3b\n\t"
      ".popsection\n\t"
      : [head] "=&r"(head), [tmp] "=&r"(tmp)
      : [slot] "r"(slot), [rs] "r"(rs), [cpu] "r"(cpu)
      : "memory", "cc");
#      elif defined(__s390x__)
  __asm__ __volatile__(
      ".pushsection __rseq_cs, \"aw\"\n\t"
      ".balign 32\n\t"
      "1:\n\t"
      ".long 0, 0\n\t"
      ".quad 2f, 3f - 2f, 4f\n\t"
      ".popsection\n\t"
      "larl %[tmp], 1b\n\t"
      "stg %[tmp], 8(%[rs])\n\t"
      "2:\n\t"
      "cl %[cpu], 4(%[rs])\n\t"
      "jne 4f\n\t"
      "lg %[head], 0(%[slot])\n\t"
      "ltgr %[head], %[head]\n\t"
      "jz 3f\n\t"
      "lg %[tmp], 0(%[head])\n\t"
      "stg %[tmp], 0(%[slot])\n\t"
      "3:\n\t"
      ".pushsection .text.rseq_abort, \"ax\"\n\t"
      ".balign 4\n\t"
      ".long 0x53053053\n\t"
      "4:\n\t"
      "lghi %[head], -1\n\t"
      "jg 3b\n\t"
      ".popsection\n\t"
      : [head] "=&a"(head), [tmp] "=&d"(tmp)
      : [slot] "a"(slot), [rs] "a"(rs), [cpu] "d"(cpu)
      : "memory", "cc");
#      elif defined(__aarch64__)
  __asm__ __volatile__(
      ".pushsection __rseq_cs, \"aw\"\n\t"
      ".balign 32\n\t"
      "1:\n\t"
      ".long 0, 0\n\t"
      ".quad 2f, 3f - 2f, 4f\n\t"
      ".popsection\n\t"
      "adrp %[tmp], 1b\n\t"
      "add %[tmp], %[tmp], :lo12:1b\n\t"
      "str %[tmp], [%[rs], #8]\n\t"
      "2:\n\t"
      "ldr %w[tmp], [%[rs], #4]\n\t"
      "cmp %w[tmp], %w[cpu]\n\t"
      "b.eq 5f\n\t"
      "b 4f\n\t"
      "5:\n\t"
      "ldr %[head], [%[slot]]\n\t"
      "cbz %[head], 3f\n\t"
      "ldr %[tmp], [%[head]]\n\t"
      "str %[tmp], [%[slot]]\n\t"
      "3:\n\t"
      ".pushsection .text.rseq_abort, \"ax\"\n\t"
      ".balign 4\n\t"
      ".long 0xd428bc00\n\t"
      "4:\n\t"
      "mov %[head], #-1\n\t"
      "b 3b\n\t"
      ".popsection\n\t"
      : [head] "=&r"(head), [tmp] "=&r"(tmp)
      : [slot] "r"(slot), [rs] "r"(rs), [cpu] "r"(cpu)
      : "memory", "cc");
#      endif
  return head;
}

static inline int aiwn_rseq_slab_push_once(CMemBlk **slot, CMemBlk *blk,
                                           struct rseq *rs, uint32_t cpu) {
  int ok;
  uint64_t tmp;
#      if defined(__x86_64__)
  __asm__ __volatile__(
      ".pushsection __rseq_cs, \"aw\"\n\t"
      ".balign 32\n\t"
      "1:\n\t"
      ".long 0, 0\n\t"
      ".quad 2f, 3f - 2f, 4f\n\t"
      ".popsection\n\t"
      "leaq 1b(%%rip), %[tmp]\n\t"
      "movq %[tmp], 8(%[rs])\n\t"
      "2:\n\t"
      "cmpl %[cpu], 4(%[rs])\n\t"
      "jne 4f\n\t"
      "movl $1, %[ok]\n\t"
      "movq (%[slot]), %[tmp]\n\t"
      "movq %[tmp], (%[blk])\n\t"
      "movq %[blk], (%[slot])\n\t"
      "3:\n\t"
      ".pushsection .text.rseq_abort, \"ax\"\n\t"
      ".balign 4\n\t"
      ".long 0x53053053\n\t"
      "4:\n\t"
      "xorl %[ok], %[ok]\n\t"
      "jmp 3b\n\t"
      ".popsection\n\t"
      : [ok] "=&r"(ok), [tmp] "=&r"(tmp)
      : [slot] "r"(slot), [blk] "r"(blk), [rs] "r"(rs), [cpu] "r"(cpu)
      : "memory", "cc");
#      elif defined(__s390x__)
  __asm__ __volatile__(
      ".pushsection __rseq_cs, \"aw\"\n\t"
      ".balign 32\n\t"
      "1:\n\t"
      ".long 0, 0\n\t"
      ".quad 2f, 3f - 2f, 4f\n\t"
      ".popsection\n\t"
      "larl %[tmp], 1b\n\t"
      "stg %[tmp], 8(%[rs])\n\t"
      "2:\n\t"
      "cl %[cpu], 4(%[rs])\n\t"
      "jne 4f\n\t"
      "lhi %[ok], 1\n\t"
      "lg %[tmp], 0(%[slot])\n\t"
      "stg %[tmp], 0(%[blk])\n\t"
      "stg %[blk], 0(%[slot])\n\t"
      "3:\n\t"
      ".pushsection .text.rseq_abort, \"ax\"\n\t"
      ".balign 4\n\t"
      ".long 0x53053053\n\t"
      "4:\n\t"
      "lhi %[ok], 0\n\t"
      "jg 3b\n\t"
      ".popsection\n\t"
      : [ok] "=&d"(ok), [tmp] "=&d"(tmp)
      : [slot] "a"(slot), [blk] "a"(blk), [rs] "a"(rs), [cpu] "d"(cpu)
      : "memory", "cc");
#      elif defined(__aarch64__)
  __asm__ __volatile__(
      ".pushsection __rseq_cs, \"aw\"\n\t"
      ".balign 32\n\t"
      "1:\n\t"
      ".long 0, 0\n\t"
      ".quad 2f, 3f - 2f, 4f\n\t"
      ".popsection\n\t"
      "adrp %[tmp], 1b\n\t"
      "add %[tmp], %[tmp], :lo12:1b\n\t"
      "str %[tmp], [%[rs], #8]\n\t"
      "2:\n\t"
      "ldr %w[tmp], [%[rs], #4]\n\t"
      "cmp %w[tmp], %w[cpu]\n\t"
      "b.eq 5f\n\t"
      "b 4f\n\t"
      "5:\n\t"
      "mov %w[ok], #1\n\t"
      "ldr %[tmp], [%[slot]]\n\t"
      "str %[tmp], [%[blk]]\n\t"
      "str %[blk], [%[slot]]\n\t"
      "3:\n\t"
      ".pushsection .text.rseq_abort, \"ax\"\n\t"
      ".balign 4\n\t"
      ".long 0xd428bc00\n\t"
      "4:\n\t"
      "mov %w[ok], #0\n\t"
      "b 3b\n\t"
      ".popsection\n\t"
      : [ok] "=&r"(ok), [tmp] "=&r"(tmp)
      : [slot] "r"(slot), [blk] "r"(blk), [rs] "r"(rs), [cpu] "r"(cpu)
      : "memory", "cc");
#      endif
  return ok;
}

static inline CMemBlk *aiwn_rseq_slab_pop(int k, int64_t pags) {
  struct rseq *rs = (struct rseq *)(uintptr_t)mem_rseq_base();
#      if defined(__s390x__)
  if (!rs) return aiwn_s390x_cdsg_pop(k, pags);
#      else
  if (!rs) return NULL;
#      endif
  for (int tries = 0; tries < 4; tries++) {
    int32_t cid = (int32_t)__atomic_load_n(&rs->cpu_id, __ATOMIC_RELAXED);
    if (cid < 0 || (uint32_t)cid >= AIWN_RSEQ_SLAB_MAX_CPUS) return NULL;
    CMemBlk *b = aiwn_rseq_slab_pop_once(&rseq_slab_cpus[cid].head[k], rs,
                                         (uint32_t)cid);
    if (b == (CMemBlk *)(intptr_t)-1) continue;
    if (b) {
      b->pags = pags;
      b->order = k;
    }
    return b;
  }
  return NULL;
}

static inline int aiwn_rseq_slab_push(CMemBlk *blk, int k) {
  struct rseq *rs = (struct rseq *)(uintptr_t)mem_rseq_base();
#      if defined(__s390x__)
  if (!rs) return aiwn_s390x_cdsg_push(blk, k);
#      else
  if (!rs) return 0;
#      endif
  for (int tries = 0; tries < 4; tries++) {
    int32_t cid = (int32_t)__atomic_load_n(&rs->cpu_id, __ATOMIC_RELAXED);
    if (cid < 0 || (uint32_t)cid >= AIWN_RSEQ_SLAB_MAX_CPUS) return 0;
    CMemBlk **slot = &rseq_slab_cpus[cid].head[k];
    CMemBlk *cur = __atomic_load_n(slot, __ATOMIC_RELAXED);
    int64_t depth = cur ? -(cur->pags + 100) : 0;
    if (depth >= AIWN_RSEQ_SLAB_CAP) return 0;
    blk->pags = -(100 + depth + 1);
    blk->order = k;
    if (aiwn_rseq_slab_push_once(slot, blk, rs, (uint32_t)cid)) return 1;
  }
  return 0;
}
#    endif /* AIWN_MEM_RSEQ_SLAB */

#    if AIWN_ARCH_E2K
// Slabs are never unmapped. A published address range proves only that
// the page is mapped (as msync would), not that an allocation is live.
static int slab_contains(const void *p) {
  uintptr_t a = (uintptr_t)p;
  LIST_WALK(CSlab, s, __atomic_load_n(&slab_code, __ATOMIC_ACQUIRE),
            P(a >= (uintptr_t)s->base && a < (uintptr_t)s->end, 1));
  DO(AIWN_MAX_NUMA_NODES,
     LIST_WALK(CSlab, s, __atomic_load_n(&slab_data_node[i], __ATOMIC_ACQUIRE),
               P(a >= (uintptr_t)s->base && a < (uintptr_t)s->end, 1)));
  return 0;
}
#    endif

static CSlab *slab_reserve(int is_code, int node) {
#    if AIWN_CAP_DUAL_CODE_MAP
  /* Keep W^X backing regions compact so OpenBSD shm/low-2G and Haiku
   * area limits comfortably fit HCRT2 + JIT in 1-2 slabs (bisecting down to
   * 1 MiB code / 4 MiB data). */
  int64_t want = is_code ? (8ll << 20) : (32ll << 20);
  const int max_tries = 4;
#    else
  int64_t want = is_code ? (128ll << 20) : (512ll << 20);
  const int max_tries = 6;
#    endif
  void *p = NULL, *rx = NULL;
  for (int i = 0; i < max_tries; i++, want >>= 1) {
    p = mem_os_alloc_slab_region(is_code, want, &rx);
    if (p) break;
  }
  P(!p, NULL);
  if (!is_code) mem_os_bind_numa(p, want, node);
  CSlab *s = calloc(1, sizeof(CSlab));
  if (!s) {
    mem_os_free_slab_region(is_code, p, rx, want);
    return NULL;
  }
  s->base = s->bump = (char *)p;
  s->end = (char *)p + want;
#    if AIWN_CAP_DUAL_CODE_MAP
  s->rx_base = (char *)rx;
#    endif
  s->is_code = is_code;
  DO(20, QueInit(&s->free[i]));
  while (mem_lock_test_set(&slab_init_lock, 0)) PAUSE;
  CSlab **head = is_code ? &slab_code : &slab_data_node[node];
  s->next = __atomic_load_n(head, __ATOMIC_RELAXED);
  __atomic_store_n(head, s, __ATOMIC_RELEASE);
  mem_lock_clear(&slab_init_lock, 0);
  return s;
}

static CMemBlk *slab_carve(int is_code, int64_t pags, CSlab **out_s) {
  P(mem_os_skip_slab(), NULL);
  int k = 0;
  int64_t v = 1;
  while (v < pags) {
    v <<= 1;
    P(++k >= 20, NULL); // Larger than any slab: use the legacy path.
  }
  // The bounds checker demands that every allocation live below 2GiB, but
  // the data slab is a full 64-bit mapping.  Let legacy handle that mode.
  P(bc_enable && !is_code, NULL);
#    ifdef AIWN_MEM_RSEQ_SLAB
  if (!is_code && k < AIWN_RSEQ_SLAB_ORDERS) {
    CMemBlk *fast = aiwn_rseq_slab_pop(k, pags);
    if (fast) {
      *out_s = (CSlab *)fast->slab;
      return fast;
    }
  }
#    endif

  int node = is_code ? 0 : mem_current_numa_node();
  CMemBlk *r = NULL;
  for (int attempt = 0; attempt < 2 && !r; attempt++) {
    CSlab **head = is_code ? &slab_code : &slab_data_node[node];
    CSlab *first = __atomic_load_n(head, __ATOMIC_ACQUIRE);
    if (!first) first = slab_reserve(is_code, node);
    for (CSlab *s = first; s && !r; s = s->next) {
      while (mem_lock_test_set(&s->lock, 0)) PAUSE;
      // Recycle the smallest free chunk that can hold this order, splitting
      // it down and parking the upper halves on the smaller free lists.
      for (int m = k; m < 20 && !r; m++) {
        if (s->free[m].next == &s->free[m]) continue;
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
  if (r) *out_s = r->slab;
  return r;
}

static void slab_release(CMemBlk *blk) {
  CSlab *s = (CSlab *)blk->slab;
  int64_t k = blk->order, off = (char *)blk - s->base;
  PV(k < 0 || k >= 20);
#    ifdef AIWN_MEM_RSEQ_SLAB
  if (!s->is_code && k < AIWN_RSEQ_SLAB_ORDERS &&
      aiwn_rseq_slab_push(blk, (int)k))
    return;
#    endif
  while (mem_lock_test_set(&s->lock, 0)) PAUSE;
  int64_t bumped = s->bump - s->base;
  /* Never merge past the top order (19): a merged order-20 run has no free
   * list, and the old code removed the buddy before noticing, then filed the
   * combined 2^20-page run as a single order-19 block (losing half of it). */
  while (k + 1 < 20) {
    int64_t bytes = 1ll << k;
    int64_t buddy_off = off ^ (bytes * MEM_PAG_SIZE);
    if (buddy_off + bytes * MEM_PAG_SIZE > bumped) break;
    CMemBlk *buddy = (CMemBlk *)(s->base + buddy_off);
    if (buddy->pags != -(k + 1) || buddy->order != k || buddy->slab != s) break;
    QueRem(&buddy->base);
    if (buddy_off < off) off = buddy_off;
    ++k;
  }
  CMemBlk *m = (CMemBlk *)(s->base + off);
  m->pags = -(k + 1);
  m->order = k;
  m->slab = s;
  QueIns(&m->base, &s->free[k]);
  mem_lock_clear(&s->lock, 0);
}
#  endif /* AIWN_CAP_SLAB */

static CMemBlk *MemPagTaskAlloc(int64_t pags, CHeapCtrl *hc) {
  if (!hc) hc = Fs->heap;
  mem_os_init();
  if (bc_enable && !hc->is_code_heap) {
    CMemBlk *bc_blk = bc_arena_alloc(pags, hc);
    P(bc_blk, bc_blk);
  }
#  if AIWN_CAP_SLAB
  CSlab *s = NULL;
  CMemBlk *p = slab_carve(hc->is_code_heap, pags, &s);
  if (p) {
    QueIns(&p->base, hc->mem_blks.last);
    /* slab_carve already initialized these fields under the slab lock.
     * Other heaps sharing this slab inspect buddy metadata during release;
     * the per-heap lock does not protect redundant rewrites here. */
#    if AIWN_CAP_DUAL_CODE_MAP
    p->rw = p;
    p->rx = (hc->is_code_heap && s->rx_base)
                ? (void *)((char *)s->rx_base + ((char *)p - s->base))
                : p;
    p->shm_pag = -1;
#    endif
    hc->alloced_u8s += pags * MEM_PAG_SIZE;
    return p;
  }
#  endif
#  if AIWN_OS_BSD_WX
  return BsdWxLegacyAlloc(pags, hc);
#  else
  return mem_os_alloc_legacy_blk(pags, hc);
#  endif
}
#endif /* !AIWN_ARCH_WASM */

/* ---- 4. MT state, arena selection, W^X helpers & size-class LUT --------- */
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
#  define mem_set_wnp(st) SetWriteNP(st)
#else
static inline int mem_set_wnp(int st) { (void)st; return 0; }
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
  uint32_t h;
#if defined(AIWN_MEM_HAVE_RSEQ)
  /* Linux 6.3+ rseq mm_cid (offset 28): dense, collision-free per-CPU ID for
   * active threads in this mm; zero syscalls and auto-tracks CPU migration. */
  const char *rs = mem_rseq_base();
  if (LIKELY(rs != NULL)) {
    uint32_t cid = 0;
    memcpy(&cid, rs + 28, sizeof cid);
    h = cid & 15u;
  } else
#endif
  {
    h = (LIKELY(mem_arena_hint_inited) ? mem_arena_hint
                                       : mem_init_arena_hint()) & 15u;
  }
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
  while (__atomic_fetch_or((uint64_t *)&hc->arena_lock, mask, __ATOMIC_ACQUIRE) & mask) {
    do { PAUSE; } while (__atomic_load_n((uint64_t *)&hc->arena_lock, __ATOMIC_RELAXED) & mask);
  }
}
__attribute__((always_inline)) static inline void
mem_arena_unlock(CHeapCtrl *hc, int64_t idx) {
  __atomic_fetch_and((uint64_t *)&hc->arena_lock, ~(1ull << (unsigned)idx), __ATOMIC_RELEASE);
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

/* ---- 5. Core heap allocator API ----------------------------------------- */
void *__AIWNIOS_MAlloc(int64_t cnt, void *t) {
  P(cnt <= 0 || cnt > INT64_MAX - (int64_t)sizeof(CMemUnused) - 64, NULL);
  int old_wnp = mem_set_wnp(0);
  t = mem_wasm_fix_heap_ptr(t);
  if (!t) t = Fs->heap;
  int64_t orig = cnt;
  cnt += sizeof(CMemUnused);
  CHeapCtrl *hc = t;
  int64_t pags = 0, which_bucket = 0;
  CMemUnused *ret;
  if (hc->hc_signature != 'H') hc = ((CTask *)hc)->heap;
  if (RARE(hc->hc_signature != 'H')) throw(*(int64_t *)"BadMAll");
  if (RARE(bc_enable && !hc->is_code_heap)) cnt += 16;
  const int mt = __atomic_load_n(&aiwn_mem_multithreaded, __ATOMIC_ACQUIRE);
  int64_t arena_idx = 0;
  CHeapCtrlArena *arena = mt ? PickArenaMT(hc, &arena_idx) : &hc->arenas[0];
  // When mt != 0, PickArenaMT() acquired arena_lock[arena_idx]; every exit
  // path must release it, including both OOM returns below.
  if (mem_code_heap_big_only(hc) || cnt > MEM_HEAP_HASH_SIZE) goto big;
  {
    MemSizeClass sc = mem_size_class[(uint64_t)(cnt - 1) >> 6];
    cnt = sc.sz;
    which_bucket = sc.bucket;
  }
  ret = arena->heap_hash[which_bucket];
  if (LIKELY(ret != (CMemUnused *)&new_nul)) {
    arena->heap_hash[which_bucket] = ret->next;
    goto almost_done;
  }
  ret = arena->malloc_free_lst;
  if (ret == (CMemUnused *)&new_nul) {
  new_lunk:
    if (mt) while (mem_lock_test_set(&hc->locked_flags, 1)) PAUSE;
    // One backing region for 256 pages (~1MB) instead of 17 (~68KB): the
    // bump region is carved into size-class buckets, and each fresh region
    // costs an mmap plus 17 demand-zero page faults.  Fewer, larger regions
    // cut both VMA churn and kernel zeroing substantially.
    pags = (cnt + 256 * MEM_PAG_SIZE - 1) >> MEM_PAG_BITS;
    ret = (CMemUnused *)MemPagTaskAlloc(pags + 1, hc);
#if AIWN_CAP_DUAL_CODE_MAP
    if (ret) ret = (CMemUnused *)((CMemBlk *)ret)->rw;
#endif
    if (!ret) {
      mem_wasm_oom_log("MALLOC-OOM", orig, pags);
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
    if (mt) mem_lock_clear(&hc->locked_flags, 1);
  }
  // Chip off; we must make sure there is room for another CMemUnused.
  ret = arena->malloc_free_lst;
  if (!mem_e2k_pad_code_slot(&ret, hc, arena, cnt)) goto new_lunk;
  if (LIKELY(ret->sz >= cnt)) {
    CMemUnused *new_head = (CMemUnused *)((char *)ret + cnt);
    new_head->sz = ret->sz - cnt;
    ret->sz = cnt;
    arena->malloc_free_lst = new_head;
    goto almost_done;
  }
  goto new_lunk;
big:
  if (mt) while (mem_lock_test_set(&hc->locked_flags, 1)) PAUSE;
  pags = 1 + ((cnt + sizeof(CMemBlk)) >> MEM_PAG_BITS);
  ret = (CMemUnused *)MemPagTaskAlloc(pags, hc);
#if AIWN_CAP_DUAL_CODE_MAP
  if (ret) ret = (CMemUnused *)((CMemBlk *)ret)->rw;
#endif
  if (mt) mem_lock_clear(&hc->locked_flags, 1);
  if (!ret) {
    mem_wasm_oom_log("MALLOC-BIG-OOM", orig, pags);
    if (mt) mem_arena_unlock(hc, arena_idx);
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
  if (mt) __atomic_fetch_add(&hc->used_u8s, cnt, __ATOMIC_RELAXED);
  else hc->used_u8s += cnt;
  ret->hc = hc;
  ret++;
  if (RARE(bc_enable && !hc->is_code_heap))
    bc_mark_alloc(ret, orig, cnt - (int64_t)sizeof(CMemUnused));
  if (mt) mem_arena_unlock(hc, arena_idx);
  mem_set_wnp(old_wnp);
#if AIWN_CAP_DUAL_CODE_MAP
  if (hc->is_code_heap) ret = MemGetExecPtr(ret);
#endif
  return ret;
}

void __AIWNIOS_Free(void *ptr) {
  PV(!ptr || mem_is_wasm_code_ptr(ptr));
  int oldwnp = mem_set_wnp(0);
  CMemUnused *un = (CMemUnused *)ptr - 1; // Area before ptr is CMemUnused*
  if (un->sz < 0) un = (CMemUnused *)(un->sz + (char *)un); // Aligned chunks
  CHeapCtrl *hc = un->hc;
  if (RARE(!hc || hc->hc_signature != 'H')) {
    static int bf_n;
    if (bf_n++ < 12) {
      extern char *WhichFun(char *fptr);
      void *ret_addr = MEM_CALLER_RA();
      char *caller = WhichFun((char *)ret_addr);
      fprintf(stderr, "BADFREE ptr=%p hdr=%p sz=%lld hc=%p Fs=%p ra=%p (%s)\n",
              ptr, (void *)un, (long long)un->sz, (void *)un->hc,
              (void *)Fs, ret_addr, caller ? caller : "?");
#if defined(__aarch64__) || defined(__x86_64__)
      uint64_t *q = (uint64_t *)((uintptr_t)ptr & ~(uintptr_t)7);
      fprintf(stderr, "  *ptr=[%llx %llx %llx %llx]\n",
              (unsigned long long)q[0], (unsigned long long)q[1],
              (unsigned long long)q[2], (unsigned long long)q[3]);
      mem_dump_frames(0);
#endif
    }
    throw(*(int64_t *)"BadFree");
  }
  int64_t cnt = un->sz;
  const int mt = __atomic_load_n(&aiwn_mem_multithreaded, __ATOMIC_ACQUIRE);
  /* Concurrent frees on different arenas share this heap-wide byte counter. */
  if (mt) __atomic_fetch_sub(&hc->used_u8s, cnt, __ATOMIC_RELAXED);
  else hc->used_u8s -= cnt;
  int64_t which_bucket = un->which_bucket;
#if AIWN_CAP_DUAL_CODE_MAP
  if (hc->is_code_heap) un = (CMemUnused *)MemGetWritePtr(un);
#endif
  if (mt) mem_arena_lock(hc, which_bucket);
  if (RARE(bc_enable && !hc->is_code_heap))
    bc_mark_freed(ptr, cnt - (int64_t)sizeof(CMemUnused));
  un->hc = NULL;
  mem_que_rem((CQue *)(void *)un);
  if (LIKELY(cnt > 0 && cnt <= MEM_HEAP_HASH_SIZE)) {
    int64_t which_bucket2 = mem_size_class[(uint64_t)(cnt - 1) >> 6].bucket;
    CHeapCtrlArena *arena = &hc->arenas[which_bucket];
    un->next = arena->heap_hash[which_bucket2];
    arena->heap_hash[which_bucket2] = un;
  } else {
    if (mt) while (mem_lock_test_set(&hc->locked_flags, 1)) PAUSE;
    MemPagTaskFree((CMemBlk *)((char *)un - sizeof(CMemBlk)), hc);
    if (mt) mem_lock_clear(&hc->locked_flags, 1);
  }
  if (mt) mem_arena_unlock(hc, which_bucket);
  mem_set_wnp(oldwnp);
}

int64_t MSize(void *ptr) {
  P(!ptr, 0);
  int oldwnp = mem_set_wnp(0);
  CMemUnused *un = (CMemUnused *)ptr - 1;
  if (un->sz < 0) un = (CMemUnused *)(un->sz + (char *)un);
  // Do not dereference un->hc: stock's MSize() only reads the size field, so a
  // non-heap pointer (e.g. &Function, whose "header" is just code bytes)
  // yields a garbage size instead of faulting.
  int64_t cnt = un->sz - sizeof(CMemUnused);
  mem_set_wnp(oldwnp);
  return cnt;
}

void *__AIWNIOS_CAlloc(int64_t cnt, void *t) {
  P(cnt <= 0, NULL);
  void *ret = __AIWNIOS_MAlloc(cnt, t);
  P(!ret, NULL);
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
  if (!ct) ct = calloc(1, sizeof(CHeapCtrl));
  if (!task) task = Fs;
  ct->is_code_heap = is_code_heap;
  ct->hc_signature = 'H';
  ct->mem_task = task;
  QueInit(&ct->mem_blks);
  DOi(a, 16, {
    DOi(b, 5, ct->arenas[a].heap_hash[b] = (CMemUnused *)&new_nul);
    ct->arenas[a].malloc_free_lst = (CMemUnused *)&new_nul;
    QueInit((CQue *)&ct->arenas[a].used_next);
  });
#if AIWN_OS_OPENBSD
  ct->buddies = calloc(1, sizeof(CBuddyPair));
  ct->buddies->offset_r = (1ul << 31) / 2;
#endif
  return ct;
}

void (*aiwn_tier_release_heap_hook)(CHeapCtrl *ct) = NULL;

void HeapCtrlDel(CHeapCtrl *ct) {
  if (ct->is_code_heap) {
    void (*hook)(CHeapCtrl *) =
        __atomic_load_n(&aiwn_tier_release_heap_hook, __ATOMIC_ACQUIRE);
    if (hook) hook(ct);
  }
  int old = SetWriteNP(0);
  /* The caller must prevent new heap users before destruction. This
     acquire pairs with release of an already-held backing-list lock. */
  while (mem_lock_held(&ct->locked_flags, 1)) PAUSE;
  for (CMemBlk *m = (CMemBlk *)ct->mem_blks.next, *next;
       &m->base != &ct->mem_blks; m = next) {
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
    if (mem_keep_code_blk_on_del(ct)) {
      QueRem(&m->base);
      continue;
    }
#if !AIWN_ARCH_WASM
    mem_os_free_blk(ct, m, 1);
#else
    if (m->base2.next) QueRem(&m->base2);
    munmap(m, mem_rounded_bytes(m->pags));
#endif
  }
#if AIWN_OS_OPENBSD
  if (ct->code_shm_fd) close(ct->code_shm_fd);
  OBSD_SexyBuddyDel0(ct->buddies);
#endif
  free(ct);
  SetWriteNP(old);
}

char *__AIWNIOS_StrDup(const char *str, void *t) {
  P(!str, NULL);
  int64_t cnt = strlen(str);
  char *ret = A_MALLOC(cnt + 1, t);
  P(!ret, NULL);
  memcpy(ret, str, cnt + 1);
  return ret;
}

// Returns good region if good, else NULL and after is set how many bytes OOB.
// Returns INVALID_PTR if bounds checking is disabled.
void *BoundsCheck(void *ptr, int64_t *after) {
  P(!bc_enable, (void *)(uintptr_t)INVALID_PTR);
  if (after) *after = 0;
  P(!bc_in_arena(ptr), ptr);
  uintptr_t off = (uintptr_t)ptr - aiwn_bc_base;
  uint8_t s = aiwn_bc_shadow[off >> 3];
  uint8_t lane = (uint8_t)(off & 7);
  P(AIWN_BETWEEN(s, 1, 8) && lane < s, (void *)((uintptr_t)ptr & ~7ull));
  /* Scan backwards at most 4 KiB to estimate OOB distance from nearest valid granule. */
  uintptr_t g = off >> 3, limit = g > 512 ? g - 512 : 0;
  while (g > limit) {
    uint8_t prev = aiwn_bc_shadow[--g];
    if (AIWN_BETWEEN(prev, 1, 8)) {
      if (after) *after = (int64_t)(off - ((g << 3) + prev));
      return NULL;
    }
  }
  return NULL;
}

/* ---- 6. Dual-mapping & write-protect copy helpers ----------------------- */
#if AIWN_OS_BSD_WX
int64_t WriteProtectMemCpy(char *dst, char *src, int64_t len) {
  CMemPair mp;
  if (FindMemPairForPtrRX(dst, &mp))
    return (int64_t)memcpy(mp.rw + (dst - mp.rx), src, len);
  return (int64_t)memcpy(dst, src, len);
}
void *(MemGetWritePtr)(void *ptr) {
  CMemPair mp;
  P(!FindMemPairForPtrRX(ptr, &mp), ptr);
  return mp.rw + ((char *)ptr - mp.rx);
}
void *(MemGetExecPtr)(void *ptr) {
  CMemPair mp;
  P(!FindMemPairForPtrRW(ptr, &mp), ptr);
  return mp.rx + ((char *)ptr - mp.rw);
}
#elif AIWN_OS_HAIKU
int64_t WriteProtectMemCpy(char *dst, char *src, int64_t len) {
  int old = SetWriteNP(0);
  int64_t r = (int64_t)memcpy(AiwnHaikuGetWritePtr(dst), src, len);
  SetWriteNP(old);
  return r;
}
void *(MemGetWritePtr)(void *ptr) { return AiwnHaikuGetWritePtr(ptr); }
void *(MemGetExecPtr)(void *ptr) { return AiwnHaikuGetExecPtr(ptr); }
#else
int64_t WriteProtectMemCpy(char *dst, char *src, int64_t len) {
#  if defined(__APPLE__)
  int old = SetWriteNP(0);
  int64_t r = (int64_t)memcpy(dst, src, len);
  SetWriteNP(old);
  return r;
#  else
  return (int64_t)memcpy(dst, src, len);
#  endif
}
void *(MemGetWritePtr)(void *ptr) { return ptr; }
void *(MemGetExecPtr)(void *ptr) { return ptr; }
#endif
