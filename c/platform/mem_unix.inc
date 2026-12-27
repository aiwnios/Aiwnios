
/* ==== c/platform/mem_wasm.inc ==== */
#if AIWN_ARCH_WASM
// Platform memory backing for Emscripten/WebAssembly (malloc-backed page blocks).
/* WASM has no W^X: page blocks and the code heap stay readable/writable, and
   creation/clearing of the instruction cache is a no-op (the engine owns it). */
int SetWriteNP(int st) { return st; }

static CMemBlk *MemPagTaskAlloc(int64_t pags, CHeapCtrl *hc) {
  if (!hc)
    hc = Fs->heap;
  int64_t b;
  static int64_t ps = MEM_PAG_SIZE;
  CMemBlk *ret;
  b = (pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
  ret = malloc(b);
  if (!ret) {
    static int pag_oom_prints;
    if (pag_oom_prints++ < 8)
      fprintf(stderr, "AIWN PAG-OOM bytes=%lld pags=%lld mempages=%zu\n",
              (long long)b, (long long)pags,
              (size_t)__builtin_wasm_memory_size(0));
    return NULL;
  }
  memset(ret, 0, sizeof(CMemBlk));
  QueIns(&ret->base, hc->mem_blks.last);
  ret->pags = pags;
  hc->alloced_u8s += pags * MEM_PAG_SIZE;
  return ret;
}

static void MemPagTaskFree(CMemBlk *blk, CHeapCtrl *hc) {
  QueRem(&blk->base);
  hc->alloced_u8s -= blk->pags * MEM_PAG_SIZE;
  free(blk);
}
#elif defined(__HAIKU__)
// Platform memory backing for Haiku OS x86-64:
//   - Low-2 GiB (< 0x80000000) JIT code reservation using Haiku <OS.h> areas.
//   - W^X-safe twin RW/RX mappings via clone_area(), with set_area_protection()
//     toggling as a fallback if twin cloning is unavailable.
//   - Optional /dev/misc/aiwn_low2g ioctl client fallback when ASLR or VM
//     fragmentation prevents userspace B_EXACT_ADDRESS placement below 2 GiB.
#ifdef __HAIKU__

#  include <OS.h>
#  include <fcntl.h>
#  include <stdint.h>
#  include <stddef.h>
#  include <stdlib.h>
#  include <string.h>
#  include <sys/ioctl.h>
#  include <unistd.h>

#  define AIWN_HAIKU_LOW2G_BASE   ((uintptr_t)0x00100000ULL)
#  define AIWN_HAIKU_LOW2G_LIMIT  ((uintptr_t)0x80000000ULL)
#  define AIWN_HAIKU_LOW2G_DEVICE "/dev/misc/aiwn_low2g"
#  define AIWN_LOW2G_MAGIC        0x41495732u /* 'AIW2' */

/* Keep in sync with ports/haiku/low2g_driver/low2g_driver.c. */
#  define AIWN_LOW2G_IOCTL_ALLOC  0x41495701u
#  define AIWN_LOW2G_IOCTL_FREE   0x41495702u
#  define AIWN_LOW2G_IOCTL_INFO   0x41495703u

#  define AIWN_LOW2G_FLAG_DUAL_WX 0x00000001u
#  define AIWN_LOW2G_FLAG_EXEC    0x00000002u

typedef struct aiwn_low2g_alloc_req {
  uint32_t magic;
  uint32_t flags;
  uint64_t size;
  uint64_t max_addr;
  int32_t backing_area;
  int32_t reserved;
  uint64_t suggested_rx_addr;
  uint64_t actual_size;
} aiwn_low2g_alloc_req_t;

typedef struct aiwn_low2g_free_req {
  uint32_t magic;
  uint32_t reserved;
  int32_t backing_area;
  int32_t status;
} aiwn_low2g_free_req_t;

typedef struct aiwn_low2g_info_req {
  uint32_t magic;
  uint32_t version;
  uint64_t max_alloc_size;
  uint64_t active_bytes;
} aiwn_low2g_info_req_t;

typedef struct CHaikuRange {
  uintptr_t start;
  uintptr_t end;
} CHaikuRange;

typedef struct CHaikuMemPair {
  char *rx;
  char *rw;
  size_t len;
  area_id rx_area;
  area_id rw_area;
  area_id drv_backing_area; /* >= 0 when backed by /dev/misc/aiwn_low2g */
  int single_wx;            /* 1 if rw == rx and W^X uses set_area_protection */
} CHaikuMemPair;

static volatile int haiku_pairs_lock = 0;
static CHaikuMemPair *haiku_pairs_rx = NULL;
static CHaikuMemPair *haiku_pairs_rw = NULL;
static size_t haiku_pairs_count = 0;
static size_t haiku_pairs_cap = 0;
static int32_t haiku_single_wx_count = 0;
static int haiku_drv_fd = -2; /* -2 = unopened, -1 = unavailable */

static _Thread_local int64_t haiku_last_idx_rx = -1;
static _Thread_local int64_t haiku_last_idx_rw = -1;
static _Thread_local int haiku_write_protected = 1;

static inline void HaikuSpinLock(volatile int *lock) {
  while (__atomic_exchange_n(lock, 1, __ATOMIC_ACQUIRE) != 0) {
#  if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#  endif
  }
}

static inline void HaikuSpinUnlock(volatile int *lock) {
  __atomic_store_n(lock, 0, __ATOMIC_RELEASE);
}

static size_t HaikuPageSize(void) {
  static size_t ps = 0;
  if (!ps) {
    long sys_ps = sysconf(_SC_PAGESIZE);
    ps = (sys_ps > 0) ? (size_t)sys_ps : (size_t)B_PAGE_SIZE;
  }
  return ps;
}

static size_t HaikuRoundUpPage(size_t len) {
  size_t ps = HaikuPageSize();
  return (len + ps - 1) & ~(ps - 1);
}

#include "../aiwn_sort.h"

#define HAIKU_RANGE_LESS(a, b)                                                 \
  ((a).start < (b).start || ((a).start == (b).start && (a).end < (b).end))
AIWN_DEFINE_SORT(HaikuRangeSort, CHaikuRange, HAIKU_RANGE_LESS)

static void HaikuInsertPair(CHaikuMemPair *arr, size_t n,
                            const CHaikuMemPair *mp, int by_rw) {
  const char *key = by_rw ? mp->rw : mp->rx;
  size_t lo = 0, hi = n;
  while (lo < hi) {
    size_t mid = lo + ((hi - lo) >> 1);
    const char *cur = by_rw ? arr[mid].rw : arr[mid].rx;
    if (cur < key)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo < n)
    memmove(&arr[lo + 1], &arr[lo], (n - lo) * sizeof(*arr));
  arr[lo] = *mp;
}

/* Haiku's get_next_area_info() does not guarantee ascending address order, so
   snapshot and sort all team areas overlapping [LOW2G_BASE, LOW2G_LIMIT)
   before picking a free virtual address window for rel32 JIT code. */
static size_t HaikuCollectLow2gGaps(size_t len, CHaikuRange *gaps_out,
                                    size_t max_gaps) {
  CHaikuRange stack_used[256];
  CHaikuRange *used = stack_used;
  size_t used_cap = sizeof(stack_used) / sizeof(stack_used[0]);
  size_t used_cnt = 0;

  ssize_t cookie = 0;
  area_info info;
  while (get_next_area_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
    uintptr_t s = (uintptr_t)info.address;
    uintptr_t e = s + info.size;
    if (e <= AIWN_HAIKU_LOW2G_BASE || s >= AIWN_HAIKU_LOW2G_LIMIT)
      continue;
    if (s < AIWN_HAIKU_LOW2G_BASE)
      s = AIWN_HAIKU_LOW2G_BASE;
    if (e > AIWN_HAIKU_LOW2G_LIMIT)
      e = AIWN_HAIKU_LOW2G_LIMIT;
    if (used_cnt == used_cap) {
      size_t next_cap = used_cap * 2;
      CHaikuRange *next = (CHaikuRange *)malloc(next_cap * sizeof(*next));
      if (!next)
        break;
      memcpy(next, used, used_cnt * sizeof(*next));
      if (used != stack_used)
        free(used);
      used = next;
      used_cap = next_cap;
    }
    used[used_cnt].start = s;
    used[used_cnt].end = e;
    used_cnt++;
  }

  if (used_cnt > 1)
    HaikuRangeSort(used, used_cnt);

  size_t gap_cnt = 0;
  uintptr_t cursor = AIWN_HAIKU_LOW2G_BASE;
  for (size_t i = 0; i < used_cnt && gap_cnt < max_gaps; i++) {
    if (used[i].start > cursor) {
      uintptr_t avail = used[i].start - cursor;
      if (avail >= len) {
        gaps_out[gap_cnt].start = cursor;
        gaps_out[gap_cnt].end = used[i].start;
        gap_cnt++;
      }
    }
    if (used[i].end > cursor)
      cursor = used[i].end;
  }
  if (gap_cnt < max_gaps && cursor < AIWN_HAIKU_LOW2G_LIMIT &&
      (AIWN_HAIKU_LOW2G_LIMIT - cursor) >= len) {
    gaps_out[gap_cnt].start = cursor;
    gaps_out[gap_cnt].end = AIWN_HAIKU_LOW2G_LIMIT;
    gap_cnt++;
  }

  if (used != stack_used)
    free(used);
  return gap_cnt;
}

__attribute__((unused)) static void *GetAvailRegion32(int64_t len) {
  if (len <= 0)
    return NULL;
  size_t want = HaikuRoundUpPage((size_t)len);
  CHaikuRange gap;
  if (HaikuCollectLow2gGaps(want, &gap, 1) == 0)
    return NULL;
  return (void *)gap.start;
}

static int HaikuAddMemPair(const CHaikuMemPair *mp) {
  HaikuSpinLock(&haiku_pairs_lock);
  if (haiku_pairs_count == haiku_pairs_cap) {
    size_t next_cap = haiku_pairs_cap ? haiku_pairs_cap * 2 : 32;
    CHaikuMemPair *nrx = (CHaikuMemPair *)realloc(
        haiku_pairs_rx, next_cap * sizeof(CHaikuMemPair));
    if (!nrx) {
      HaikuSpinUnlock(&haiku_pairs_lock);
      return -1;
    }
    haiku_pairs_rx = nrx;
    CHaikuMemPair *nrw = (CHaikuMemPair *)realloc(
        haiku_pairs_rw, next_cap * sizeof(CHaikuMemPair));
    if (!nrw) {
      HaikuSpinUnlock(&haiku_pairs_lock);
      return -1;
    }
    haiku_pairs_rw = nrw;
    haiku_pairs_cap = next_cap;
  }
  HaikuInsertPair(haiku_pairs_rx, haiku_pairs_count, mp, 0);
  HaikuInsertPair(haiku_pairs_rw, haiku_pairs_count, mp, 1);
  haiku_pairs_count++;
  if (mp->single_wx)
    __atomic_fetch_add(&haiku_single_wx_count, 1, __ATOMIC_RELAXED);
  haiku_last_idx_rx = -1;
  haiku_last_idx_rw = -1;
  HaikuSpinUnlock(&haiku_pairs_lock);
  return 0;
}

static int HaikuLookupPair(const CHaikuMemPair *arr, size_t n, const char *ptr,
                           int by_rw, int64_t *cache_idx, CHaikuMemPair *out) {
  if (n == 0)
    return 0;
  int64_t cached = *cache_idx;
  if (cached >= 0 && (size_t)cached < n) {
    const CHaikuMemPair *c = &arr[cached];
    const char *base = by_rw ? c->rw : c->rx;
    if (ptr >= base && ptr < base + c->len) {
      if (out)
        *out = *c;
      return 1;
    }
  }
  size_t lo = 0, hi = n;
  while (lo < hi) {
    size_t mid = lo + ((hi - lo) >> 1);
    const CHaikuMemPair *c = &arr[mid];
    const char *base = by_rw ? c->rw : c->rx;
    if (ptr < base) {
      hi = mid;
    } else if (ptr >= base + c->len) {
      lo = mid + 1;
    } else {
      *cache_idx = (int64_t)mid;
      if (out)
        *out = *c;
      return 1;
    }
  }
  return 0;
}

static int HaikuFindPairByRX(const void *rx, CHaikuMemPair *out) {
  HaikuSpinLock(&haiku_pairs_lock);
  int found = HaikuLookupPair(haiku_pairs_rx, haiku_pairs_count,
                              (const char *)rx, 0, &haiku_last_idx_rx, out);
  HaikuSpinUnlock(&haiku_pairs_lock);
  return found;
}

static int HaikuFindPairByRW(const void *rw, CHaikuMemPair *out) {
  HaikuSpinLock(&haiku_pairs_lock);
  int found = HaikuLookupPair(haiku_pairs_rw, haiku_pairs_count,
                              (const char *)rw, 1, &haiku_last_idx_rw, out);
  HaikuSpinUnlock(&haiku_pairs_lock);
  return found;
}

static int HaikuRemovePairByRX(const void *rx, CHaikuMemPair *out) {
  HaikuSpinLock(&haiku_pairs_lock);
  int64_t tmp = -1;
  CHaikuMemPair found_pair;
  if (!HaikuLookupPair(haiku_pairs_rx, haiku_pairs_count, (const char *)rx, 0,
                       &tmp, &found_pair)) {
    HaikuSpinUnlock(&haiku_pairs_lock);
    return 0;
  }
  size_t idx = (size_t)tmp;
  if (idx + 1 < haiku_pairs_count) {
    memmove(&haiku_pairs_rx[idx], &haiku_pairs_rx[idx + 1],
            (haiku_pairs_count - idx - 1) * sizeof(CHaikuMemPair));
  }
  for (size_t i = 0; i < haiku_pairs_count; i++) {
    if (haiku_pairs_rw[i].rx == found_pair.rx &&
        haiku_pairs_rw[i].rw == found_pair.rw) {
      if (i + 1 < haiku_pairs_count) {
        memmove(&haiku_pairs_rw[i], &haiku_pairs_rw[i + 1],
                (haiku_pairs_count - i - 1) * sizeof(CHaikuMemPair));
      }
      break;
    }
  }
  haiku_pairs_count--;
  if (found_pair.single_wx)
    __atomic_fetch_sub(&haiku_single_wx_count, 1, __ATOMIC_RELAXED);
  haiku_last_idx_rx = -1;
  haiku_last_idx_rw = -1;
  HaikuSpinUnlock(&haiku_pairs_lock);
  if (out)
    *out = found_pair;
  return 1;
}

static int HaikuOpenLow2gDriverLocked(void) {
  if (haiku_drv_fd >= 0)
    return haiku_drv_fd;
  if (haiku_drv_fd == -1)
    return -1;
  int fd = open(AIWN_HAIKU_LOW2G_DEVICE, O_RDWR | O_CLOEXEC);
  haiku_drv_fd = (fd >= 0) ? fd : -1;
  return haiku_drv_fd;
}

static void HaikuReleaseDriverBacking(area_id backing_area) {
  if (backing_area < 0)
    return;
  HaikuSpinLock(&haiku_pairs_lock);
  int fd = haiku_drv_fd;
  HaikuSpinUnlock(&haiku_pairs_lock);
  if (fd >= 0) {
    aiwn_low2g_free_req_t req;
    memset(&req, 0, sizeof(req));
    req.magic = AIWN_LOW2G_MAGIC;
    req.backing_area = (int32_t)backing_area;
    (void)ioctl(fd, AIWN_LOW2G_IOCTL_FREE, &req, sizeof(req));
  }
}

/* Clone an existing backing area into a < 2 GiB virtual address using
   B_EXACT_ADDRESS across discovered free gaps, then B_BASE_ADDRESS bounded
   below 2 GiB. Never accepts an address >= 2 GiB. */
static area_id HaikuCloneLow2g(const char *name, area_id source_area, size_t len,
                               uint32 prot, void **addr_out) {
  CHaikuRange gaps[32];
  size_t ngaps = HaikuCollectLow2gGaps(len, gaps, 32);
  size_t ps = HaikuPageSize();

  for (size_t g = 0; g < ngaps; g++) {
    uintptr_t probe = gaps[g].start;
    for (int tries = 0; tries < 8 && probe + len <= gaps[g].end; tries++) {
      void *addr = (void *)probe;
      area_id id = clone_area(name, &addr, B_EXACT_ADDRESS, prot, source_area);
      if (id >= B_OK) {
        if ((uintptr_t)addr + len <= AIWN_HAIKU_LOW2G_LIMIT) {
          *addr_out = addr;
          return id;
        }
        delete_area(id);
      }
      probe += (len > ps * 16) ? ps * 16 : len;
    }
  }

  void *base_addr = (void *)AIWN_HAIKU_LOW2G_BASE;
  area_id id = clone_area(name, &base_addr, B_BASE_ADDRESS, prot, source_area);
  if (id >= B_OK) {
    if ((uintptr_t)base_addr + len <= AIWN_HAIKU_LOW2G_LIMIT) {
      *addr_out = base_addr;
      return id;
    }
    delete_area(id);
  }
  return B_NO_MEMORY;
}

static area_id HaikuCreateLow2g(const char *name, size_t len, uint32 prot,
                                void **addr_out) {
  CHaikuRange gaps[32];
  size_t ngaps = HaikuCollectLow2gGaps(len, gaps, 32);
  size_t ps = HaikuPageSize();

  for (size_t g = 0; g < ngaps; g++) {
    uintptr_t probe = gaps[g].start;
    for (int tries = 0; tries < 8 && probe + len <= gaps[g].end; tries++) {
      void *addr = (void *)probe;
      area_id id = create_area(name, &addr, B_EXACT_ADDRESS, len, B_NO_LOCK, prot);
      if (id >= B_OK) {
        if ((uintptr_t)addr + len <= AIWN_HAIKU_LOW2G_LIMIT) {
          *addr_out = addr;
          return id;
        }
        delete_area(id);
      }
      probe += (len > ps * 16) ? ps * 16 : len;
    }
  }

  void *base_addr = (void *)AIWN_HAIKU_LOW2G_BASE;
  area_id id = create_area(name, &base_addr, B_BASE_ADDRESS, len, B_NO_LOCK, prot);
  if (id >= B_OK) {
    if ((uintptr_t)base_addr + len <= AIWN_HAIKU_LOW2G_LIMIT) {
      *addr_out = base_addr;
      return id;
    }
    delete_area(id);
  }
  return B_NO_MEMORY;
}

static int HaikuAllocViaDriver(size_t len, CHaikuMemPair *out) {
  HaikuSpinLock(&haiku_pairs_lock);
  int fd = HaikuOpenLow2gDriverLocked();
  HaikuSpinUnlock(&haiku_pairs_lock);
  if (fd < 0)
    return -1;

  aiwn_low2g_alloc_req_t req;
  memset(&req, 0, sizeof(req));
  req.magic = AIWN_LOW2G_MAGIC;
  req.flags = AIWN_LOW2G_FLAG_DUAL_WX | AIWN_LOW2G_FLAG_EXEC;
  req.size = (uint64_t)len;
  req.max_addr = (uint64_t)AIWN_HAIKU_LOW2G_LIMIT;
  req.backing_area = -1;
  if (ioctl(fd, AIWN_LOW2G_IOCTL_ALLOC, &req, sizeof(req)) < 0 ||
      req.backing_area < 0) {
    return -1;
  }

  size_t actual = (req.actual_size >= len) ? (size_t)req.actual_size : len;
  void *rx_addr = (void *)(uintptr_t)req.suggested_rx_addr;
  area_id rx_area = B_ERROR;
  if (rx_addr && (uintptr_t)rx_addr + actual <= AIWN_HAIKU_LOW2G_LIMIT) {
    rx_area = clone_area("aiwn_drv_rx", &rx_addr, B_EXACT_ADDRESS,
                         B_READ_AREA | B_EXECUTE_AREA, (area_id)req.backing_area);
    if (rx_area >= B_OK &&
        (uintptr_t)rx_addr + actual > AIWN_HAIKU_LOW2G_LIMIT) {
      delete_area(rx_area);
      rx_area = B_ERROR;
    }
  }
  if (rx_area < B_OK) {
    rx_area = HaikuCloneLow2g("aiwn_drv_rx", (area_id)req.backing_area, actual,
                              B_READ_AREA | B_EXECUTE_AREA, &rx_addr);
  }
  if (rx_area < B_OK) {
    HaikuReleaseDriverBacking((area_id)req.backing_area);
    return -1;
  }

  void *rw_addr = NULL;
  area_id rw_area = clone_area("aiwn_drv_rw", &rw_addr, B_ANY_ADDRESS,
                               B_READ_AREA | B_WRITE_AREA,
                               (area_id)req.backing_area);
  if (rw_area < B_OK) {
    delete_area(rx_area);
    HaikuReleaseDriverBacking((area_id)req.backing_area);
    return -1;
  }

  out->rx = (char *)rx_addr;
  out->rw = (char *)rw_addr;
  out->len = actual;
  out->rx_area = rx_area;
  out->rw_area = rw_area;
  out->drv_backing_area = (area_id)req.backing_area;
  out->single_wx = 0;
  return 0;
}

/* Allocate a low-2 GiB W^X-safe code pair (RX < 2 GiB, RW alias anywhere).
   Falls back from pure userspace clone_area() to /dev/misc/aiwn_low2g, then to
   a single low-2 GiB area whose protection toggles via SetWriteNP(). */
__attribute__((unused)) static void *AiwnHaikuMapCodePair(size_t len,
                                                           void **rw_out) {
  if (!len)
    return NULL;
  len = HaikuRoundUpPage(len);
  CHaikuMemPair mp;
  memset(&mp, 0, sizeof(mp));
  mp.rx_area = -1;
  mp.rw_area = -1;
  mp.drv_backing_area = -1;

  /* 1. Strict W^X twin alias: RW area anywhere -> RX clone below 2 GiB. */
  void *rw_addr = NULL;
  area_id rw_area = create_area("aiwn_code_rw", &rw_addr, B_ANY_ADDRESS, len,
                                B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
  if (rw_area >= B_OK) {
    void *rx_addr = NULL;
    area_id rx_area = HaikuCloneLow2g("aiwn_code_rx", rw_area, len,
                                      B_READ_AREA | B_EXECUTE_AREA, &rx_addr);
    if (rx_area >= B_OK) {
      mp.rx = (char *)rx_addr;
      mp.rw = (char *)rw_addr;
      mp.len = len;
      mp.rx_area = rx_area;
      mp.rw_area = rw_area;
      goto record;
    }
    delete_area(rw_area);
  }

  /* 2. If Haiku requires source permissions to cover cloned protections, create
        the low-2 GiB area with R|W|X, clone an R|W alias, and immediately strip
        W from the RX alias so W^X holds for the lifetime of the code. */
  {
    void *rx_addr = NULL;
    area_id rx_area = HaikuCreateLow2g(
        "aiwn_code_rx", len, B_READ_AREA | B_WRITE_AREA | B_EXECUTE_AREA,
        &rx_addr);
    if (rx_area >= B_OK) {
      void *rw_alias = NULL;
      area_id rw_clone = clone_area("aiwn_code_rw", &rw_alias, B_ANY_ADDRESS,
                                    B_READ_AREA | B_WRITE_AREA, rx_area);
      if (rw_clone >= B_OK &&
          set_area_protection(rx_area, B_READ_AREA | B_EXECUTE_AREA) == B_OK) {
        mp.rx = (char *)rx_addr;
        mp.rw = (char *)rw_alias;
        mp.len = len;
        mp.rx_area = rx_area;
        mp.rw_area = rw_clone;
        goto record;
      }
      if (rw_clone >= B_OK)
        delete_area(rw_clone);
      delete_area(rx_area);
    }
  }

  /* 3. Kernel driver fallback when userspace ASLR/fragmentation blocks < 2 GiB. */
  if (HaikuAllocViaDriver(len, &mp) == 0)
    goto record;

  /* 4. Single-area < 2 GiB fallback using set_area_protection() W^X toggling. */
  {
    void *addr = NULL;
    area_id area = HaikuCreateLow2g("aiwn_code_wx", len,
                                    B_READ_AREA | B_WRITE_AREA, &addr);
    if (area < B_OK)
      return NULL;
    mp.rx = (char *)addr;
    mp.rw = (char *)addr;
    mp.len = len;
    mp.rx_area = area;
    mp.rw_area = area;
    mp.single_wx = 1;
  }

record:
  if (HaikuAddMemPair(&mp) != 0) {
    if (mp.rx_area >= 0)
      delete_area(mp.rx_area);
    if (mp.rw_area >= 0 && mp.rw_area != mp.rx_area)
      delete_area(mp.rw_area);
    HaikuReleaseDriverBacking(mp.drv_backing_area);
    return NULL;
  }
  if (rw_out)
    *rw_out = mp.rw;
  return mp.rx;
}

__attribute__((unused)) static void AiwnHaikuUnmapCodePair(void *exec,
                                                           size_t len) {
  (void)len;
  CHaikuMemPair mp;
  if (!HaikuRemovePairByRX(exec, &mp)) {
    area_id id = area_for(exec);
    if (id >= B_OK)
      delete_area(id);
    return;
  }
  if (mp.rx_area >= 0)
    delete_area(mp.rx_area);
  if (mp.rw_area >= 0 && mp.rw_area != mp.rx_area)
    delete_area(mp.rw_area);
  HaikuReleaseDriverBacking(mp.drv_backing_area);
}

__attribute__((unused)) static void *AiwnHaikuAllocDataArea(size_t len) {
  if (!len)
    return NULL;
  len = HaikuRoundUpPage(len);
  void *addr = NULL;
  area_id id = create_area("aiwn_data", &addr, B_ANY_ADDRESS, len, B_NO_LOCK,
                           B_READ_AREA | B_WRITE_AREA);
  if (id < B_OK)
    return NULL;
  return addr;
}

__attribute__((unused)) static void AiwnHaikuFreeArea(void *addr, size_t len) {
  (void)len;
  if (!addr)
    return;
  area_id id = area_for(addr);
  if (id >= B_OK)
    delete_area(id);
}

__attribute__((unused)) static void *AiwnHaikuGetWritePtr(void *ptr) {
  CHaikuMemPair mp;
  if (!HaikuFindPairByRX(ptr, &mp))
    return ptr;
  return mp.rw + ((char *)ptr - mp.rx);
}

__attribute__((unused)) static void *AiwnHaikuGetExecPtr(void *ptr) {
  CHaikuMemPair mp;
  if (!HaikuFindPairByRW(ptr, &mp))
    return ptr;
  return mp.rx + ((char *)ptr - mp.rw);
}

int AiwnCodePatchSafeInPlace(const void *rx) {
  CHaikuMemPair mp;
  if (!HaikuFindPairByRX(rx, &mp))
    return 0;
  /* Single-WX areas alias rx==rw and only become writable by removing execute
   * permission from every code area; concurrent execution would fault, so
   * live-code patching must not use that fallback. */
  return !mp.single_wx;
}

int SetWriteNP(int st) {
  int old = haiku_write_protected;
  int next = st ? 1 : 0;
  haiku_write_protected = next;
  if (__atomic_load_n(&haiku_single_wx_count, __ATOMIC_RELAXED) == 0)
    return old;

  uint32 prot =
      next ? (B_READ_AREA | B_EXECUTE_AREA) : (B_READ_AREA | B_WRITE_AREA);
  HaikuSpinLock(&haiku_pairs_lock);
  for (size_t i = 0; i < haiku_pairs_count; i++) {
    if (haiku_pairs_rx[i].single_wx && haiku_pairs_rx[i].rx_area >= B_OK)
      set_area_protection(haiku_pairs_rx[i].rx_area, prot);
  }
  HaikuSpinUnlock(&haiku_pairs_lock);
  return old;
}

int64_t IsValidPtr(char *chk) {
  if ((uintptr_t)chk < 0x1000u)
    return 0;
  return area_for((void *)chk) >= B_OK;
}

void *AiwnMapCodePair(size_t len, void **rw_out) {
  return AiwnHaikuMapCodePair(len, rw_out);
}

void AiwnUnmapCodePair(void *exec, size_t len) {
  AiwnHaikuUnmapCodePair(exec, len);
}

#endif /* __HAIKU__ */
#else /* POSIX */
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
#endif /* POSIX */
