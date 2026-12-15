// Compile orchestration: IR preparation, frame setup, lowering and teardown.

static char *compile_impl(CCmpCtrl *cc, int64_t *res_sz, char **dbg_info,
                          CHeapCtrl *heap) {
  CLFuncInfo info;
  CL_GetFuncInfo(cc, &info);
  CLIrArray arr = CL_IrArrayBuild(cc);
  if (!arr.order || !arr.chunks || arr.n_order <= 0)
    FAIL("IR view empty");
#if AIWN_BLOCK_WASM
  if (info.is_aot && CL_AotBundleActive()) {
    static _Thread_local int air_aot_mode;
    if (!air_aot_mode)
      air_aot_mode=aiwn_env_flag("AIWN_AIR_WASM_AOT_STRICT",1)?2:
                   aiwn_env_flag("AIWN_AIR_WASM_AOT",1)?1:-1;
    if (air_aot_mode>0) {
      const char *why=NULL;
      char *entry=air_try_wasm_aot(cc,&arr,&info,res_sz,dbg_info,&why);
      if (entry) return entry;
      if (getenv("AIWN_AIR_WASM_AOT_TRACE")) {
        const char *name=CL_AotFunName(cc);
        fprintf(stderr,"air-wasm-aot fallback %s reason=%s\n",
                name && *name?name:"<anon>",why?why:"unknown");
      }
      if (air_aot_mode==2) {
        const char *name=CL_AotFunName(cc);
        FAIL("AIR Wasm AOT strict mode: %s: %s",
             name && *name?name:"<anon>",why?why:"unknown");
      }
    }
  }
#if defined(__EMSCRIPTEN__)
  static _Thread_local int air_wasm_mode;
  if (!info.is_aot && !air_wasm_mode) {
    air_wasm_mode=AiwnWasmAirJitEnabled();
    if (!air_wasm_mode) air_wasm_mode=-1;
  }
  if (!info.is_aot && air_wasm_mode>0) {
    const char *why=NULL;
    char *result=air_try_wasm(cc,&arr,&info,res_sz,dbg_info,&why);
    const char *name=aiwn_compile_dbg_name(CL_CurFuncName(cc),&arr,(uint32_t)arr.n_order);
    fprintf(stderr,"air-wasm-jit %s entry=%llu fun='%s'%s%s\n",result?"owned":air_wasm_mode==2?"rejected":"fallback",
            (unsigned long long)(uintptr_t)result,name,why?" reason=":"",why?why:"");
    if (result) return result;
    if (air_wasm_mode==2) FAIL("AIR Wasm JIT strict mode: %s: %s",name,why?why:"unknown");
  }
#endif /* __EMSCRIPTEN__ */
#elif AIWN_BLOCK_NATIVE
  if (aiwn_env_snapshot().block_backend) {
    const char *block_reason = NULL;
    char *entry = air_try_compile(cc, &arr, &info, res_sz, dbg_info, heap,
                                  &block_reason);
    if (aiwn_env_snapshot().block_trace) {
      const char *fn = info.is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
      fprintf(stderr, "block-backend %s fun='%s' entry=%p nodes=%d bytes=%lld%s%s\n",
              entry ? "owned" : "fallback", fn && *fn ? fn : "<anon>",
              (void *)entry, arr.n_order - 1,
              (long long)(entry && res_sz ? *res_sz : 0),
              block_reason ? " reason=" : "", block_reason ? block_reason : "");
    }
    if (entry) return entry;
    if (aiwn_env_snapshot().block_strict) {
      const char *fn = info.is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
      FAIL("block-backend strict mode: fallback on '%s' (aot=%d nodes=%d): %s",
           fn && *fn ? fn : "<anon>", info.is_aot, arr.n_order - 1,
           block_reason ? block_reason : "unknown");
    }
  }
#elif (AIWN_ARCH_AARCH64 || AIWN_ARCH_RISCV64) && !AIWN_WASM_EMIT
  if (aiwn_env_snapshot().block_strict)
    FAIL("block-backend strict mode: unsupported target ABI");
#endif
#define FLAT_AT(i) CL_IrNode(&arr, (uint32_t)(i))
#define FLAT_PREV(i) CL_IrNode(&arr, CL_IrPrevExec(&arr, (uint32_t)(i)))
  int n = arr.n_order;

  if (cl_debug())
    fprintf(stderr, "CL compile aot=%d fun='%s' argc=%lld\n", info.is_aot,
            aiwn_compile_dbg_name(info.is_aot ? CL_AotFunName(cc)
                                              : CL_CurFuncName(cc),
                                  &arr, (uint32_t)n),
            (long long)info.param_count);

  int has_pinned = 0, regvar_regs[AIWN_MAX_REG_VAR + 1] = {0}, label_nodes = 0;
  int64_t statics_size = 0, dbg_min = 0, dbg_max = 0;
  for (int i = 1; i < n; i++) {
    const CLFlatNode *nd = FLAT_AT(i);
    if (nd->op == IC_LABEL && CL_NODE_MISC(nd))
      label_nodes++;
    if ((nd->op == IC_IREG || nd->op == IC_FREG) &&
        nd->integer == (uint64_t)AIWN_PINNED_R15)
      has_pinned = 1;
    if (nd->op == IC_FS || nd->op == IC_GS)
      has_pinned = 1;
    if (nd->op == IC_IREG || nd->op == IC_FREG) {
      int64_t id = (int64_t)nd->integer, r = -1;
      if (id < AIWN_REGVAR_BASE) {
        int64_t k = AIWN_REGVAR_BASE - id;
        if (k >= 0 && k <= AIWN_MAX_REG_VAR)
          r = (int)k;
      }
      /* R10/R11 are MIR's default scratch temps, but MIR relocates them
         per function when a global func reg pins one (see mir-gen.c), so they
         can be used as physical reg vars like any other GPR.  x28 is the TLS
         pointer on aarch64 and is never a reg var (aiwn_regvar_valid). */
      if (r >= 0 && aiwn_regvar_valid(r) && r != 4 && r != 5)
        regvar_regs[r] = 1;
    }
    if (nd->op == __IC_STATICS_SIZE && (int64_t)nd->integer > statics_size)
      statics_size = (int64_t)nd->integer;
    if (nd->line) {
      int64_t ln = nd->line;
      if (!dbg_min || ln < dbg_min)
        dbg_min = ln;
      if (ln > dbg_max)
        dbg_max = ln;
    }
  }
  int *nodes = malloc((size_t)n * sizeof *nodes);
  int nnodes = 0;
  for (uint32_t w = 1; w < (uint32_t)n; w++)
    if (arr.order[w])
      nodes[nnodes++] = (int)w;
  if (aiwn_env_flatdump()) { // temporary flat-chain debug
    fprintf(stderr, "FLAT[%s]:", CL_CurFuncName(cc));
    for (int i = 0; i < nnodes; i++) {
      const CLFlatNode *dn = FLAT_AT(nodes[i]);
      if (dn->op == IC_IREG || dn->op == IC_FREG)
        fprintf(stderr, " %d(ireg=%lld)", dn->op, (long long)dn->integer);
      else
        fprintf(stderr, " %d", dn->op);
    }
    fprintf(stderr, "\n");
  }

  // Fast path: a single IC_NOP returns 0.
  if (!AIWN_ARCH_WASM && !AIWN_WASM_HCRT_C && nnodes == 1 && FLAT_AT(nodes[0])->op == IC_NOP) {
    // x86 `xor eax,eax; ret` vs AArch64 `mov w0,#0; ret`.  This is one
    // of the few places where the backend writes machine bytes directly, so
    // it needs the same arch switch as the MIR emitters.
#if AIWN_CAP_RAW_NOP_AARCH64
    static const unsigned char nop_bytes[8] = {0x00, 0x00, 0x80, 0x52,
                                               0xc0, 0x03, 0x5f, 0xd6};
#elif AIWN_CAP_RAW_NOP_RISCV64
    // addi a0,zero,0; ret (RV64IMAFDC, 4-byte encodings).
    static const unsigned char nop_bytes[8] = {0x13, 0x05, 0x00, 0x00,
                                               0x67, 0x80, 0x00, 0x00};
#else
    static const unsigned char nop_bytes[3] = {0x31, 0xc0, 0xc3};
#endif
    void *exec = CL_CodeAlloc(heap, (int64_t)sizeof nop_bytes);
    if (!exec)
      FAIL("code allocation failed");
    unsigned char *p = (unsigned char *)CL_CodeWritePtr(exec);
    memcpy(p, nop_bytes, sizeof nop_bytes);
#if defined(AIWN_MIR_APPLE_JIT)
    aiwn_flush_code(p, sizeof nop_bytes);
#endif
    if (res_sz)
      *res_sz = (int64_t)sizeof nop_bytes;
    if (dbg_info)
      dbg_info[0] = (char *)exec;
    free(nodes);
    return (char *)exec;
  }

  Be b;
  memset(&b, 0, sizeof b);
  b.ctx = aiwn_mir_ctx();
  b.ir = &arr;
  b.n = n;
  b.is_aot = info.is_aot != 0;
  b.aot_fun_name =
      b.is_aot ? (const char *)(uintptr_t)cc->backend_user_data0 : NULL;
  b.strings_on_heap = info.strings_on_heap != 0;
  b.frame_size = info.frame_size > 0 ? (int)info.frame_size : 0;
  b.statics_idx = SIZE_MAX;
  // an F64 result is returned in XMM0 (SysV) AND RAX (the i64 bit
  // pattern TempleOS leaves in the last-expression register).
  b.ret_f64 = fun_ret_f64(declared_fun(&b, cc));

  // ---- MIR module (data items are created inside it) -------------------
  b.mod = MIR_new_module(b.ctx, "aiwn");
  aiwn_open_ctx = b.ctx;

  // ---- data layout ----------------------------------------------------
  if (statics_size > 0) {
    DataItem *d = data_add(&b, DK_BYTES, 8, NULL);
    data_push(&b, d, NULL, (size_t)statics_size);
    memset(d->bytes, 0, d->len);
    b.statics_idx = b.ndata - 1;
  }
  for (int k = 0; k < nnodes; k++) {
    const CLFlatNode *nd = FLAT_AT(nodes[k]);
    if (nd->op == IC_STR && !b.strings_on_heap && CL_NODE_MISC(nd) &&
        find_data(&b, DK_BYTES, (CCodeMisc *)CL_NODE_MISC(nd)) < 0) {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      DataItem *d = data_add(&b, DK_BYTES, 1, m);
      int64_t len = CL_MiscStrLen(m);
      if (len > 0 && CL_MiscStr(m))
        data_push(&b, d, CL_MiscStr(m), (size_t)len);
    }
    if (nd->op == IC_RELOC && CL_NODE_MISC(nd) &&
        find_data(&b, DK_RELOC, (CCodeMisc *)CL_NODE_MISC(nd)) < 0) {
      DataItem *d = data_add(&b, DK_RELOC, 8, (CCodeMisc *)CL_NODE_MISC(nd));
      data_push(&b, d, NULL, 8);
      memset(d->bytes + d->len - 8, 0, 8);
    }
  }
  {
    for (int k = 0; k < nnodes; k++) {
      const CLFlatNode *nd = FLAT_AT(nodes[k]);
      if (nd->op == IC_GLOBAL && CL_NODE_MISC(nd)) {
        CHashGlblVar *g = (CHashGlblVar *)CL_NODE_MISC(nd);
        int kind = CL_GlobalKind(g);
        void *p = CL_GlobalPtr(g);
        if ((kind == 2 && (b.is_aot || !p)) ||
            (kind == 1 && !aiwn_valid_call_target(p, b.is_aot))) {
          CCodeMisc *m = CL_GlobalRelocMisc(cc, g);
          if (m && find_data(&b, DK_RELOC, m) < 0) {
            DataItem *d = data_add(&b, DK_RELOC, 8, m);
            data_push(&b, d, NULL, 8);
            memset(d->bytes + d->len - 8, 0, 8);
          }
        }
      }
    }
  }
  if (b.is_aot) {
    for (int k = 0; k < nnodes; k++) {
      const CLFlatNode *nd = FLAT_AT(nodes[k]);
      if ((nd->op == IC_BOUNDED_SWITCH || nd->op == IC_UNBOUNDED_SWITCH) &&
          CL_NODE_MISC(nd)) {
        CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
        int64_t cnt = CL_MiscJmpCount(m);
        if (cnt > 0 && find_data(&b, DK_JMPTAB, m) < 0) {
          DataItem *d = data_add(&b, DK_JMPTAB, 8, m);
          data_push(&b, d, NULL, (size_t)cnt * 8);
          memset(d->bytes + d->len - (size_t)cnt * 8, 0, (size_t)cnt * 8);
        }
      }
    }
  }
  AIWN_PROPAGATE(); // data_add()/data_push() failures during layout
  // data layout is computed AFTER the IR walk.  IC_SHORT_ADDR adds a
  // DK_SHORT item while lowering (see case IC_SHORT_ADDR), i.e. after this
  // point; assigning offsets earlier left that item at off=0 and made its
  // finalization overwrite the string/reloc items at the start of the blob.

  // ---- MIR module / function ------------------------------------------
  // the host ABI passes F64 parameters in XMM registers only.  Use the
  // declared parameter types on both sides of a call; no GPR shadow argument
  // is emitted for a float.  RAX remains the primary (i64 bit-pattern) return.
  // MIR returns the i64 bit pattern in RAX (TempleOS last-expression
  // rule); F64 functions additionally publish the same bits in XMM0 with a
  // custom insn just before RET, so host-ABI callers see the SysV result too.
  // SysV uses MIR's native two-result RET (I64->RAX, D->XMM0).  Win64
  // rejects nres>1, so publish XMM0 with a custom insn and return RAX only.
  MIR_type_t rts[2] = {MIR_T_I64, MIR_T_D};
  MIR_type_t *rt = rts;
  int nres = 1;
#if !AIWN_WIN64
  if (b.ret_f64)
    nres = 2;
#endif
  int np = info.param_count > 0 ? (int)info.param_count : 1;
  int *praw = flagbuf(&b, np);
  MIR_var_t *vars = calloc((size_t)np, sizeof *vars);
  MIR_reg_t *params = malloc((size_t)np * sizeof *params);
  for (int64_t i = 0; i < info.param_count; i++) {
    char name[24];
    snprintf(name, sizeof name, "arg%lld", (long long)i);
    if (info.has_cur_fun) {
      praw[i] = CL_FunMemberRaw(cc, i);
    } else {
      uint32_t argi = CL_ProArgIndex(cc, i);
      praw[i] =
          argi > 1 && argi < (uint32_t)n ? FLAT_PREV(argi)->raw : RT_I64i;
    }
    vars[i].type = praw[i] == RT_F64 ? MIR_T_D : MIR_T_I64;
    vars[i].name = strdup(name);
    vars[i].size = 0;
  }
  // the JIT compiler has cur_fun on its CCmpCtrl; an AOT body gets its
  // stable name from CL_AotSetFunName instead.  "fn" is the anonymous fallback
  // for statement compiles that are not part of a function body.
  const char *fname = b.is_aot ? b.aot_fun_name : CL_CurFuncName(cc);
  /* AOT bodies live in the image's bundle and are never callable in the build
     process.  A JIT compile in the same MIR context must not have its imports
     linked to an AOT function item of the same HolyC name (that item's
     machine_code is a bundle index, not a table address), so give AOT items a
     distinct linkage name. */
  const char *mname = fname && *fname ? fname : "fn";
#if AIWN_WASM_EMIT
  char aot_mname[256];
  if (b.is_aot) {
    snprintf(aot_mname, sizeof aot_mname, "aiwn$aot$%s", mname);
    mname = aot_mname;
  }
#endif
  int vararg_p = info.is_vargs || fun_is_vargs(declared_fun(&b, cc));
  // Only x86_64 uses SysV vararg %al/%ah semantics; on AArch64 (especially
  // Darwin's stack-vararg ABI), RV64, and WASM, HolyC varargs pass
  // (fixed..., argc, argv) as plain fixed parameters matching calls.inc.
#if AIWN_ARCH_X86_64
  if (vararg_p)
    b.func = MIR_new_vararg_func_arr(b.ctx, mname,
                                     (size_t)nres, rt, (size_t)info.param_count,
                                     vars);
  else
#endif
    b.func = MIR_new_func_arr(b.ctx, mname, (size_t)nres, rt,
                              (size_t)info.param_count, vars);
  aiwn_open_func = b.func;
  b.mf = b.func->u.func;
  b.mf->aiwn_aot = b.is_aot;
  for (int64_t i = 0; i < info.param_count; i++) {
    char name[24];
    snprintf(name, sizeof name, "arg%lld", (long long)i);
    params[i] = MIR_reg(b.ctx, name, b.mf);
  }
  free(vars);

  // The data blob lives AFTER the generated code in the same allocation (the
  // sink reserves data_total bytes for it), exactly like the Rust backend's
  // code+data blob.  data_addr() emits MIR_AIWN_BLOB_REF (`lea r, [rip+X]`)
  // per reference; the disp32 is finalized below once code_len is known.
  // Position-independent, so JIT and AOT share one encoding.

  // Frame: ALLOCA gives the base; frame_base = base + frame_size.
  int64_t min_off = 0;
  for (int i = 1; i < n; i++) {
    const CLFlatNode *nd = FLAT_AT(i);
    if (nd->op == IC_BASE_PTR && (int64_t)nd->integer < min_off)
      min_off = (int64_t)nd->integer;
  }
  int neg_span = (int)(-min_off);
  int frame_bytes =
      (int)align_up((size_t)b.frame_size + (size_t)neg_span + 16, 16);
  if (frame_bytes < 16)
    frame_bytes = 16;
  b.frame_alloc = new_i64(&b);
  emit2(&b, MIR_ALLOCA, rop(b.frame_alloc), iop(frame_bytes));
  b.frame_base = new_i64(&b);
  addi(&b, b.frame_base, b.frame_alloc, b.frame_size);

  // Physical pinned regs (global func regs) with shadow slots; save incoming.
  // each pinned GPR gets its OWN stack slot, exactly like the oracle's
  // `scratch_slot(b, 8)` saves (lib.rs:1553-1558).  Computing the slot address
  // as `frame_alloc + 16*(r-1)` wrote past the end of the HolyC frame whenever
  // the highest live reg id (e.g. R15 for Fs/Gs) exceeded the number of pinned
  // regs, clobbering the saved RBP/return address.
  for (int r = 0; r <= AIWN_MAX_REG_VAR; r++) {
    // x28 is the TLS pointer; it is never a general-purpose pin on aarch64.
    if (!aiwn_regvar_valid(r))
      continue;
    if (!regvar_regs[r] && !(has_pinned && r == AIWN_PINNED_GPR))
      continue;
    char ln[24];
    const char *rn = aiwn_hard_reg_names[r];
    snprintf(ln, sizeof ln, "pin%d", r);
    MIR_reg_t g = MIR_new_global_func_reg(b.ctx, b.mf, MIR_T_I64, ln, rn);
    MIR_reg_t sh = new_i64(&b);
    emit2(&b, MIR_ALLOCA, rop(sh), iop(8));
    if (b.npins == b.pincap) {
      int cap = b.pincap ? b.pincap * 2 : 8;
      void *p = realloc(b.pins, (size_t)cap * sizeof *b.pins);
      if (!p)
        FAIL("out of memory");
      b.pins = p;
      b.pincap = cap;
    }
    b.pins[b.npins].reg = g;
    b.pins[b.npins].shadow = sh;
    b.pins[b.npins].idx = r;
    b.npins++;
    emit2(&b, MIR_MOV, MIR_new_mem_op(b.ctx, MIR_T_I64, 0, sh, 0, 1), rop(g));
  }
  b.sub_ret = new_i64(&b);
  movi(&b, b.sub_ret, 0);

  // ---- pre-scan control-flow metadata --------------------------------
  // one continuation label per IC_SUB_CALL node (oracle
  // lib.rs:1738-1746). The continuation label is placed right after the
  // sub-call's jump, so the IC_SUB_RET dispatch resumes at the call site.
  MIR_label_t *sub_cont_idx = calloc((size_t)nnodes + 1, sizeof *sub_cont_idx);
  b.sub_ids = calloc((size_t)nnodes + 1, sizeof *b.sub_ids);
  if (!b.sub_ids)
    FAIL("out of memory");
  int nsub = 0;
  for (int k = 0; k < nnodes; k++)
    if (FLAT_AT(nodes[k])->op == IC_SUB_CALL) {
      sub_cont_idx[k] = nl(&b, "subcont");
      // continuation id = execution ordinal (oracle lib.rs:1741-1742).
      // Precomputed here instead of re-walking the IR at every sub-call/ret.
      b.sub_ids[k] = ++nsub;
    }
  if (label_nodes > 8) {
    int cap = 16;
    while (cap < 2 * label_nodes)
      cap *= 2;
    b.label_map = calloc((size_t)cap, sizeof *b.label_map);
    if (!b.label_map)
      FAIL("out of memory");
    b.label_map_cap = cap;
  }
  for (int k = 0; k < nnodes; k++) {
    const CLFlatNode *nd = FLAT_AT(nodes[k]);
    if (nd->op != IC_LABEL || !CL_NODE_MISC(nd))
      continue;
    CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
    int found = find_label(&b, m);
    if (found < 0) {
      if (b.nlabels == b.labelcap) {
        int cap = b.labelcap ? b.labelcap * 2 : 16;
        void *p = realloc(b.labels, (size_t)cap * sizeof *b.labels);
        if (!p)
          FAIL("out of memory");
        b.labels = p;
        b.labelcap = cap;
      }
      found = b.nlabels++;
      b.labels[found].m = m;
      b.labels[found].label = nl(&b, "prescan");
      if (b.label_map)
        label_map_insert(&b, m, found);
    }
    b.labels[found].last = k;
  }
  MIR_label_t *sc_begin = calloc((size_t)nnodes + 1, sizeof *sc_begin);
  MIR_label_t *sc_after = calloc((size_t)nnodes + 1, sizeof *sc_after);
  int *sc_kind = calloc((size_t)nnodes + 1, sizeof *sc_kind);
  int *sc_op_at = calloc((size_t)nnodes + 1, sizeof *sc_op_at);
  int *sc_op_for_rhs = calloc((size_t)nnodes + 1, sizeof *sc_op_for_rhs);
  MIR_reg_t *sc_phi = calloc((size_t)nnodes + 1, sizeof *sc_phi);
  MIR_label_t *sc_skip = calloc((size_t)nnodes + 1, sizeof *sc_skip);
  {
    int *sim = malloc((size_t)nnodes * sizeof *sim);
    int top = 0;
    for (int k = 0; k < nnodes; k++) {
      const CLFlatNode *nd = FLAT_AT(nodes[k]);
      int pop, push;
      rpn_arity(nd->op, nd->length, &pop, &push);
      if ((nd->op == IC_AND_AND || nd->op == IC_OR_OR) && top >= 2) {
        int rhs = sim[top - 1];
        sc_begin[rhs] = nl(&b, "sc_begin");
        sc_after[rhs] = nl(&b, "sc_after");
        sc_kind[rhs] = nd->op;
        sc_op_for_rhs[rhs] = k + 1;
      }
      if (pop > 0 && pop <= top) {
        int start = sim[top - pop];
        top -= pop;
        for (int j = 0; j < push; j++)
          sim[top++] = start;
      } else
        for (int j = 0; j < push; j++)
          sim[top++] = k;
    }
    free(sim);
    for (int i = 0; i < nnodes; i++)
      if (sc_op_for_rhs[i])
        sc_op_at[sc_op_for_rhs[i] - 1] = i + 1;
    free(sc_op_for_rhs);
  }
  unsigned char *chain = calloc((size_t)n + 1, 1);
  for (int k = 0; k < nnodes; k++) {
    int r = nodes[k];
    if (!is_relcmp(FLAT_AT(r)->op) || r <= 1)
      continue;
    uint32_t nx = CL_IrPrevExec(&arr, (uint32_t)r);
    uint32_t nxt = nx == CL_NODE_NONE ? CL_NODE_NONE
                                     : CL_IrLink(&arr, FLAT_AT(nx)->fwd);
    if (nxt == CL_NODE_NONE || nxt >= (uint32_t)n || !is_relcmp(FLAT_AT(nxt)->op))
      continue;
    uint32_t a1 = CL_IrLink(&arr, FLAT_AT(r)->arg1);
    if (a1 != CL_NODE_NONE && a1 < (uint32_t)n)
      chain[a1] = 1;
  }
  MIR_label_t sub_ret_default = nl(&b, "subret_dflt");

  // ---- prologue: parameters -------------------------------------------
  if (info.has_cur_fun) {
    for (int64_t i = 0; i < info.param_count; i++) {
      int64_t off = 0;
      int kind = CL_FunMemberSlot(cc, i, &off), raw = CL_FunMemberRaw(cc, i);
      Val dest;
      if (kind == 0) {
        MIR_reg_t a = new_i64(&b);
        addi(&b, a, b.frame_base, -off);
        dest = val_l(a, raw, 0);
      } else if (kind == 1) {
        int idx = -1;
        for (int p = 0; p < b.npins; p++)
          if (b.pins[p].idx == off)
            idx = p;
        dest = idx >= 0
                   ? val_pin(b.pins[idx].shadow, (int)off, raw, 0)
                   : val_reg(reg_slot(&b, &b.ireg, off, MIR_T_I64), raw, 0);
      } else if (kind == 2) {
        dest = val_reg(reg_slot(&b, &b.freg, off, MIR_T_D), raw, 0);
      } else
        FAIL("bad member slot kind %d for arg %lld", kind, (long long)i);
      // keep an F64 parameter in its incoming XMM register; the HolyC
      // frame slot is only materialized if something actually needs its bits.
      if (kind == 0 && fparam_forwardable_raw(praw[i]))
        dest.fparam = fparam_add(&b, off, params[i]);
      else
        store_lvalue(&b, &dest, raw, params[i]);
      if (info.is_vargs && i == info.param_count - 1)
        b.argv_reg = params[i];
    }
  } else {
    int64_t cnt = CL_ProArgCount(cc);
    if (cnt != info.param_count)
      FAIL("prologue arg mismatch %lld vs %lld", (long long)cnt,
           (long long)info.param_count);
    for (int64_t i = 0; i < cnt; i++) {
      uint32_t argi = CL_ProArgIndex(cc, i);
      if (argi == CL_NODE_NONE || argi <= 1 || argi >= (uint32_t)n)
        FAIL("prologue arg dest out of range");
      const CLFlatNode *dn = FLAT_PREV(argi);
      int raw = dn->raw;
      Val dest;
      int forwarded = 0;
      if (dn->op == IC_BASE_PTR) {
        MIR_reg_t a = new_i64(&b);
        addi(&b, a, b.frame_base, -(int64_t)dn->integer);
        dest = val_l(a, raw, 0);
        // forward the incoming XMM register instead of spilling it.
        if (fparam_forwardable_raw(praw[i])) {
          dest.fparam = fparam_add(&b, (int64_t)dn->integer, params[i]);
          forwarded = 1;
        }
      } else if (dn->op == IC_IREG) {
        int64_t id = (int64_t)dn->integer;
        int target = -1, idx = -1;
        // `reg Rn` parameters arrive encoded like locals (-2000-n, or
        // -1001 for R15), not as the raw physical id.  Decode them here or the
        // argument is stored to a stack slot and never loaded into the GPR.
        if (id < AIWN_REGVAR_BASE && id >= AIWN_REGVAR_BASE - AIWN_MAX_REG_VAR) {
          int k = (int)(AIWN_REGVAR_BASE - id);
          if (aiwn_regvar_valid(k))
            target = k;
        }
        else if (id == AIWN_PINNED_R15)
          target = 15;
        if (target >= 0)
          for (int p = 0; p < b.npins; p++)
            if (b.pins[p].idx == target)
              idx = p;
        dest = idx >= 0 ? val_pin(b.pins[idx].shadow, target, raw, 0)
                        : val_reg(reg_slot(&b, &b.ireg, id, MIR_T_I64), raw, 0);
      } else if (dn->op == IC_FREG) {
        dest = val_reg(reg_slot(&b, &b.freg, (int64_t)dn->integer, MIR_T_D),
                       raw, 0);
      } else
        FAIL("unsupported prologue dest type %d", dn->op);
      if (FLAT_AT(argi)->op == IC_GET_VARGS_PTR)
        b.argv_reg = params[i];
      if (!forwarded)
        store_lvalue(&b, &dest, raw, params[i]);
    }
  }
  // a varargs body reads the raw argument words from its frame, so all
  // forwarded F64 parameters must be present there before the body runs.
  if (vararg_p)
    fparam_materialize_all(&b);
  AIWN_PROPAGATE(); // prologue helpers (store_lvalue), pin/reg setup

  const LoweringFlow flow = {
    .nodes = nodes, .nnodes = nnodes,
    .sub_cont_idx = sub_cont_idx, .sub_ret_default = sub_ret_default,
    .sc_begin = sc_begin, .sc_after = sc_after, .sc_skip = sc_skip,
    .sc_phi = sc_phi, .sc_kind = sc_kind, .sc_op_at = sc_op_at, .chain = chain,
  };
  if (!lower_ir(&b, cc, heap, &flow))
    goto aiwn_fail;


#if AIWN_ARCH_WASM
  wasm_watch_jit_loops(&b);
#endif

  // Fallthrough return.
  restore_pins(&b);
  if (b.ret_f64) {
#if AIWN_WIN64
    MIR_reg_t z = new_i64(&b), pub = new_i64(&b);
    movi(&b, z, 0);
    mov(&b, pub, z);
    emit_insn(&b, MIR_aiwn_set_xmm0(b.ctx, rop(pub)));
    emit1(&b, MIR_RET, rop(z));
#else
    MIR_reg_t z = new_i64(&b), dz = new_i64(&b);
    movi(&b, z, 0);
    movi(&b, dz, 0);
    MIR_op_t rr[2] = {rop(z), rop(to_f64(&b, dz))};
    emit_arr(&b, MIR_RET, 2, rr);
#endif
  } else
    emit1(&b, MIR_RET, iop(0));

  // MIR_output() for all ~27k bootstrap compiles takes longer than the
  // harnesses' timeout.  With no AIWN_CL_DUMP_FN filter, emit a compact
  // per-function line (the pinned-accessor lines come from dump_pin); with a
  // filter, dump the full MIR of just that function.
  if (cl_dump_for(b.aot_fun_name ? b.aot_fun_name : CL_CurFuncName(cc)) ||
      cl_dump_fail()) {
    const char *filter = aiwn_env_cl_dump_fn();
    if (filter && *filter) {
      MIR_output(b.ctx, stderr);
      fprintf(stderr, "\n");
    } else
      fprintf(stderr, "CLIF: fn nodes=%d aot=%d pins=%d\n", nnodes, b.is_aot,
              b.npins);
  }
  { // temporary gen dump for && / || miscompile debugging
    static int gen_dbg_on = -1;
    if (gen_dbg_on < 0) {
      gen_dbg_on = aiwn_env_gendump() != NULL;
      if (gen_dbg_on)
        MIR_gen_set_debug_file(b.ctx, stderr);
    }
    if (gen_dbg_on)
      MIR_gen_set_debug_level(b.ctx, 1000);
  }
  MIR_finish_func(b.ctx);
  MIR_finish_module(b.ctx);
  aiwn_open_func = NULL; // the fail-path cleanup must not double-finish
  aiwn_open_ctx = NULL;

  if (!generate_code(&b, heap, dbg_info, dbg_min))
    goto aiwn_fail;

  if (res_sz)
    *res_sz = (int64_t)b.total;
  if (cl_debug())
    fprintf(
        stderr,
        "FUNC '%s' at %p size %zu aot=%d nodes=%d lines=%lld..%lld verify=%d\n",
        aiwn_compile_dbg_name(fname && *fname ? fname : CL_CurFuncName(cc),
                              &arr, (uint32_t)n),
        b.exec, b.total, b.is_aot, nnodes, (long long)dbg_min,
        (long long)dbg_max, CL_GetVerifyCode());

  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0 = 0;
  free(nodes);
  free(params);
  free(sub_cont_idx);
  free(b.sub_ids);
  free(b.fparams);
  free(sc_begin);
  free(sc_phi);
  free(sc_skip);
  free(sc_after);
  free(sc_kind);
  free(sc_op_at);
  free(chain);
  free(b.label_map);
  // publish the entry address so later function-pointer calls can use
  // this function's typed prototype (XMM for F64, %ah for varargs).
  {
    uint64_t mask = 0;
    // recompute here -- `praw` shares the scratch buffer that call
    // lowering reuses for per-argument MIR_T_D flags, so its contents at the
    // end of the walk are no longer the declared parameter types.
    for (int64_t i = 0; i < info.param_count && i < 64; i++) {
      int raw = info.has_cur_fun ? CL_FunMemberRaw(cc, i) : RT_I64i;
      if (!info.has_cur_fun) {
        uint32_t argi = CL_ProArgIndex(cc, i);
        if (argi > 1 && argi < (uint32_t)n)
          raw = FLAT_PREV(argi)->raw;
      }
      if (raw == RT_F64)
        mask |= 1ULL << (unsigned)i;
    }
    fnsig_add((uint64_t)(uintptr_t)b.exec, (int)info.param_count, mask,
              vararg_p);
  }
  free(b.call_vals);
  free(b.call_regs);
  free(b.call_flags);
  free(b.blob_refs);
  free(b.asm_relocs);
  for (int i = 0; i < b.ndata; i++)
    free(b.data[i].bytes);
  free(b.data);
  for (int i = 0; i < b.nimports; i++)
    free(b.imports[i].name);
  free(b.imports);
  for (int i = 0; i < b.ncall_targets; i++)
    free(b.call_targets[i].name);
  free(b.call_targets);
  for (int i = 0; i < b.nshorts; i++)
    free(b.shorts[i].name);
  free(b.shorts);
  free(b.labels);
  free(b.pins);
  free(b.ireg.v);
  free(b.ireg.ids);
  free(b.freg.v);
  free(b.freg.ids);
  free(b.ops);
#if defined(AIWN_MIR_APPLE_JIT)
  aiwn_flush_code(b.base, b.code_len);
#endif
  return (char *)b.exec;
aiwn_fail:
  // explicit error path (no longjmp).  The MIR context is
  // long-lived; close the module/function so the next compile works.
  if (aiwn_open_func)
    MIR_finish_func(aiwn_open_ctx);
  if (aiwn_open_ctx)
    MIR_finish_module(aiwn_open_ctx);
  aiwn_open_ctx = NULL;
  aiwn_open_func = NULL;
  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0 = 0;
  return NULL;
#undef FLAT_AT
#undef FLAT_PREV
}
