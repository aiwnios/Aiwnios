// Platform memory backing for OpenBSD/NetBSD W^X dual RX/RW code mappings.
//
// Invariant: PROT_WRITE and PROT_EXEC are NEVER simultaneously active on any
// virtual mapping. Code heaps and JIT thunks obtain two distinct virtual
// aliases over the same physical backing pages: an RX alias (PROT_READ|PROT_EXEC)
// published to generated code and hash entries, and an RW alias
// (PROT_READ|PROT_WRITE) used exclusively for code emission and patching.
//
// Mapping lookup architecture:
//   L1: 8-entry seqlock-guarded MRU hot-range cache (256 B = 4 cache lines)
//       with a thread-local slot hint. Steady-state read hits require zero
//       locks and zero shared writes, avoiding cross-core cache-line bouncing.
//   L2: Dual flat node-pool B-trees (fanout 16, keyed by RX and RW bases)
//       backed by a flat pair-record pool with intrusive free-lists. All
//       capacities are pre-reserved before tree mutation so OOM leaves both
//       trees and L1 completely unmodified, and inserts/erases/lookups are
//       strictly O(log N) with zero per-insert heap allocations.

typedef struct CMemPair {
  int64_t len;
  int fd;
  char *rw;
  char *rx;
} CMemPair;

/* ---- Flat pair pool + dual flat-pool B-trees (order T=8, fanout 16) ---- */

#define WX_BT_T        8
#define WX_BT_MAX_KEYS (2 * WX_BT_T - 1) /* 15 */
#define WX_BT_MIN_KEYS (WX_BT_T - 1)     /* 7  */
#define WX_BT_MAX_CHLD (2 * WX_BT_T)     /* 16 */
#define WX_L1_CAP      8

typedef struct WxPairRec {
  uintptr_t rx;
  uintptr_t rw;
  uintptr_t len;
  int32_t fd;
  int32_t next_free;
} WxPairRec;

/* Pack sorted start keys and node metadata at the front of the node so
   in-node binary search touches only 1-2 contiguous 64-byte cache lines;
   len/pair_idx/child are read only on candidate match or child descent. */
typedef struct WxBTreeNode {
  uintptr_t start[WX_BT_MAX_KEYS];
  uint16_t count;
  uint8_t is_leaf;
  uint8_t _pad[5];
  uintptr_t len[WX_BT_MAX_KEYS];
  uint32_t pair_idx[WX_BT_MAX_KEYS];
  int32_t child[WX_BT_MAX_CHLD];
} WxBTreeNode;

typedef struct WxBTree {
  WxBTreeNode *nodes;
  int32_t cap;
  int32_t alloc_hi;
  int32_t free_head;
  int32_t free_count;
  int32_t root;
  int32_t height;
} WxBTree;

typedef struct WxL1Slot {
  uintptr_t rx;
  uintptr_t rw;
  uintptr_t len;
  int32_t fd;
  uint32_t used_epoch;
} WxL1Slot; /* 32 bytes; 8 slots = 256 bytes = 4 cache lines */

/* Keep seqlock/epoch metadata on its own cache line, separate from the
   4 slot lines, so read hits never pull dirty metadata lines unnecessarily. */
typedef struct WxL1Cache {
  _Alignas(64) uint64_t seq;
  uint64_t miss_epoch;
  uint64_t active_count;
  _Alignas(64) WxL1Slot slots[WX_L1_CAP];
} WxL1Cache;

static WxPairRec *wx_pairs = NULL;
static int32_t wx_pairs_cap = 0;
static int32_t wx_pairs_hi = 0;
static int32_t wx_pairs_free_head = -1;
static int32_t wx_pairs_free_count = 0;
static uint64_t wx_active_count = 0;

static WxBTree wx_rx_tree = {NULL, 0, 0, -1, 0, -1, 0};
static WxBTree wx_rw_tree = {NULL, 0, 0, -1, 0, -1, 0};
static WxL1Cache wx_l1;
static _Alignas(64) int wx_pair_lock = 0;
static _Thread_local uint8_t wx_l1_tls_hint = 0;

/* TTAS spinlock using compiler/CPU acquire-release atomics so thread
   sanitizers observe exact happens-before edges across threads. */
static inline void wx_pair_lock_acquire(void) {
  while (__atomic_exchange_n(&wx_pair_lock, 1, __ATOMIC_ACQUIRE) != 0) {
    while (__atomic_load_n(&wx_pair_lock, __ATOMIC_RELAXED) != 0) {
#if defined(__x86_64__) || defined(_M_X64)
      __asm__ volatile("pause" ::: "memory");
#elif defined(__aarch64__) || defined(_M_ARM64)
      __asm__ volatile("yield" ::: "memory");
#endif
    }
  }
}

static inline void wx_pair_lock_release(void) {
  __atomic_store_n(&wx_pair_lock, 0, __ATOMIC_RELEASE);
}

/* Seqlock protocol:
   Writer stores odd seq, issues an ACQ_REL fence so no payload store can
   sink before the odd transition, writes L1 fields with relaxed atomics,
   then publishes even seq with RELEASE.
   Reader loads seq with ACQUIRE, reads L1 fields with relaxed atomics,
   issues an ACQUIRE fence (preventing payload loads from reordering past
   the closing seq check on weakly ordered CPUs), and verifies seq matches. */
static inline uint64_t wx_l1_seq_begin(void) {
  uint64_t s = __atomic_load_n(&wx_l1.seq, __ATOMIC_RELAXED);
  __atomic_store_n(&wx_l1.seq, s + 1, __ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_ACQ_REL);
  return s;
}

static inline void wx_l1_seq_end(uint64_t s) {
  __atomic_store_n(&wx_l1.seq, s + 2, __ATOMIC_RELEASE);
}

