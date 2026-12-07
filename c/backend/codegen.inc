// Emit and publish native code or link WASM; finalize native relocations.

// ---------------------------------------------------------------------------
// Code sink: one allocator for code + data blob, all inside the Aiwnios heap.
// ---------------------------------------------------------------------------
typedef struct {
  CHeapCtrl *heap;
  void *exec;
  unsigned char *write;
  size_t extra; // bytes reserved after generated code for the data blob
  size_t total;
  size_t data_off; // blob offset where the data area starts (16-aligned)
} Sink;
static uint8_t *aiwn_code_sink(size_t len, void *ud) {
  Sink *s = ud;
  s->data_off = align_up(len, 16);
  size_t total = s->data_off + s->extra;
  /* AIWN: MIR aligns its RIP-relative constant pool to 16 bytes relative to
     the pointer returned here.  Legacy xorpd/movdqa encode a 16-byte-aligned
     memory operand, so the AOT blob's code base must itself be 16-aligned;
     otherwise the WinMgr task faults in LowPass1's MIR_DNEG. */
  size_t alloc = total + 24;
  void *exec = CL_CodeAlloc(s->heap, (int64_t)alloc);
  if (!exec)
    return NULL;
  unsigned char *raw = (unsigned char *)CL_CodeWritePtr(exec);
  /* AIWN: when 16-byte alignment shifts the returned pointer forward, write the
     MAllocAligned negative offset header immediately before `s->write` so
     Free() / MSize() walk back to the true CMemUnused header instead of
     throwing BadFree. */
  size_t pad = (16 - ((uintptr_t)raw & 15)) & 15;
  if (pad && pad < sizeof(int64_t))
    pad += 16;
  s->write = raw + pad;
  if (pad)
    ((int64_t *)s->write)[-1] = -(int64_t)pad;
  s->exec = aiwn_publish_code_ptr(s->write);
  s->total = total;
  memset(s->write, 0, total);
  return s->write;
}

// AIWN: MIR can emit straight into a caller-provided RWX buffer, eliminating
// the temporary result_code buffer and the per-function code memcpy.  The
// capacity comes from MIR's own size estimate; data follows code in the same
// slab allocation, as in the oracle's colocated data model.
static uint8_t *aiwn_code_reserve(size_t capacity, size_t *actual_capacity,
                                  void *ud) {
  Sink *s = ud;
  size_t alloc = capacity + s->extra + 24;
  void *exec = CL_CodeAlloc(s->heap, (int64_t)alloc);
  if (!exec)
    return NULL;
  unsigned char *raw = (unsigned char *)CL_CodeWritePtr(exec);
  /* AIWN: when 16-byte alignment shifts the returned pointer forward, write the
     MAllocAligned negative offset header immediately before `s->write` so
     Free() / MSize() walk back to the true CMemUnused header instead of
     throwing BadFree. */
  size_t pad = (16 - ((uintptr_t)raw & 15)) & 15;
  if (pad && pad < sizeof(int64_t))
    pad += 16;
  s->write = raw + pad;
  if (pad)
    ((int64_t *)s->write)[-1] = -(int64_t)pad;
  s->exec = aiwn_publish_code_ptr(s->write);
  s->total = capacity + s->extra;       // provisional; fixed after generation
  s->data_off = align_up(capacity, 16); // provisional
  memset(s->write, 0, capacity + s->extra);
  if (actual_capacity)
    *actual_capacity = capacity;
  return s->write;
}


