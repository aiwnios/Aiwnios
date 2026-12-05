// WASM bundle state, last-module export and JIT backedge instrumentation.

#if AIWN_WASM_EMIT
/* The AOT writer serialises the module bytes into the image, but the backend
   only returns a table index for the function address, so publish the buffer
   separately (valid until the next compile). */
static uint8_t *aiwn_wasm_last_module;
static size_t aiwn_wasm_last_module_len;
uint8_t *AiwnWasmLastModuleBytes(void) { return aiwn_wasm_last_module; }
size_t AiwnWasmLastModuleLen(void) { return aiwn_wasm_last_module_len; }
#endif
#if AIWN_ARCH_WASM
static int wasm_may_branch_backward(MIR_insn_t insn) {
  if (insn->code == MIR_JMPI)
    return 1;
  if (!MIR_any_branch_code_p(insn->code))
    return 0;
  for (size_t i = 0; i < insn->nops; ++i) {
    MIR_op_t op = insn->ops[i];
    if (op.mode == MIR_OP_LABEL && op.u.label->data == op.u.label)
      return 1;
  }
  return 0;
}

static void wasm_poll_before(Be *b, MIR_insn_t branch, MIR_insn_t poll) {
  MIR_aiwn_set_insn_line(poll, branch->aiwn_line);
  MIR_insert_insn_before(b->ctx, b->func, branch, poll);
}

static void wasm_watch_jit_loops(Be *b) {
#if defined(__EMSCRIPTEN__)
  if (b->is_aot)
    return;
  int64_t poll = (intptr_t)CL_SymValByName("AiwnWasmBreakCheck");
  int64_t yield = (intptr_t)CL_SymValByName("Yield");
  int64_t poll_flag = AiwnWasmPollFlagAddr();
  if (!poll || !yield || !poll_flag)
    return;

  MIR_item_t proto = NULL;
  MIR_reg_t pending = 0, result = 0;
  MIR_context_t ctx = b->ctx;
  for (MIR_insn_t insn = DLIST_HEAD(MIR_insn_t, b->mf->insns); insn;
       insn = DLIST_NEXT(MIR_insn_t, insn)) {
    if (insn->code == MIR_LABEL)
      insn->data = insn;
    if (!wasm_may_branch_backward(insn))
      continue;

    if (!proto) {
      proto = get_proto(b, 0, NULL, 0);
      pending = new_i64(b);
      result = new_i64(b);
    }

    /* Timer-driven shared-memory epoch poll: aiwn_clock_thread sets
     * aiwn_wasm_poll_flag only if the main thread has gone >=50ms without
     * yielding (or keydown sets it immediately on Ctrl+Alt+C/X).  Hot loops
     * execute only 1 byte load + 1 predicted-taken branch with zero counter. */
    MIR_label_t done = MIR_new_label(ctx);
    wasm_poll_before(b, insn, MIR_new_insn(ctx, MIR_MOV, rop(pending),
        MIR_new_mem_op(ctx, MIR_T_U8, poll_flag, 0, 0, 1)));
    wasm_poll_before(b, insn, MIR_new_insn(ctx, MIR_BF, lop(b, done),
                                            rop(pending)));

    MIR_op_t call_ops[] = {MIR_new_ref_op(ctx, proto), iop(poll), rop(result)};
    MIR_insn_t call = MIR_new_insn_arr(ctx, MIR_CALL, 3, call_ops);
    call->aiwn_name = _MIR_uniq_string(ctx, "AiwnWasmBreakCheck");
    wasm_poll_before(b, insn, call);
    wasm_poll_before(b, insn, MIR_new_insn(ctx, MIR_BF, lop(b, done),
                                            rop(result)));
    call_ops[1] = iop(yield);
    wasm_poll_before(b, insn, MIR_new_insn_arr(ctx, MIR_CALL, 3, call_ops));
    wasm_poll_before(b, insn, done);
  }
  for (MIR_insn_t insn = DLIST_HEAD(MIR_insn_t, b->mf->insns); insn;
       insn = DLIST_NEXT(MIR_insn_t, insn))
    if (insn->code == MIR_LABEL)
      insn->data = NULL;
#else
  (void)b;
#endif
}
#endif

/* Set only in WASM-emit builds while an AOT bundle is being produced;
   declared unconditionally because compile_impl's success check reads it
   on every target (it is always 0 for native backends). */
static int aiwn_aot_bundle;
#if AIWN_WASM_EMIT
/* AOT images are one WebAssembly module: all compiled functions are emitted
   into a bundle, installed at a fixed table base, and share one data segment
   at the fixed AOT arena.  Function values are therefore stable constants. */
#define AIWN_WASM_BUNDLE_BASE UINT64_C(1048576)

typedef struct { char *name; uint64_t index; } AiwnWasmFun;
static AiwnWasmFun *aiwn_funcs;
static int aiwn_funcs_n, aiwn_funcs_cap;

void CL_AotBundleBegin(void) {
  aiwn_aot_bundle = 1;
  aiwn_funcs_n = 0;
  AiwnWasmDataMark();
  MIR_wasm_bundle_begin(aiwn_mir_ctx(), AIWN_WASM_BUNDLE_BASE,
                        MIR_WASM_EMIT_TABLE64 | MIR_WASM_EMIT_RUNTIME_STACK |
                        MIR_WASM_EMIT_SHARED_MEMORY);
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
  /* The bytes are [start, used); their baked addresses are arena+start+off,
     so the active data segment must be placed at arena+start. */
  return MIR_wasm_bundle_finish(
      aiwn_mir_ctx(),
      (uint64_t)(uintptr_t)AiwnWasmDataBase() + AiwnWasmDataStart(),
      (uint8_t *)AiwnWasmDataBase() + AiwnWasmDataStart(),
      AiwnWasmDataUsed() - AiwnWasmDataStart(), len, nfuncs);
}

/* Named relocation slots of the current AOT compile.  At load the image
   re-registers each slot so symbol resolution fills it with the value of the
   symbol in *that* process (image table indices are meaningless there). */
typedef struct {
  char *name;
  void *address;
} AiwnWasmSlot;
static AiwnWasmSlot *aiwn_slots;
static int aiwn_slots_n, aiwn_slots_cap;

void CL_AotSlotReset(void) { aiwn_slots_n = 0; }
void CL_AotSlotAdd(const char *name, void *address) {
  /* Unnamed slots are still recorded: the image must be able to zero them at
     load, otherwise a build-process pointer written during the build survives
     into the new process (this is how a stale task pointer reached MAlloc). */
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
  aiwn_slots[aiwn_slots_n].name = strdup(name);
  aiwn_slots[aiwn_slots_n].address = address;
  aiwn_slots_n++;
}
int CL_AotSlotCount(void) { return aiwn_slots_n; }
const char *CL_AotSlotName(int k) {
  return k >= 0 && k < aiwn_slots_n ? aiwn_slots[k].name : "";
}
void *CL_AotSlotAddress(int k) {
  return k >= 0 && k < aiwn_slots_n ? aiwn_slots[k].address : NULL;
}
#endif