static void wx_l1_publish(const WxPairRec *rec, uint64_t active_cnt) {
  int match_slot = -1;
  int empty_slot = -1;
  int lru_slot = 0;
  uint32_t min_epoch = UINT32_MAX;
  for (int i = 0; i < WX_L1_CAP; i++) {
    uintptr_t slen = __atomic_load_n(&wx_l1.slots[i].len, __ATOMIC_RELAXED);
    if (slen == 0) {
      if (empty_slot < 0)
        empty_slot = i;
      continue;
    }
    if (__atomic_load_n(&wx_l1.slots[i].rx, __ATOMIC_RELAXED) == rec->rx) {
      match_slot = i;
      break;
    }
    uint32_t ue = __atomic_load_n(&wx_l1.slots[i].used_epoch, __ATOMIC_RELAXED);
    if (ue < min_epoch) {
      min_epoch = ue;
      lru_slot = i;
    }
  }
  int victim =
      match_slot >= 0 ? match_slot : (empty_slot >= 0 ? empty_slot : lru_slot);

  uint64_t s = wx_l1_seq_begin();
  uint64_t next_epoch = __atomic_load_n(&wx_l1.miss_epoch, __ATOMIC_RELAXED) + 1;
  __atomic_store_n(&wx_l1.miss_epoch, next_epoch, __ATOMIC_RELAXED);
  __atomic_store_n(&wx_l1.active_count, active_cnt, __ATOMIC_RELAXED);
  __atomic_store_n(&wx_l1.slots[victim].rx, rec->rx, __ATOMIC_RELAXED);
  __atomic_store_n(&wx_l1.slots[victim].rw, rec->rw, __ATOMIC_RELAXED);
  __atomic_store_n(&wx_l1.slots[victim].len, rec->len, __ATOMIC_RELAXED);
  __atomic_store_n(&wx_l1.slots[victim].fd, (int32_t)rec->fd, __ATOMIC_RELAXED);
  __atomic_store_n(&wx_l1.slots[victim].used_epoch, (uint32_t)next_epoch,
                   __ATOMIC_RELAXED);
  wx_l1_seq_end(s);

  wx_l1_tls_hint = (uint8_t)victim;
}

static void wx_l1_invalidate_rx(uintptr_t rx, uint64_t active_cnt) {
  uint64_t s = wx_l1_seq_begin();
  uint64_t next_epoch = __atomic_load_n(&wx_l1.miss_epoch, __ATOMIC_RELAXED) + 1;
  __atomic_store_n(&wx_l1.miss_epoch, next_epoch, __ATOMIC_RELAXED);
  __atomic_store_n(&wx_l1.active_count, active_cnt, __ATOMIC_RELAXED);
  for (int i = 0; i < WX_L1_CAP; i++) {
    if (__atomic_load_n(&wx_l1.slots[i].len, __ATOMIC_RELAXED) != 0 &&
        __atomic_load_n(&wx_l1.slots[i].rx, __ATOMIC_RELAXED) == rx) {
      __atomic_store_n(&wx_l1.slots[i].len, 0, __ATOMIC_RELAXED);
      __atomic_store_n(&wx_l1.slots[i].rx, 0, __ATOMIC_RELAXED);
      __atomic_store_n(&wx_l1.slots[i].rw, 0, __ATOMIC_RELAXED);
      __atomic_store_n(&wx_l1.slots[i].fd, 0, __ATOMIC_RELAXED);
      __atomic_store_n(&wx_l1.slots[i].used_epoch, 0, __ATOMIC_RELAXED);
    }
  }
  wx_l1_seq_end(s);
}

