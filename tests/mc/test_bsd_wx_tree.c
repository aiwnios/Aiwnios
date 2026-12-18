#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* ---- Lightweight Aiwnios + BSD shims so mem_bsd_wx.inc runs natively on Linux ---- */

#ifndef AIWN_OS_OPENBSD
#  define AIWN_OS_OPENBSD 1
#endif
#ifndef AIWN_OS_NETBSD
#  define AIWN_OS_NETBSD 0
#endif
#define AIWN_OS_BSD_WX (AIWN_OS_OPENBSD || AIWN_OS_NETBSD)

#define MEM_PAG_BITS 12
#define MEM_PAG_SIZE (1 << MEM_PAG_BITS)

typedef struct CQue {
  struct CQue *next, *last;
} CQue;

static inline void QueInit(CQue *q) { q->next = q->last = q; }
static inline void QueIns(CQue *elem, CQue *pred) {
  CQue *succ = pred->next;
  elem->next = succ;
  elem->last = pred;
  pred->next = elem;
  succ->last = elem;
}
static inline void QueRem(CQue *elem) {
  CQue *pred = elem->last;
  CQue *succ = elem->next;
  pred->next = succ;
  succ->last = pred;
}

typedef struct CBuddyPair {
  int64_t offset_l, offset_r;
  struct CBuddyPair *left, *right;
  char occupied, partial;
} CBuddyPair;

typedef struct CHeapCtrl {
  int32_t is_code_heap;
  int64_t alloced_u8s;
  CQue mem_blks;
  int code_shm_fd;
  CBuddyPair *buddies;
} CHeapCtrl;

typedef struct CMemBlk {
  CQue base;
  int64_t pags;
  void *rx;
  void *rw;
  int64_t shm_pag;
  void *slab;
  int64_t order;
} CMemBlk;

typedef struct TestTask {
  CHeapCtrl *heap;
} TestTask;

static _Thread_local TestTask test_task_tls;
#define Fs (&test_task_tls)

static int64_t bc_enable = 0;
static inline CMemBlk *bc_arena_alloc(int64_t pags, CHeapCtrl *hc) {
  (void)pags;
  (void)hc;
  return NULL;
}

#if AIWN_OS_OPENBSD
static inline int64_t LBts(int64_t *p, int64_t bit) {
  uint64_t mask = 1ull << (uint64_t)bit;
  uint64_t old = __atomic_fetch_or((uint64_t *)p, mask, __ATOMIC_SEQ_CST);
  return (old & mask) != 0;
}

static inline int64_t LBtr(int64_t *p, int64_t bit) {
  uint64_t mask = 1ull << (uint64_t)bit;
  uint64_t old = __atomic_fetch_and((uint64_t *)p, ~mask, __ATOMIC_SEQ_CST);
  return (old & mask) != 0;
}
#endif

#define PAUSE __asm__ volatile("" ::: "memory")

