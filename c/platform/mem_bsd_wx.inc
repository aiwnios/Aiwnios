// Platform memory backing for OpenBSD/NetBSD W^X dual RX/RW code mappings.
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
static int FindMemPairForPtrRX(void *rx, CMemPair *out) {
  int64_t ptr = 0, len;
  int found = 0;
  while (LBts(&mem_pairs_lock, 0))
    PAUSE;
  len = mem_pairs_len;
  CMemPair *cur = mem_pairs;
  if (len > 0 && mem_pair_last_idx_rx >= 0 && mem_pair_last_idx_rx < len) {
    cur = mem_pairs + mem_pair_last_idx_rx;
    if (cur->rw && cur->rx <= (char *)rx && cur->rx + cur->len > (char *)rx) {
      if (out)
        *out = *cur;
      found = 1;
      goto end;
    }
  }
  for (cur = mem_pairs; ptr != len; ptr++, cur++) {
    if (!cur->rw)
      continue;
    if (cur->rx <= (char *)rx) {
      if (cur->rx + cur->len > (char *)rx) {
        mem_pair_last_idx_rx = ptr;
        if (out)
          *out = *cur;
        found = 1;
        goto end;
      }
    } else if (cur->rx > (char *)rx) {
      goto end;
    }
  }
end:
  LBtr(&mem_pairs_lock, 0);
  return found;
}

static int FindMemPairForPtrRW(void *rw, CMemPair *out) {
  int64_t ptr, len;
  int found = 0;
  while (LBts(&mem_pairs_lock, 0))
    PAUSE;
  len = mem_pairs_len;
  CMemPair *base = mem_pairs + len;
  if (len > 0 && mem_pair_last_idx_rw >= 0 && mem_pair_last_idx_rw < len) {
    CMemPair *cur = base + mem_pair_last_idx_rw;
    if (cur->rw && cur->rw <= (char *)rw && cur->rw + cur->len > (char *)rw) {
      if (out)
        *out = *cur;
      found = 1;
      goto end;
    }
  }
  for (ptr = 0; ptr != len; ptr++) {
    CMemPair *cur = base + ptr;
    if (!cur->rw)
      continue;
    if (cur->rw <= (char *)rw) {
      if (cur->rw + cur->len > (char *)rw) {
        mem_pair_last_idx_rw = ptr;
        if (out)
          *out = *cur;
        found = 1;
        goto end;
      }
    } else if (cur->rw > (char *)rw) {
      goto end;
    }
  }
end:
  LBtr(&mem_pairs_lock, 0);
  return found;
}

static int RemoveMemPairByRX(void *rx, CMemPair *out) {
  int64_t ptr, len;
  int found = 0;
  while (LBts(&mem_pairs_lock, 0))
    PAUSE;
  len = mem_pairs_len;
  CMemPair *mp = NULL;
  for (ptr = 0; ptr != len; ptr++) {
    CMemPair *cur = mem_pairs + ptr;
    if (!cur->rw)
      continue;
    if (cur->rx <= (char *)rx && cur->rx + cur->len > (char *)rx) {
      mp = cur;
      break;
    } else if (cur->rx > (char *)rx) {
      break;
    }
  }
  if (mp) {
    CMemPair copy = *mp;
    for (ptr = 0; ptr != len; ptr++) {
      CMemPair *del = &mem_pairs[ptr + len];
      if (del->rx == copy.rx && del->rw == copy.rw) {
        del->rx = 0;
        del->rw = 0;
        del->len = 0;
        break;
      }
    }
    mp->rw = 0;
    mp->rx = 0;
    mp->len = 0;
    if (out)
      *out = copy;
    found = 1;
  }
  LBtr(&mem_pairs_lock, 0);
  return found;
}

// W^X-safe code mapping for consumers outside the Aiwnios heap (MIR's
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
  CMemPair mp;
  if (!RemoveMemPairByRX(exec, &mp))
    return;
  if (mp.rw)
    munmap(mp.rw, len);
  munmap(exec, len);
}

#if AIWN_OS_OPENBSD
static int64_t obsd_shm_lock;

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
    void *chosen = low;
    low = (char *)low + len;
    return chosen;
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
    if (new)
      shm_unlink(the_name); // OpenBSD keeps them until all fd's are closed
    LBtr(&obsd_shm_lock, 0);
    if (low32_rx)
      *low32_rx = p1;
    if (rw)
      *rw = p2;
    AddMemPair(p2, p1, len, fd);
    // We unlink the shm file then we close later ,got it
  }
  return foffset / ps;
}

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
  QueIns(&rw->base, hc->mem_blks.last);
  rw->pags = pags;
  rw->rw = rw;
  rw->rx = rx;
  hc->alloced_u8s += pags * MEM_PAG_SIZE;
  return ret;
}
#endif
