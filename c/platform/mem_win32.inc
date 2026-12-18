// Platform memory backing for Windows x86_64 (VirtualAlloc + ACG disable).
typedef BOOL (*fp_GetProcessMitigationPolicy_t)(HANDLE,
                                                PROCESS_MITIGATION_POLICY,
                                                PVOID, size_t);
fp_GetProcessMitigationPolicy_t DynamicFptr_GetProcessMitigationPolicy(void) {
  static int init = 0;
  static fp_GetProcessMitigationPolicy_t ret = NULL;
  if (!init) {
    HMODULE k32_dll = GetModuleHandleA("kernel32.dll");
    ret = (fp_GetProcessMitigationPolicy_t)(void *)GetProcAddress(
        k32_dll, "GetProcessMitigationPolicy");
    init = 1;
  }
  return ret;
}

typedef BOOL (*fp_SetProcessMitigationPolicy_t)(PROCESS_MITIGATION_POLICY,
                                                PVOID, SIZE_T);
fp_SetProcessMitigationPolicy_t DynamicFptr_SetProcessMitigationPolicy(void) {
  static int init = 0;
  static fp_SetProcessMitigationPolicy_t ret = NULL;
  if (!init) {
    HMODULE k32_dll = GetModuleHandleA("kernel32.dll");
    ret = (fp_SetProcessMitigationPolicy_t)(void *)GetProcAddress(
        k32_dll, "SetProcessMitigationPolicy");
    init = 1;
  }
  return ret;
}


// Disable ACG once before any RWX allocation (the code slab is reserved before
// the legacy path's old inline init would have run).  Also cache the allocation
// granularity the legacy path rounds to.
static uint64_t win_ag;
// false = use the big slabs; true = skip them entirely.
static bool win_skip_slab;
static void win_mem_init(void) {
  static bool init;
  if (init)
    return;
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  win_ag = si.dwAllocationGranularity;
  // a reserve-only slab needs a VirtualQuery guard in slab_release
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

#  define VALLOC(addr, sz, memflags, pagflags)                                 \
    VirtualAlloc((void *)addr, sz, memflags, pagflags)
// requirement: popcnt(to) == 1
#  define ALIGNNUM(x, to) ((x + to - 1) & ~(to - 1))
// Reserve and commit in one step.
static void *NewVirtualChunk(uint64_t sz, bool low32, bool exec) {
  static int64_t running = 0;
  static bool init, topdown;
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
    while (region <= max &&
           VirtualQuery((LPCVOID)(uintptr_t)region, &mbi, sizeof mbi)) {
      region = (uint64_t)mbi.BaseAddress + mbi.RegionSize;
      uint64_t addr = ALIGNNUM((uint64_t)mbi.BaseAddress, ag);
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
  ret = VALLOC(NULL, sz, flags | (MEM_TOP_DOWN * topdown), prot);
ret:
  LBtr(&running, 0);
  return ret;
}

