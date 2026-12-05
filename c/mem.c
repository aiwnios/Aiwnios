#include "aiwn_arch.h"
#include "aiwn_asm.h"
#include "aiwn_except.h"
#include "aiwn_mem.h"
#if defined(__EMSCRIPTEN__)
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
#  define _WIN32_WINNT 0x0602 /* [2] (GetProcessMitigationPolicy) */
#  include <windows.h>
#  include <memoryapi.h>
#  include <processthreadsapi.h>
#  include <sysinfoapi.h>
#else
#  include <fcntl.h>
#  include <sys/mman.h>
#  include <unistd.h>
#endif
//
// Dec 8, I volenterreed today
// Jun 29,Im staying up all night
//

// Bounds checker works like this.
// All allocations will be in first 32bits
// There will be a bitmap of "good" 8bytes(this is ok as most accesses are 8
// bytes wide) Beacuse the address space will be 2 GB,we can have a fixed length
// bitmap of 2GB/8/64 int64_t's and i can Bt it to check if it is valid
//

// Dear reader,you may be wondering what the fuck this is - it is a godless
// abomination I am forced to call by the law of language, "code". From what I
// can see GCC 12 and 13 has a bug I am not even sure about what to name it, it
// seems to have been fixed in GCC 14 but some of the less fortunate of
// my colleagues are stuck on older versions. This will serve as a historical
// relic that https://blog.plover.com/2017/11/12/ - a feeble attempt at
// defending the infalliability of compilers - must forever be ridiculed for its
// naivety.
#if defined(_WIN32) || defined(_WIN64)
typedef BOOL (*fp_GetProcessMitigationPolicy_t)(HANDLE,
                                                PROCESS_MITIGATION_POLICY,
                                                PVOID, size_t);
fp_GetProcessMitigationPolicy_t *DynamicFptr_GetProcessMitigationPolicy() {
  static int init = 0;
  static fp_GetProcessMitigationPolicy_t ret = NULL;
  if (!init) {
    HANDLE *k32_dll = GetModuleHandleA("kernel32.dll");
    ret = GetProcAddress(k32_dll, "GetProcessMitigationPolicy");
    init = 1;
  }
  return ret;
}

typedef BOOL (*fp_SetProcessMitigationPolicy_t)(PROCESS_MITIGATION_POLICY,
                                                PVOID, SIZE_T);
fp_SetProcessMitigationPolicy_t DynamicFptr_SetProcessMitigationPolicy() {
  static int init = 0;
  static fp_SetProcessMitigationPolicy_t ret = NULL;
  if (!init) {
    HMODULE k32_dll = GetModuleHandleA("kernel32.dll");
    ret = (fp_SetProcessMitigationPolicy_t)GetProcAddress(
        k32_dll, "SetProcessMitigationPolicy");
    init = 1;
  }
  return ret;
}

#endif
#if !defined(__clang__) && __GNUC__ < 14 // we only use either gcc or clang
static volatile int64_t bc_enable = 0, *volatile bc_enablep = &bc_enable;
#  define bc_enable (*bc_enablep)
#else
static int64_t bc_enable = 0;
#endif
static char *bc_good_bitmap;
static int64_t NextPower2(uint64_t v) {
  return 1ull << ((sizeof(v) << 3) - __builtin_clzll(v) - !(v & (v - 1)));
}
static void **new_nul = &new_nul;
void InitBoundsChecker() {
  int64_t want = (1ull << 31) / 8;
  bc_good_bitmap = calloc(want, 1);
  bc_enable = 1;
}
/* AIWN: the bytecode build already allocated page blocks straight from
 * malloc(); stock kept that path for USE_BYTECODE only.  The WASM build needs
 * it too: emscripten's mmap emulation stops handing out address space around
 * 1 GiB, which killed the HCRT compile in StrNew, while malloc/sbrk keeps
 * growing up to the module's memory maximum. */
#if defined(USE_BYTECODE) || defined(__EMSCRIPTEN__)
#if defined(__EMSCRIPTEN__)
/* WASM has no W^X: page blocks and the code heap stay readable/writable, and
   creation/clearing of the instruction cache is a no-op (the engine owns it). */