/* Returns 1 on L1 hit, -1 when store is definitely empty, 0 on miss/contention. */
static inline int wx_l1_lookup(uintptr_t addr, int is_rw, CMemPair *out) {
  for (int attempt = 0; attempt < 2; attempt++) {
    uint64_t s1 = __atomic_load_n(&wx_l1.seq, __ATOMIC_ACQUIRE);
    if (s1 & 1u)
      return 0;

    uint64_t cnt = __atomic_load_n(&wx_l1.active_count, __ATOMIC_RELAXED);
    if (cnt == 0) {
      __atomic_thread_fence(__ATOMIC_ACQUIRE);
      if (__atomic_load_n(&wx_l1.seq, __ATOMIC_RELAXED) == s1)
        return -1;
      continue;
    }

    uint8_t hint = wx_l1_tls_hint & (WX_L1_CAP - 1);
    int hit = 0;
    uint8_t hit_idx = 0;
    uint32_t slot_epoch = 0;
    CMemPair cand;

    {
      uintptr_t key = is_rw
          ? __atomic_load_n(&wx_l1.slots[hint].rw, __ATOMIC_RELAXED)
          : __atomic_load_n(&wx_l1.slots[hint].rx, __ATOMIC_RELAXED);
      uintptr_t len = __atomic_load_n(&wx_l1.slots[hint].len, __ATOMIC_RELAXED);
      if (len && (addr - key) < len) {
        uintptr_t other = is_rw
            ? __atomic_load_n(&wx_l1.slots[hint].rx, __ATOMIC_RELAXED)
            : __atomic_load_n(&wx_l1.slots[hint].rw, __ATOMIC_RELAXED);
        cand.rx = (char *)(is_rw ? other : key);
        cand.rw = (char *)(is_rw ? key : other);
        cand.len = (int64_t)len;
        cand.fd = (int)__atomic_load_n(&wx_l1.slots[hint].fd, __ATOMIC_RELAXED);
        slot_epoch = __atomic_load_n(&wx_l1.slots[hint].used_epoch, __ATOMIC_RELAXED);
        hit = 1;
        hit_idx = hint;
      }
    }

    if (!hit) {
      for (uint8_t i = 0; i < WX_L1_CAP; i++) {
        if (i == hint)
          continue;
        uintptr_t key = is_rw
            ? __atomic_load_n(&wx_l1.slots[i].rw, __ATOMIC_RELAXED)
            : __atomic_load_n(&wx_l1.slots[i].rx, __ATOMIC_RELAXED);
        uintptr_t len = __atomic_load_n(&wx_l1.slots[i].len, __ATOMIC_RELAXED);
        if (len && (addr - key) < len) {
          uintptr_t other = is_rw
              ? __atomic_load_n(&wx_l1.slots[i].rx, __ATOMIC_RELAXED)
              : __atomic_load_n(&wx_l1.slots[i].rw, __ATOMIC_RELAXED);
          cand.rx = (char *)(is_rw ? other : key);
          cand.rw = (char *)(is_rw ? key : other);
          cand.len = (int64_t)len;
          cand.fd = (int)__atomic_load_n(&wx_l1.slots[i].fd, __ATOMIC_RELAXED);
          slot_epoch = __atomic_load_n(&wx_l1.slots[i].used_epoch, __ATOMIC_RELAXED);
          hit = 1;
          hit_idx = i;
          break;
        }
      }
    }

    uint32_t epoch = (uint32_t)__atomic_load_n(&wx_l1.miss_epoch, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint64_t s2 = __atomic_load_n(&wx_l1.seq, __ATOMIC_RELAXED);
    if (s1 != s2)
      continue;
    if (!hit)
      return 0;

    if (hit_idx != hint)
      wx_l1_tls_hint = hit_idx;
    /* Coarse LRU: update at most once per miss epoch so repeated hits on the
       same slot perform zero shared stores. */
    if (slot_epoch != epoch)
      __atomic_store_n(&wx_l1.slots[hit_idx].used_epoch, epoch, __ATOMIC_RELAXED);
    if (out)
      *out = cand;
    return 1;
  }
  return 0;
}

/* ---- Pair pool helpers ---- */

static int wx_pairs_ensure(int32_t need) {
  int32_t avail = wx_pairs_free_count + (wx_pairs_cap - wx_pairs_hi);
  if (avail >= need)
    return 1;
  int32_t new_cap = wx_pairs_cap ? wx_pairs_cap * 2 : 64;
  while (wx_pairs_free_count + (new_cap - wx_pairs_hi) < need) {
    if (new_cap > INT32_MAX / 2)
      return 0;
    new_cap *= 2;
  }
  WxPairRec *grown = (WxPairRec *)realloc(wx_pairs, (size_t)new_cap * sizeof(WxPairRec));
  if (!grown)
    return 0;
  wx_pairs = grown;
  wx_pairs_cap = new_cap;
  return 1;
}

static uint32_t wx_pairs_alloc(uintptr_t rx, uintptr_t rw, uintptr_t len, int fd) {
  int32_t idx;
  if (wx_pairs_free_head >= 0) {
    idx = wx_pairs_free_head;
    wx_pairs_free_head = wx_pairs[idx].next_free;
    wx_pairs_free_count--;
  } else {
    idx = wx_pairs_hi++;
  }
  wx_pairs[idx].rx = rx;
  wx_pairs[idx].rw = rw;
  wx_pairs[idx].len = len;
  wx_pairs[idx].fd = (int32_t)fd;
  wx_pairs[idx].next_free = -1;
  return (uint32_t)idx;
}

static void wx_pairs_free(uint32_t idx) {
  wx_pairs[idx].len = 0;
  wx_pairs[idx].rx = 0;
  wx_pairs[idx].rw = 0;
  wx_pairs[idx].next_free = wx_pairs_free_head;
  wx_pairs_free_head = (int32_t)idx;
  wx_pairs_free_count++;
}

/* ---- Flat node-pool B-tree operations ---- */

static int wx_bt_ensure(WxBTree *t, int32_t need) {
  int32_t avail = t->free_count + (t->cap - t->alloc_hi);
  if (avail >= need)
    return 1;
  int32_t new_cap = t->cap ? t->cap * 2 : 32;
  while (t->free_count + (new_cap - t->alloc_hi) < need) {
    if (new_cap > INT32_MAX / 2)
      return 0;
    new_cap *= 2;
  }
  WxBTreeNode *grown = (WxBTreeNode *)realloc(t->nodes, (size_t)new_cap * sizeof(WxBTreeNode));
  if (!grown)
    return 0;
  t->nodes = grown;
  t->cap = new_cap;
  return 1;
}

static int32_t wx_bt_alloc_node(WxBTree *t, uint8_t is_leaf) {
  int32_t idx;
  if (t->free_head >= 0) {
    idx = t->free_head;
    t->free_head = t->nodes[idx].child[0];
    t->free_count--;
  } else {
    idx = t->alloc_hi++;
  }
  t->nodes[idx].count = 0;
  t->nodes[idx].is_leaf = is_leaf;
  return idx;
}

static void wx_bt_free_node(WxBTree *t, int32_t idx) {
  t->nodes[idx].count = 0;
  t->nodes[idx].child[0] = t->free_head;
  t->free_head = idx;
  t->free_count++;
}

static inline int wx_bt_upper_bound(const WxBTreeNode *n, uintptr_t addr) {
  int lo = 0;
  int hi = (int)n->count;
  while (lo < hi) {
    int mid = lo + ((hi - lo) >> 1);
    if (n->start[mid] <= addr)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo;
}

static inline int wx_bt_lower_bound(const WxBTreeNode *n, uintptr_t addr) {
  int lo = 0;
  int hi = (int)n->count;
  while (lo < hi) {
    int mid = lo + ((hi - lo) >> 1);
    if (n->start[mid] < addr)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo;
}

/* Search interval tree for interval [start, start + len) containing addr.
   Returns pair index >= 0 on match, or -1 if unmapped. */
static int32_t wx_bt_find(const WxBTree *t, uintptr_t addr) {
  int32_t cur = t->root;
  while (cur >= 0) {
    const WxBTreeNode *n = &t->nodes[cur];
    int i = wx_bt_upper_bound(n, addr);
    if (i > 0) {
      uintptr_t s = n->start[i - 1];
      uintptr_t l = n->len[i - 1];
      if ((addr - s) < l)
        return (int32_t)n->pair_idx[i - 1];
    }
    if (n->is_leaf)
      return -1;
    cur = n->child[i];
  }
  return -1;
}

static void wx_bt_split_child(WxBTree *t, int32_t parent_idx, int c_pos) {
  int32_t y_idx = t->nodes[parent_idx].child[c_pos];
  int32_t z_idx = wx_bt_alloc_node(t, t->nodes[y_idx].is_leaf);
  WxBTreeNode *parent = &t->nodes[parent_idx];
  WxBTreeNode *y = &t->nodes[y_idx];
  WxBTreeNode *z = &t->nodes[z_idx];

  z->count = WX_BT_MIN_KEYS;
  for (int j = 0; j < WX_BT_MIN_KEYS; j++) {
    z->start[j] = y->start[j + WX_BT_T];
    z->len[j] = y->len[j + WX_BT_T];
    z->pair_idx[j] = y->pair_idx[j + WX_BT_T];
  }
  if (!y->is_leaf) {
    for (int j = 0; j < WX_BT_T; j++)
      z->child[j] = y->child[j + WX_BT_T];
  }
  y->count = WX_BT_MIN_KEYS;

  for (int j = (int)parent->count; j >= c_pos + 1; j--)
    parent->child[j + 1] = parent->child[j];
  parent->child[c_pos + 1] = z_idx;

  for (int j = (int)parent->count - 1; j >= c_pos; j--) {
    parent->start[j + 1] = parent->start[j];
    parent->len[j + 1] = parent->len[j];
    parent->pair_idx[j + 1] = parent->pair_idx[j];
  }
  parent->start[c_pos] = y->start[WX_BT_T - 1];
  parent->len[c_pos] = y->len[WX_BT_T - 1];
  parent->pair_idx[c_pos] = y->pair_idx[WX_BT_T - 1];
  parent->count++;
}

static void wx_bt_insert_nonfull(WxBTree *t, int32_t x_idx, uintptr_t start,
                                 uintptr_t len, uint32_t pair_idx) {
  while (1) {
    WxBTreeNode *x = &t->nodes[x_idx];
    int i = wx_bt_lower_bound(x, start);
    if (i < (int)x->count && x->start[i] == start) {
      x->len[i] = len;
      x->pair_idx[i] = pair_idx;
      return;
    }
    if (x->is_leaf) {
      for (int j = (int)x->count - 1; j >= i; j--) {
        x->start[j + 1] = x->start[j];
        x->len[j + 1] = x->len[j];
        x->pair_idx[j + 1] = x->pair_idx[j];
      }
      x->start[i] = start;
      x->len[i] = len;
      x->pair_idx[i] = pair_idx;
      x->count++;
      return;
    }
    int32_t c_idx = x->child[i];
    if (t->nodes[c_idx].count == WX_BT_MAX_KEYS) {
      wx_bt_split_child(t, x_idx, i);
      x = &t->nodes[x_idx];
      if (start == x->start[i]) {
        x->len[i] = len;
        x->pair_idx[i] = pair_idx;
        return;
      }
      if (start > x->start[i])
        i++;
      c_idx = x->child[i];
    }
    x_idx = c_idx;
  }
}

static void wx_bt_insert(WxBTree *t, uintptr_t start, uintptr_t len,
                         uint32_t pair_idx) {
  if (t->root < 0) {
    int32_t r = wx_bt_alloc_node(t, 1);
    t->nodes[r].start[0] = start;
    t->nodes[r].len[0] = len;
    t->nodes[r].pair_idx[0] = pair_idx;
    t->nodes[r].count = 1;
    t->root = r;
    t->height = 1;
    return;
  }
  if (t->nodes[t->root].count == WX_BT_MAX_KEYS) {
    int32_t s = wx_bt_alloc_node(t, 0);
    t->nodes[s].child[0] = t->root;
    t->root = s;
    t->height++;
    wx_bt_split_child(t, s, 0);
    wx_bt_insert_nonfull(t, s, start, len, pair_idx);
  } else {
    wx_bt_insert_nonfull(t, t->root, start, len, pair_idx);
  }
}

static void wx_bt_merge(WxBTree *t, int32_t x_idx, int idx) {
  WxBTreeNode *x = &t->nodes[x_idx];
  int32_t y_idx = x->child[idx];
  int32_t z_idx = x->child[idx + 1];
  WxBTreeNode *y = &t->nodes[y_idx];
  WxBTreeNode *z = &t->nodes[z_idx];

  y->start[WX_BT_T - 1] = x->start[idx];
  y->len[WX_BT_T - 1] = x->len[idx];
  y->pair_idx[WX_BT_T - 1] = x->pair_idx[idx];

  for (int j = 0; j < (int)z->count; j++) {
    y->start[j + WX_BT_T] = z->start[j];
    y->len[j + WX_BT_T] = z->len[j];
    y->pair_idx[j + WX_BT_T] = z->pair_idx[j];
  }
  if (!y->is_leaf) {
    for (int j = 0; j <= (int)z->count; j++)
      y->child[j + WX_BT_T] = z->child[j];
  }
  y->count += (uint16_t)(1 + z->count);

  for (int j = idx + 1; j < (int)x->count; j++) {
    x->start[j - 1] = x->start[j];
    x->len[j - 1] = x->len[j];
    x->pair_idx[j - 1] = x->pair_idx[j];
  }
  for (int j = idx + 2; j <= (int)x->count; j++)
    x->child[j - 1] = x->child[j];
  x->count--;
  wx_bt_free_node(t, z_idx);
}

static void wx_bt_borrow_from_prev(WxBTree *t, int32_t x_idx, int idx) {
  WxBTreeNode *x = &t->nodes[x_idx];
  WxBTreeNode *c = &t->nodes[x->child[idx]];
  WxBTreeNode *sib = &t->nodes[x->child[idx - 1]];

  for (int j = (int)c->count - 1; j >= 0; j--) {
    c->start[j + 1] = c->start[j];
    c->len[j + 1] = c->len[j];
    c->pair_idx[j + 1] = c->pair_idx[j];
  }
  if (!c->is_leaf) {
    for (int j = (int)c->count; j >= 0; j--)
      c->child[j + 1] = c->child[j];
  }
  c->start[0] = x->start[idx - 1];
  c->len[0] = x->len[idx - 1];
  c->pair_idx[0] = x->pair_idx[idx - 1];
  if (!c->is_leaf)
    c->child[0] = sib->child[sib->count];

  x->start[idx - 1] = sib->start[sib->count - 1];
  x->len[idx - 1] = sib->len[sib->count - 1];
  x->pair_idx[idx - 1] = sib->pair_idx[sib->count - 1];
  c->count++;
  sib->count--;
}

static void wx_bt_borrow_from_next(WxBTree *t, int32_t x_idx, int idx) {
  WxBTreeNode *x = &t->nodes[x_idx];
  WxBTreeNode *c = &t->nodes[x->child[idx]];
  WxBTreeNode *sib = &t->nodes[x->child[idx + 1]];

  c->start[c->count] = x->start[idx];
  c->len[c->count] = x->len[idx];
  c->pair_idx[c->count] = x->pair_idx[idx];
  if (!c->is_leaf)
    c->child[c->count + 1] = sib->child[0];

  x->start[idx] = sib->start[0];
  x->len[idx] = sib->len[0];
  x->pair_idx[idx] = sib->pair_idx[0];

  for (int j = 1; j < (int)sib->count; j++) {
    sib->start[j - 1] = sib->start[j];
    sib->len[j - 1] = sib->len[j];
    sib->pair_idx[j - 1] = sib->pair_idx[j];
  }
  if (!sib->is_leaf) {
    for (int j = 1; j <= (int)sib->count; j++)
      sib->child[j - 1] = sib->child[j];
  }
  c->count++;
  sib->count--;
}

static void wx_bt_fill(WxBTree *t, int32_t x_idx, int idx) {
  WxBTreeNode *x = &t->nodes[x_idx];
  if (idx != 0 && t->nodes[x->child[idx - 1]].count >= WX_BT_T)
    wx_bt_borrow_from_prev(t, x_idx, idx);
  else if (idx != (int)x->count && t->nodes[x->child[idx + 1]].count >= WX_BT_T)
    wx_bt_borrow_from_next(t, x_idx, idx);
  else if (idx != (int)x->count)
    wx_bt_merge(t, x_idx, idx);
  else
    wx_bt_merge(t, x_idx, idx - 1);
}

static void wx_bt_remove_from_node(WxBTree *t, int32_t x_idx, uintptr_t key) {
  WxBTreeNode *x = &t->nodes[x_idx];
  int idx = wx_bt_lower_bound(x, key);

  if (idx < (int)x->count && x->start[idx] == key) {
    if (x->is_leaf) {
      for (int j = idx + 1; j < (int)x->count; j++) {
        x->start[j - 1] = x->start[j];
        x->len[j - 1] = x->len[j];
        x->pair_idx[j - 1] = x->pair_idx[j];
      }
      x->count--;
      return;
    }
    int32_t y_idx = x->child[idx];
    int32_t z_idx = x->child[idx + 1];
    if (t->nodes[y_idx].count >= WX_BT_T) {
      int32_t cur = y_idx;
      while (!t->nodes[cur].is_leaf)
        cur = t->nodes[cur].child[t->nodes[cur].count];
      WxBTreeNode *pred_node = &t->nodes[cur];
      int p = (int)pred_node->count - 1;
      uintptr_t ps = pred_node->start[p];
      x->start[idx] = ps;
      x->len[idx] = pred_node->len[p];
      x->pair_idx[idx] = pred_node->pair_idx[p];
      wx_bt_remove_from_node(t, y_idx, ps);
    } else if (t->nodes[z_idx].count >= WX_BT_T) {
      int32_t cur = z_idx;
      while (!t->nodes[cur].is_leaf)
        cur = t->nodes[cur].child[0];
      WxBTreeNode *succ_node = &t->nodes[cur];
      uintptr_t ss = succ_node->start[0];
      x->start[idx] = ss;
      x->len[idx] = succ_node->len[0];
      x->pair_idx[idx] = succ_node->pair_idx[0];
      wx_bt_remove_from_node(t, z_idx, ss);
    } else {
      wx_bt_merge(t, x_idx, idx);
      wx_bt_remove_from_node(t, y_idx, key);
    }
    return;
  }

  if (x->is_leaf)
    return;
  int at_end = (idx == (int)x->count);
  int32_t c_idx = x->child[idx];
  if (t->nodes[c_idx].count < WX_BT_T)
    wx_bt_fill(t, x_idx, idx);
  if (at_end && idx > (int)x->count)
    wx_bt_remove_from_node(t, x->child[idx - 1], key);
  else
    wx_bt_remove_from_node(t, x->child[idx], key);
}

static void wx_bt_remove(WxBTree *t, uintptr_t key) {
  if (t->root < 0)
    return;
  wx_bt_remove_from_node(t, t->root, key);
  if (t->nodes[t->root].count == 0) {
    int32_t old_root = t->root;
    if (t->nodes[old_root].is_leaf) {
      t->root = -1;
      t->height = 0;
    } else {
      t->root = t->nodes[old_root].child[0];
      t->height--;
    }
    wx_bt_free_node(t, old_root);
  }
}

/* ---- Pair store API ---- */

static int wx_pair_insert_checked(void *rw, void *rx, int64_t mlen, int fd) {
  if (!rw || !rx || mlen <= 0)
    return 0;
  uintptr_t rx_u = (uintptr_t)rx;
  uintptr_t rw_u = (uintptr_t)rw;
  uintptr_t len_u = (uintptr_t)mlen;

  wx_pair_lock_acquire();
  /* Pre-reserve every needed slot/node before mutating either tree so an
     allocation failure leaves the store and L1 completely unchanged. */
  if (!wx_pairs_ensure(1) ||
      !wx_bt_ensure(&wx_rx_tree, wx_rx_tree.height + 2) ||
      !wx_bt_ensure(&wx_rw_tree, wx_rw_tree.height + 2)) {
    wx_pair_lock_release();
    return 0;
  }

  uint32_t pidx = wx_pairs_alloc(rx_u, rw_u, len_u, fd);
  wx_bt_insert(&wx_rx_tree, rx_u, len_u, pidx);
  wx_bt_insert(&wx_rw_tree, rw_u, len_u, pidx);
  wx_active_count++;
  wx_l1_publish(&wx_pairs[pidx], wx_active_count);
  wx_pair_lock_release();
  return 1;
}

static void AddMemPair(void *rw, void *rx, int64_t mlen, int fd) {
  (void)wx_pair_insert_checked(rw, rx, mlen, fd);
}

static inline void wx_rec_to_pair(const WxPairRec *r, CMemPair *out) {
  out->len = (int64_t)r->len;
  out->fd = r->fd;
  out->rw = (char *)r->rw;
  out->rx = (char *)r->rx;
}

static int FindMemPairForPtrRX(void *rx, CMemPair *out) {
  if (!rx)
    return 0;
  uintptr_t addr = (uintptr_t)rx;
  int l1 = wx_l1_lookup(addr, 0, out);
  if (l1 > 0)
    return 1;
  if (l1 < 0)
    return 0;

  wx_pair_lock_acquire();
  int32_t pidx = wx_bt_find(&wx_rx_tree, addr);
  if (pidx >= 0) {
    const WxPairRec *rec = &wx_pairs[pidx];
    if (out)
      wx_rec_to_pair(rec, out);
    wx_l1_publish(rec, wx_active_count);
    wx_pair_lock_release();
    return 1;
  }
  wx_pair_lock_release();
  return 0;
}

static int FindMemPairForPtrRW(void *rw, CMemPair *out) {
  if (!rw)
    return 0;
  uintptr_t addr = (uintptr_t)rw;
  int l1 = wx_l1_lookup(addr, 1, out);
  if (l1 > 0)
    return 1;
  if (l1 < 0)
    return 0;

  wx_pair_lock_acquire();
  int32_t pidx = wx_bt_find(&wx_rw_tree, addr);
  if (pidx >= 0) {
    const WxPairRec *rec = &wx_pairs[pidx];
    if (out)
      wx_rec_to_pair(rec, out);
    wx_l1_publish(rec, wx_active_count);
    wx_pair_lock_release();
    return 1;
  }
  wx_pair_lock_release();
  return 0;
}

static int RemoveMemPairByRX(void *rx, CMemPair *out) {
  if (!rx)
    return 0;
  uintptr_t addr = (uintptr_t)rx;

  wx_pair_lock_acquire();
  int32_t pidx = wx_bt_find(&wx_rx_tree, addr);
  if (pidx < 0) {
    wx_pair_lock_release();
    return 0;
  }
  WxPairRec copy = wx_pairs[pidx];
  wx_bt_remove(&wx_rx_tree, copy.rx);
  wx_bt_remove(&wx_rw_tree, copy.rw);
  wx_pairs_free((uint32_t)pidx);
  wx_active_count--;
  wx_l1_invalidate_rx(copy.rx, wx_active_count);
  wx_pair_lock_release();

  if (out)
    wx_rec_to_pair(&copy, out);
  return 1;
}

// W^X-safe code mapping for consumers outside the Aiwnios heap (FFI thunks/
// default code allocator allocates thunks and wrappers this way).  Map two
// aliases of the same pages, register them like the heap's own pairs, and
// hand out the executable alias.  Writes go through MemGetWritePtr(rx).
void *AiwnMapCodePair(size_t len, void **rw_out) {
  if (!len || !rw_out)
    return NULL;
  size_t ps = (size_t)sysconf(_SC_PAGESIZE);
  if (!ps || len > SIZE_MAX - ps + 1)
    return NULL;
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
  if (!wx_pair_insert_checked(rw, rx, (int64_t)len, -1)) {
    munmap(rw, len);
    munmap(rx, len);
    return NULL;
  }
  *rw_out = rw;
  return rx;
}

void AiwnUnmapCodePair(void *exec, size_t len) {
  CMemPair mp;
  if (!RemoveMemPairByRX(exec, &mp))
    return;
  size_t unmap_len = mp.len > 0 ? (size_t)mp.len : len;
  if (mp.rw)
    munmap(mp.rw, unmap_len);
  munmap(exec, unmap_len);
}

#if AIWN_OS_OPENBSD
static int64_t obsd_shm_lock;

/* Reserve a contiguous PROT_NONE low-2 GiB arena during single-threaded
 * process startup so OpenBSD's randomized mmap() in concurrent threads (libc,
 * pthread_create, SDL) cannot place a mapping inside our code range between
 * mquery() and mmap(MAP_FIXED). Slices are carved under obsd_shm_lock with
 * zero TOCTOU window. */
static uintptr_t obsd_low_arena_cur;
static uintptr_t obsd_low_arena_end;

#if defined(__OpenBSD__)
__attribute__((constructor)) static void obsd_reserve_low_code_arena(void) {
  static const size_t sizes[] = {256ull << 20, 128ull << 20, 64ull << 20};
  for (size_t si = 0; si < sizeof(sizes) / sizeof(sizes[0]); si++) {
    size_t want = sizes[si];
    for (uintptr_t probe = (256ull << 20); probe + want <= (1ull << 31);
         probe += (16ull << 20)) {
      if (mquery((void *)probe, want, PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED) {
        void *r = mmap((void *)probe, want, PROT_NONE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        if (r == (void *)probe) {
          obsd_low_arena_cur = probe;
          obsd_low_arena_end = probe + want;
          return;
        }
        if (r != MAP_FAILED)
          munmap(r, want);
      }
    }
  }
}
#endif

static void *OBSD_SexyGetLow32(int64_t len, int fd) {
  static int64_t ps = 0;
  static void *low;
  int attempt;
  if (!ps) {
    ps = sysconf(_SC_PAGE_SIZE);
    /* Start at 256 MiB (well above ELF text/bss/brk and ld.so) to avoid
     * racing with low-address mappings while staying strictly below 2 GiB. */
    low = (void *)(uintptr_t)(256ull << 20);
  }
  if (len > 0 && obsd_low_arena_cur &&
      (uintptr_t)len <= obsd_low_arena_end - obsd_low_arena_cur) {
    uintptr_t step = ((uintptr_t)len + (uintptr_t)ps - 1u) & ~((uintptr_t)ps - 1u);
    if (step <= obsd_low_arena_end - obsd_low_arena_cur) {
      void *chosen = (void *)obsd_low_arena_cur;
      obsd_low_arena_cur += step;
      return chosen;
    }
  }
  for (attempt = 0; attempt != 2; attempt++) {
    while ((uintptr_t)low + (uintptr_t)len <= (1ull << 31) &&
           MAP_FAILED == mquery(low, len, PROT_READ | PROT_WRITE,
                                MAP_SHARED | MAP_FIXED, fd, 0)) {
      low = (char *)low + ps;
    }
    if ((uintptr_t)low + (uintptr_t)len > (1ull << 31)) {
      low = (void *)ps;
      continue;
    }
    void *chosen = low;
    low = (char *)low + len;
    return chosen;
  }
  return NULL;
}
#    include <sys/stat.h>
static int64_t bsd_next_pow2(uint64_t v) {
  if (v <= 1)
    return 1;
  return (int64_t)(1ull << ((sizeof(v) << 3) - (unsigned)__builtin_clzll(v) -
                            (unsigned)!(v & (v - 1))));
}
static void OBSD_SexyBuddyDel0(CBuddyPair *bp) {
  if (!bp)
    return;
  OBSD_SexyBuddyDel0(bp->left);
  OBSD_SexyBuddyDel0(bp->right);
  free(bp);
}
static int64_t OBSD_SexyBuddyAlloc(int64_t use, int64_t want, int64_t order,
                                   CBuddyPair *root) {
  int64_t tmp = 0;
  want = bsd_next_pow2((uint64_t)want);
  int64_t pags = 1ll << order;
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
    new = root->left = calloc(1, sizeof(CBuddyPair));
    new->offset_l = root->offset_l;
    new->offset_r = root->offset_l + (1ll << (order - 1));
    return OBSD_SexyBuddyAlloc(new->offset_l, want, order - 1, new);
  }
  if (root->left) {
    tmp = OBSD_SexyBuddyAlloc(root->offset_l, want, order - 1, root->left);
    if (0 <= tmp) {
      return tmp;
    }
  }
  if (!root->right) {
    new = root->right = calloc(1, sizeof(CBuddyPair));
    new->offset_l = root->offset_r;
    new->offset_r = root->offset_r + (1ll << (order - 1));
    return OBSD_SexyBuddyAlloc(new->offset_r, want, order - 1, new);
  }
  if (root->right) {
    tmp = OBSD_SexyBuddyAlloc(root->offset_r, want, order - 1, root->right);
    if (0 <= tmp) {
      return tmp;
    }
  }
  return -1;
}
static int OBSD_SexyBuddyFree(int64_t off, int64_t pags, int64_t order,
                              CBuddyPair *root) {
  pags = bsd_next_pow2((uint64_t)pags);
  if (pags == (1ll << order)) {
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
}

static void OBSD_SexyDelShm(CHeapCtrl *hc, void *rx) {
  CMemPair mp;
  if (!RemoveMemPairByRX(rx, &mp))
    return;
  CMemBlk *blk = rx;
  while (LBts(&obsd_shm_lock, 0))
    PAUSE;
  if (OBSD_SexyBuddyFree(blk->shm_pag, blk->pags, 31, hc->buddies)) {
    hc->buddies = calloc(1, sizeof(CBuddyPair));
    hc->buddies->offset_r = (1ul << 31) / 2;
  }
  LBtr(&obsd_shm_lock, 0);
}
// RETURNS pag in shm file
static int64_t OBSD_SexyShmAlloc(void **low32_rx, void **rw, int64_t len,
                                 CHeapCtrl *hc) {
  while (LBts(&obsd_shm_lock, 0))
    PAUSE;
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
    if (rw)
      *rw = NULL;
    LBtr(&obsd_shm_lock, 0);
    return -1; /* page 0 is a valid offset: never report it on failure */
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
      // Fall back to kernel-chosen address if low32 fixed mapping failed.
      p1 = mmap(NULL, len, PROT_READ | PROT_EXEC, MAP_SHARED, fd, foffset);
    }
    if (new)
      shm_unlink(the_name); // OpenBSD keeps them until all fd's are closed
    if (p1 == MAP_FAILED || p2 == MAP_FAILED)
      OBSD_SexyBuddyFree(foffset / ps, len / ps, 31, hc->buddies);
    LBtr(&obsd_shm_lock, 0);
    if (p1 == MAP_FAILED || p2 == MAP_FAILED) {
      /* Never register MAP_FAILED in the RW/RX pair tree. */
      if (p1 != MAP_FAILED)
        munmap(p1, len);
      if (p2 != MAP_FAILED)
        munmap(p2, len);
      if (low32_rx)
        *low32_rx = NULL;
      if (rw)
        *rw = NULL;
      return -1;
    }
    if (low32_rx)
      *low32_rx = p1;
    if (rw)
      *rw = p2;
    AddMemPair(p2, p1, len, fd);
    // We unlink the shm file then we close later
  }
  return foffset / ps;
}

/* Allocate a permanent low-2 GiB W^X twin-alias slab (RX < 2 GiB, RW anywhere)
   registered once in the pair tree.  Returns RX on success, NULL on failure. */
__attribute__((unused)) static void *AiwnBsdMapCodeSlab(size_t len,
                                                          void **rw_out) {
  if (!len || !rw_out)
    return NULL;
  size_t ps = (size_t)sysconf(_SC_PAGESIZE);
  if (!ps || len > SIZE_MAX - ps + 1)
    return NULL;
  len = (len + ps - 1) & ~(ps - 1);

  char name[] = "/tmp/AiwnSlabXXXXXX";
  int fd = shm_mkstemp(name);
  if (fd < 0)
    return NULL;
  shm_unlink(name);
  if (ftruncate(fd, (off_t)len) < 0) {
    close(fd);
    return NULL;
  }

  while (LBts(&obsd_shm_lock, 0))
    PAUSE;
  void *the_addy = OBSD_SexyGetLow32((int64_t)len, fd);
  void *rx = MAP_FAILED;
  if (the_addy)
    rx = mmap(the_addy, len, PROT_READ | PROT_EXEC, MAP_SHARED | MAP_FIXED, fd,
              0);
  /* Fail cleanly when <2 GiB placement fails so slab_reserve() bisects to a
   * smaller low-2 GiB chunk instead of mapping an out-of-range >=2 GiB slab. */
  void *rw = (rx != MAP_FAILED)
                 ? mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)
                 : MAP_FAILED;
  LBtr(&obsd_shm_lock, 0);
  close(fd);

  if (rx == MAP_FAILED || rw == MAP_FAILED) {
    if (rx != MAP_FAILED)
      munmap(rx, len);
    if (rw != MAP_FAILED)
      munmap(rw, len);
    return NULL;
  }
  if (!wx_pair_insert_checked(rw, rx, (int64_t)len, -1)) {
    munmap(rw, len);
    munmap(rx, len);
    return NULL;
  }
  *rw_out = rw;
  return rx;
}

static CMemBlk *BsdWxLegacyAlloc(int64_t pags, CHeapCtrl *hc) {
  if (!hc)
    hc = Fs->heap;
  int64_t b;
  static int64_t ps = 0;
  int64_t pag = -1;
  CMemBlk *ret;
  CMemBlk *rw = NULL, *rx = NULL;
  if (!ps)
    ps = sysconf(_SC_PAGESIZE);
  b = (pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
  if (hc->is_code_heap) {
    pag = OBSD_SexyShmAlloc((void **)&rx, (void **)&rw, b, hc);
    ret = rx;
  } else {
    if (bc_enable) {
      CMemBlk *bc_blk = bc_arena_alloc(pags, hc);
      if (bc_blk) {
        bc_blk->rw = bc_blk;
        bc_blk->rx = bc_blk;
        bc_blk->shm_pag = -1;
        return bc_blk;
      }
    }
    ret = mmap(NULL, b, PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    rw = rx = ret;
  }
  if (rw == MAP_FAILED || !rw)
    return NULL;
  QueIns(&rw->base, hc->mem_blks.last);
  rw->pags = pags;
  rw->slab = NULL;
  rw->order = 0;
  rw->rw = rw;
  rw->rx = rx;
  rw->shm_pag = pag;
  hc->alloced_u8s += pags * MEM_PAG_SIZE;
  return ret;
}

#ifndef AIWN_IN_MEM_C
static CMemBlk *MemPagTaskAlloc(int64_t pags, CHeapCtrl *hc) {
  return BsdWxLegacyAlloc(pags, hc);
}
#endif
#  elif AIWN_OS_NETBSD

static int nbsd_wx_alloc_lock = 0;

/* Non-aborting low-2 GiB W^X twin-alias slab mapper for NetBSD; returns RX
   on success, NULL on failure so slab_reserve() can bisect safely. */
__attribute__((unused)) static void *AiwnBsdMapCodeSlab(size_t len,
                                                          void **rw_out) {
  if (!len || !rw_out)
    return NULL;
  static uintptr_t cur = 0, ps = 0;
  /* Use C11/GCC atomic spinlock instead of LBts/LBtr so standalone test
     harnesses that don't shim LBts/LBtr for NetBSD link cleanly. */
  while (__atomic_exchange_n(&nbsd_wx_alloc_lock, 1, __ATOMIC_ACQUIRE) != 0)
    PAUSE;
  if (!ps)
    ps = (uintptr_t)sysconf(_SC_PAGESIZE);
  len = (len + ps - 1) & ~(ps - 1);
  if (!cur)
    cur = ps;

  void *rx = MAP_FAILED;
  for (int attempt = 0; attempt < 2; attempt++) {
    while (cur + len <= (1ull << 31)) {
      void *p = mmap((void *)cur, len,
                     PROT_MPROTECT(PROT_EXEC | PROT_READ | PROT_WRITE),
                     MAP_TRYFIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
      if (p != MAP_FAILED) {
        if ((uintptr_t)p + len <= (1ull << 31)) {
          rx = p;
          cur = (uintptr_t)p + len;
          break;
        }
        munmap(p, len);
      }
      cur += ps * 16;
    }
    if (rx != MAP_FAILED)
      break;
    cur = ps;
  }
  __atomic_store_n(&nbsd_wx_alloc_lock, 0, __ATOMIC_RELEASE);
  if (rx == MAP_FAILED)
    return NULL;

  void *rw = mremap(rx, len, 0, len, MAP_REMAPDUP);
  if (rw == MAP_FAILED) {
    munmap(rx, len);
    return NULL;
  }
  if (mprotect(rw, len, PROT_READ | PROT_WRITE) < 0 ||
      mprotect(rx, len, PROT_READ | PROT_EXEC) < 0 ||
      !wx_pair_insert_checked(rw, rx, (int64_t)len, -1)) {
    munmap(rw, len);
    munmap(rx, len);
    return NULL;
  }
  *rw_out = rw;
  return rx;
}

static void GetAvail32(int64_t sz, void **_rw, void **_rx) {
  static uintptr_t cur, ps;
  while (__atomic_exchange_n(&nbsd_wx_alloc_lock, 1, __ATOMIC_ACQUIRE) != 0)
    PAUSE;
  if (!cur)
    ps = cur = sysconf(_SC_PAGESIZE);
  void *p, *rx, *rw;
  while (MAP_FAILED ==
         (p = mmap((void *)cur, sz,
                   PROT_MPROTECT(PROT_EXEC | PROT_READ | PROT_WRITE),
                   MAP_TRYFIXED | MAP_PRIVATE | MAP_ANON, -1, 0)))
    cur += ps;
  cur = (uintptr_t)p + sz;
  __atomic_store_n(&nbsd_wx_alloc_lock, 0, __ATOMIC_RELEASE);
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

static CMemBlk *BsdWxLegacyAlloc(int64_t pags, CHeapCtrl *hc) {
  if (!hc)
    hc = Fs->heap;
  int64_t b;
  static int64_t ps;
  CMemBlk *ret;
  CMemBlk *rw = 0, *rx = 0;
  if (!ps)
    ps = sysconf(_SC_PAGESIZE);
  b = (pags * MEM_PAG_SIZE + ps - 1) & ~(ps - 1);
  if (hc->is_code_heap) {
    GetAvail32(b, (void **)&rw, (void **)&rx);
    ret = rx;
  } else {
    if (bc_enable) {
      CMemBlk *bc_blk = bc_arena_alloc(pags, hc);
      if (bc_blk) {
        bc_blk->rw = bc_blk;
        bc_blk->rx = bc_blk;
        return bc_blk;
      }
    }
    ret = mmap(NULL, b, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    rw = rx = ret;
  }
  if (rw == MAP_FAILED || !rw)
    return NULL;
  QueIns(&rw->base, hc->mem_blks.last);
  rw->pags = pags;
  rw->slab = NULL;
  rw->order = 0;
  rw->rw = rw;
  rw->rx = rx;
  hc->alloced_u8s += pags * MEM_PAG_SIZE;
  return ret;
}

#ifndef AIWN_IN_MEM_C
static CMemBlk *MemPagTaskAlloc(int64_t pags, CHeapCtrl *hc) {
  return BsdWxLegacyAlloc(pags, hc);
}
#endif
#endif
