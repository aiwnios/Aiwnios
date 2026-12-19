#  define VALLOC(addr, sz, memflags, pagflags)                                 \
    VirtualAlloc((void *)addr, sz, memflags, pagflags)
// requirement: popcnt(to) == 1
#  define ALIGNNUM(x, to) ((x + to - 1) & ~(to - 1))
static INIT_ONCE win_chunk_once = INIT_ONCE_STATIC_INIT;
static uint64_t win_chunk_granularity;
static bool win_chunk_topdown;

static BOOL CALLBACK WinInitChunkConfig(PINIT_ONCE once, PVOID param,
                                        PVOID *ctx) {
  (void)once;
  (void)param;
  (void)ctx;
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  win_chunk_granularity = si.dwAllocationGranularity;
  PROCESS_MITIGATION_ASLR_POLICY aslr = {0};
  fp_GetProcessMitigationPolicy_t query = DynamicFptr_GetProcessMitigationPolicy();
  /* Prefer the existing top-down fallback when the query is unavailable. */
  win_chunk_topdown =
      !query || !query(GetCurrentProcess(), ProcessASLRPolicy, &aslr,
                      sizeof aslr) || !aslr.EnableBottomUpRandomization;
  return TRUE;
}

// Reserve and commit in one step.
static void *NewVirtualChunk(uint64_t sz, bool low32, bool exec) {
  static int64_t running = 0;
  static uint64_t cur = 0x10000;
  const uint64_t max = (1ull << 31) - 1;
  /* Publish the granularity and fallback policy together before any caller
   * reads them. The allocation lock below protects the low-address cursor. */
  if (!InitOnceExecuteOnce(&win_chunk_once, WinInitChunkConfig, NULL, NULL))
    return NULL;
  DWORD flags = MEM_RESERVE | MEM_COMMIT;
  DWORD prot = exec ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
  void *ret;
  while (LBts(&running, 0))
    while (Bt(&running, 0))
      __builtin_ia32_pause();
  if (low32) {
    MEMORY_BASIC_INFORMATION mbi;
    uint64_t region = cur;
    while (region <= max &&
           VirtualQuery((LPCVOID)(uintptr_t)region, &mbi, sizeof mbi)) {
      region = (uint64_t)mbi.BaseAddress + mbi.RegionSize;
      uint64_t addr = ALIGNNUM((uint64_t)mbi.BaseAddress, win_chunk_granularity);
      if ((mbi.State & MEM_FREE) && addr < region && sz <= region - addr) {
        ret = VALLOC(addr, sz, flags, prot);
        if (ret) {
          cur = (uint64_t)(uintptr_t)ret + sz;
          goto ret;
        }
      }
    }
  }
  /* Fallback if we cant grab a 32bit address */
  ret = VALLOC(NULL, sz, flags | (MEM_TOP_DOWN * win_chunk_topdown), prot);
ret:
  LBtr(&running, 0);
  return ret;
}
