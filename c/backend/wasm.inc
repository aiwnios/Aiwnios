// WASM bundle state and last-module export.

#if AIWN_WASM_EMIT
static uint8_t *aiwn_wasm_last_module;
static size_t aiwn_wasm_last_module_len;
uint8_t *AiwnWasmLastModuleBytes(void) { return aiwn_wasm_last_module; }
size_t AiwnWasmLastModuleLen(void) { return aiwn_wasm_last_module_len; }
#endif

static int aiwn_aot_bundle;
#if AIWN_WASM_EMIT
#define AIWN_WASM_BUNDLE_BASE UINT64_C(1048576)

typedef struct { char *name; uint64_t index; } AiwnWasmFun;
static AiwnWasmFun *aiwn_funcs;
static int aiwn_funcs_n, aiwn_funcs_cap;

void CL_AotBundleBegin(void) {
  aiwn_aot_bundle = 1;
  aiwn_funcs_n = 0;
  AiwnWasmDataMark();
  AiwnWasmAotBundleBegin(AIWN_WASM_BUNDLE_BASE, 1);
}
int CL_AotBundleActive(void) { return aiwn_aot_bundle; }
uint64_t CL_AotBundleBase(void) { return AIWN_WASM_BUNDLE_BASE; }
void CL_AotFuncAdd(const char *name, uint64_t index) {
  if (!name || !*name)
    return;
  for (int i = 0; i < aiwn_funcs_n; i++)
    if (!strcmp(aiwn_funcs[i].name, name)) {
      aiwn_funcs[i].index = index;
      return;
    }
  if (aiwn_funcs_n == aiwn_funcs_cap) {
    int nc = aiwn_funcs_cap ? aiwn_funcs_cap * 2 : 64;
    AiwnWasmFun *nf = realloc(aiwn_funcs, (size_t)nc * sizeof *nf);
    if (!nf)
      return;
    aiwn_funcs = nf;
    aiwn_funcs_cap = nc;
  }
  aiwn_funcs[aiwn_funcs_n].name = strdup(name);
  aiwn_funcs[aiwn_funcs_n].index = index;
  aiwn_funcs_n++;
}
int CL_AotFuncCount(void) { return aiwn_funcs_n; }
const char *CL_AotFuncName(int k) {
  return k >= 0 && k < aiwn_funcs_n ? aiwn_funcs[k].name : "";
}
uint64_t CL_AotFuncIndex(int k) {
  return k >= 0 && k < aiwn_funcs_n ? aiwn_funcs[k].index : 0;
}
uint8_t *CL_AotBundleFinish(size_t *len, int *nfuncs) {
  aiwn_aot_bundle = 0;
  return AiwnWasmAotBundleFinish(
      (uint64_t)(uintptr_t)AiwnWasmDataBase() + AiwnWasmDataStart(),
      (uint8_t *)AiwnWasmDataBase() + AiwnWasmDataStart(),
      AiwnWasmDataUsed() - AiwnWasmDataStart(), len, nfuncs);
}

typedef struct {
  char *name;
  void *address;
} AiwnWasmSlot;
static AiwnWasmSlot *aiwn_slots;
static int aiwn_slots_n, aiwn_slots_cap;

void CL_AotSlotReset(void) { aiwn_slots_n = 0; }
void CL_AotSlotAdd(const char *name, void *address) {
  if (!address)
    return;
  if (aiwn_slots_n == aiwn_slots_cap) {
    int nc = aiwn_slots_cap ? aiwn_slots_cap * 2 : 64;
    AiwnWasmSlot *ns = realloc(aiwn_slots, (size_t)nc * sizeof *ns);
    if (!ns)
      return;
    aiwn_slots = ns;
    aiwn_slots_cap = nc;
  }
  aiwn_slots[aiwn_slots_n].name = name && *name ? strdup(name) : NULL;
  aiwn_slots[aiwn_slots_n].address = address;
  aiwn_slots_n++;
}
int CL_AotSlotCount(void) { return aiwn_slots_n; }
const char *CL_AotSlotName(int k) {
  return k >= 0 && k < aiwn_slots_n && aiwn_slots[k].name ? aiwn_slots[k].name
                                                           : "";
}
void *CL_AotSlotAddress(int k) {
  return k >= 0 && k < aiwn_slots_n ? aiwn_slots[k].address : NULL;
}
#endif