#if AIWN_OS_OPENBSD
static void *mquery(void *addr, size_t len, int prot, int flags, int fd,
                    off_t off) {
  (void)prot;
  (void)flags;
  (void)fd;
  (void)off;
  return mmap(addr, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}
static int shm_mkstemp(char *tmpl) { return mkstemp(tmpl); }
#  define shm_unlink(path) unlink(path)
#elif AIWN_OS_NETBSD
/* NetBSD PROT_MPROTECT + mremap(MAP_REMAPDUP) twin-mapping shim on Linux:
 * back each anonymous mapping with a temporary unlinked file so mremap
 * creates a genuine second virtual alias to the same physical pages. */
#  define PROT_MPROTECT(p) (p)
#  define MAP_REMAPDUP 0x0040
#  define MAP_TRYFIXED 0
typedef struct NetBsdShimRec {
  void *base;
  size_t len;
  int fd;
} NetBsdShimRec;
static NetBsdShimRec nbsd_recs[2048];
static int nbsd_rec_cnt = 0;
static pthread_mutex_t nbsd_mu = PTHREAD_MUTEX_INITIALIZER;
static void *nbsd_mmap(void *addr, size_t len, int prot, int flags, int fd,
                       off_t off) {
  if (fd == -1 && (flags & MAP_ANONYMOUS)) {
    char tmpl[] = "/tmp/aiwn_nbsd_wx_XXXXXX";
    int sfd = mkstemp(tmpl);
    if (sfd < 0)
      return MAP_FAILED;
    unlink(tmpl);
    if (ftruncate(sfd, (off_t)len) != 0) {
      close(sfd);
      return MAP_FAILED;
    }
    void *p = mmap(addr, len, prot, MAP_SHARED, sfd, 0);
    if (p == MAP_FAILED) {
      close(sfd);
      return MAP_FAILED;
    }
    pthread_mutex_lock(&nbsd_mu);
    if (nbsd_rec_cnt < 2048) {
      nbsd_recs[nbsd_rec_cnt].base = p;
      nbsd_recs[nbsd_rec_cnt].len = len;
      nbsd_recs[nbsd_rec_cnt].fd = sfd;
      nbsd_rec_cnt++;
    } else {
      close(sfd);
    }
    pthread_mutex_unlock(&nbsd_mu);
    return p;
  }
  return mmap(addr, len, prot, flags, fd, off);
}
static void *nbsd_mremap(void *old_addr, size_t old_size, void *new_addr,
                         size_t new_size, int flags) {
  (void)old_size;
  (void)new_addr;
  if (!(flags & MAP_REMAPDUP))
    return MAP_FAILED;
  int sfd = -1;
  pthread_mutex_lock(&nbsd_mu);
  for (int i = 0; i < nbsd_rec_cnt; i++) {
    if (nbsd_recs[i].base == old_addr) {
      sfd = nbsd_recs[i].fd;
      break;
    }
  }
  pthread_mutex_unlock(&nbsd_mu);
  if (sfd < 0)
    return MAP_FAILED;
  return mmap(NULL, new_size, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
}
#  define mmap nbsd_mmap
#  define mremap nbsd_mremap
#endif

#include "../../c/platform/mem_bsd_wx.inc"

/* Mirror c/mem.c translation entrypoints directly for end-to-end verification. */
static int64_t test_WriteProtectMemCpy(char *dst, const char *src, int64_t len) {
  CMemPair mp;
  if (FindMemPairForPtrRX(dst, &mp))
    return (int64_t)(uintptr_t)memcpy(mp.rw + (dst - mp.rx), src, (size_t)len);
  return (int64_t)(uintptr_t)memcpy(dst, src, (size_t)len);
}

static void *test_MemGetWritePtr(void *ptr) {
  CMemPair mp;
  if (!FindMemPairForPtrRX(ptr, &mp))
    return ptr;
  return mp.rw + ((char *)ptr - mp.rx);
}

static void *test_MemGetExecPtr(void *ptr) {
  CMemPair mp;
  if (!FindMemPairForPtrRW(ptr, &mp))
    return ptr;
  return mp.rx + ((char *)ptr - mp.rw);
}

/* ---- Helpers & B-tree structural invariant checker ---- */

static uint64_t prng_next(uint64_t *state) {
  uint64_t x = *state;
  x ^= x >> 12;
  x ^= x << 25;
  x ^= x >> 27;
  *state = x;
  return x * 0x2545F4914F6CDD1DULL;
}

static double elapsed_ns(struct timespec a, struct timespec b) {
  return (double)(b.tv_sec - a.tv_sec) * 1e9 + (double)(b.tv_nsec - a.tv_nsec);
}

static size_t verify_bt_subtree(const WxBTree *t, int32_t node_idx, int depth,
                                int *leaf_depth, int has_lo, uintptr_t lo_key,
                                int has_hi, uintptr_t hi_key, int is_rw) {
  assert(node_idx >= 0 && node_idx < t->alloc_hi);
  const WxBTreeNode *n = &t->nodes[node_idx];
  if (node_idx == t->root) {
    assert(n->count >= 1 && n->count <= WX_BT_MAX_KEYS);
  } else {
    assert(n->count >= WX_BT_MIN_KEYS && n->count <= WX_BT_MAX_KEYS);
  }

  for (int i = 0; i < (int)n->count; i++) {
    uintptr_t s = n->start[i];
    uintptr_t l = n->len[i];
    uint32_t pidx = n->pair_idx[i];
    assert(l > 0);
    assert(pidx < (uint32_t)wx_pairs_hi);
    assert(wx_pairs[pidx].len == l);
    assert((is_rw ? wx_pairs[pidx].rw : wx_pairs[pidx].rx) == s);
    if (has_lo)
      assert(s > lo_key);
    if (has_hi)
      assert(s < hi_key);
    if (i > 0)
      assert(n->start[i - 1] < s);
  }

  if (n->is_leaf) {
    if (*leaf_depth < 0)
      *leaf_depth = depth;
    else
      assert(*leaf_depth == depth);
    return (size_t)n->count;
  }

  size_t total = (size_t)n->count;
  for (int i = 0; i <= (int)n->count; i++) {
    int c_has_lo = (i > 0) ? 1 : has_lo;
    uintptr_t c_lo = (i > 0) ? n->start[i - 1] : lo_key;
    int c_has_hi = (i < (int)n->count) ? 1 : has_hi;
    uintptr_t c_hi = (i < (int)n->count) ? n->start[i] : hi_key;
    total += verify_bt_subtree(t, n->child[i], depth + 1, leaf_depth, c_has_lo,
                               c_lo, c_has_hi, c_hi, is_rw);
  }
  return total;
}

static void verify_all_invariants(uint64_t expected_count) {
  wx_pair_lock_acquire();
  assert(wx_active_count == expected_count);
  if (expected_count == 0) {
    assert(wx_rx_tree.root == -1 && wx_rx_tree.height == 0);
    assert(wx_rw_tree.root == -1 && wx_rw_tree.height == 0);
  } else {
    int rx_ld = -1, rw_ld = -1;
    size_t rx_n = verify_bt_subtree(&wx_rx_tree, wx_rx_tree.root, 1, &rx_ld, 0,
                                    0, 0, 0, 0);
    size_t rw_n = verify_bt_subtree(&wx_rw_tree, wx_rw_tree.root, 1, &rw_ld, 0,
                                    0, 0, 0, 1);
    assert(rx_ld == wx_rx_tree.height);
    assert(rw_ld == wx_rw_tree.height);
    assert(rx_n == expected_count);
    assert(rw_n == expected_count);
  }
  wx_pair_lock_release();
}

/* Verify in /proc/self/maps that no mapping covering addr has both 'w' and 'x'. */
static void assert_proc_maps_wx(void *addr, char expect_w, char expect_x) {
  FILE *f = fopen("/proc/self/maps", "r");
  if (!f)
    return;
  uintptr_t target = (uintptr_t)addr;
  char line[512];
  int found = 0;
  while (fgets(line, sizeof(line), f)) {
    unsigned long long lo = 0, hi = 0;
    char perms[8] = {0};
    if (sscanf(line, "%llx-%llx %7s", &lo, &hi, perms) == 3) {
      if (target >= (uintptr_t)lo && target < (uintptr_t)hi) {
        assert(perms[0] == 'r');
        assert(perms[1] == expect_w);
        assert(perms[2] == expect_x);
        assert(!(perms[1] == 'w' && perms[2] == 'x'));
        found = 1;
        break;
      }
    }
  }
  fclose(f);
  assert(found);
}

/* ---- Test 1: Real Linux W^X Dual-Mapping & Allocator Integration ---- */

static void test_real_wx_dual_mappings(void) {
  size_t sizes[4] = {4096, 8192, 16384, 65536};
  void *rxs[4] = {0};
  void *rws[4] = {0};

  for (int i = 0; i < 4; i++) {
    rxs[i] = AiwnMapCodePair(sizes[i], &rws[i]);
    assert(rxs[i] != NULL && rws[i] != NULL);
    assert(rxs[i] != rws[i]);

    /* W^X check on actual kernel VMAs */
    assert_proc_maps_wx(rxs[i], '-', 'x');
    assert_proc_maps_wx(rws[i], 'w', '-');

    assert(test_MemGetWritePtr(rxs[i]) == rws[i]);
    assert(test_MemGetExecPtr(rws[i]) == rxs[i]);
    assert(test_MemGetWritePtr((char *)rxs[i] + 123) == (char *)rws[i] + 123);
    assert(test_MemGetExecPtr((char *)rws[i] + 123) == (char *)rxs[i] + 123);

    uint8_t pat[32];
    for (int j = 0; j < 32; j++)
      pat[j] = (uint8_t)(0xA0 + i * 17 + j);
    test_WriteProtectMemCpy((char *)rxs[i] + 64, (const char *)pat, sizeof(pat));
    assert(memcmp((char *)rxs[i] + 64, pat, sizeof(pat)) == 0);
  }

  /* Non-pair fallback must return identity and copy directly. */
  char stack_buf[16] = {0};
  const char msg[16] = "hello-wx-test!!";
  assert(test_MemGetWritePtr(stack_buf) == stack_buf);
  assert(test_MemGetExecPtr(stack_buf) == stack_buf);
  test_WriteProtectMemCpy(stack_buf, msg, sizeof(msg));
  assert(memcmp(stack_buf, msg, sizeof(msg)) == 0);

  for (int i = 0; i < 4; i++) {
    AiwnUnmapCodePair(rxs[i], sizes[i]);
    CMemPair mp;
    assert(FindMemPairForPtrRX(rxs[i], &mp) == 0);
    assert(FindMemPairForPtrRW(rws[i], &mp) == 0);
  }

  /* Exercise MemPagTaskAlloc + OBSD_SexyDelShm on OpenBSD code heap path. */
  CHeapCtrl hc;
  memset(&hc, 0, sizeof(hc));
  hc.is_code_heap = 1;
  QueInit(&hc.mem_blks);
  hc.buddies = calloc(1, sizeof(CBuddyPair));
  assert(hc.buddies != NULL);
  hc.buddies->offset_r = (1ul << 31) / 2;

  CMemBlk *rx_blk = MemPagTaskAlloc(4, &hc);
  assert(rx_blk != NULL);
  CMemBlk *rw_blk = (CMemBlk *)test_MemGetWritePtr(rx_blk);
  assert(rw_blk != (void *)rx_blk);
  assert(rw_blk->rx == rx_blk);
  assert(rw_blk->rw == rw_blk);
  assert(test_MemGetExecPtr(rw_blk) == rx_blk);
  assert_proc_maps_wx(rx_blk, '-', 'x');
  assert_proc_maps_wx(rw_blk, 'w', '-');

  size_t ps = (size_t)sysconf(_SC_PAGESIZE);
  size_t map_b = (4 * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
  QueRem(&rw_blk->base);
#if AIWN_OS_OPENBSD
  OBSD_SexyDelShm(&hc, rx_blk);
  munmap(rw_blk, map_b);
  munmap(rx_blk, map_b);
  if (hc.code_shm_fd > 0)
    close(hc.code_shm_fd);
  OBSD_SexyBuddyDel0(hc.buddies);
#elif AIWN_OS_NETBSD
  {
    CMemPair mp;
    assert(RemoveMemPairByRX(rx_blk, &mp));
    munmap(rw_blk, map_b);
    munmap(rx_blk, map_b);
    free(hc.buddies);
  }
#endif

  verify_all_invariants(0);
  printf("[PASS] Test 1: Real W^X dual mappings & MemPagTaskAlloc/DelShm\n");
}

/* ---- Test 2: Adjacent Interval Boundary Stress ---- */

static void test_adjacent_boundaries(void) {
  enum { N = 512 };
  uintptr_t rx_bases[N], rw_bases[N], lens[N];
  int fds[N];
  uintptr_t rx_cur = 0x10000000ULL;
  uintptr_t rw_cur = 0x20000000ULL;

  for (int i = 0; i < N; i++) {
    uintptr_t sz = (uintptr_t)(4096u * (1u + (unsigned)(i % 5)));
    rx_bases[i] = rx_cur;
    rw_bases[i] = rw_cur;
    lens[i] = sz;
    fds[i] = 100 + i;
    rx_cur += sz;
    rw_cur += sz;
    AddMemPair((void *)rw_bases[i], (void *)rx_bases[i], (int64_t)sz, fds[i]);
  }
  verify_all_invariants(N);

  CMemPair mp;
  assert(FindMemPairForPtrRX((void *)(rx_bases[0] - 1), &mp) == 0);
  assert(FindMemPairForPtrRX((void *)rx_cur, &mp) == 0);
  assert(FindMemPairForPtrRW((void *)(rw_bases[0] - 1), &mp) == 0);
  assert(FindMemPairForPtrRW((void *)rw_cur, &mp) == 0);

  for (int i = 0; i < N; i++) {
    uintptr_t probes[4] = {0, 1, lens[i] / 2, lens[i] - 1};
    for (int p = 0; p < 4; p++) {
      assert(FindMemPairForPtrRX((void *)(rx_bases[i] + probes[p]), &mp) == 1);
      assert((uintptr_t)mp.rx == rx_bases[i] &&
             (uintptr_t)mp.rw == rw_bases[i] && mp.len == (int64_t)lens[i] &&
             mp.fd == fds[i]);

      assert(FindMemPairForPtrRW((void *)(rw_bases[i] + probes[p]), &mp) == 1);
      assert((uintptr_t)mp.rx == rx_bases[i] &&
             (uintptr_t)mp.rw == rw_bases[i] && mp.len == (int64_t)lens[i] &&
             mp.fd == fds[i]);
    }
  }

  /* Remove odd indices, check gaps vs remaining even intervals. */
  for (int i = 1; i < N; i += 2) {
    assert(RemoveMemPairByRX((void *)(rx_bases[i] + lens[i] / 2), &mp) == 1);
    assert((uintptr_t)mp.rx == rx_bases[i] &&
           (uintptr_t)mp.rw == rw_bases[i]);
  }
  verify_all_invariants(N / 2);

  for (int i = 0; i < N; i++) {
    int alive = (i % 2) == 0;
    assert(FindMemPairForPtrRX((void *)rx_bases[i], &mp) == alive);
    assert(FindMemPairForPtrRW((void *)(rw_bases[i] + lens[i] - 1), &mp) ==
           alive);
  }

  for (int i = 0; i < N; i += 2)
    assert(RemoveMemPairByRX((void *)rx_bases[i], NULL) == 1);
  verify_all_invariants(0);
  printf("[PASS] Test 2: 512 contiguous adjacent boundary intervals\n");
}

/* ---- Test 3: 20,000+ Randomized Operations vs Reference Oracle ---- */

typedef struct OraclePair {
  uintptr_t rx;
  uintptr_t rw;
  uintptr_t len;
  int fd;
} OraclePair;

static int oracle_overlaps(const OraclePair *arr, size_t n, uintptr_t rx,
                           uintptr_t rw, uintptr_t len) {
  for (size_t i = 0; i < n; i++) {
    if (rx < arr[i].rx + arr[i].len && arr[i].rx < rx + len)
      return 1;
    if (rw < arr[i].rw + arr[i].len && arr[i].rw < rw + len)
      return 1;
  }
  return 0;
}

static int oracle_find_rx(const OraclePair *arr, size_t n, uintptr_t addr,
                          OraclePair *out) {
  for (size_t i = 0; i < n; i++) {
    if (addr >= arr[i].rx && (addr - arr[i].rx) < arr[i].len) {
      if (out)
        *out = arr[i];
      return 1;
    }
  }
  return 0;
}

static int oracle_find_rw(const OraclePair *arr, size_t n, uintptr_t addr,
                          OraclePair *out) {
  for (size_t i = 0; i < n; i++) {
    if (addr >= arr[i].rw && (addr - arr[i].rw) < arr[i].len) {
      if (out)
        *out = arr[i];
      return 1;
    }
  }
  return 0;
}

static void test_randomized_oracle(void) {
  enum { OPS = 20000, MAX_LIVE = 2048 };
  OraclePair *oracle = calloc(MAX_LIVE, sizeof(OraclePair));
  assert(oracle != NULL);
  size_t live = 0;
  uint64_t rng = 0xDEADBEEFCAFEBABEULL;
  uint64_t inserts = 0, rx_lookups = 0, rw_lookups = 0, removes = 0;

  for (int step = 0; step < OPS; step++) {
    uint64_t r = prng_next(&rng);
    int op = (int)(r % 100);

    /* Phase bias: grow first, churn middle, drain near end */
    if (step < 1000 && live < 400)
      op = 0;
    else if (step >= OPS - 1000 && live > 0)
      op = 90;

    if (op < 35 && live < MAX_LIVE) {
      /* Insert either disjoint random interval or adjacent to an existing one */
      uintptr_t rx = 0, rw = 0, len = 0;
      int placed = 0;
      if (live > 0 && (r & 0x100)) {
        size_t base_i = (size_t)(prng_next(&rng) % live);
        rx = oracle[base_i].rx + oracle[base_i].len;
        rw = oracle[base_i].rw + oracle[base_i].len;
        len = (uintptr_t)(4096u * (1u + (unsigned)(prng_next(&rng) % 8)));
        if (rx > 0x10000 && rw > 0x10000 &&
            !oracle_overlaps(oracle, live, rx, rw, len)) {
          placed = 1;
        }
      }
      if (!placed) {
        for (int tries = 0; tries < 16; tries++) {
          uint64_t a = prng_next(&rng) & 0x7FFFFFFFULL;
          uint64_t b = prng_next(&rng) & 0x7FFFFFFFULL;
          rx = 0x100000000ULL + (a & ~0xFFFULL);
          rw = 0x200000000ULL + (b & ~0xFFFULL);
          len = (uintptr_t)(4096u * (1u + (unsigned)(prng_next(&rng) % 16)));
          if (!oracle_overlaps(oracle, live, rx, rw, len)) {
            placed = 1;
            break;
          }
        }
      }
      if (placed) {
        int fd = (int)(step & 0x7FFF);
        AddMemPair((void *)rw, (void *)rx, (int64_t)len, fd);
        oracle[live++] = (OraclePair){rx, rw, len, fd};
        inserts++;
      }
    } else if (op < 60) {
      /* RX lookup (hit, partial offset, boundary, or miss) */
      uintptr_t q = 0x100000000ULL + (prng_next(&rng) & 0x7FFFFFFFULL);
      if (live > 0 && (r & 0x200) == 0) {
        size_t idx = (size_t)(prng_next(&rng) % live);
        uint64_t mode = prng_next(&rng) % 5;
        if (mode == 0)
          q = oracle[idx].rx;
        else if (mode == 1)
          q = oracle[idx].rx + oracle[idx].len - 1;
        else if (mode == 2)
          q = oracle[idx].rx + (prng_next(&rng) % oracle[idx].len);
        else if (mode == 3)
          q = oracle[idx].rx + oracle[idx].len;
        else
          q = oracle[idx].rx - 1;
      }
      OraclePair exp = {0};
      int exp_hit = oracle_find_rx(oracle, live, q, &exp);
      CMemPair got = {0};
      int got_hit = FindMemPairForPtrRX((void *)q, &got);
      assert(got_hit == exp_hit);
      if (exp_hit) {
        assert((uintptr_t)got.rx == exp.rx);
        assert((uintptr_t)got.rw == exp.rw);
        assert((uintptr_t)got.len == exp.len);
        assert(got.fd == exp.fd);
      }
      if ((step & 7) == 0)
        assert(FindMemPairForPtrRX((void *)q, NULL) == exp_hit);
      rx_lookups++;
    } else if (op < 85) {
      /* RW lookup (hit, partial offset, boundary, or miss) */
      uintptr_t q = 0x200000000ULL + (prng_next(&rng) & 0x7FFFFFFFULL);
      if (live > 0 && (r & 0x200) == 0) {
        size_t idx = (size_t)(prng_next(&rng) % live);
        uint64_t mode = prng_next(&rng) % 5;
        if (mode == 0)
          q = oracle[idx].rw;
        else if (mode == 1)
          q = oracle[idx].rw + oracle[idx].len - 1;
        else if (mode == 2)
          q = oracle[idx].rw + (prng_next(&rng) % oracle[idx].len);
        else if (mode == 3)
          q = oracle[idx].rw + oracle[idx].len;
        else
          q = oracle[idx].rw - 1;
      }
      OraclePair exp = {0};
      int exp_hit = oracle_find_rw(oracle, live, q, &exp);
      CMemPair got = {0};
      int got_hit = FindMemPairForPtrRW((void *)q, &got);
      assert(got_hit == exp_hit);
      if (exp_hit) {
        assert((uintptr_t)got.rx == exp.rx);
        assert((uintptr_t)got.rw == exp.rw);
        assert((uintptr_t)got.len == exp.len);
        assert(got.fd == exp.fd);
      }
      if ((step & 7) == 0)
        assert(FindMemPairForPtrRW((void *)q, NULL) == exp_hit);
      rw_lookups++;
    } else {
      /* Remove by RX (base or partial offset) or miss */
      uintptr_t q = 0x100000000ULL + (prng_next(&rng) & 0x7FFFFFFFULL);
      size_t rm_idx = (size_t)-1;
      if (live > 0 && (r & 0x400) == 0) {
        rm_idx = (size_t)(prng_next(&rng) % live);
        q = oracle[rm_idx].rx + (prng_next(&rng) % oracle[rm_idx].len);
      } else {
        for (size_t i = 0; i < live; i++) {
          if (q >= oracle[i].rx && (q - oracle[i].rx) < oracle[i].len) {
            rm_idx = i;
            break;
          }
        }
      }
      CMemPair got = {0};
      int got_rm = RemoveMemPairByRX((void *)q, &got);
      if (rm_idx != (size_t)-1) {
        assert(got_rm == 1);
        assert((uintptr_t)got.rx == oracle[rm_idx].rx);
        assert((uintptr_t)got.rw == oracle[rm_idx].rw);
        assert((uintptr_t)got.len == oracle[rm_idx].len);
        assert(got.fd == oracle[rm_idx].fd);
        /* Verify immediate L1 + L2 invalidation */
        assert(FindMemPairForPtrRX((void *)q, NULL) == 0);
        assert(FindMemPairForPtrRW((void *)oracle[rm_idx].rw, NULL) == 0);
        oracle[rm_idx] = oracle[--live];
      } else {
        assert(got_rm == 0);
      }
      removes++;
    }

    if ((step % 250) == 0)
      verify_all_invariants(live);
  }

  while (live > 0) {
    assert(RemoveMemPairByRX((void *)oracle[live - 1].rx, NULL) == 1);
    live--;
  }
  verify_all_invariants(0);
  free(oracle);

  printf("[PASS] Test 3: %d randomized ops vs oracle "
         "(ins=%" PRIu64 ", rx=%" PRIu64 ", rw=%" PRIu64 ", rm=%" PRIu64 ")\n",
         OPS, inserts, rx_lookups, rw_lookups, removes);
}

/* ---- Test 4: Multi-Threaded Concurrent Readers + Mutators ---- */

enum { MT_PINNED = 256, MT_CHURN_PER_MUT = 512, MT_READER_ITERS = 60000 };

typedef struct MtCtx {
  int start_flag;
  uintptr_t pinned_rx[MT_PINNED];
  uintptr_t pinned_rw[MT_PINNED];
  uintptr_t pinned_len[MT_PINNED];
} MtCtx;

typedef struct MtWorkerArg {
  MtCtx *ctx;
  int tid;
  uint64_t ops_done;
} MtWorkerArg;

static uintptr_t mt_expected_rw_from_rx(uintptr_t rx) {
  return rx + 0x100000000ULL;
}

static void *mt_reader_fn(void *arg) {
  MtWorkerArg *w = (MtWorkerArg *)arg;
  MtCtx *c = w->ctx;
  uint64_t rng = 0x9E3779B97F4A7C15ULL ^ (uint64_t)(w->tid + 1) * 0x10001ULL;

  while (!__atomic_load_n(&c->start_flag, __ATOMIC_ACQUIRE))
    ;

  for (int i = 0; i < MT_READER_ITERS; i++) {
    uint64_t r = prng_next(&rng);
    CMemPair mp = {0};
    if ((r & 3u) < 2u) {
      /* Pinned range: must ALWAYS succeed with exact match */
      size_t idx = (size_t)(r % MT_PINNED);
      uintptr_t off = (uintptr_t)((r >> 16) % c->pinned_len[idx]);
      if (r & 1u) {
        assert(FindMemPairForPtrRX((void *)(c->pinned_rx[idx] + off), &mp) ==
               1);
      } else {
        assert(FindMemPairForPtrRW((void *)(c->pinned_rw[idx] + off), &mp) ==
               1);
      }
      assert((uintptr_t)mp.rx == c->pinned_rx[idx]);
      assert((uintptr_t)mp.rw == c->pinned_rw[idx]);
      assert((uintptr_t)mp.len == c->pinned_len[idx]);
      assert(mp.fd == (int)(1000 + idx));
    } else if ((r & 3u) == 2u) {
      /* Dynamic churn range: may hit or miss, but any hit must be consistent */
      int m = (int)((r >> 8) & 1u);
      uintptr_t slot = (uintptr_t)((r >> 10) % MT_CHURN_PER_MUT);
      uintptr_t rx = 0x400000000ULL + (uintptr_t)m * 0x10000000ULL +
                     slot * 0x10000ULL + 123u;
      if (FindMemPairForPtrRX((void *)rx, &mp)) {
        uintptr_t base = (uintptr_t)mp.rx;
        assert((uintptr_t)mp.rw == mt_expected_rw_from_rx(base));
        assert((rx - base) < (uintptr_t)mp.len);
      }
    } else {
      /* Unmapped range: must always miss */
      uintptr_t miss = 0x800000000ULL + (r & 0xFFFFFFFULL);
      assert(FindMemPairForPtrRX((void *)miss, &mp) == 0);
      assert(FindMemPairForPtrRW((void *)miss, &mp) == 0);
    }
    w->ops_done++;
  }
  return NULL;
}

static void *mt_mutator_fn(void *arg) {
  MtWorkerArg *w = (MtWorkerArg *)arg;
  MtCtx *c = w->ctx;
  uint8_t active[MT_CHURN_PER_MUT];
  memset(active, 0, sizeof(active));
  uint64_t rng = 0xBF58476D1CE4E5B9ULL ^ (uint64_t)(w->tid + 1) * 0x9999ULL;
  uintptr_t region_base = 0x400000000ULL + (uintptr_t)w->tid * 0x10000000ULL;

  while (!__atomic_load_n(&c->start_flag, __ATOMIC_ACQUIRE))
    ;

  for (int i = 0; i < 8000; i++) {
    uint64_t r = prng_next(&rng);
    size_t slot = (size_t)(r % MT_CHURN_PER_MUT);
    uintptr_t rx = region_base + (uintptr_t)slot * 0x10000ULL;
    uintptr_t rw = mt_expected_rw_from_rx(rx);
    if (!active[slot]) {
      AddMemPair((void *)rw, (void *)rx, 8192, (int)(2000 + slot));
      active[slot] = 1;
    } else {
      CMemPair mp = {0};
      assert(RemoveMemPairByRX((void *)(rx + 512), &mp) == 1);
      assert((uintptr_t)mp.rx == rx && (uintptr_t)mp.rw == rw &&
             mp.len == 8192);
      active[slot] = 0;
    }
    w->ops_done++;
  }

  for (size_t slot = 0; slot < MT_CHURN_PER_MUT; slot++) {
    if (active[slot]) {
      uintptr_t rx = region_base + (uintptr_t)slot * 0x10000ULL;
      assert(RemoveMemPairByRX((void *)rx, NULL) == 1);
    }
  }
  return NULL;
}

static void test_multithreaded_concurrent(void) {
  MtCtx *ctx = calloc(1, sizeof(MtCtx));
  assert(ctx != NULL);

  for (int i = 0; i < MT_PINNED; i++) {
    ctx->pinned_rx[i] = 0x300000000ULL + (uintptr_t)i * 0x10000ULL;
    ctx->pinned_rw[i] = 0x380000000ULL + (uintptr_t)i * 0x10000ULL;
    ctx->pinned_len[i] = 4096u * (1u + (unsigned)(i % 4));
    AddMemPair((void *)ctx->pinned_rw[i], (void *)ctx->pinned_rx[i],
               (int64_t)ctx->pinned_len[i], 1000 + i);
  }

  pthread_t readers[4], mutators[2];
  MtWorkerArg r_args[4], m_args[2];
  for (int i = 0; i < 4; i++) {
    r_args[i] = (MtWorkerArg){ctx, i, 0};
    assert(pthread_create(&readers[i], NULL, mt_reader_fn, &r_args[i]) == 0);
  }
  for (int i = 0; i < 2; i++) {
    m_args[i] = (MtWorkerArg){ctx, i, 0};
    assert(pthread_create(&mutators[i], NULL, mt_mutator_fn, &m_args[i]) == 0);
  }

  __atomic_store_n(&ctx->start_flag, 1, __ATOMIC_RELEASE);

  uint64_t total_reads = 0, total_muts = 0;
  for (int i = 0; i < 4; i++) {
    pthread_join(readers[i], NULL);
    total_reads += r_args[i].ops_done;
  }
  for (int i = 0; i < 2; i++) {
    pthread_join(mutators[i], NULL);
    total_muts += m_args[i].ops_done;
  }

  for (int i = 0; i < MT_PINNED; i++)
    assert(RemoveMemPairByRX((void *)ctx->pinned_rx[i], NULL) == 1);

  verify_all_invariants(0);
  free(ctx);

  printf("[PASS] Test 4: Concurrent 4-reader + 2-mutator stress "
         "(reads=%" PRIu64 ", mutations=%" PRIu64 ")\n",
         total_reads, total_muts);
}

/* ---- Test 5: Lookup Throughput Benchmark (MRU L1 Hit vs Cold B-Tree Miss) ---- */

static void bench_lookup_latency(void) {
  enum { N_MAX = 8192 };
  uintptr_t *rxs = malloc(N_MAX * sizeof(uintptr_t));
  uintptr_t *rws = malloc(N_MAX * sizeof(uintptr_t));
  assert(rxs && rws);

  for (int i = 0; i < N_MAX; i++) {
    rxs[i] = 0x500000000ULL + (uintptr_t)i * 0x10000ULL;
    rws[i] = 0x600000000ULL + (uintptr_t)i * 0x10000ULL;
    AddMemPair((void *)rws[i], (void *)rxs[i], 4096, i);
  }

  volatile uintptr_t sink = 0;
  uintptr_t acc = 0;
  CMemPair mp;
  struct timespec t0, t1;

  /* 1. Single-entry MRU / TLS hint L1 hit (RX -> RW) */
  assert(FindMemPairForPtrRX((void *)(rxs[0] + 64), &mp) == 1);
  enum { HOT_ITERS = 10000000 };
  clock_gettime(CLOCK_MONOTONIC, &t0);
  for (int i = 0; i < HOT_ITERS; i++) {
    void *p = (void *)(rxs[0] + (uintptr_t)((i * 16) & 0xFFF));
    FindMemPairForPtrRX(p, &mp);
    acc ^= (uintptr_t)mp.rw;
  }
  clock_gettime(CLOCK_MONOTONIC, &t1);
  double l1_single_ns = elapsed_ns(t0, t1) / (double)HOT_ITERS;

  /* 2. 8-entry MRU working set hit (RX <-> RW alternating) */
  for (int k = 0; k < 8; k++)
    assert(FindMemPairForPtrRX((void *)rxs[k], &mp) == 1);
  clock_gettime(CLOCK_MONOTONIC, &t0);
  for (int i = 0; i < HOT_ITERS; i++) {
    int k = i & 7;
    if (i & 8) {
      FindMemPairForPtrRW((void *)(rws[k] + 128), &mp);
      acc ^= (uintptr_t)mp.rx;
    } else {
      FindMemPairForPtrRX((void *)(rxs[k] + 128), &mp);
      acc ^= (uintptr_t)mp.rw;
    }
  }
  clock_gettime(CLOCK_MONOTONIC, &t1);
  double l1_set8_ns = elapsed_ns(t0, t1) / (double)HOT_ITERS;

  /* 3. Cold tree miss: stride through 1024 ranges (exceeds 8-entry L1) */
  enum { COLD_1K_ITERS = 2000000 };
  clock_gettime(CLOCK_MONOTONIC, &t0);
  for (int i = 0; i < COLD_1K_ITERS; i++) {
    int k = (i * 17) & 1023;
    FindMemPairForPtrRX((void *)(rxs[k] + 256), &mp);
    acc ^= (uintptr_t)mp.rw;
  }
  clock_gettime(CLOCK_MONOTONIC, &t1);
  double cold_1k_ns = elapsed_ns(t0, t1) / (double)COLD_1K_ITERS;

  /* 4. Cold tree miss: stride through 8192 ranges */
  enum { COLD_8K_ITERS = 1000000 };
  clock_gettime(CLOCK_MONOTONIC, &t0);
  for (int i = 0; i < COLD_8K_ITERS; i++) {
    int k = (i * 131) & 8191;
    FindMemPairForPtrRW((void *)(rws[k] + 256), &mp);
    acc ^= (uintptr_t)mp.rx;
  }
  clock_gettime(CLOCK_MONOTONIC, &t1);
  double cold_8k_ns = elapsed_ns(t0, t1) / (double)COLD_8K_ITERS;
  sink = acc;

  for (int i = 0; i < N_MAX; i++)
    assert(RemoveMemPairByRX((void *)rxs[i], NULL) == 1);
  verify_all_invariants(0);
  free(rxs);
  free(rws);

  (void)sink;
  printf("[BENCH] L1 single-slot MRU hit : %.2f ns/op\n", l1_single_ns);
  printf("[BENCH] L1 8-slot MRU hit      : %.2f ns/op\n", l1_set8_ns);
  printf("[BENCH] Cold B-tree (N=1024)   : %.2f ns/op\n", cold_1k_ns);
  printf("[BENCH] Cold B-tree (N=8192)   : %.2f ns/op\n", cold_8k_ns);
}

int main(void) {
  test_real_wx_dual_mappings();
  test_adjacent_boundaries();
  test_randomized_oracle();
  test_multithreaded_concurrent();
  bench_lookup_latency();
  printf("ALL BSD W^X TREE TESTS PASSED.\n");
  return 0;
}
