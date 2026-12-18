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