static int generate_code(Be *b, CHeapCtrl *heap, char **dbg_info, int64_t dbg_min) {
  // ---- generate -------------------------------------------------------
  // The sink places the data area right after the code in the same
  // allocation, so the blob handed to the HolyC AOT writer is complete.
  Sink sink;
  memset(&sink, 0, sizeof sink);
  sink.heap = heap;
  // AIWN: lay out the blob only now, once every data_add() (including the
  // DK_SHORT items created by IC_SHORT_ADDR lowering) has run.  The oracle
  // assigns data indices in add_data() and fixes the blob size at the end of
  // the compile, not before lowering.
  {
    size_t cur = 0;
    for (int i = 0; i < b->ndata; i++) {
      cur = align_up(cur, b->data[i].align);
      b->data[i].off = cur;
      cur += b->data[i].len;
    }
    // AIWN: the oracle returns a 16-aligned total code+data size (lib.rs:3181).
    b->data_total = align_up(cur, 16);
  }
  sink.extra = b->data_total;
  // AIWN: Cranelift's "speed" and "speed_and_size" are the same setting;
  // MIR has no such split, so always use its fullest supported level (2)
  // on native.  The wasm JIT path exits before machinize/RA (V8 redoes
  // the work), so level 1 there -- level 2's SSA/coalescing passes are
  // pure fixed cost per tiny JIT function.  AOT bundle keeps level 2.
  (void)aiwn_opt_level;
#if AIWN_WASM_EMIT
  MIR_gen_set_optimize_level(b->ctx, b->is_aot ? 2 : 1);
#else
  MIR_gen_set_optimize_level(b->ctx, 2);
#endif
  MIR_gen_set_verify(b->ctx, CL_GetVerifyCode());
  MIR_gen_set_code_sink(b->ctx, aiwn_code_sink, &sink); // fallback
  MIR_gen_set_code_buffer_reserve(b->ctx, aiwn_code_reserve, &sink);
#if AIWN_WASM_EMIT
  /* Native BLOB_REF is RIP-relative to a colocated data blob.  An auxiliary
     WebAssembly module instead shares the host's linear memory: place the JIT
     data there and turn each token into an absolute i64 address before MIR's
     level-2 mid-end runs.  The allocation has code lifetime, just like the
     table entry that references it. */
  if (b->data_total && (AIWN_ARCH_WASM || b->is_aot)) {
    /* AIWN: AOT needs the same treatment -- its string/static/jump-table data
       must live at absolute linear-memory addresses too (the aux module cannot
       RIP-relate to a blob that is never loaded). */
    unsigned char *wasm_data;
    if (b->is_aot) {
      /* AOT code is reloaded in another process, so its data must live at an
         address that process can reproduce: the stable BSS arena. */
      wasm_data = AiwnWasmDataAlloc((size_t)b->data_total);
    } else {
      wasm_data = calloc(1, b->data_total);
      if (!wasm_data)
        FAIL("out of memory for WASM data blob");
    }
    for (int i = 0; i < b->ndata; i++) {
      DataItem *d = &b->data[i];
      if (d->bytes && d->len)
        memcpy(wasm_data + d->off, d->bytes, d->len);
    }
    for (MIR_insn_t insn = DLIST_HEAD(MIR_insn_t, b->mf->insns), next; insn;
         insn = next) {
      next = DLIST_NEXT(MIR_insn_t, insn);
      if (insn->code != MIR_AIWN_BLOB_REF)
        continue;
      size_t tok = (size_t)insn->aiwn_imm0;
      if (tok >= (size_t)b->nblob_refs)
        FAIL("WASM blob ref token out of range");
      int idx = b->blob_refs[tok].idx;
      if (idx < 0 || idx >= b->ndata)
        FAIL("WASM blob ref item out of range");
      int64_t target = (int64_t)(uintptr_t)(wasm_data + b->data[idx].off +
                                            b->blob_refs[tok].extra);
      /* BLOB_REF has only its output operand; do not append ops[1] in place. */
      MIR_insn_t mov = MIR_new_insn(b->ctx, MIR_MOV, insn->ops[0],
                                    MIR_new_int_op(b->ctx, target));
      mov->aiwn_line = insn->aiwn_line;
      DLIST_INSERT_BEFORE(MIR_insn_t, b->mf->insns, insn, mov);
      MIR_remove_insn(b->ctx, b->func, insn);
    }
    for (int i = 0; i < b->ndata; i++) {
      DataItem *d = &b->data[i];
      if (!d->misc)
        continue;
      if (d->kind == DK_RELOC) {
        CL_FinalizeRelocEx(d->misc, wasm_data + d->off, 0);
        if (b->is_aot)
          CL_AotSlotAdd(CL_RelocName(d->misc), wasm_data + d->off);
      } else if (d->kind == DK_SHORT) {
        CL_FinalizeShortReloc(d->misc, wasm_data + d->off);
        if (b->is_aot)
          CL_AotSlotAdd(CL_RelocName(d->misc), wasm_data + d->off);
      }
    }
  }
#endif
  MIR_load_module(b->ctx, b->mod);
  MIR_link(b->ctx, NULL, NULL);
  void *entry = MIR_gen(b->ctx, b->func);
#if AIWN_WASM_EMIT
  if (aiwn_aot_bundle && b->is_aot) {
    /* MIR_wasm_bundle_gen already appended the body; `entry` is BASE+ordinal.
       There is no standalone module and no build-time table link.  A JIT
       compile that happens *inside* an AOT pass (#exe blocks, initializer
       evaluation) is NOT in the bundle: MIR_gen late-links it and returns its
       live table index, so it must take the normal single-module path. */
    if (b->aot_fun_name && *b->aot_fun_name)
      CL_AotFuncAdd(b->aot_fun_name, (uint64_t)(uintptr_t)entry);
    b->code_len = 0;
    b->base = NULL;
    b->exec = entry;
    b->total = 0;
    goto wasm_finalize;
  }
#ifndef AIWN_MIR_WASM_NATIVE_JIT
  size_t wasm_module_len = 0;
  sink.write = MIR_wasm_pending(&wasm_module_len);
  entry = (void *)(uintptr_t)AiwnWasmLateLink();
  b->func->u.func->machine_code = entry;
  b->func->u.func->call_addr = entry;
  sink.exec = entry;
  b->code_len = wasm_module_len;
#endif /* AIWN_MIR_WASM_NATIVE_JIT */
#endif
  // AIWN: register finished bodies as inlining candidates for later compiles.
  // The pass is conservative (small, payload-free, no pinned regs) and matches
  // call sites by the stable HolyC symbol name, so recycled code addresses and
  // AOT short-call placeholders are never used as identities.  AOT bodies are
  // registered in the AOT namespace (b->mf->aiwn_aot), and only ever inline
  // other AOT bodies -- a JIT thunk address must never land in a module blob.
  if ((b->is_aot && b->aot_fun_name && *b->aot_fun_name) || !b->is_aot)
    MIR_aiwn_register_inline_candidate(b->ctx, b->func);
  b->code_len = MIR_gen_get_code_size(b->ctx);
  if (!entry || (!aiwn_aot_bundle && (!sink.write || b->code_len == 0)))
    FAIL("code generation failed");
#if AIWN_WASM_EMIT
#ifndef AIWN_MIR_WASM_NATIVE_JIT
  /* AIWN: AOT compiles emit one aux module per function too (no bundles), so
     they late-link exactly like JIT bodies: the module bytes land in the AOT
     code-heap reservation (the image records them) and the published code
     pointer is the stable table index.  Calls between generated functions go
     through call_indirect on that index, so no byte patching is needed. */
  b->base = sink.write;
  b->exec = entry; /* stable table index published by the late-link start fn */
  b->total = wasm_module_len;
  aiwn_wasm_last_module = (uint8_t *) sink.write;
  aiwn_wasm_last_module_len = wasm_module_len;
  goto wasm_finalize;
#endif /* AIWN_MIR_WASM_NATIVE_JIT */
#endif
  // AIWN: the reservation was sized from MIR's conservative estimate; lay out
  // the data blob from the ACTUAL code size so AOT checksums stay stable.
  sink.data_off = align_up(b->code_len, 16);
  sink.total = sink.data_off + sink.extra;
  b->base = sink.write;
  b->exec = sink.exec;
  b->total = sink.total;
  unsigned char *data_blob = b->base + sink.data_off;
  (void)data_blob;
  // AIWN: MIR reports blob-ref sites once; both the disp32 fixup and the
  // IC_SHORT_ADDR short-ref registration below consume the same arrays.
  uint64_t *blob_tokens = NULL;
  size_t *blob_offs = NULL;
  size_t nblob_refs = MIR_get_blob_ref_sites(b->ctx, &blob_tokens, &blob_offs);

  // ---- inline JIT asm relocations -------------------------------------
  // AIWN: MIR's raw-bytes emitter reports each AIWN header record with its
  // final code address.  Resolve them now, like the oracle's
  // ctx.finalize_relocs() pass.
  {
    MIR_aiwn_asm_reloc_t *ar = NULL;
    size_t nar = MIR_get_asm_reloc_sites(b->ctx, &ar);
    for (size_t i = 0; i < nar; i++) {
      AsmReloc rr;
      memset(&rr, 0, sizeof rr);
      rr.off = ar[i].off;
      rr.width = ar[i].width;
      rr.kind = ar[i].kind;
      rr.flags = ar[i].flags;
      rr.addend = ar[i].addend;
      memcpy(rr.name, ar[i].name, sizeof rr.name);
      asm_resolve_reloc(b, &rr, (unsigned char *)(uintptr_t)ar[i].site,
                        (int64_t)(uintptr_t)b->exec,
                        (int64_t)(uintptr_t)b->exec + (int64_t)sink.data_off);
    }
    free(ar);
  }
  AIWN_PROPAGATE(); // asm_resolve_reloc() failure

  // ---- data blob finalization -----------------------------------------
  // Copy every data item into the blob (reloc slots, strings, statics, jump
  // tables).  All addresses below are blob-internal and final.
  for (int i = 0; i < b->ndata; i++) {
    DataItem *d = &b->data[i];
    if (d->bytes && d->len)
      memcpy(data_blob + d->off, d->bytes, d->len);
  }
  // AIWN: apply relocations of blob-wrapped inline asm now that the data blob
  // has its final address (oracle lib.rs:3245-3323).
  for (int i = 0; i < b->nasm_relocs; i++) {
    AsmReloc *rr = &b->asm_relocs[i].r;
    DataItem *d = &b->data[b->asm_relocs[i].data_idx];
    if (rr->off + rr->width > d->len)
      FAIL("asm reloc outside its blob");
    asm_resolve_reloc(b, rr, data_blob + d->off + rr->off,
                      (int64_t)(uintptr_t)b->exec,
                      (int64_t)(uintptr_t)b->exec + (int64_t)sink.data_off);
  }
  // AIWN: finalize every MIR_AIWN_BLOB_REF.  Site and target are both in the
  // same blob; PC-relative encodings (x86 lea / AArch64 adr) therefore survive
  // module relocation without any load-time relocation record.  Never bake a
  // compile-time absolute base into these instructions: AOT modules are
  // copied to a base with a different page offset.
  for (size_t i = 0; i < nblob_refs; i++) {
    size_t tok = (size_t)blob_tokens[i];
    if (tok >= (size_t)b->nblob_refs)
      FAIL("blob ref token out of range");
    int idx = b->blob_refs[tok].idx;
    int64_t extra = b->blob_refs[tok].extra;
    if (idx < 0 || idx >= b->ndata)
      FAIL("blob ref item out of range");
    int64_t target = (int64_t)sink.data_off + (int64_t)b->data[idx].off + extra;
#if AIWN_CAP_BLOB_REF_ADR
    // AArch64 BLOB_REF is `adr xDst,#imm21; add xDst,xDst,#lo2`, both with
    // zero placeholders.  ADR's imm21 is the SIGNED BYTE offset: immlo (bits
    // 30:29) holds its low two bits, immhi (bits 23:5) the remaining 19.  The
    // ADD handles data items that are not 4-byte aligned.  A blob-relative
    // displacement is correct at both compile-time and load-time addresses;
    // range is +/-1 MiB, far larger than any statement's blob (~37 KiB max).
    uint32_t *site = (uint32_t *)(void *)(b->base + blob_offs[i]);
    uint32_t dst = site[0] & 0x1fu;
    int64_t disp = target - (int64_t)blob_offs[i];
    int64_t aligned = disp & ~3;
    if (aligned < -(1 << 20) || aligned >= (1 << 20))
      FAIL("blob ref ADR overflow");
    site[0] = 0x10000000u | dst | ((uint32_t)(aligned & 3) << 29) |
              ((uint32_t)((aligned >> 2) & 0x7ffff) << 5);
    site[1] = 0x91000000u | ((uint32_t)(disp & 3) << 10) | (dst << 5) | dst;
    aiwn_flush_code(site, 8);
    if (aiwn_env_blobdbg())
      fprintf(stderr,
              "BLOBREF tok=%zu site=%zu target=%lld a64=%08x/%08x disp=%lld\n",
              tok, (size_t)blob_offs[i], (long long)target, site[0], site[1],
              (long long)disp);
#elif AIWN_CAP_BLOB_REF_AUIPC
    // AIWN: AUIPC rd,hi20 / ADDI rd,rd,lo12.  Patch only the two immediate
    // fields, preserving rd/opcode: like ADR, the code/data displacement is
    // invariant when an AOT module is relocated.
    if (b->data[idx].kind == DK_SHORT)
      continue; /* short-ref site, registered below */
    unsigned char *site = (unsigned char *)(b->base + blob_offs[i]);
    uint32_t insn[2];
    int64_t disp = target - (int64_t)blob_offs[i];
    int64_t hi = (disp + 0x800) >> 12;
    int64_t lo = disp - hi * 4096;
    if (hi < -(1 << 19) || hi >= (1 << 19))
      FAIL("blob ref AUIPC overflow");
    // A preceding compressed instruction can leave the pair only halfword-aligned.
    memcpy(insn, site, sizeof insn);
    insn[0] = (insn[0] & 0x00000fffu) | ((uint32_t)hi << 12);
    insn[1] = (insn[1] & 0x000fffffu) | ((uint32_t)(lo & 0xfff) << 20);
    memcpy(site, insn, sizeof insn);
    __builtin___clear_cache((char *)site, (char *)site + sizeof insn);
    if (aiwn_env_blobdbg())
      fprintf(stderr, "BLOBREF tok=%zu site=%zu target=%lld rv64=%08x/%08x\n",
              tok, (size_t)blob_offs[i], (long long)target, insn[0], insn[1]);
#else
    if (b->data[idx].kind == DK_SHORT)
      continue; /* AIWN: short-ref site, registered below */
    int64_t disp = target - ((int64_t)blob_offs[i] + 4);
    int32_t d32 = (int32_t)disp;
    if ((int64_t)d32 != disp)
      FAIL("blob ref disp32 overflow");
    if (aiwn_env_blobdbg())
      fprintf(stderr,
              "BLOBREF tok=%zu site=%zu target=%lld data_off=%zu code_len=%zu "
              "disp=%lld\n",
              tok, (size_t)blob_offs[i], (long long)target, sink.data_off,
              b->code_len, (long long)disp);
    memcpy(b->base + blob_offs[i], &d32, 4);
    aiwn_flush_code(b->base + blob_offs[i], 4);
#endif
  }
  // Reloc slots: JIT patches them through the import mechanism (the slot
  // address is final here); AOT hands the blob slot to CL_FinalizeRelocEx,
  // whose misc->addr the HolyC AOT writer turns into IET entries.
  for (int i = 0; i < b->ndata; i++) {
    DataItem *d = &b->data[i];
    if (d->kind != DK_RELOC || !d->misc)
      continue;
    void *slot = (void *)(uintptr_t)(data_blob + d->off);
    if (!b->is_aot) {
      // Match the oracle: unresolved JIT imports point at DoNothing, not NULL.
      uint64_t dn = (uint64_t)(uintptr_t)CL_DoNothingAddr();
      memcpy(data_blob + d->off, &dn, 8);
    }
    CL_FinalizeRelocEx((CCodeMisc *)d->misc, slot, b->is_aot);
  }
  for (int i = 0; i < b->ndata; i++) {
    DataItem *d = &b->data[i];
    if (d->kind == DK_JMPTAB && d->misc)
      CL_FinalizeJmpTab((CCodeMisc *)d->misc,
                        (void *)(uintptr_t)(data_blob + d->off));
  }

  // ---- AOT short-call GOT slots ---------------------------------------
  // On x86 MIR reports E8 rel32 sites and CL_AddShortRef lets the HolyC
  // writer patch the disp32.  RV64 emits AUIPC+LD+JALR (a GOT load), so
  // there is no instruction displacement to patch: register the 8-byte
  // literal slot itself as an IET_IMM_I64 relocation instead.  The literal
  // holds the 0x8 placeholder and is replaced with the final AOT address
  // by the loader, so no bootstrap JIT address is ever baked into the blob.
  size_t *call_offs = NULL;
  const char **call_names = NULL;
  size_t ncalls = MIR_get_call_sites(b->ctx, &call_offs, &call_names);
  size_t *abs_offs = NULL;
  size_t nabs = MIR_get_got_slots(b->ctx, &abs_offs);
  unsigned char *used_got = nabs ? calloc(nabs / 2, 1) : NULL;
  for (size_t i = 0; i < ncalls; i++) {
#if !AIWN_ARCH_RISCV64
    CCodeMisc *m = short_by_name(b, call_names[i]);
    if (m)
      CL_AddShortRef(m, (void *)(uintptr_t)call_offs[i]);
#else
    if (!call_names[i] || !*call_names[i])
      continue;
    // RV64 calls are AUIPC+LD+JALR through a GOT literal.  The literal must
    // hold the final AOT address; patching the AUIPC+LD pair as if it were
    // AUIPC+JALR (the old short-ref scheme) loads the callee's code bytes.
    size_t got_slot = SIZE_MAX, best = SIZE_MAX, best_j = SIZE_MAX;
    for (size_t j = 0; j + 1 < nabs; j += 2) {
      size_t site = abs_offs[j];
      if (site > call_offs[i] || call_offs[i] - site > 32)
        continue;
      if (used_got && used_got[j / 2])
        continue;
      size_t dist = call_offs[i] - site;
      if (dist < best) {
        best = dist;
        best_j = j / 2;
        got_slot = abs_offs[j + 1];
      }
    }
    if (got_slot != SIZE_MAX) {
      if (used_got)
        used_got[best_j] = 1;
      // The literal may still hold the 0x8 placeholder, or a module-shaped
      // offset left by an earlier short-ref pass.  Either way the loader
      // must overwrite it with the final symbol address.
      CL_AotAsmRelocAdd((void *)(uintptr_t)(b->base + got_slot), call_names[i], 0,
                        11 /* IET_IMM_I64 */, 8);
    }
#endif
    (void)abs_offs;
    (void)nabs;
  }
  if (abs_offs)
    free(abs_offs);
  free(used_got);
  if (call_offs)
    free(call_offs);
  if (call_names)
    free(call_names);

  // ---- IC_SHORT_ADDR value sites ---------------------------------------
  // AIWN: a short-address value is a `lea dst,[rip+disp32]` emitted through
  // MIR_AIWN_BLOB_REF against a DK_SHORT placeholder.  Its disp32 is a short
  // ref (FillInShortCalls writes `fun->exe_addr - (rip+4)`), not a
  // blob-internal address, so register the site with CL_AddShortRef exactly
  // like the oracle's colocated sym_ref.  The old movabs-magic emulation
  // mixed a build-time high half with a patched low half and produced calls
  // into unrelated code/data.
  for (size_t i = 0; i < nblob_refs; i++) {
    size_t tok = (size_t)blob_tokens[i];
    if (tok >= (size_t)b->nblob_refs)
      FAIL("blob ref token out of range");
    int idx = b->blob_refs[tok].idx;
    if (idx < 0 || idx >= b->ndata || b->data[idx].kind != DK_SHORT)
      continue;
    if (!b->data[idx].misc)
      FAIL("short-addr site without a symbol");
    /* AIWN: MIR_get_blob_ref_sites reports offsets from the sink buffer;
       CL_AddShortRef needs the absolute blob address (the AOT writer
       computes rip as addr - machine_code).  On AArch64 the patch target is
       the 8-byte slot the ADR loads from, not the ADR instruction itself. */
#if AIWN_CAP_SHORTREF_PTR_SLOT
    void *site =
        (void *)(uintptr_t)(b->base + sink.data_off + (size_t)b->data[idx].off);
#else
    void *site = (void *)(uintptr_t)(b->base + blob_offs[i]);
#endif
    if (aiwn_env_scdbg())
      fprintf(stderr, "SHORT-ADDR site=%#lx misc=%p\n",
              (unsigned long)blob_offs[i], (void *)b->data[idx].misc);
    CL_AddShortRef(b->data[idx].misc, site);
  }
  free(blob_tokens);
  free(blob_offs);

  // ---- dbg_info -------------------------------------------------------
  // DbgInfo contract: slot 0 = function start, then one entry per source
  // line indexed by (line - min_line), each holding the ABSOLUTE code
  // address of the line's first instruction.  aiwn_line_offs records the
  // first emission offset per line (first-or-keep, like the oracle's
  // get_srclocs_sorted + or_insert).
  if (dbg_info) {
    size_t *lines = NULL, *offs = NULL;
    size_t nl = MIR_gen_get_line_map(b->ctx, &lines, &offs);
    int64_t slots = CL_DbgInfoSlots(dbg_info);
    for (size_t i = 0; i < nl; i++) {
      int64_t idx = (int64_t)lines[i] - dbg_min;
      if (idx > 0 && idx < slots)
        dbg_info[idx] = (char *)(b->exec + offs[i]);
    }
    dbg_info[0] = (char *)b->exec;
    if (lines)
      free(lines);
    if (offs)
      free(offs);
  }

#if AIWN_WASM_EMIT
wasm_finalize:
#endif
  return 1;
aiwn_fail:
  return 0;
}