int SetWriteNP(int st) { return st; }
#endif
static CMemBlk *MemPagTaskAlloc(int64_t pags, CHeapCtrl *hc) {
  if (!hc)
    hc = Fs->heap;
  int64_t b;
  static int64_t ps = MEM_PAG_SIZE;
  int64_t pag = -1;
  CMemBlk *ret;
  CMemBlk *rw = 0, *rx = 0;
  b = (pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
  ret = malloc(b);
#if defined(__EMSCRIPTEN__)
  if (!ret) {
    static int pag_oom_prints;
    if (pag_oom_prints++ < 8)
      fprintf(stderr, "AIWN PAG-OOM bytes=%lld pags=%lld mempages=%zu\n",
              (long long)b, (long long)pags,
              (size_t)__builtin_wasm_memory_size(0));
  }
#endif
  memset(ret, 0, sizeof(CMemBlk));
  rw = rx = ret;

  QueIns(&rw->base, hc->mem_blks.last);
  rw->pags = pags;
  hc->alloced_u8s += pags * MEM_PAG_SIZE;
  return ret;
}
static void MemPagTaskFree(CMemBlk *blk, CHeapCtrl *hc) {
  QueRem(&blk->base);
  hc->alloced_u8s -= blk->pags * MEM_PAG_SIZE;
  free(blk);
}
#else
#  if AIWN_OS_BSD_WX
/* THESE ARE MOTHERFUCKIN SORTED BY ->rx
 * Keep it that way or the computer will get confused.
 * */
typedef struct CMemPair {
  int64_t len;
  int fd;
  char *rw;
  char *rx;
} CMemPair;
static CMemPair *mem_pairs = NULL;
static int64_t mem_pairs_lock, mem_pairs_len;
static _Thread_local int64_t mem_pair_last_idx_rx;
static _Thread_local int64_t mem_pair_last_idx_rw;
static int PtrCmp(const CMemPair *a, const CMemPair *b) {
  if (a->rx > b->rx)
    return 1;
  if (b->rx > a->rx)
    return -1;
  return 0;
}
static int PtrCmp2(const CMemPair *a, const CMemPair *b) {
  if (a->rw > b->rw)
    return 1;
  if (b->rw > a->rw)
    return -1;
  return 0;
}
static void AddMemPair(void *rw, void *rx, int64_t mlen, int fd) {
  int64_t ptr, len, ptr2;
  char *last = NULL;
  CMemPair *cur = mem_pairs, *copy;
  int64_t density;
  while (LBts(&mem_pairs_lock, 0))
    PAUSE;
again:;
  len = mem_pairs_len;
  last = (1ull << 31);
  for (ptr = len - 1; ptr >= 0; ptr--) {
    cur = mem_pairs + ptr;
    if (!cur->rw && !cur->rx) {
      cur->rx = rx;
      cur->rw = rw;
      cur->len = mlen;
      cur->fd = fd;
      goto end;
    }
  }
rs:;
  // Resize with spacing
  cur = mem_pairs;
  density = 0;
  for (ptr = 0; ptr != len; ptr++) {
    if (cur->rx)
      density++;
    cur++;
  }
  mem_pairs_len = density + 32;
  cur = mem_pairs;

  mem_pairs = calloc(sizeof(CMemPair), mem_pairs_len * 2);
  for (ptr2 = ptr = 0; ptr != len; ptr++) {
    CMemPair *old = &cur[ptr];
    if (old->rx) {
      mem_pairs[ptr2++] = *old;
    }
  }
  free(cur);
  goto again;
end:
  qsort(mem_pairs, mem_pairs_len, sizeof(CMemPair), &PtrCmp);
  // Sort by RW at end
  memcpy(mem_pairs + mem_pairs_len, mem_pairs,
         mem_pairs_len * sizeof(CMemPair));
  qsort(mem_pairs + mem_pairs_len, mem_pairs_len, sizeof(CMemPair), &PtrCmp2);
  LBtr(&mem_pairs_lock, 0);
}
static CMemPair *GetMemPairForPtrRX(void *rx) {
  int64_t ptr = 0, len;
  while (LBts(&mem_pairs_lock, 0))
    PAUSE;
  len = mem_pairs_len;
  CMemPair *cur = mem_pairs;
  if (mem_pair_last_idx_rx < len) {
    cur = mem_pairs + mem_pair_last_idx_rx;
    if (cur->rx <= rx) {
      if (cur->rx + cur->len > rx) {
        goto end;
      }
    }
  }
  for (cur = mem_pairs; ptr != len; ptr++, cur++) {
    if (!cur->rw)
      continue;
    if (cur->rx <= rx) {
      if (cur->rx + cur->len > rx) {
        mem_pair_last_idx_rx = ptr;
        goto end;
      }
    } else if (cur->rx > rx) {
      cur = NULL;
      goto end;
    }
  }
  cur = NULL;
end:
  LBtr(&mem_pairs_lock, 0);
  return cur;
}

static CMemPair *GetMemPairForPtrRW(void *rw) {
  int64_t ptr, len;
  while (LBts(&mem_pairs_lock, 0))
    PAUSE;
  len = mem_pairs_len;
  CMemPair *cur = mem_pairs + len;
  if (mem_pair_last_idx_rw < len) {
    cur = mem_pairs + mem_pair_last_idx_rw;
    if (cur->rw <= rw) {
      if (cur->rw + cur->len > rw) {
        goto end;
      }
    }
  }

  cur = mem_pairs + len;
  for (ptr = 0; ptr != len; ptr++, cur++) {
    if (!cur->rw)
      continue;
    if (cur->rw <= rw) {
      if (cur->rw + cur->len > rw) {
        LBtr(&mem_pairs_lock, 0);
        mem_pair_last_idx_rw = ptr;
        return GetMemPairForPtrRX(cur->rx);
      }
    } else if (cur->rw > rw) {
      cur = NULL;
      goto end;
    }
  }
  cur = NULL;
end:
  LBtr(&mem_pairs_lock, 0);
  return cur;
}

// AIWN: W^X-safe code mapping for consumers outside the Aiwnios heap (MIR's
// default code allocator allocates thunks and wrappers this way).  Map two
// aliases of the same pages, register them like the heap's own pairs, and
// hand out the executable alias.  Writes go through MemGetWritePtr(rx).
void *AiwnMapCodePair(size_t len, void **rw_out) {
  if (!len)
    return NULL;
  size_t ps = (size_t)sysconf(_SC_PAGESIZE);
  len = (len + ps - 1) & ~(ps - 1);
  void *rx = MAP_FAILED, *rw = MAP_FAILED;
#if AIWN_OS_OPENBSD
  char name[] = "/tmp/AiwnMIRXXXXXX";
  int fd = shm_mkstemp(name);
  if (fd < 0)
    return NULL;
  shm_unlink(name);
  if (ftruncate(fd, (off_t)len) < 0) {
    close(fd);
    return NULL;
  }
  rx = mmap(NULL, len, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
  rw = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
#elif AIWN_OS_NETBSD
  rx = mmap(NULL, len, PROT_MPROTECT(PROT_EXEC | PROT_READ | PROT_WRITE),
            MAP_PRIVATE | MAP_ANON, -1, 0);
  if (rx != MAP_FAILED) {
    rw = mremap(rx, len, 0, len, MAP_REMAPDUP);
    if (rw != MAP_FAILED) {
      if (mprotect(rw, len, PROT_READ | PROT_WRITE) < 0 ||
          mprotect(rx, len, PROT_READ | PROT_EXEC) < 0) {
        munmap(rw, len);
        munmap(rx, len);
        return NULL;
      }
    }
  }
#endif
  if (rx == MAP_FAILED || rw == MAP_FAILED) {
    if (rx != MAP_FAILED)
      munmap(rx, len);
    if (rw != MAP_FAILED)
      munmap(rw, len);
    return NULL;
  }
  AddMemPair(rw, rx, (int64_t)len, -1);
  *rw_out = rw;
  return rx;
}

void AiwnUnmapCodePair(void *exec, size_t len) {
  CMemPair *mp = GetMemPairForPtrRX(exec);
  if (!mp)
    return;
  char *rw = mp->rw;
  while (LBts(&mem_pairs_lock, 0))
    PAUSE;
  mp->rw = mp->rx = 0;
  mp->len = 0;
  LBtr(&mem_pairs_lock, 0);
  if (rw)
    munmap(rw, len);
  munmap(exec, len);
}

#  endif
#  if AIWN_OS_OPENBSD

static void *OBSD_SexyGetLow32(int64_t len, int fd) {
  static int64_t ps = 0;
  static void *low;
  int attempt;
  if (!ps) {
    ps = sysconf(_SC_PAGE_SIZE);
    low = (void *)ps;
  }
  for (attempt = 0; attempt != 2; attempt++) {
    while (MAP_FAILED == mquery(low, len, PROT_READ | PROT_WRITE,
                                MAP_SHARED | MAP_FIXED, fd, 0)) {
      if (low > (void *)(1ull << 31)) {
        break;
      }
      low = (char *)low + ps;
    }
    if (low > (void *)(1ull << 31)) {
      low = (void *)ps;
      continue;
    }
    return low;
  }
  return NULL;
}
#    include <sys/stat.h>
static void OBSD_SexyBuddyDel0(CBuddyPair *bp) {
  if (!bp)
    return;
  OBSD_SexyBuddyDel0(bp->left);
  OBSD_SexyBuddyDel0(bp->right);
  free(bp);
}
static int64_t OBSD_SexyBuddyAlloc(int64_t use, int64_t want, int64_t order,
                                   CBuddyPair *root) {
  int64_t bits = 0, tmp = 0, tmp2;
  want = NextPower2(want);
  int64_t pags = 1ul << order;
  CBuddyPair *new;
  if (pags < want)
    return -1;
  if (root->occupied)
    return -1;
  if (pags == want) {
    if (root->left != NULL || root->right != NULL)
      return -1;
    root->occupied = 1;
    return use;
  }

  if (!root->left) {
  new_left:
    new = root->left = calloc(1, sizeof(CBuddyPair));
    new->offset_l = root->offset_l;
    new->offset_r = root->offset_l + (1ul << (order - 1));
    return OBSD_SexyBuddyAlloc(new->offset_l, want, order - 1, new);
  }
  if (root->left) {
    if (1) {
      tmp = OBSD_SexyBuddyAlloc(root->offset_l, want, order - 1, root->left);
      if (0 <= tmp) {
        return tmp;
      }
    }
  }
  if (!root->right) {
  new_right:
    new = root->right = calloc(1, sizeof(CBuddyPair));
    new->offset_l = root->offset_r;
    new->offset_r = root->offset_r + (1ul << (order - 1));
    return OBSD_SexyBuddyAlloc(new->offset_r, want, order - 1, new);
  }
  if (root->right) {
    if (1) {
      tmp = OBSD_SexyBuddyAlloc(root->offset_r, want, order - 1, root->right);
      if (0 <= tmp) {
        return tmp;
      }
    }
  }
  return -1;
};
static int OBSD_SexyBuddyFree(int64_t off, int64_t pags, int64_t order,
                              CBuddyPair *root) {
  pags = NextPower2(pags);
  if (pags == (1u << order)) {
    OBSD_SexyBuddyDel0(root);
    return 1;
  }
  if (off < root->offset_r && root->left)
    if (OBSD_SexyBuddyFree(off, pags, order - 1, root->left))
      root->left = NULL;
  if (root->right && off >= root->offset_r)
    if (OBSD_SexyBuddyFree(off, pags, order - 1, root->right))
      root->right = NULL;
  if (!root->left && !root->right) {
    OBSD_SexyBuddyDel0(root);
    return 1;
  }
  return 0;
};

static void OBSD_SexyDelShm(CHeapCtrl *hc, void *rx) {
  CMemPair *mp = GetMemPairForPtrRX(rx);
  CMemBlk *blk = rx;
  if (!mp)
    return; //???
  if (OBSD_SexyBuddyFree(blk->shm_pag, blk->pags, 31, hc->buddies)) {
    hc->buddies = calloc(1, sizeof(CBuddyPair));
    hc->buddies->offset_r = (1ul << 31) / 2;
  }
  while (LBts(&mem_pairs_lock, 0))
    PAUSE;
  int64_t ptraa;
  for (ptraa = 0; ptraa != mem_pairs_len; ptraa++) {
    if (mp->rx == mem_pairs[ptraa + mem_pairs_len].rx &&
        mp->rw == mem_pairs[ptraa + mem_pairs_len].rw) {
      CMemPair *del = &mem_pairs[ptraa + mem_pairs_len];
      del->rx = 0;
      del->rw = 0;
      del->len = 0;
      break;
    }
  }
  mp->rw = 0;
  mp->rx = 0;
  mp->len = 0;
  LBtr(&mem_pairs_lock, 0);
}
// RETURNS pag in shm file
static int64_t OBSD_SexyShmAlloc(void **low32_rx, void **rw, int64_t len,
                                 CHeapCtrl *hc) {
  int fd = hc->code_shm_fd;
  int64_t foffset = 0;
  char the_name[0x100];
  int new = 0;
  if (fd == 0) {
    new = 1;
    strcpy(the_name, "/tmp/AiwnPhysXXXXXXX");
    fd = hc->code_shm_fd = shm_mkstemp(the_name);
  }
  void *the_addy, *p1, *p2;
  static int64_t ps = 0;
  if (!ps)
    ps = sysconf(_SC_PAGE_SIZE);
  if (len % ps)
    len = (len / ps + 1) * ps;
  if (fd < 0) {
    if (low32_rx)
      *low32_rx = NULL;
    if (low32_rx)
      *rw = NULL;
  } else {
    foffset = OBSD_SexyBuddyAlloc(0, len / ps, 31, hc->buddies) * ps;
    int64_t flen;
    struct stat sb;
    fstat(fd, &sb);
    flen = sb.st_size;
    flen = flen >= foffset + len ? flen : foffset + len;
    ftruncate(fd, flen);
    the_addy = OBSD_SexyGetLow32(len, fd);
    if (the_addy != NULL)
      p1 = mmap(the_addy, len, PROT_READ | PROT_EXEC, MAP_SHARED | MAP_FIXED,
                fd, foffset);
    else
      p1 = mmap(NULL, len, PROT_READ | PROT_EXEC, MAP_SHARED, fd, foffset);
    p2 = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, foffset);
    if (p1 == MAP_FAILED) {
      // Fuck,your on your own.
      p1 = mmap(NULL, len, PROT_READ | PROT_EXEC, MAP_SHARED, fd, foffset);
    }
    if (low32_rx)
      *low32_rx = p1;
    if (rw)
      *rw = p2;
    AddMemPair(p2, p1, len, fd);
    if (new)
      shm_unlink(the_name); // OpenBSD keeps them until all fd's are closed
    // We unlink the shm file then we close later ,got it
  }
  return foffset / ps;
}
#  endif
#  if defined(__APPLE__)
static CQue code_pages = {0};
_Thread_local int is_write_np = 123;
void InvalidateCache() {
  CMemBlk *blk;
  CQue *head, *cur, cnt;
  // Mac exclusive! CLEAR THE CODE PAGES
  if (code_pages.next) {
    head = &code_pages;
    for (cur = head->next; cur != head; cur = cur->next) {
      blk = (char *)cur - offsetof(CMemBlk, base2);
      AIWN_CLEAR_CACHE(blk, (char *)blk + blk->pags * MEM_PAG_SIZE);
    }
  }
}

#    include <pthread.h>
int SetWriteNP(int st) {
  int old = is_write_np;
  is_write_np = st;
  if (st != old) {
    pthread_jit_write_protect_np(st);
    if (!old && st)
      InvalidateCache();
  }
  return old;
}
#  else
int SetWriteNP(int st) {
  return st;
}
#  endif

#  if !AIWN_OS_BSD_WX && (defined(__linux__) || defined(_WIN64)) &&              \
     defined(__x86_64__) && !defined(USE_BYTECODE)
static void slab_release(CMemBlk *blk);
#  endif
static void MemPagTaskFree(CMemBlk *blk, CHeapCtrl *hc) {
#  ifndef _WIN64
  static int64_t ps;
  int64_t b;
  if (!ps)
    ps = sysconf(_SC_PAGE_SIZE);
  b = (blk->pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);

#  endif
#  if AIWN_OS_OPENBSD
  CMemBlk *rw, *rx;
  blk = blk->rw;
  hc->alloced_u8s -= blk->pags * MEM_PAG_SIZE;
  rw = blk;
  rx = blk->rx;
  QueRem(rw);
  OBSD_SexyDelShm(hc, rx);
  munmap(rw, b);
  if (rx && rx != rw)
    munmap(rx, b);
  return;
#  elif AIWN_OS_NETBSD
  CMemBlk *rw, *rx;
  blk = blk->rw;
  hc->alloced_u8s -= blk->pags * MEM_PAG_SIZE;
  rw = blk;
  rx = blk->rx;
  QueRem(rw);
  CMemPair *mp = GetMemPairForPtrRX(rx);
  if (!mp)
    return; //???
  while (LBts(&mem_pairs_lock, 0))
    PAUSE;
  int64_t ptraa;
  for (ptraa = 0; ptraa != mem_pairs_len; ptraa++) {
    if (mp->rx == mem_pairs[ptraa + mem_pairs_len].rx &&
        mp->rw == mem_pairs[ptraa + mem_pairs_len].rw) {
      CMemPair *del = &mem_pairs[ptraa + mem_pairs_len];
      del->rx = 0;
      del->rw = 0;
      del->len = 0;
      break;
    }
  }

  mp->rw = 0;
  mp->rx = 0;
  mp->len = 0;

  LBtr(&mem_pairs_lock, 0);
  munmap(rw, b);
  if (rx && rx != rw)
    munmap(rx, b);

  return;
#  endif
  QueRem(blk);
  hc->alloced_u8s -= blk->pags * MEM_PAG_SIZE;
#  if !AIWN_OS_BSD_WX && (defined(__linux__) || defined(_WIN64)) &&              \
     defined(__x86_64__) && !defined(USE_BYTECODE)
  if (blk->slab) {
    slab_release(blk);
    return;
  }
#  endif
#  if AIWN_ARCH_AARCH64
  // AIWN: JIT code and its import slots stay referenced after the compile
  // context is gone.  With no slab allocator on aarch64, keep the RWX page
  // mapped instead of unmapping it (x86 takes the slab_release path above).
  if (hc->is_code_heap)
    return;
#  endif
#  ifdef _WIN64
  VirtualFree(blk, 0, MEM_RELEASE);
#  else
#    if defined(__APPLE__)
  if (blk->base2.next)
    QueRem(&blk->base2);
#    endif
  munmap(blk, b);
#  endif
}

#  ifndef _WIN32
static void *GetAvailRegion32(int64_t b);
#  else
static void *NewVirtualChunk(uint64_t sz, bool low32, bool exec);
#  endif
#  if AIWN_OS_OPENBSD && !defined(USE_BYTECODE)
static CMemBlk *MemPagTaskAlloc(int64_t pags, CHeapCtrl *hc) {
  if (!hc)
    hc = Fs->heap;
  int64_t b;
  static int64_t ps = 0;
  int64_t pag = -1;
  CMemBlk *ret;
  CMemBlk *rw = NULL, *rx = NULL;
  int fd = -1;
  if (!ps)
    ps = sysconf(_SC_PAGESIZE);
  b = (pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
  if (hc->is_code_heap) {
    pag = OBSD_SexyShmAlloc(&rx, &rw, b, hc);
    ret = rx;
  } else {
    ret = mmap(NULL, b, PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    rw = rx = ret;
  }
  QueIns(&rw->base, hc->mem_blks.last);
  rw->pags = pags;
  rw->rw = rw;
  rw->rx = rx;
  rw->shm_pag = pag;
  hc->alloced_u8s += pags * MEM_PAG_SIZE;
  return ret;
}
#  elif AIWN_OS_NETBSD

static void GetAvail32(int64_t sz, void **_rw, void **_rx) {
  static uintptr_t cur, ps;
  if (!cur)
    ps = cur = sysconf(_SC_PAGESIZE);
  void *p, *rx, *rw;
  while (MAP_FAILED ==
         (p = mmap((void *)cur, sz,
                   PROT_MPROTECT(PROT_EXEC | PROT_READ | PROT_WRITE),
                   MAP_TRYFIXED | MAP_PRIVATE | MAP_ANON, -1, 0)))
    cur += ps;
  cur = (uintptr_t)p + sz;
  if ((uintptr_t)p > 1ull << 31)
    abort();
  rx = p;
  rw = mremap(p, sz, 0, sz, MAP_REMAPDUP);
  if (-1 == mprotect(rw, sz, PROT_READ | PROT_WRITE))
    abort();
  if (-1 == mprotect(rx, sz, PROT_READ | PROT_EXEC))
    abort();
  AddMemPair(rw, rx, sz, -1);
  *_rw = rw;
  *_rx = rx;
}

static CMemBlk *MemPagTaskAlloc(int64_t pags, CHeapCtrl *hc) {
  if (!hc)
    hc = Fs->heap;
  int64_t b;
  static int64_t ps;
  int64_t pag = -1;
  CMemBlk *ret;
  CMemBlk *rw = 0, *rx = 0;
  if (!ps)
    ps = sysconf(_SC_PAGESIZE);
  b = (pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
  if (hc->is_code_heap) {
    GetAvail32(b, &rw, &rx);
    ret = rx;
  } else {
    ret = mmap(NULL, b, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    rw = rx = ret;
  }
  QueIns(&rw->base, hc->mem_blks.last);
  rw->pags = pags;
  rw->rw = rw;
  rw->rx = rx;
  hc->alloced_u8s += pags * MEM_PAG_SIZE;
  return ret;
}
#  else // !AIWN_OS_OPENBSD && !AIWN_OS_NETBSD
#    if defined(_WIN64)
// Disable ACG once before any RWX allocation (the code slab is reserved before
// the legacy path's old inline init would have run).  Also cache the allocation
// granularity the legacy path rounds to.
static uint64_t win_ag;
// AIWN: false = use the big slabs; true = skip them entirely.
static bool win_skip_slab;
static void win_mem_init(void) {
  static bool init;
  if (init)
    return;
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  win_ag = si.dwAllocationGranularity;
  // AIWN: a reserve-only slab needs a VirtualQuery guard in slab_release
  // (uncommitted buddies cannot be read), and that guard dominated
  // bootstrap time in profiling.  Commit the slabs eagerly on machines
  // with enough RAM; otherwise skip the slabs and use the legacy
  // per-allocation allocator, which only commits what it hands out.
  MEMORYSTATUSEX ms = {0};
  ms.dwLength = sizeof ms;
  BOOL got_mem = GlobalMemoryStatusEx(&ms);
  win_skip_slab = !(got_mem && ms.ullTotalPhys >= (8ull << 30) &&
                    ms.ullAvailPhys >= (4ull << 30));
  fprintf(stderr,
          "AIWN: mem policy: TotalPhys=%.2fGiB AvailPhys=%.2fGiB -> %s\n",
          ms.ullTotalPhys / 1073741824.0, ms.ullAvailPhys / 1073741824.0,
          win_skip_slab ? "legacy allocator (slabs disabled)"
                        : "eager slabs (512MiB data + 128MiB code)");
  fp_SetProcessMitigationPolicy_t fp_SetProcessMitigationPolicy =
      DynamicFptr_SetProcessMitigationPolicy();
  if (fp_SetProcessMitigationPolicy) {
    PROCESS_MITIGATION_DYNAMIC_CODE_POLICY dynamic_code_policy = {0};
    /* Disable ACG: this is a JIT, so dynamic code generation must be allowed.
     */
    dynamic_code_policy.ProhibitDynamicCode = 0;
    if (!fp_SetProcessMitigationPolicy(ProcessDynamicCodePolicy,
                                       &dynamic_code_policy,
                                       sizeof dynamic_code_policy))
      fprintf(stderr,
              "WARNING: SetProcessMitigationPolicy(ProcessDynamicCodePolicy)"
              " failed (GetLastError=%lu): dynamic code generation may be "
              "blocked by ACG.\n",
              (unsigned long)GetLastError());
  } else {
    fprintf(stderr,
            "WARNING: could not resolve SetProcessMitigationPolicy: cannot "
            "disable ACG; dynamic code generation may be blocked.\n");
  }
  init = true;
}
#    endif
#    if !AIWN_OS_BSD_WX && (defined(__linux__) || defined(_WIN64)) &&            \
         defined(__x86_64__) && !defined(USE_BYTECODE)
/* ---- two-slab backing allocator ----
 * Two large slabs are reserved lazily on first use: an RWX low-32 slab for
 * code (rel32 calls require addresses below 2GiB) and a plain RW slab for
 * data.  Chunks are page-aligned powers of two handed out by a bump cursor;
 * freed chunks are recycled through per-order free lists and coalesced with
 * their buddy.  Slab storage is never unmapped, so every pointer into it
 * stays stable for the life of the process.  If no slab can be reserved the
 * caller falls through to the original per-allocation mmap/VirtualAlloc path.
 * Linux uses MAP_32BIT; Win64 uses NewVirtualChunk(low32=true) for code.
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
  int64_t is_code;
  int64_t lock;
  CQue free[20];
};
static CSlab *slab_code, *slab_data;
static int64_t slab_init_lock;

static CSlab *slab_reserve(int is_code) {
  int64_t want = is_code ? (128ll << 20) : (512ll << 20), i;
  void *p = NULL;
  // Bisect on failure: 128->64->32->16->8->4MiB (code),
  // 512->256->128->64->32->16MiB (data).
  for (i = 0; i < 6; i++, want >>= 1) {
#      if defined(_WIN64)
    // NewVirtualChunk(low32, exec) mirrors the Linux MAP_32BIT|PROT_EXEC code
    // slab: RWX below 2GiB for rel32 code, plain RW anywhere for data.
    // win_mem_init() (called by MemPagTaskAlloc) already disabled ACG.
    p = NewVirtualChunk((uint64_t)want, is_code, is_code);
    if (p)
      break;
#      else
    p = mmap(NULL, (size_t)want,
             PROT_READ | PROT_WRITE | (is_code ? PROT_EXEC : 0),
             MAP_PRIVATE | MAP_ANONYMOUS | (is_code ? MAP_32BIT : 0), -1, 0);
    if (p != MAP_FAILED)
      break;
    p = NULL;
#      endif
  }
  if (!p)
    return NULL;
  CSlab *s = calloc(1, sizeof(CSlab));
  if (!s) {
#      if defined(_WIN64)
    VirtualFree(p, 0, MEM_RELEASE);
#      else
    munmap(p, (size_t)want);
#      endif
    return NULL;
  }
  s->base = s->bump = (char *)p;
  s->end = (char *)p + want;
  s->is_code = is_code;
  for (i = 0; i < 20; i++)
    QueInit(&s->free[i]);
  while (LBts(&slab_init_lock, 0))
    PAUSE;
  CSlab **head = is_code ? &slab_code : &slab_data;
  s->next = *head;
  *head = s;
  LBtr(&slab_init_lock, 0);
  return s;
}

static CMemBlk *slab_carve(int is_code, int64_t pags, CSlab **out_s) {
#      if defined(_WIN64)
  // AIWN: low-RAM hosts use the legacy per-allocation allocator.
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

  CMemBlk *r = NULL;
  for (int attempt = 0; attempt < 2 && !r; attempt++) {
    CSlab **head = is_code ? &slab_code : &slab_data;
    if (!*head)
      slab_reserve(is_code);
    for (CSlab *s = *head; s && !r; s = s->next) {
      while (LBts(&s->lock, 0))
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
        r = b;
      }
      // No free chunk fit: carve a fresh power-of-two chunk off the bump.
      if (!r && s->bump + v * MEM_PAG_SIZE <= s->end) {
        r = (CMemBlk *)s->bump;
        s->bump += v * MEM_PAG_SIZE;
        r->slab = s;
        r->order = k;
      }
      LBtr(&s->lock, 0);
    }
    if (!r && attempt == 0)
      slab_reserve(is_code); // Nothing fit: try one more fresh slab.
  }
  if (r) {
    r->pags = pags;
    *out_s = r->slab;
  }
  return r;
}

static void slab_release(CMemBlk *blk) {
  CSlab *s = (CSlab *)blk->slab;
  int64_t k = blk->order, off = (char *)blk - s->base;
  int64_t total = s->end - s->base;
  if (k < 0 || k >= 20)
    return;
  while (LBts(&s->lock, 0))
    PAUSE;
  for (;;) {
    int64_t bytes = 1ll << k;
    int64_t buddy_off = off ^ (bytes * MEM_PAG_SIZE);
    if (buddy_off + bytes * MEM_PAG_SIZE > total)
      break;
    CMemBlk *buddy = (CMemBlk *)(s->base + buddy_off);
    if (buddy->pags != -(k + 1) || buddy->order != k || buddy->slab != s)
      break;
    QueRem(&buddy->base);
    if (buddy_off < off)
      off = buddy_off;
    if (k + 1 >= 20)
      break;
    ++k;
  }
  CMemBlk *m = (CMemBlk *)(s->base + off);
  m->pags = -(k + 1);
  m->order = k;
  m->slab = s;
  QueIns(&m->base, &s->free[k]);
  LBtr(&s->lock, 0);
}
#    endif

static CMemBlk *MemPagTaskAlloc(int64_t pags, CHeapCtrl *hc) {
  if (!hc)
    hc = Fs->heap;
#    if defined(_WIN64)
  win_mem_init(); // ACG must be off before the RWX code slab is reserved.
#    endif
#    if !AIWN_OS_BSD_WX && (defined(__linux__) || defined(_WIN64)) &&            \
         defined(__x86_64__) && !defined(USE_BYTECODE)
  {
    CSlab *s = NULL;
    CMemBlk *p = slab_carve(hc->is_code_heap, pags, &s);
    if (p) {
      QueIns(&p->base, hc->mem_blks.last);
      p->pags = pags;
      p->slab = s;
      hc->alloced_u8s += pags * MEM_PAG_SIZE;
      return p;
    }
  }
#    endif
  void *at = NULL;
#    ifdef _WIN64
  int64_t b = (pags * MEM_PAG_SIZE) / win_ag * win_ag, _try, addr;
  CMemBlk *ret = NULL;
  if ((pags * MEM_PAG_SIZE) % win_ag)
    b += win_ag;
  ret = NewVirtualChunk(b, bc_enable || hc->is_code_heap, hc->is_code_heap);
  if (!ret)
    return NULL;
#    else
#      ifdef __x86_64__
  int64_t add_flags = bc_enable || hc->is_code_heap ? MAP_32BIT : 0;
#      else
  int64_t add_flags = 0;
#      endif
  static int64_t ps;
  int64_t b;
  if (!ps)
    ps = sysconf(_SC_PAGESIZE);
  b = (pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
#      if defined(__riscv__) || defined(__riscv)
  if (hc->is_code_heap || bc_enable)
    at = GetAvailRegion32(b);
#      endif
#      if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(__APPLE__)
  if (bc_enable)
    at = GetAvailRegion32(b);
#      endif
#      if defined(__APPLE__)
  CMemBlk *ret =
      mmap(at, b, (hc->is_code_heap ? PROT_EXEC : PROT_READ) | PROT_WRITE,
           MAP_PRIVATE | MAP_ANONYMOUS | add_flags |
               (hc->is_code_heap ? MAP_JIT | MAP_NOCACHE : 0),
           -1, 0);
#      else
  // AIWN: anonymous mmap is already zero-filled lazily by the kernel;
  // calloc(b,1) forced the pages to be touched up front.  Free() uses
  // munmap for this path on every non-Apple POSIX target.
  CMemBlk *ret = mmap(at, b,
                      hc->is_code_heap ? PROT_EXEC | PROT_READ | PROT_WRITE
                                       : PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | add_flags, -1, 0);
#      endif
#      if defined(__x86_64__)
  if (ret == MAP_FAILED && (add_flags & MAP_32BIT))
    ret = mmap(GetAvailRegion32(b), b,
               (hc->is_code_heap ? PROT_EXEC : 0) | PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS | add_flags, -1, 0);

  // Just give it a 64bit address and hope for the best
  // AIWN: same lazy-zero mmap fallback for the 32-bit-address retry.
  if (ret == MAP_FAILED && (add_flags & MAP_32BIT))
    ret = mmap(NULL, b,
               hc->is_code_heap ? PROT_EXEC | PROT_READ | PROT_WRITE
                                : PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS | (add_flags & ~MAP_32BIT), -1, 0);
#      endif
  if (ret == MAP_FAILED)
    return NULL;
#    endif
  int64_t threshold = MEM_HEAP_HASH_SIZE >> 4, cnt, something_happened;
  CMemUnused *unm, *tmp, *tmp2, *got;
  QueIns(&ret->base, hc->mem_blks.last);
  ret->pags = pags;
  hc->alloced_u8s += pags * MEM_PAG_SIZE;
#    if defined(__APPLE__)
  if (!code_pages.next) {
    QueInit(&code_pages);
  }
#    endif
  return ret;
}
#  endif
#endif
static CHeapCtrlArena *PickArena(CHeapCtrl *hc) {
  int64_t a;
again:
  for (a = 0; a != 16; a++) {
    if (!LBts(&hc->arena_lock, a))
      return &hc->arenas[a];
  }
  PAUSE;
  goto again;
}
// Every caller passes a power of two in [64,1024] (MAlloc rounds up with
// NextPower2, Free re-rounds the stored size).  log2(cnt)-6 is the bucket, so
// one ctz replaces a five-case jump table on the hot allocation path.
__attribute__((always_inline)) static inline int64_t WhichBucket(int64_t cnt) {
  int64_t bucket = __builtin_ctzll((uint64_t)cnt) - 6;
  return bucket < 0 ? 0 : (bucket > 4 ? 4 : bucket);
}
void *__AIWNIOS_MAlloc(int64_t cnt, void *t) {
  if (!cnt)
    return NULL;
  int old_wnp = SetWriteNP(0);
#if defined(__EMSCRIPTEN__)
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
  if (bc_enable)
    cnt += 16;
  CHeapCtrl *hc = t;
  int64_t pags;
  int64_t which_bucket = 0;
  CMemUnused *ret, *got;
  if (hc->hc_signature != 'H')
    hc = ((CTask *)hc)->heap;
  if (hc->hc_signature != 'H')
    throw(*(int64_t *)"BadMAll");
  CHeapCtrlArena *arena = PickArena(hc);
  // PickArena() acquired arena_lock[arena_idx]; every exit path must release
  // it, including both OOM returns below (otherwise all future allocations
  // spin forever once the 16 lock bits are exhausted).
  int64_t arena_idx = arena - (CHeapCtrlArena *)&hc->arenas;
  // During MemPagTaskAlloc,i splt up the malloc_free_lst into power of 2
  // things,so use power of two to use them
  if (cnt <= MEM_HEAP_HASH_SIZE)
    cnt = NextPower2(cnt);
  // XXX TODO arm64 OpenBSD optpassfinal
#if AIWN_OS_OPENBSD && !defined(__x86_64__) && !defined(USE_BYTECODE)
  if (hc->is_code_heap)
    goto big;
#endif
  if (cnt > MEM_HEAP_HASH_SIZE)
    goto big;
  which_bucket = WhichBucket(cnt);
again:;
  ret = arena->heap_hash[which_bucket];
  if (ret != &new_nul) {
    arena->heap_hash[which_bucket] = ret->next;
    goto almost_done;
  } else {
    ret = arena->malloc_free_lst;
  }
  if (ret == &new_nul) {
  new_lunk:
    while (LBts(&hc->locked_flags, 1))
      PAUSE;
    // One backing region for 256 pages (~1MB) instead of 17 (~68KB): the
    // bump region is carved into size-class buckets, and each fresh region
    // costs an mmap plus 17 demand-zero page faults.  Fewer, larger regions
    // cut both VMA churn and kernel zeroing substantially.
    ret = MemPagTaskAlloc(
        (pags = ((cnt + 256 * MEM_PAG_SIZE - 1) >> MEM_PAG_BITS)) + 1, hc);
#if AIWN_OS_BSD_WX && !defined(USE_BYTECODE)
    ret = ((CMemBlk *)ret)->rw;
#endif
    if (!ret) {
#if defined(__EMSCRIPTEN__)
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
      LBtr(&hc->locked_flags, 1);
      LBtr(&hc->arena_lock, arena_idx);
      SetWriteNP(old_wnp);
      return NULL;
    }
    ret = (char *)ret + sizeof(CMemBlk);
    ret->sz = (pags << MEM_PAG_BITS) - sizeof(CMemBlk);
    arena->malloc_free_lst = ret;
    LBtr(&hc->locked_flags, 1);
  }
  // Chip off
  //
  // We must make sure there is room for another CMemUnused
  //
chip_off:;
  ret = arena->malloc_free_lst;
  if (ret->sz >= cnt) {
    CMemUnused *new = (char *)arena->malloc_free_lst + cnt;
    new->sz = ret->sz - cnt;
    ret->sz = cnt;
    arena->malloc_free_lst = new;
    goto almost_done;
  } else {
    goto new_lunk;
  }
big:
  while (LBts(&hc->locked_flags, 1))
    PAUSE;
  ret = MemPagTaskAlloc(1 + ((cnt + sizeof(CMemBlk)) >> MEM_PAG_BITS), hc);
#if AIWN_OS_BSD_WX && !defined(USE_BYTECODE)
  ret = ((CMemBlk *)ret)->rw;
#endif
  LBtr(&hc->locked_flags, 1);
  if (!ret) {
#if defined(__EMSCRIPTEN__)
    {
      static int big_oom_prints;
      if (big_oom_prints++ < 8)
        fprintf(stderr, "AIWN MALLOC-BIG-OOM req=%lld mempages=%zu\n",
                (long long)orig, (size_t)__builtin_wasm_memory_size(0));
    }
#endif
    LBtr(&hc->arena_lock, arena_idx);
    SetWriteNP(old_wnp);
    return NULL;
  }
  ret = (char *)ret + sizeof(CMemBlk);
  ret->sz = cnt;
  goto almost_done;
almost_done:
  QueIns(&ret->next, &arena->used_next);
  ret->which_bucket = arena - (CHeapCtrlArena *)&hc->arenas;
  hc->used_u8s += cnt;
  ret->hc = hc;
  ret++;
  LBtr(&hc->arena_lock, arena_idx);
  if (bc_enable) {
    assert((int64_t)ret < (1ll << 31));
    if (orig < 8)
      orig = 8;
    if (orig & 7)
      orig = 8 + orig & ~7ll;
    memset(&bc_good_bitmap[(int64_t)ret / 8], 7, orig / 8);
  }
  SetWriteNP(old_wnp);
#if AIWN_OS_BSD_WX && !defined(USE_BYTECODE)
  if (hc->is_code_heap) {
    // Translate back to rx if code_heap
    while (LBts(&hc->locked_flags, 1))
      PAUSE;
    static int64_t ps = 0;
    if (!ps)
      ps = sysconf(_SC_PAGE_SIZE);

    CMemBlk *mm = hc->mem_blks.next;
    while (mm != &hc->mem_blks) {
      if ((char *)mm->rw <= (char *)ret)
        if ((char *)mm->rw + mm->pags * ps > (char *)ret) {
          int64_t off = (char *)ret - (char *)mm->rw;
          ret = (char *)mm->rx + off;
          break;
        }
      mm = mm->base.next;
    }
    LBtr(&hc->locked_flags, 1);
  }
#endif
  return ret;
}

void __AIWNIOS_Free(void *ptr) {
  CMemUnused *un = ptr, *hash;
  CHeapCtrl *hc;
  int64_t cnt, which_bucket, which_bucket2;
  if (!ptr)
    return;
#if defined(__EMSCRIPTEN__)
  /* Late-linked functions are table entries owned by the module registry, not
     linear-memory allocations.  Their MIR byte buffers are reclaimed by the
     next compile; freeing a table index as a heap pointer corrupts memory. */
  if (AiwnWasmIsCodePtr(ptr))
    return;
#endif
  int oldwnp = SetWriteNP(0);
  un--;           // Area before ptr is CMemUnused*
  if (un->sz < 0) // Aligned chunks are negative and point to start
    un = un->sz + (char *)un;
  if (!un->hc || un->hc->hc_signature != 'H') {
#if defined(__EMSCRIPTEN__)
    { static int bf_n;
      if (bf_n++ < 12) {
        char *t = (char *)Fs;
        long long nex = t ? *(long long *)(t + 2664) : 0;
        long long lex = t ? *(long long *)(t + 2672) : 0;
        fprintf(stderr, "BADFREE ptr=%p hdr=%p sz=%lld hc=%p Fs=%p "
                        "next_except=%p last_except=%p\n",
                ptr, (void *)un, (long long)un->sz, (void *)un->hc,
                (void *)Fs, (void *)(intptr_t)nex, (void *)(intptr_t)lex);
      } }
#endif
    throw(*(int64_t *)"BadFree");
  }
  if (bc_enable) {
    cnt = MSize(ptr);
    assert((int64_t)ptr < (1ll << 31));
    memset(&bc_good_bitmap[(int64_t)ptr / 8], 0, cnt / 8);
  }
  hc = un->hc;
  hc->used_u8s -= un->sz;
  which_bucket = un->which_bucket;
#if AIWN_OS_BSD_WX && !defined(USE_BYTECODE)
  if (hc->is_code_heap) {
    // Translate back to rx if code_heap
    while (LBts(&hc->locked_flags, 1))
      PAUSE;
    static int64_t ps = 0;
    if (!ps)
      ps = sysconf(_SC_PAGE_SIZE);

    un = (CMemUnused *)MemGetWritePtr(un);
    LBtr(&hc->locked_flags, 1);
  }
#endif
  while (LBts(&hc->arena_lock, which_bucket))
    PAUSE;
  un->hc = NULL;
  QueRem(&un->next);
  if (un->sz <= MEM_HEAP_HASH_SIZE) {
    cnt = un->sz;
    which_bucket2 = WhichBucket(NextPower2(cnt));
    un->next = hc->arenas[which_bucket].heap_hash[which_bucket2];
    hc->arenas[which_bucket].heap_hash[which_bucket2] = un;
  } else {
    // CMemUnused
    // CMemBlk
    // page start
    while (LBts(&hc->locked_flags, 1))
      PAUSE;
    MemPagTaskFree((char *)(un) - sizeof(CMemBlk), hc);
    LBtr(&hc->locked_flags, 1);
  }
  LBtr(&hc->arena_lock, which_bucket);
fin:
  SetWriteNP(oldwnp);
}

int64_t MSize(void *ptr) {
  CMemUnused *un = ptr;
  int64_t cnt;
  if (!ptr)
    return 0;
  int oldwnp = SetWriteNP(0);
  un--;
  if (un->sz < 0) // Aligned chunks are negative and point to start
    un = un->sz + (char *)un;
  // Do not dereference un->hc: stock's MSize() only reads the size field, so a
  // non-heap pointer (e.g. &Function, whose "header" is just code bytes)
  // yields a garbage size instead of faulting.
  cnt = un->sz - sizeof(CMemUnused);
  SetWriteNP(oldwnp);
  return cnt;
}

void *__AIWNIOS_CAlloc(int64_t cnt, void *t) {
  void *ret = __AIWNIOS_MAlloc(cnt, t);
  if (!ret)
    return NULL;
  int oldwnp = SetWriteNP(0);
  memset(MemGetWritePtr(ret), 0, cnt);
  SetWriteNP(oldwnp);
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
      ct->arenas[a].heap_hash[b] = &new_nul;
    ct->arenas[a].malloc_free_lst = &new_nul;
    QueInit(&ct->arenas[a].used_next);
  }
#if AIWN_OS_OPENBSD && !defined(USE_BYTECODE)
  ct->buddies = calloc(1, sizeof(CBuddyPair));
  ct->buddies->offset_r = (1ul << 31) / 2;
#endif
  return ct;
}

void HeapCtrlDel(CHeapCtrl *ct) {
  CMemBlk *next, *m;
  int old = SetWriteNP(0);
  while (Bt(&ct->locked_flags, 1))
    PAUSE;
  for (m = ct->mem_blks.next; m != &ct->mem_blks; m = next) {
    next = m->base.next;
#if !AIWN_OS_BSD_WX && (defined(__linux__) || defined(_WIN64)) &&              \
    defined(__x86_64__) && !defined(USE_BYTECODE)
    if (m->slab) {
      // Slab storage outlives individual heaps: recycle the chunk instead of
      // unmapping it so pointers handed to other heaps stay valid.
      QueRem(&m->base);
      slab_release(m);
      continue;
    }
#endif
#if AIWN_ARCH_AARCH64
    // AIWN: aarch64 has no slab allocator, so a code-heap block must stay
    // mapped after the temporary compile heap is deleted: JIT code and its
    // import slots are still referenced by the HolyC hash table (see
    // SysSymImportsResolve).  Leaking the RWX page is the intended behaviour,
    // matching the x86 slab path above.
    if (ct->is_code_heap) {
      QueRem(&m->base);
      continue;
    }
#endif
#if (defined(_WIN32) || defined(WIN32)) && !defined(USE_BYTECODE)
    VirtualFree(m, 0, MEM_RELEASE);
#elif !(defined(_WIN32) || defined(WIN32)) && !defined(USE_BYTECODE)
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
#if AIWN_OS_OPENBSD && !defined(USE_BYTECODE)
  if (ct->code_shm_fd)
    close(ct->code_shm_fd);
  OBSD_SexyBuddyDel0(ct->buddies);
#endif
  free(ct);
  SetWriteNP(old);
}

char *__AIWNIOS_StrDup(char *str, void *t) {
  if (!str)
    return NULL;
  int64_t cnt = strlen(str);
  char *ret = A_MALLOC(cnt + 1, t);
  if (!ret)
    return NULL;
  memcpy(ret, str, cnt + 1);
  return ret;
}

#if defined(_WIN64)
int64_t IsValidPtr(char *chk) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!VirtualQuery(chk, &mbi, sizeof mbi))
    return 0;
  // https://stackoverflow.com/questions/496034/most-efficient-replacement-for-isbadreadptr
  DWORD mask =
      (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
       PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY);
  return !!(mbi.Protect & mask);
}
#endif

#if defined(_WIN64) || defined(_WIN32)
#  define VALLOC(addr, sz, memflags, pagflags)                                 \
    VirtualAlloc((void *)addr, sz, memflags, pagflags)
// requirement: popcnt(to) == 1
#  define ALIGNNUM(x, to) ((x + to - 1) & ~(to - 1))
// Reserve and commit in one step.
static void *NewVirtualChunk(uint64_t sz, bool low32, bool exec) {
  static bool running, init, topdown;
  static uint64_t ag, cur = 0x10000, max = (1ull << 31) - 1;
  if (!init) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    ag = si.dwAllocationGranularity;
    HANDLE proc = GetCurrentProcess();
    PROCESS_MITIGATION_ASLR_POLICY aslr;
    fp_GetProcessMitigationPolicy_t fptr =
        DynamicFptr_GetProcessMitigationPolicy();
    /* If DEP is disabled, don't let RW pages pile on RWX pages to avoid OOM */
    if (fptr) {
      fptr(proc, ProcessASLRPolicy, &aslr, sizeof aslr);
      if (!aslr.EnableBottomUpRandomization)
        topdown = true;
    } else
      topdown = true;
    init = true;
  }
  DWORD flags = MEM_RESERVE | MEM_COMMIT;
  DWORD prot = exec ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
  void *ret;
  while (LBts(&running, 0))
    while (Bt(&running, 0))
      __builtin_ia32_pause();
  if (low32) {
    MEMORY_BASIC_INFORMATION mbi;
    uint64_t region = cur;
    while (region <= max && VirtualQuery(region, &mbi, sizeof mbi)) {
      region = (uint64_t)mbi.BaseAddress + mbi.RegionSize;
      uint64_t addr = ALIGNNUM((uint64_t)mbi.BaseAddress, ag);
      if ((mbi.State & MEM_FREE) && sz <= region - addr) {
        ret = VALLOC(addr, sz, flags, prot);
        cur = (uint64_t)ret + sz;
        goto ret;
      }
    }
  }
  /* Fallback if we cant grab a 32bit address */
  ret = VALLOC(NULL, sz, flags | (MEM_TOP_DOWN * topdown), prot);
ret:
  LBtr(&running, 0);
  return ret;
}

#else

static void *Str2Ptr(char *ptr, char **end) {
  int64_t v = 0;
  char c;
  while (isxdigit(*ptr)) {
    v <<= 4;
    switch (c = toupper(*ptr)) {
    case '0' ... '9':
      v += c - '0';
      break;
    case 'A' ... 'F':
      v += c - 'A' + 10;
      break;
    }
    ptr++;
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
static int RangeSort(const CRange *a, const CRange *b) {
  /* Keep the exact qsort callback signature for WASM indirect calls. */
  return (a->s > b->s) - (a->s < b->s);
}
static void *GetAvailRegion32(int64_t len) {
  int64_t poop_ant;
  // https://forums.freebsd.org/threads/how-to-get-virtual-memory-size-of-current-process-in-c-c.87022/
  // Thank God
  struct procstat *ps = procstat_open_sysctl();
  void *ret;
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
  qsort(ranges, vm_cnt, sizeof(CRange), &RangeSort);
  for (poop_ant = 0; poop_ant != vm_cnt + 1; poop_ant++) {
    if (ranges[poop_ant + 1].s - ranges[poop_ant].e >= len) {
      ret = ranges[poop_ant].e;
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
  void *last_gap_end = 0x10000;
  void *start;
  void *retv = NULL, *ptr;
  int fd = open("/proc/self/maps", O_RDONLY);
  if (fd == -1)
    return NULL;
  char buf[BUFSIZ];
  ssize_t n;
  while ((n = read(fd, buf, BUFSIZ)) > 0) {
    ssize_t pos = 0;
    while (pos < n) {
      char *ptr = buf + pos;
      start = Str2Ptr(ptr, &ptr);
      if (last_gap_end && start - last_gap_end >= len) {
        retv = last_gap_end;
        goto ret;
      }
      ++ptr;
      last_gap_end = Str2Ptr(ptr, &ptr);
      while (pos < n && buf[pos] != '\n')
        ++pos;
      ++pos;
    }
  }
ret:
  close(fd);
  return ((int64_t)retv + ps - 1) & ~(ps - 1);
}

#  endif // Linux
// AIWN: libnuma's get_mempolicy() is a Linux/x86_64 fast path only.  AArch64
// uses the native msync() fallback below, so cross builds need no numa
// headers, no libnuma and no stub library.
#  if defined(__linux__) && AIWN_ARCH_X86_64
#    include <numa.h>
#    include <numaif.h>
#  endif
int64_t IsValidPtr(char *chk) {
#  if AIWN_OS_BSD_WX || !defined(__linux__) || !AIWN_ARCH_X86_64
  static int64_t ps;
  int64_t mptr = chk;
  if (!ps)
    ps = sysconf(_SC_PAGESIZE);
  mptr &= ~(ps - 1);
  // https://renatocunha.com/2015/12/msync-pointer-validity/
  return -1 != msync(mptr, ps, MS_ASYNC);
#  else
  // 10%p faster
  return !get_mempolicy(0, 0, 0, chk, MPOL_F_ADDR);
#  endif
}
#endif // Posix

// Returns good region if good,else NULL and after is set how many bytes OOB
// Returns INVALID_PTR on error
void *BoundsCheck(void *ptr, int64_t *after) {
  if (!bc_enable)
    return INVALID_PTR;
  int64_t waste = 0;
  int64_t optr = ptr;
  ptr = ((int64_t)ptr) & ~7ll;
  if (after)
    *after = 0;
  // TOO big
  if ((int64_t)ptr > 1ll << 31)
    return ptr;
  while ((int64_t)ptr + waste >= 0) {
    if (bc_good_bitmap[(int64_t)(ptr + waste) / 8])
      break;
    waste -= 8;
  }
  if (!waste || (optr - (int64_t)(ptr + waste)) == 0)
    return ptr;
  if (after)
    *after = optr - (int64_t)(ptr + waste) - 8;
  return NULL;
}

int64_t WriteProtectMemCpy(char *dst, char *src, int64_t len) {
#if AIWN_OS_BSD_WX && !defined(USE_BYTECODE)
  CMemPair *mp = GetMemPairForPtrRX(dst);
  if (mp) {
    return (int64_t *)memcpy(mp->rw + (dst - mp->rx), src, len);
  }
#elif defined(__APPLE__) && !defined(USE_BYTECODE)
  int old = SetWriteNP(0);
  int64_t r = (int64_t)memcpy(dst, src, len);
  SetWriteNP(old);
  return r;
#else
  return (int64_t)memcpy(dst, src, len);
#endif
}

void *(MemGetWritePtr)(void *ptr) {
#if AIWN_OS_BSD_WX && !defined(USE_BYTECODE)
  CMemPair *mp = GetMemPairForPtrRX(ptr);
  if (!mp)
    return ptr;
  size_t off = (char *)ptr - mp->rx;
  return mp->rw + off;
#endif
  return ptr;
}
void *(MemGetExecPtr)(void *ptr) {
#if AIWN_OS_BSD_WX && !defined(USE_BYTECODE)
  CMemPair *mp = GetMemPairForPtrRW(ptr);
  if (!mp)
    return ptr;
  size_t off = (char *)ptr - mp->rw;
  return mp->rx + off;
#endif
  return ptr;
}
