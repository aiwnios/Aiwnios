// HolyC IR stack arity and the MIR lowering pass.

// ---------------------------------------------------------------------------
// RPN arity (identical to rpn_arity() in the oracle)
// ---------------------------------------------------------------------------
static void rpn_arity(int ty, int64_t len, int *pop, int *push) {
  *push = *pop = 0;
  switch (ty) {
  case IC_I64:
  case IC_F64:
  case IC_STR:
  case IC_CHR:
  case IC_STATIC:
  case IC_BASE_PTR:
  case IC_IREG:
  case IC_FREG:
  case IC_GLOBAL:
  case IC_RELOC:
  case IC_SHORT_ADDR:
    *push = 1;
    return;
  case IC_NOP:
  case __IC_SET_FRAME_SIZE:
  case IC_SUB_PROLOG:
  case __IC_SET_STATIC_DATA:
  case __IC_STATICS_SIZE:
  case IC_LABEL:
  case IC_GOTO:
  case IC_SUB_CALL:
  case IC_SUB_RET:
  case IC_LOCK:
  case IC_RAW_BYTES:
    return;
  case IC_RET:
  case IC_GOTO_IF:
  case __IC_ARG:
  case IC_GET_VARGS_PTR:
  case IC_BOUNDED_SWITCH:
  case IC_UNBOUNDED_SWITCH:
    *pop = 1;
    return;
  case IC_CALL:
  case __IC_CALL:
    *pop = (int)(len > 0 ? len : 0) + 1;
    *push = 1;
    return;
  case __IC_VARGS:
    *pop = (int)(len > 0 ? len : 0);
    *push = 1;
    return;
  case IC_STORE:
    *pop = 2;
    return;
  case IC_NEG:
  case IC_POS:
  case IC_LNOT:
  case IC_BNOT:
  case IC_TO_I64:
  case IC_TO_F64:
  case IC_TO_BOOL:
  case IC_TYPECAST:
  case IC_SQRT:
  case IC_SQR:
  case IC_SQR_I64:
  case IC_SQR_U64:
  case IC_ABS:
  case IC_SIGN_I64:
  case IC_SIN:
  case IC_COS:
  case IC_TAN:
  case IC_ATAN:
  case IC_DEREF:
  case IC_ADDR_OF:
  case IC_POST_INC:
  case IC_POST_DEC:
  case IC_PRE_INC:
  case IC_PRE_DEC:
  case IC_LOAD:
  case IC_FS:
  case IC_GS:
    *pop = 1;
    *push = 1;
    return;
  default:
    *pop = 2;
    *push = 1;
    return;
  }
}
static int is_relcmp(int ty) {
  return ty == IC_LT || ty == IC_GT || ty == IC_LE || ty == IC_GE;
}

typedef struct {
  const int *nodes;
  int nnodes;
  MIR_label_t *sub_cont_idx;
  MIR_label_t sub_ret_default;
  MIR_label_t *sc_begin, *sc_after, *sc_skip;
  MIR_reg_t *sc_phi;
  int *sc_kind, *sc_op_at;
  const unsigned char *chain;
} LoweringFlow;

static int lower_ir(Be *b, CCmpCtrl *cc, CHeapCtrl *heap, const LoweringFlow *flow) {
  const CLIrArray *ir = b->ir;
  const int n = b->n, nnodes = flow->nnodes;
  const int *nodes = flow->nodes;
  MIR_label_t *sub_cont_idx = flow->sub_cont_idx;
  MIR_label_t sub_ret_default = flow->sub_ret_default;
  int sub_ret_default_placed = 0;
  MIR_label_t *sc_begin = flow->sc_begin, *sc_after = flow->sc_after,
              *sc_skip = flow->sc_skip;
  MIR_reg_t *sc_phi = flow->sc_phi;
  int *sc_kind = flow->sc_kind, *sc_op_at = flow->sc_op_at;
  const unsigned char *chain = flow->chain;
#define FLAT_AT(i) CL_IrNode(ir, (uint32_t)(i))
  Val *stack = malloc(((size_t)nnodes + 8) * sizeof *stack);
  if (!stack)
    FAIL("out of memory");
  int sp = 0;
  for (int k = 0; k < nnodes; k++) {
    int r = nodes[k];
    const CLFlatNode *nd = FLAT_AT(r);
    int ty = nd->op;
    b->line = nd->line;
    AIWN_PROPAGATE(); // a helper used by a previous node failed

    if (sc_op_at[k]) {
      int rhs = sc_op_at[k] - 1;
      if (aiwn_env_scdbg())
        fprintf(stderr, "SC-MERGE at node %d (op %d) rhs=%d phi=%d\n", k, ty,
                rhs, sc_phi[rhs]);
      if (sp < 1)
        FAIL("short-circuit rhs underflow");
      Val rv = stack[--sp];
      // MIR has no block params, so the && / || result must be one
      // register that BOTH paths store before the merge label (the oracle
      // merges through a Cranelift block param; lib.rs sc_active).
      MIR_reg_t merged = sc_phi[rhs] ? sc_phi[rhs] : new_i64(b);
      bini(b, MIR_NE, merged, ensure_bits(b, &rv), 0);
      if (sc_kind[rhs] == IC_OR_OR) {
        // ||: the RHS path must jump over the skip code, which carries the
        // true-side constant and could only be placed here (after the RHS).
        emit1(b, MIR_JMP, lop(b, sc_after[rhs]));
        ap(b, sc_skip[rhs]); // the skip label
        movi(b, merged, 1);
      }
      ap(b, sc_after[rhs]);
      stack[sp++] = val_r(merged, RT_I64i, (uint32_t)r);
      continue; // the && / || node is already consumed
    }
    if (sc_begin[k]) {
      if (aiwn_env_scdbg())
        fprintf(stderr, "SC-BEGIN at node %d (op %d) kind=%d\n", k, ty,
                sc_kind[k]);
      if (sp < 1)
        FAIL("short-circuit lhs underflow");
      Val lhs = stack[--sp];
      MIR_reg_t c = new_i64(b);
      bini(b, MIR_NE, c, ensure_bits(b, &lhs), 0);
      int is_and = sc_kind[k] == IC_AND_AND;
      MIR_label_t skip = nl(b, "sc_skip");
      sc_skip[k] = skip;
      MIR_reg_t phi = new_i64(b);
      sc_phi[k] = phi;
      if (is_and) {
        // &&: c != 0 -> RHS; c == 0 falls into the skip code below.
        MIR_op_t br1[3] = {lop(b, sc_begin[k]), rop(c), iop(0)};
        emit_arr(b, MIR_BNE, 3, br1);
        ap(b, skip);
        movi(b, phi, 0);
        emit1(b, MIR_JMP, lop(b, sc_after[k]));
        ap(b, sc_begin[k]);
      } else {
        // ||: c != 0 -> skip code (emitted at the merge); c == 0 -> RHS.
        MIR_op_t br1[3] = {lop(b, skip), rop(c), iop(0)};
        emit_arr(b, MIR_BNE, 3, br1);
        ap(b, sc_begin[k]);
      }
    }
    if (ty == IC_LABEL) {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int li = find_label(b, m);
      if (li >= 0 && b->labels[li].last == k)
        ap(b, b->labels[li].label);
      sp = 0;
      continue;
    }

    switch (ty) {
    case IC_NOP:
    case __IC_SET_FRAME_SIZE:
    case __IC_ARG:
    case IC_SUB_PROLOG:
      break;
    case IC_LOAD: {
      if (sp < 1)
        FAIL("load underflow");
      Val src = stack[--sp];
      MIR_reg_t ptr = ensure_bits(b, &src);
      stack[sp++] =
          val_r(load_from(b, ptr, nd->raw), nd->raw, (uint32_t)r);
      break;
    }
    case IC_STORE: {
      if (sp < 2)
        FAIL("store underflow");
      Val val = stack[--sp], dest = stack[--sp];
      // a store through an opaque pointer may target a forwarded
      // parameter slot; materialize those slots before the write.
      int known_frame_slot = dest.kind == VK_LVALUE &&
                             dest.origin < (uint32_t)n &&
                             FLAT_AT(dest.origin)->op == IC_BASE_PTR;
      if (!dest.fparam && !known_frame_slot)
        fparam_materialize_all(b);
      MIR_reg_t bits = ensure_bits(b, &val);
      store_lvalue(b, &dest, nd->raw, bits);
      break;
    }
    case IC_FS:
    case IC_GS: {
      // segment-relative loads are pure IR.  The offset operand is
      // always an IC_I64 constant produced from __Fs/__Gs; no C helper exists.
      if (sp < 1)
        FAIL("fs/gs underflow");
      Val op = stack[--sp];
      if (!(op.origin < (uint32_t)n && FLAT_AT(op.origin)->op == IC_I64))
        FAIL("fs/gs offset must be a constant");
      MIR_reg_t sg = new_i64(b);
      emit_insn(b, MIR_aiwn_seg_load(b->ctx, rop(sg), ty == IC_GS,
                                      (int64_t)FLAT_AT(op.origin)->integer));
      stack[sp++] = val_r(sg, RT_I64i, (uint32_t)r);
      break;
    }
    case IC_LOCK:
      break;
    case __IC_SET_STATIC_DATA: {
      if (b->statics_idx == SIZE_MAX)
        FAIL("__IC_SET_STATIC_DATA without statics area");
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int64_t off = CL_MiscInteger(m), len = CL_MiscStrLen(m);
      // oracle clamps negative offsets to 0 (lib.rs:1940).
      if (off < 0)
        off = 0;
      DataItem *d = &b->data[b->statics_idx];
      if (len > 0 && off + len <= (int64_t)d->len)
        memcpy(d->bytes + off, CL_MiscStr(m), (size_t)len);
      else if (len > 0)
        FAIL("__IC_SET_STATIC_DATA out of range");
      break;
    }
    case IC_I64:
    case IC_CHR: {
      int raw = nd->raw;
      if (raw == RT_F64)
        raw = RT_I64i;
      MIR_reg_t v = new_i64(b);
      movi(b, v, (int64_t)nd->integer);
      Val x = val_r(v, raw, (uint32_t)r);
      int64_t ip = (int64_t)nd->integer;
      if (ip >= 0x10000 && aiwn_valid_call_target((void *)(uintptr_t)ip, b->is_aot))
        x.known_addr = ip;
      stack[sp++] = x;
      break;
    }
    case IC_F64: {
      MIR_reg_t v = new_i64(b);
      movi(b, v, (int64_t)nd->integer);
      stack[sp++] = val_r(v, RT_F64, (uint32_t)r);
      break;
    }
    case IC_STR: {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      if (b->strings_on_heap) {
        MIR_reg_t v = new_i64(b);
        movi(b, v, m && CL_MiscStr(m) ? (int64_t)(uintptr_t)CL_MiscStr(m) : 0);
        CL_MiscStealStr(m);
        stack[sp++] = val_r(v, nd->raw, (uint32_t)r);
      } else {
        int idx = find_data(b, DK_BYTES, m);
        if (idx < 0)
          FAIL("string data item missing");
        stack[sp++] = val_r(data_addr(b, idx, 0), nd->raw, (uint32_t)r);
      }
      break;
    }
    case IC_BASE_PTR: {
      MIR_reg_t a = new_i64(b);
      addi(b, a, b->frame_base, -(int64_t)nd->integer);
      Val x = val_l(a, nd->raw, (uint32_t)r);
      x.is_frame = 1;
      // consume an unescaped F64 parameter straight from its incoming
      // XMM register.  Keep the slot address so &param can materialize it.
      // The alias is recorded even when this node is typed as a pointer
      // (e.g. `&param`), so taking the address invalidates the register.
      int fp = fparam_find(b, (int64_t)nd->integer);
      if (fp) {
        x.fparam = fp;
        if (is_f64(nd->raw)) {
          x = val_reg(b->fparams[fp - 1].reg, nd->raw, (uint32_t)r);
          x.addr = a;
          x.fparam = fp;
        }
      }
      stack[sp++] = x;
      break;
    }
    case IC_IREG:
    case IC_FREG: {
      int64_t id = (int64_t)nd->integer;
      if (ty == IC_IREG && id < AIWN_REGVAR_BASE &&
          id >= AIWN_REGVAR_BASE - AIWN_MAX_REG_VAR &&
          aiwn_regvar_valid((int)(AIWN_REGVAR_BASE - id))) {
        int target = (int)(AIWN_REGVAR_BASE - id), idx = -1;
        for (int p = 0; p < b->npins; p++)
          if (b->pins[p].idx == target)
            idx = p;
        stack[sp++] = idx >= 0 ? val_pin(b->pins[idx].shadow, target,
                                         nd->raw, (uint32_t)r)
                               : val_reg(reg_slot(b, &b->ireg, id, MIR_T_I64),
                                         nd->raw, (uint32_t)r);
      } else if (ty == IC_IREG && id == AIWN_PINNED_R15) {
        int idx = -1;
        for (int p = 0; p < b->npins; p++)
          if (b->pins[p].idx == 15)
            idx = p;
        stack[sp++] = idx >= 0 ? val_pin(b->pins[idx].shadow, 15, nd->raw,
                                         (uint32_t)r)
                               : val_reg(reg_slot(b, &b->ireg, id, MIR_T_I64),
                                         nd->raw, (uint32_t)r);
      } else {
        stack[sp++] = val_reg(reg_slot(b, ty == IC_IREG ? &b->ireg : &b->freg,
                                       id, ty == IC_IREG ? MIR_T_I64 : MIR_T_D),
                              nd->raw, (uint32_t)r);
      }
      break;
    }
    case IC_STATIC: {
      MIR_reg_t a = new_i64(b);
      movi(b, a, (int64_t)nd->integer);
      stack[sp++] = val_l(a, nd->raw, (uint32_t)r);
      break;
    }
    case __IC_STATIC_REF: {
      if (b->statics_idx == SIZE_MAX)
        FAIL("__IC_STATIC_REF without statics area");
      stack[sp++] =
          val_l(data_addr(b, (int)b->statics_idx, (int64_t)nd->integer),
                nd->raw, (uint32_t)r);
      break;
    }
    case IC_GLOBAL: {
      CHashGlblVar *g = (CHashGlblVar *)CL_NODE_MISC(nd);
      int kind = CL_GlobalKind(g);
      if (kind == 1) {
        void *f = CL_GlobalPtr(g);
        if (aiwn_valid_call_target(f, b->is_aot)) {
          MIR_reg_t v = new_i64(b);
          movi(b, v, (int64_t)(uintptr_t)f);
          Val x = val_r(v, RT_FUNC, (uint32_t)r);
          x.known_addr = (int64_t)(uintptr_t)f;
          stack[sp++] = x;
        } else {
          CCodeMisc *m = CL_GlobalRelocMisc(cc, g);
          int idx = find_data(b, DK_RELOC, m);
          if (idx < 0)
            FAIL("global reloc slot missing");
          MIR_reg_t slot = data_addr(b, idx, 0), v = new_i64(b);
          emit2(b, MIR_MOV, rop(v),
                MIR_new_mem_op(b->ctx, MIR_T_I64, 0, slot, 0, 1));
          stack[sp++] = val_r(v, RT_FUNC, (uint32_t)r);
        }
      } else if (kind == 2) {
        if (cl_debug())
          fprintf(stderr, "GLBL-JIT name=%s addr=%p raw=%d\n", CL_GlobalName(g),
                  CL_GlobalPtr(g), CL_GlobalRawType(g));
        void *p = CL_GlobalPtr(g);
        // the oracle fails compilation on an unresolved JIT global
        // (lib.rs:2076-2084) rather than silently emitting a NULL slot.
        if (!b->is_aot && !p)
          FAIL("unresolved global");
        if (b->is_aot || !p) {
          CCodeMisc *m = CL_GlobalRelocMisc(cc, g);
          int idx = find_data(b, DK_RELOC, m);
          if (idx < 0)
            FAIL("global reloc slot missing");
          MIR_reg_t slot = data_addr(b, idx, 0), a = new_i64(b);
          emit2(b, MIR_MOV, rop(a),
                MIR_new_mem_op(b->ctx, MIR_T_I64, 0, slot, 0, 1));
          stack[sp++] = val_l(a, CL_GlobalRawType(g), (uint32_t)r);
        } else {
          MIR_reg_t a = new_i64(b);
          movi(b, a, (int64_t)(uintptr_t)p);
          stack[sp++] = val_l(a, CL_GlobalRawType(g), (uint32_t)r);
        }
      } else
        FAIL("global kind unknown");
      break;
    }
    case IC_RELOC: {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      const char *nm = CL_RelocName(m);
      if (!b->is_aot && nm && *nm) {
        void *p = CL_SymValByName(nm);
        if (p) {
          MIR_reg_t v = new_i64(b);
          movi(b, v, (int64_t)(uintptr_t)p);
#if AIWN_WASM_EMIT
          int64_t addend = CL_RelocAddend(m);
          if (addend) {
            MIR_reg_t c = new_i64(b);
            movi(b, c, addend);
            bin(b, MIR_ADD, v, v, c);
          }
#endif
          Val x = val_r(v, nd->raw, (uint32_t)r);
          stack[sp++] = x;
          break;
        }
      }
      int idx = find_data(b, DK_RELOC, m);
      if (idx < 0)
        FAIL("reloc slot missing");
      MIR_reg_t slot = data_addr(b, idx, 0), v = new_i64(b);
      emit2(b, MIR_MOV, rop(v),
            MIR_new_mem_op(b->ctx, MIR_T_I64, 0, slot, 0, 1));
      // the self-hosted compiler folds `global + constant` (array
      // element indices and friends) into the reloc misc's HolyC-tail offset.
      // The wasm loader resolves slots by name only (no addend), so the
      // backend must add it here; the native loader applies the IET offset
      // word itself, and native JIT miscs are C-layout (byte 156 is not the
      // HolyC tail) -- adding it on native double-applies/corrupts (fb0d0f8
      // broke native RUN; verified by bisect).
#if AIWN_WASM_EMIT
      int64_t addend = CL_RelocAddend(m);
      if (addend) {
        MIR_reg_t c = new_i64(b);
        movi(b, c, addend);
        bin(b, MIR_ADD, v, v, c);
      }
#endif
      Val x = val_r(v, nd->raw, (uint32_t)r);
      stack[sp++] = x;
      break;
    }
    case IC_SHORT_ADDR: {
      // AOT-only address-of-label value.  The oracle uses a colocated
      // sym_ref (lib.rs:2991-3000 -> 591-599): a PC-relative disp32 that
      // FillInShortCalls patches with `fun->exe_addr - (rip+4)`.  Emit the
      // same shape with a blob-ref `lea dst,[rip+disp32]` whose site is
      // registered as a short ref instead of a blob-internal address.
      // On AArch64 a sym_ref cannot be a materialized function address with
      // ADR (limited to +/-1 MiB), so use the same relocation-slot model as
      // DK_RELOC: ADR to the slot, then load the 64-bit address from it.  The
      // HolyC AOT writer patches that slot with IET_IMM_I64.
      if (!b->is_aot)
        FAIL("IC_SHORT_ADDR outside AOT");
      CCodeMisc *sm = (CCodeMisc *)CL_NODE_MISC(nd);
      if (!sm)
        FAIL("IC_SHORT_ADDR without a symbol");
      int idx = find_data(b, DK_SHORT, sm);
      if (idx < 0) {
        DataItem *d = data_add(b, DK_SHORT, 8, sm);
        data_push(b, d, NULL, 8);
        memset(d->bytes + d->len - 8, 0, 8);
        idx = b->ndata - 1;
      }
      MIR_reg_t v = data_addr(b, idx, 0);
#if AIWN_CAP_DEREF_VIA_LOAD
      MIR_reg_t a = new_i64(b);
      emit2(b, MIR_MOV, rop(a),
            MIR_new_mem_op(b->ctx, MIR_T_I64, 0, v, 0, 1));
      stack[sp++] = val_r(a, nd->raw, (uint32_t)r);
#else
      stack[sp++] = val_r(v, nd->raw, (uint32_t)r);
#endif
      break;
    }
    case IC_DEREF: {
      if (sp < 1)
        FAIL("deref underflow");
      Val src = stack[--sp];
      if (nd->raw == RT_FUNC) {
        if (src.kind == VK_LVALUE) {
          Val x = val_r(ensure_bits(b, &src), RT_FUNC, (uint32_t)r);
          x.addr = src.addr;
          x.known_addr = src.known_addr;
          stack[sp++] = x;
        } else
          stack[sp++] = val_l(ensure_bits(b, &src), RT_FUNC, (uint32_t)r);
      } else {
        // a forwarded F64 parameter has both a value and a frame
        // address; a dereference needs the slot, so materialize it first.
        if (src.fparam && src.kind == VK_REG) {
          fparam_materialize(b, src.fparam);
          src = val_l(src.addr, src.raw, src.origin);
        }
        // stock-quirk repair (lib.rs:2161-2177).  The Src compiler's
        // IMM_I64->IMM_F64 pass can hand us an F64 constant whose VALUE is
        // the address; use the value, not its IEEE-754 bit pattern.
        MIR_reg_t ptr = 0;
        if (src.origin < (uint32_t)n && FLAT_AT(src.origin)->op == IC_F64) {
          uint64_t bits = FLAT_AT(src.origin)->integer;
          double f;
          memcpy(&f, &bits, sizeof f);
          if (isfinite(f) && f >= 65536.0 && f < 140737488355328.0 &&
              f == trunc(f)) {
            ptr = new_i64(b);
            movi(b, ptr, (int64_t)f);
          }
        }
        if (!ptr)
          ptr = ensure_bits(b, &src);
        stack[sp++] = val_l(ptr, nd->raw, (uint32_t)r);
      }
      break;
    }
    case IC_ADDR_OF: {
      if (sp < 1)
        FAIL("addr_of underflow");
      Val src = stack[--sp];
      if (src.fparam)
        fparam_materialize(b, src.fparam);
      MIR_reg_t a = src.kind == VK_LVALUE   ? src.addr
                    : src.kind == VK_REG    ? src.addr
                    : src.kind == VK_PINNED ? src.shadow
                                            : src.bits;
      if (!a)
        FAIL("addr_of of value without address");
      // the parser tags ADDR_OF of an F64[] element as RT_F64 (its
      // element type), but the value is an address.  Keeping RT_F64 here makes
      // call marshalling run the F64->I64 numeric conversion on the bit
      // pattern, passing NULL instead of the array address (MatrixLookAt ->
      // MatrixInvert).  An address is always a pointer.
      stack[sp++] = val_r(a, RT_PTR, (uint32_t)r);
      break;
    }
    case IC_COMMA: {
      if (sp < 2)
        FAIL("comma underflow");
      Val right = stack[--sp];
      sp--;
      stack[sp++] = val_r(ensure_bits(b, &right), nd->raw, (uint32_t)r);
      break;
    }
    case IC_EQ:
    case IC_ADD_EQ:
    case IC_SUB_EQ:
    case IC_MUL_EQ:
    case IC_DIV_EQ:
    case IC_LSH_EQ:
    case IC_RSH_EQ:
    case IC_AND_EQ:
    case IC_OR_EQ:
    case IC_XOR_EQ:
    case IC_MOD_EQ: {
      if (sp < 2)
        FAIL("assign underflow");
      Val right = stack[--sp], lhs = stack[--sp];
      if (lhs.kind == VK_RVALUE && !lhs.bits)
        FAIL("assignment to non-lvalue");
      int lr = lhs.raw;
      MIR_reg_t rb = ensure_bits(b, &right);
      if (ty == IC_EQ && is_f64(lr) != is_f64(right.raw))
        rb = is_f64(lr) ? int_to_f64(b, rb, right.raw)
                        : box_float(b, to_f64(b, rb), lr);
      int done = 0;
      if ((lhs.kind == VK_REG || lhs.kind == VK_PINNED) && ty != IC_EQ) {
        MIR_reg_t old = ensure_bits(b, &lhs);
        rb = compound(b, ty, old, lr, rb, right.raw);
      } else if (lhs.kind == VK_LVALUE && ty != IC_EQ &&
                 (nd->flags & ICF_LOCK_EXPR) && !is_f64(lr) &&
                 (ty == IC_ADD_EQ || ty == IC_SUB_EQ || ty == IC_AND_EQ ||
                  ty == IC_OR_EQ || ty == IC_XOR_EQ)) {
        MIR_reg_t prev = atomic_rmw(b, lr, lhs.addr, atomic_op(ty), rb);
        MIR_insn_code_t op = ty == IC_ADD_EQ   ? MIR_ADD
                             : ty == IC_SUB_EQ ? MIR_SUB
                             : ty == IC_AND_EQ ? MIR_AND
                             : ty == IC_OR_EQ  ? MIR_OR
                                               : MIR_XOR;
        bin(b, op, rb, prev, rb);
        stack[sp++] = val_r(rb, lr, (uint32_t)r);
        done = 1;
      } else if (lhs.kind == VK_LVALUE && ty != IC_EQ) {
        MIR_reg_t old = load_from(b, lhs.addr, lr);
        rb = compound(b, ty, old, lr, rb, right.raw);
      } else if (lhs.kind != VK_REG && lhs.kind != VK_PINNED &&
                 lhs.kind != VK_LVALUE && ty != IC_EQ) {
        MIR_reg_t old = ensure_bits(b, &lhs);
        rb = compound(b, ty, old, lr, rb, right.raw);
      }
      if (!done) {
        if (lhs.kind == VK_RVALUE) {
          // assignment to a true non-lvalue (no reg, pin, or
          // address).  Stock's ic_eq discards the store (a
          // register-to-register move nobody reads) and the expression
          // value is the computed result; reachable from ordinary HolyC
          // like `A && b = c` (TempleCraft.HC:1201).
          // Note: compound() already ran above for non-IC_EQ when
          // lhs.kind != VK_REG/VK_PIN/VK_LVALUE.
        } else
          store_lvalue(b, &lhs, lr, rb);
        stack[sp++] = val_r(rb, lr, (uint32_t)r);
      }
      break;
    }
    case IC_POST_INC:
    case IC_POST_DEC:
    case IC_PRE_INC:
    case IC_PRE_DEC: {
      if (sp < 1)
        FAIL("incdec underflow");
      Val lhs = stack[--sp];
      int raw = lhs.raw, amt = (int)nd->integer;
      int inc = ty == IC_POST_INC || ty == IC_PRE_INC;
      int post = ty == IC_POST_INC || ty == IC_POST_DEC;
      MIR_reg_t old, nv, rv;
      if (lhs.kind == VK_REG || lhs.kind == VK_PINNED) {
        old = ensure_bits(b, &lhs);
        if (is_f64(raw)) {
          MIR_reg_t f = to_f64(b, old), am = new_i64(b), dl, res = new_d(b);
          movi(b, am, amt);
          dl = int_to_f64(b, am, RT_I64i);
          bin(b, inc ? MIR_DADD : MIR_DSUB, res, f, dl);
          nv = from_f64(b, res);
        } else {
          nv = new_i64(b);
          bini(b, inc ? MIR_ADD : MIR_SUB, nv, old, amt);
        }
        store_lvalue(b, &lhs, raw, nv);
        stack[sp++] = val_r(post ? old : nv, raw, (uint32_t)r);
        break;
      }
      MIR_reg_t addr = lhs.addr;
      if (!addr)
        FAIL("incdec non-lvalue");
      if ((nd->flags & ICF_LOCK_EXPR) && !is_f64(raw)) {
        MIR_reg_t wide = new_i64(b);
        movi(b, wide, amt);
        MIR_reg_t prev =
            atomic_rmw(b, raw, addr, inc ? MIR_ADD : MIR_SUB, wide);
        rv = post ? prev : new_i64(b);
        if (!post)
          bin(b, inc ? MIR_ADD : MIR_SUB, rv, prev, wide);
        stack[sp++] = val_r(rv, raw, (uint32_t)r);
        break;
      }
      if (!lhs.is_frame)
        emit_bounds_check(b, addr, raw_bytes(raw));
      old = load_from(b, addr, raw);
      if (is_f64(raw)) {
        MIR_reg_t am = new_i64(b), dl, res = new_d(b), f = to_f64(b, old);
        movi(b, am, amt);
        dl = int_to_f64(b, am, RT_I64i);
        bin(b, inc ? MIR_DADD : MIR_DSUB, res, f, dl);
        {
          MIR_reg_t bits = from_f64(b, res);
          store_to(b, addr, raw, bits);
          rv = post ? old : bits;
        }
      } else {
        nv = new_i64(b);
        bini(b, inc ? MIR_ADD : MIR_SUB, nv, old, amt);
        store_to(b, addr, raw, nv);
        rv = post ? old : nv;
      }
      stack[sp++] = val_r(rv, raw, (uint32_t)r);
      break;
    }
    case IC_ADD:
    case IC_SUB:
    case IC_MUL:
    case IC_DIV:
    case IC_MOD:
    case IC_AND:
    case IC_OR:
    case IC_XOR:
    case IC_LSH:
    case IC_RSH:
    case IC_POW:
    case IC_MAX_I64:
    case IC_MIN_I64:
    case IC_MAX_U64:
    case IC_MIN_U64:
    case IC_MAX_F64:
    case IC_MIN_F64:
    case IC_BT:
    case IC_BTC:
    case IC_BTS:
    case IC_BTR:
    case IC_LBTC:
    case IC_LBTS:
    case IC_LBTR: {
      if (sp < 2)
        FAIL("binop underflow");
      Val right = stack[--sp], left = stack[--sp];
      int lr = left.raw, rr = right.raw;
      // an F64 operand must stay in XMM.  ensure_bits() would bitcast
      // it to a GPR, and as_f64() would bitcast straight back; consume the
      // D value directly instead.  Bitstring ops still need raw bits.
      int fop = (ty < IC_BT || ty > IC_LBTR) &&
                (is_f64(nd->raw) || (is_f64(lr) && is_f64(rr)));
      // see f64_byte_offset() -- recognize ADDR_OF +/- F64 byte offset.
      int ptr_off = 0;
      int64_t ptr_imm = 0;
      const CLFlatNode *ln = left.origin < (uint32_t)n
                                 ? FLAT_AT(left.origin) : NULL;
      const CLFlatNode *rn = right.origin < (uint32_t)n
                                 ? FLAT_AT(right.origin) : NULL;
      const CLFlatNode *cn = NULL;
      if ((ty == IC_ADD || ty == IC_SUB) && fop && ln && rn) {
        if (ln->op == IC_ADDR_OF && rn->op == IC_F64)
          cn = rn;
        else if (rn->op == IC_ADDR_OF && ln->op == IC_F64 &&
                 ty == IC_ADD)
          cn = ln;
        if (cn)
          ptr_imm = f64_byte_offset((uint64_t)cn->integer, &ptr_off);
      }
      MIR_reg_t lb = 0, rb = 0, res;
      if (!fop) {
        lb = ensure_bits(b, &left);
        rb = ensure_bits(b, &right);
      }
#define F64_ARG(v) (fop ? ensure_f64(b, &(v)) : as_f64(b, lb, (v).raw))
      if (ty >= IC_BT && ty <= IC_LBTR) {
        res = emit_bitstring(b, lb, rb, ty);
      } else if (ty == IC_POW) {
        MIR_reg_t a = F64_ARG(left), c = F64_ARG(right), d = new_d(b);
        MIR_item_t pr = get_proto(b, 2, (int[]){1, 1}, 1);
        MIR_reg_t faddr = helper_addr(b, cc, "CL_Pow", &CL_Pow);
        MIR_reg_t aa[2] = {a, c};
        emit_call(b, "CL_Pow", NULL, pr, rop(faddr), d, aa, 2);
        res = from_f64(b, d);
      } else if (ty == IC_ADD || ty == IC_SUB || ty == IC_MUL || ty == IC_DIV) {
        if (ptr_off) {
          // Pointer + integral F64 byte offset: keep it in the integer domain.
          int addr_left = ln->op == IC_ADDR_OF;
          MIR_reg_t p = ensure_bits(b, addr_left ? &left : &right);
          MIR_reg_t d = new_i64(b);
          if (ptr_imm == 0)
            movi(b, d, 0);
          if (ty == IC_SUB && addr_left) {
            if (ptr_imm)
              bini(b, MIR_SUB, d, p, ptr_imm);
            else
              bin(b, MIR_SUB, d, p, d);
          } else {
            if (ptr_imm)
              bini(b, MIR_ADD, d, p, ptr_imm);
            else
              bin(b, MIR_ADD, d, p, d);
          }
          res = d;
        } else if (fop) {
          MIR_reg_t a = ensure_f64(b, &left), c = ensure_f64(b, &right),
                    d = new_d(b);
          bin(b,
              ty == IC_ADD   ? MIR_DADD
              : ty == IC_SUB ? MIR_DSUB
              : ty == IC_MUL ? MIR_DMUL
                             : MIR_DDIV,
              d, a, c);
          res = from_f64(b, d);
        } else {
          res = new_i64(b);
          MIR_insn_code_t op = ty == IC_ADD   ? MIR_ADD
                               : ty == IC_SUB ? MIR_SUB
                               : ty == IC_MUL ? MIR_MUL
                               : (raw_unsigned(lr) || raw_unsigned(rr))
                                   ? MIR_UDIV
                                   : MIR_DIV;
          bin(b, op, res, lb, rb);
        }
      } else {
        res = new_i64(b);
        switch (ty) {
        case IC_AND:
          bin(b, MIR_AND, res, lb, rb);
          break;
        case IC_OR:
          bin(b, MIR_OR, res, lb, rb);
          break;
        case IC_XOR:
          bin(b, MIR_XOR, res, lb, rb);
          break;
        case IC_LSH:
          bin(b, MIR_LSH, res, lb, rb);
          break;
        case IC_RSH:
          bin(b, raw_unsigned(lr) ? MIR_URSH : MIR_RSH, res, lb, rb);
          break;
        case IC_MOD:
          if (fop)
            res = fmod_inline(b, ensure_f64(b, &left), ensure_f64(b, &right),
                              nd->raw);
          else
            bin(b, raw_unsigned(lr) || raw_unsigned(rr) ? MIR_UMOD : MIR_MOD,
                res, lb, rb);
          break;
        case IC_MAX_I64:
        case IC_MIN_I64:
        case IC_MAX_U64:
        case IC_MIN_U64:
        case IC_MAX_F64:
        case IC_MIN_F64: {
          MIR_reg_t choose = new_i64(b);
          if (is_f64(nd->raw)) {
            MIR_reg_t a = ensure_f64(b, &left), c = ensure_f64(b, &right);
            bin(b, ty == IC_MAX_F64 ? MIR_DGE : MIR_DLE, choose, a, c);
            res = select_reg(b, MIR_T_D, choose, a, c);
          } else {
            MIR_insn_code_t op = ty == IC_MAX_I64   ? MIR_GE
                                 : ty == IC_MIN_I64 ? MIR_LE
                                 : ty == IC_MAX_U64 ? MIR_UGE
                                                    : MIR_ULE;
            bin(b, op, choose, lb, rb);
            res = select_reg(b, MIR_T_I64, choose, lb, rb);
          }
          break;
        }
        default:
          FAIL("pow unsupported");
        }
      }
#undef F64_ARG
      stack[sp++] = val_r(res, nd->raw, (uint32_t)r);
      break;
    }
    case IC_EQ_EQ:
    case IC_NE:
    case IC_LT:
    case IC_GT:
    case IC_LE:
    case IC_GE: {
      if (sp < 2)
        FAIL("cmp underflow");
      Val right = stack[--sp], left = stack[--sp];
      int rr = right.raw, link = chain[r] || left.chain_hi != 0;
      // F64 comparisons consume the D value directly; only chained
      // relational compares reuse the previous I64 operand.
      int fcmp = !link && (is_f64(left.raw) || is_f64(rr));
      MIR_reg_t rb, lb, lr;
      if (fcmp) {
        MIR_reg_t a = ensure_f64(b, &left), z = ensure_f64(b, &right);
        MIR_insn_code_t cc = ty == IC_EQ_EQ ? MIR_DEQ
                             : ty == IC_NE  ? MIR_DNE
                             : ty == IC_LT  ? MIR_DLT
                             : ty == IC_GT  ? MIR_DGT
                             : ty == IC_LE  ? MIR_DLE
                                            : MIR_DGE;
        MIR_reg_t c = new_i64(b);
        bin(b, cc, c, a, z);
        stack[sp++] = val_r(c, nd->raw, (uint32_t)r);
        break;
      }
      rb = ensure_bits(b, &right);
      if (link && left.chain_hi) {
        lb = left.chain_hi;
        lr = left.chain_hi_raw;
      } else {
        lr = left.raw;
        lb = ensure_bits(b, &left);
      }
      MIR_reg_t c = emit_cmp(b, ty, lb, lr, rb, rr);
      if (link && left.chain_bool) {
        MIR_reg_t comb = new_i64(b);
        bin(b, MIR_AND, comb, left.chain_bool, c);
        c = comb;
      }
      Val x = val_r(c, nd->raw, (uint32_t)r);
      if (link) {
        x.chain_hi = rb;
        x.chain_hi_raw = rr;
        x.chain_bool = c;
      }
      stack[sp++] = x;
      break;
    }
    case IC_AND_AND:
    case IC_OR_OR:
    case IC_XOR_XOR: {
      if (sp < 2)
        FAIL("logic underflow");
      Val right = stack[--sp], left = stack[--sp];
      MIR_reg_t a = boolify(b, &left), c = boolify(b, &right),
                r2 = new_i64(b);
      bin(b,
          ty == IC_AND_AND ? MIR_AND
          : ty == IC_OR_OR ? MIR_OR
                           : MIR_XOR,
          r2, a, c);
      stack[sp++] = val_r(r2, nd->raw, (uint32_t)r);
      break;
    }
    case IC_NEG:
    case IC_POS:
    case IC_LNOT:
    case IC_BNOT:
    case IC_TO_BOOL:
    case IC_TO_I64:
    case IC_TO_F64:
    case IC_TYPECAST:
    case IC_SQRT:
    case IC_SQR:
    case IC_SQR_I64:
    case IC_SQR_U64:
    case IC_ABS:
    case IC_SIGN_I64:
    case IC_SIN:
    case IC_COS:
    case IC_TAN:
    case IC_ATAN: {
      if (sp < 1)
        FAIL("unop underflow");
      Val src = stack[--sp];
      int sr = src.raw, tr = nd->raw;
      MIR_reg_t v = ensure_bits(b, &src), res;
      if (ty == IC_POS || ty == IC_TYPECAST) {
        if (src.kind == VK_LVALUE) {
          stack[sp++] = val_l(src.addr, tr, (uint32_t)r);
          break;
        }
        res = v;
      } else if (ty == IC_NEG) {
        if (is_f64(sr)) {
          MIR_reg_t d = new_d(b);
          emit_insn(b, MIR_aiwn_dneg(b->ctx, rop(d), rop(to_f64(b, v))));
          res = from_f64(b, d);
        } else {
          MIR_reg_t z = new_i64(b);
          movi(b, z, 0);
          res = new_i64(b);
          bin(b, MIR_SUB, res, z, v);
        }
      } else if (ty == IC_LNOT) {
        {
          MIR_reg_t bv = boolify(b, &src);
          res = new_i64(b);
          bini(b, MIR_XOR, res, bv, 1);
        }
      } else if (ty == IC_BNOT) {
        res = new_i64(b);
        bini(b, MIR_XOR, res, v, -1);
      } else if (ty == IC_TO_BOOL) {
        res = boolify(b, &src);
      } else if (ty == IC_TO_I64) {
        res = is_f64(sr) ? f64_to_int(b, to_f64(b, v), tr) : v;
      } else if (ty == IC_TO_F64) {
        res = is_f64(sr) ? v : from_f64(b, int_to_f64(b, v, sr));
      } else if (ty == IC_SQRT) {
        MIR_reg_t f = as_f64(b, v, sr), d = new_d(b);
        emit_insn(b, MIR_aiwn_dsqrt(b->ctx, rop(d), rop(f)));
        res = from_f64(b, d);
      } else if (ty == IC_SQR || ty == IC_SQR_I64 || ty == IC_SQR_U64) {
        if (is_f64(sr) || is_f64(tr)) {
          MIR_reg_t d = new_d(b), f = as_f64(b, v, sr);
          bin(b, MIR_DMUL, d, f, f);
          res = from_f64(b, d);
        } else {
          res = new_i64(b);
          bin(b, MIR_MUL, res, v, v);
        }
      } else if (ty == IC_ABS) {
        if (is_f64(sr)) {
#if AIWN_WASM_EMIT
          if (AIWN_ARCH_WASM || (AIWN_WASM_HCRT_C && b->is_aot)) {
            MIR_reg_t f = to_f64(b, v), d = new_d(b);
            MIR_insn_t insn =
                MIR_new_insn(b->ctx, MIR_AIWN_WASM_F64_UNOP, rop(d), rop(f));
            insn->aiwn_imm0 = 0x99; /* f64.abs */
            emit_insn(b, insn);
            res = from_f64(b, d);
          } else
#endif
          {
            MIR_reg_t f = to_f64(b, v), z = dconst(b, 0);
            MIR_reg_t c = new_i64(b);
            bin(b, MIR_DLT, c, f, z);
            res = new_d(b);
            MIR_reg_t nf = new_d(b);
            emit_insn(b, MIR_aiwn_dneg(b->ctx, rop(nf), rop(f)));
            MIR_label_t th = nl(b, "fmod_th"), en = nl(b, "fmod_en");
            MIR_op_t br[3] = {lop(b, th), rop(c), iop(0)};
            emit_arr(b, MIR_BNE, 3, br);
            emit2(b, MIR_DMOV, rop(res), rop(f));
            emit1(b, MIR_JMP, lop(b, en));
            ap(b, th);
            emit2(b, MIR_DMOV, rop(res), rop(nf));
            ap(b, en);
            res = from_f64(b, res);
          }
        } else {
          MIR_reg_t c = new_i64(b), n = new_i64(b);
          bini(b, MIR_LT, c, v, 0);
          bini(b, MIR_XOR, n, v, -1);
          addi(b, n, n, 1);
          res = select_reg(b, MIR_T_I64, c, n, v);
        }
      } else if (ty == IC_SIGN_I64) {
        MIR_reg_t z = new_i64(b), o = new_i64(b), m = new_i64(b);
        movi(b, z, 0);
        movi(b, o, 1);
        movi(b, m, -1);
        MIR_reg_t gt = new_i64(b), lt = new_i64(b);
        bin(b, MIR_GT, gt, v, z);
        bin(b, MIR_LT, lt, v, z);
        res = select_reg(b, MIR_T_I64, gt, o, z);
        res = select_reg(b, MIR_T_I64, lt, m, res);
      } else if (ty == IC_SIN || ty == IC_COS || ty == IC_TAN ||
                 ty == IC_ATAN) {
        const char *nm = ty == IC_SIN   ? "CL_Sin"
                         : ty == IC_COS ? "CL_Cos"
                         : ty == IC_TAN ? "CL_Tan"
                                        : "CL_Atan";
        void *ad = ty == IC_SIN   ? (void *)&CL_Sin
                   : ty == IC_COS ? (void *)&CL_Cos
                   : ty == IC_TAN ? (void *)&CL_Tan
                                  : (void *)&CL_Atan;
        MIR_reg_t d = new_d(b), f = as_f64(b, v, sr);
        MIR_item_t pr = get_proto(b, 1, (int[]){1}, 1);
        MIR_reg_t faddr = helper_addr(b, cc, nm, ad);
        MIR_reg_t aa[1] = {f};
        emit_call(b, nm, NULL, pr, rop(faddr), d, aa, 1);
        res = from_f64(b, d);
      } else
        FAIL("unsupported unop");
      stack[sp++] = val_r(res, tr, (uint32_t)r);
      break;
    }
    case IC_RET: {
      if (sp < 1)
        FAIL("return underflow");
      Val v = stack[--sp];
      // publish the SAME double in XMM0 without a GPR->XMM bitcast on
      // the way out.  RAX still carries the i64 bit pattern for TempleOS's
      // last-expression rule.
      MIR_reg_t dret = (b->ret_f64 && is_f64(v.raw)) ? ensure_f64(b, &v) : 0;
      MIR_reg_t bits = ensure_bits(b, &v);
      restore_pins(b);
      if (b->ret_f64) {
#if AIWN_WIN64
        MIR_reg_t pub = new_i64(b);
        mov(b, pub, bits);
        emit_insn(b, MIR_aiwn_set_xmm0(b->ctx, rop(pub)));
        emit1(b, MIR_RET, rop(bits));
#else
        // two distinct return operands -- MIR maps res[0]=I64 to RAX
        // and res[1]=D to XMM0.  The `+0` keeps the operands from being
        // coalesced into one value, which would drop a return register.
        MIR_reg_t d_bits = new_i64(b);
        bini(b, MIR_ADD, d_bits, bits, 0);
        MIR_op_t rr[2] = {rop(bits), rop(dret ? dret : to_f64(b, d_bits))};
        emit_arr(b, MIR_RET, 2, rr);
#endif
      } else
        emit1(b, MIR_RET, rop(bits));
      break;
    }
    case IC_CALL:
    case __IC_CALL: {
      int nargs = nd->length > 0 ? nd->length : 0;
      uint32_t fn = CL_IrLink(ir, nd->callee);
      if (fn == CL_NODE_NONE) fn = 0;
      if (fn >= (uint32_t)n)
        FAIL("call callee out of range");
      const CLFlatNode *fnode = FLAT_AT(fn);
      if (sp < nargs + 1)
        FAIL("call arg underflow");
      Val *pv = valbuf(b, nargs > 0 ? nargs : 1);
      for (int i = 0; i < nargs; i++)
        pv[i] = stack[--sp];
      // Postfix pop order is right-to-left; the oracle reverses the popped
      // args so the call passes them left-to-right (lib.rs popped.reverse()).
      for (int i = 0; i < nargs / 2; i++) {
        Val t = pv[i];
        pv[i] = pv[nargs - 1 - i];
        pv[nargs - 1 - i] = t;
      }
      Val callee = stack[--sp];
      // varargs callees take (fixed..., argc, argv), but both
      // frontends already emit the argc IC_I64 node in the call's arg list
      // (c/optpass.c "Pass argc"), so the popped+reversed args map straight
      // onto the callee's parameters — no insertion here (matches oracle).
      MIR_reg_t *ba = regbuf(b, nargs > 0 ? nargs : 1);
      for (int i = 0; i < nargs; i++)
        ba[i] = ensure_bits(b, &pv[i]);
      CHashGlblVar *fg = (CHashGlblVar *)CL_NODE_MISC(fnode);
      const char *cname = "";
      if (fnode->op == IC_RELOC || fnode->op == IC_SHORT_ADDR)
        cname = CL_RelocName((CCodeMisc *)CL_NODE_MISC(fnode));
      else if (fnode->op == IC_GLOBAL && fg)
        cname = CL_GlobalName(fg);
      if (b->is_aot && cname && *cname) {
        int ar = CL_FunArityByName(cname);
        if (ar > nargs && !CL_FunVargsByName(cname)) {
          ba = regbuf(b, ar);
          for (int i = nargs; i < ar; i++) {
            int64_t def = 0;
            CL_FunArgDefaultByName(cname, i, &def);
            ba[i] = new_i64(b);
            movi(b, ba[i], def);
          }
          nargs = ar;
        }
      }
      MIR_reg_t ret = new_i64(b);
      int is_cimport = fnode->op == IC_GLOBAL && fg && CL_GlobalKind(fg) == 1 &&
                       (CL_GlobalFunFlags(fg) & CLSF_CIMPORT);
      int handled = 0;
#if AIWN_WASM_EMIT
      // These are generated-code context operations, not host C calls.  A host
      // setjmp cannot capture an auxiliary WebAssembly module's pc/locals.
      if ((AIWN_ARCH_WASM || (AIWN_WASM_HCRT_C && b->is_aot)) && !strcmp(cname, "AIWNIOS_SetJmp")) {
        if (nargs != 1) FAIL("AIWNIOS_SetJmp expects one WasmState pointer");
        MIR_op_t ops[2] = {rop(ret), rop(ba[0])};
        emit_arr(b, MIR_AIWN_SETJMP, 2, ops);
        handled = 1;
      } else if ((AIWN_ARCH_WASM || (AIWN_WASM_HCRT_C && b->is_aot)) && !strcmp(cname, "AIWNIOS_LongJmp")) {
        if (nargs != 1) FAIL("AIWNIOS_LongJmp expects one WasmState pointer");
        emit1(b, MIR_AIWN_LONGJMP, rop(ba[0]));
        movi(b, ret, 0);
        handled = 1;
      } else if ((AIWN_ARCH_WASM || (AIWN_WASM_HCRT_C && b->is_aot)) && !strcmp(cname, "TaskContextSetRIP")) {
        if (nargs != 2) FAIL("TaskContextSetRIP expects state and table function");
        MIR_op_t ops[2] = {rop(ba[0]), rop(ba[1])};
        emit_arr(b, MIR_AIWN_CONTEXT_SET_RIP, 2, ops);
        movi(b, ret, 0);
        handled = 1;
      }
#endif
#if AIWN_WASM_EMIT
      if (!handled && (nargs == 1 || nargs == 3) &&
          (AIWN_ARCH_WASM || (AIWN_WASM_HCRT_C && b->is_aot))) {
        const char *sname = cname;
        if ((!sname || !*sname) && !b->is_aot && fnode->op == IC_I64)
          sname = wasm_scalar_builtin_name(fnode->integer);
        if (sname && nargs == 1 &&
            (!strcmp(sname, "Floor") || !strcmp(sname, "Ceil") ||
             !strcmp(sname, "Trunc") || !strcmp(sname, "Abs") ||
             !strcmp(sname, "Sqrt"))) {
          MIR_reg_t f = as_f64(b, ba[0], pv[0].raw), d = new_d(b);
          MIR_insn_t insn =
              MIR_new_insn(b->ctx, MIR_AIWN_WASM_F64_UNOP, rop(d), rop(f));
          insn->aiwn_imm0 = !strcmp(sname, "Floor")   ? 0x9c /* f64.floor */
                            : !strcmp(sname, "Ceil")  ? 0x9b /* f64.ceil */
                            : !strcmp(sname, "Trunc") ? 0x9d /* f64.trunc */
                            : !strcmp(sname, "Sqrt")  ? 0x9f /* f64.sqrt */
                                                      : 0x99; /* f64.abs */
          emit_insn(b, insn);
          mov(b, ret, from_f64(b, d));
          handled = 1;
        } else if (sname && nargs == 1 && !strcmp(sname, "Sqr")) {
          MIR_reg_t f = as_f64(b, ba[0], pv[0].raw), d = new_d(b);
          bin(b, MIR_DMUL, d, f, f);
          mov(b, ret, from_f64(b, d));
          handled = 1;
        } else if (sname && nargs == 1 &&
                   (!strcmp(sname, "Bsf") || !strcmp(sname, "Bsr") ||
                    !strcmp(sname, "BCnt"))) {
          MIR_insn_t insn =
              MIR_new_insn(b->ctx, MIR_AIWN_WASM_BITSCAN, rop(ret), rop(ba[0]));
          insn->aiwn_imm0 = !strcmp(sname, "BCnt")  ? 2
                            : !strcmp(sname, "Bsr") ? 1
                                                    : 0;
          emit_insn(b, insn);
          handled = 1;
        } else if (sname && nargs == 3 && !strcmp(sname, "Clamp")) {
          /* Clamp(d, lo, hi): if (d < lo) lo; else if (d > hi) hi; else d */
          MIR_reg_t d = as_f64(b, ba[0], pv[0].raw);
          MIR_reg_t lo = as_f64(b, ba[1], pv[1].raw);
          MIR_reg_t hi = as_f64(b, ba[2], pv[2].raw);
          MIR_reg_t gt = new_i64(b), lt = new_i64(b);
          bin(b, MIR_DGT, gt, d, hi);
          MIR_reg_t r1 = select_reg(b, MIR_T_D, gt, hi, d);
          bin(b, MIR_DLT, lt, d, lo);
          MIR_reg_t r2 = select_reg(b, MIR_T_D, lt, lo, r1);
          mov(b, ret, from_f64(b, r2));
          handled = 1;
        }
      }
#endif
      const char *memname = cname;
      int mem_builtin = 0;
      // JIT calls from the HolyC frontend use an IC_I64 callee with
      // the thunk address instead of an IC_GLOBAL C import.
      if (!is_cimport && !b->is_aot && fnode->op == IC_I64 && nargs >= 3) {
        const char *nm = mem_builtin_name(fnode->integer);
        if (nm) {
          memname = nm;
          mem_builtin = 1;
        }
      }
      if (!handled && (is_cimport || mem_builtin) && nargs >= 3 &&
          (!strcmp(memname, "MemCpy") || !strcmp(memname, "MemMove") ||
           !strcmp(memname, "MemSet") || !strcmp(memname, "MemCmp"))) {
        int cmp = !strcmp(memname, "MemCmp");
        int isset = !strcmp(memname, "MemSet");
        // the MIR backend inlines constant sizes up to 128 bytes with
        // YMM/XMM MOVDQU and 8/4/2/1-byte GPR tails.  Like the oracle's
        // mem_intrinsic, read constants from the ORIGINAL IR node (the Val's
        // origin), never from the already-lowered GPR argument.  Wasm copies
        // and fills with dynamic or larger sizes use memory.copy / memory.fill;
        // other cases keep the host libc call below.
        int64_t sz = -1, ch = -1;
        if (pv[2].origin < (uint32_t)n) {
          const CLFlatNode *sn = FLAT_AT(pv[2].origin);
          if (sn->op == IC_I64 && sn->integer >= 0)
            sz = sn->integer;
        }
        if (isset && sz != 0 && pv[1].origin < (uint32_t)n) {
          const CLFlatNode *cn = FLAT_AT(pv[1].origin);
          if (cn->op == IC_CHR || cn->op == IC_I64)
            ch = (uint8_t)cn->integer; /* memset converts its fill to unsigned char */
        }
#if AIWN_WASM_EMIT
        if (!cmp && !isset && (sz < 0 || sz > 128) &&
            (AIWN_ARCH_WASM || (AIWN_WASM_HCRT_C && b->is_aot))) {
          emit_insn(b, MIR_new_insn(b->ctx, MIR_AIWN_WASM_MEMORY_COPY,
                                    rop(ba[0]), rop(ba[1]),
                                    sz >= 0 ? iop(sz) : rop(ba[2])));
          mov(b, ret, ba[0]);
          handled = 1;
        } else if (isset && sz != 0 && (sz < 0 || sz > 128 || ch < 0) &&
                   (AIWN_ARCH_WASM || (AIWN_WASM_HCRT_C && b->is_aot))) {
          emit_insn(b, MIR_new_insn(b->ctx, MIR_AIWN_WASM_MEMORY_FILL,
                                    rop(ba[0]), ch >= 0 ? iop(ch) : rop(ba[1]),
                                    sz >= 0 ? iop(sz) : rop(ba[2])));
          mov(b, ret, ba[0]);
          handled = 1;
        }
#endif
        int cmp_bool_only = 0;
        if (cmp && r + 1 < n) {
          int nop = FLAT_AT(r + 1)->op;
          if (nop == IC_LNOT || nop == IC_TO_BOOL || nop == IC_GOTO_IF)
            cmp_bool_only = 1;
          else if (r + 2 < n && nop == IC_I64 && FLAT_AT(r + 1)->integer == 0 &&
                   (FLAT_AT(r + 2)->op == IC_EQ_EQ ||
                    FLAT_AT(r + 2)->op == IC_NE))
            cmp_bool_only = 1;
        }
        if (!handled && sz >= 0 && sz <= 128 &&
            (!isset || sz == 0 || ch >= 0) &&
            (!cmp || sz == 0 || cmp_bool_only)) {
          if (sz == 0) {
            if (cmp)
              movi(b, ret, 0);
            else
              mov(b, ret, ba[0]);
          } else if (cmp) {
            MIR_reg_t rbool = new_i64(b);
            emit_insn(b, MIR_aiwn_memcmp_small(b->ctx, rop(rbool), rop(ba[0]),
                                                rop(ba[1]), (size_t)sz));
            mov(b, ret, rbool);
          } else if (isset) {
            emit_insn(b, MIR_aiwn_memset_small(b->ctx, rop(ba[0]), (size_t)sz,
                                                (unsigned int)ch));
            mov(b, ret, ba[0]);
          } else {
            emit_insn(b, MIR_aiwn_memcpy_small(b->ctx, rop(ba[0]), rop(ba[1]),
                                                (size_t)sz));
            mov(b, ret, ba[0]);
          }
          handled = 1;
        }
        if (!handled) {
          MIR_item_t pr = get_proto(b, 3, NULL, 0);
          void *libf = isset ? (void *)&memset
                       : cmp ? (void *)&memcmp
                             : (void *)&memmove;
          // the oracle lowers C imports as call_indirect through an
          // iconst of the raw host address (lib.rs:2753-2774), never a direct
          // call.  A direct E8 cannot represent a host pointer in AOT code (it
          // is outside the low-2GiB code heap) and gets relocated to a random
          // code-heap function.  Mirror the oracle: movabs the address, then
          // call through the register.
          MIR_reg_t faddr = new_i64(b);
          movi(b, faddr, (int64_t)(uintptr_t)libf);
          MIR_reg_t rr = new_i64(b);
          emit_call(b, memname, NULL, pr, rop(faddr), rr, ba, 3);
          if (cmp)
            emit2(b, MIR_EXT32, rop(ret), rop(rr));
          else
            mov(b, ret, ba[0]);
          handled = 1;
        }
      } else if (!handled && is_cimport) {
        void *orig = CL_GlobalOrigPtr(fg);
        if (!orig)
          FAIL("C import '%s' has no original pointer", cname);
        if (CL_GlobalFunFlags(fg) & CLSF_CIMPORT_NAKED) {
          int argc = CL_GlobalFunArity(fg);
          int *ifs = calloc((size_t)(argc > 0 ? argc : 1), sizeof *ifs);
          MIR_reg_t *ca = malloc((size_t)(argc > 0 ? argc : 1) * sizeof *ca);
          for (int i = 0; i < argc; i++) {
            int ra = CL_GlobalFunArgRaw(fg, i);
            ifs[i] = ra == RT_F64;
            MIR_reg_t v = i < nargs ? ba[i] : new_i64(b);
            if (i >= nargs)
              movi(b, v, 0);
            ca[i] = ifs[i] ? to_f64(b, v) : v;
          }
          int rf = CL_GlobalFunRetRaw(fg) == RT_F64;
          MIR_item_t pr = get_proto(b, argc, ifs, rf);
          MIR_reg_t faddr = new_i64(b);
          movi(b, faddr, (int64_t)(uintptr_t)orig);
          MIR_reg_t dr = rf ? new_d(b) : ret;
          emit_call(b, cname, NULL, pr, rop(faddr), dr, ca, argc);
          if (rf)
            emit_cast(b, ret, dr);
          free(ifs);
          free(ca);
        } else {
          // MIR_ALLOCA is a *dynamic* stack allocation: on x86-64 it
          // emits `sub rsp,size; mov reg,rsp` and the space is only
          // reclaimed by the function epilogue.  Repeating it at a call site
          // inside a loop therefore leaks `size` bytes per iteration.  The
          // oracle (Cranelift) uses a function-level explicit stack slot for
          // this argument array (lib.rs:1210 arg_array_slot).  Win64 task
          // stacks are only 2 MiB, so Cmp()'s arg-array allocas exhaust the
          // guard page; use MIR's documented scoped-allocation pair
          // (MIR.md "MIR_BSTART and MIR_BEND") to reclaim the slot after
          // each call.  mir-gen-x86_64 emits BSTART/BEND as `mov reg,rsp`
          // / `mov rsp,reg`, i.e. one balanced frame per call.  Keep the
          // Linux lowering (and its code checksum) unchanged.
#if AIWN_WIN64
          MIR_reg_t mark = new_i64(b);
          emit1(b, MIR_BSTART, rop(mark));
#endif
          MIR_reg_t slot = new_i64(b);
          emit2(b, MIR_ALLOCA, rop(slot),
                iop((int64_t)align_up((size_t)nargs * 8, 16)));
          for (int i = 0; i < nargs; i++)
            emit2(b, MIR_MOV,
                  MIR_new_mem_op(b->ctx, MIR_T_I64, i * 8, slot, 0, 1),
                  rop(ba[i]));
          MIR_item_t pr = get_proto(b, 1, NULL, 0);
          MIR_reg_t faddr = new_i64(b);
          movi(b, faddr, (int64_t)(uintptr_t)orig);
          MIR_reg_t aa[1] = {slot};
          emit_call(b, cname, NULL, pr, rop(faddr), ret, aa, 1);
#if AIWN_WIN64
          emit1(b, MIR_BEND, rop(mark));
#endif
        }
        handled = 1;
      }
      if (!handled) {
        // Direct HolyC call: F64 arguments go to XMM registers ONLY; every
        // other argument stays in a GPR (or on the stack) as its i64 bit
        // pattern.  Results remain in RAX -- the TempleOS "last expression"
        // convention -- so the result prototype stays I64.
        CHashFun *hf = (CHashFun *)fnode->misc3;
        uint64_t call_addr = fnode->op == IC_I64 ? (uint64_t)fnode->integer
                             : callee.known_addr ? (uint64_t)callee.known_addr
                                                 : 0;
        const FnSig *sig = hf ? NULL : fnsig_find(call_addr);
        int argc = hf ? CL_FunNodeArity(hf) : sig ? (int)sig->nargs : -1;
        int orig_nargs = nargs;
        if (argc > 0 && argc != nargs) {
          if (argc > nargs) {
            ba = regbuf(b, argc);
            for (int i = nargs; i < argc; i++) {
              ba[i] = new_i64(b);
              movi(b, ba[i], 0);
            }
          }
          // The oracle also truncates extra arguments to the declared arity.
          nargs = argc;
        }
        // only a real HolyC function (CHashFun on the callee node)
        // has the typed host-ABI prototype.  An IC_I64 callee is an FFI
        // thunk or a raw function pointer: the STK_* wrapper / thunk still
        // takes i64 bit patterns in GPRs, so keep its uniform i64 ABI.
        int cap = nargs > 0 ? nargs : 1;
        int *isf = flagbuf(b, cap);
        int declared = hf ? fun_arg_raws(hf, isf, cap) : 0;
        // fun_arg_raws stores raw type codes; get_proto_ex wants booleans.
        for (int i = 0; i < nargs; i++) {
          if (hf && i < declared)
            isf[i] = isf[i] == RT_F64;
          else if (sig)
            isf[i] = i < 64 && (sig->f64mask >> i) & 1;
          // an AOT HolyC function loaded from HCRT2.BIN has no entry
          // in the JIT signature registry.  Its frontends already inserted
          // IC_TO_F64/IC_TO_I64 to match the declaration, so the argument's
          // raw type is the declared parameter type.  AOT direct calls are
          // emitted as IC_SHORT_ADDR (E8 rel32), not IC_I64, so accepting
          // only IC_I64 here left every F64 argument in a GPR: Clamp/Max
          // then read garbage from XMM1/XMM2, breaking WinMgr's idle-factor
          // and FPS math.  Keep the raw-address exclusions for C math
          // builtins, whose STK_* thunks really do take i64 bit patterns.
          else if (fnode->op == IC_SHORT_ADDR ||
                   (fnode->op == IC_I64 && call_addr != 0 &&
                    !mem_builtin_name(call_addr) &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Sin") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Cos") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Tan") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Atan") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Pow") &&
                    call_addr !=
                        (uint64_t)(uintptr_t)CL_SymValByName("Pow10") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Sqrt") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Arg") &&
                    call_addr != (uint64_t)(uintptr_t)CL_SymValByName("Atan2")))
            isf[i] = i < orig_nargs && is_f64(pv[i].raw);
          else
            isf[i] = 0;
        }
        for (int i = 0; i < orig_nargs && i < nargs; i++) {
          if (isf[i])
            ba[i] = ensure_f64(b, &pv[i]);
        }
        // A defaulted F64 argument was materialized as i64 bits above.
        for (int i = orig_nargs; i < nargs; i++)
          if (isf[i])
            ba[i] = to_f64(b, ba[i]);
        // the frontend marks each variadic call with an IC_I64 argc
        // node followed by __IC_VARGS.  That is the reliable indicator even
        // when the callee is an AOT entry with no CHashFun in this process.
        int has_vargs_node = orig_nargs >= 2 &&
                             pv[orig_nargs - 1].origin < (uint32_t)n &&
                             FLAT_AT(pv[orig_nargs - 1].origin)->op == __IC_VARGS;
        int is_vargs =
            fun_is_vargs(hf) || (sig && sig->vararg) || has_vargs_node;
        MIR_item_t pr = get_proto_ex(b, nargs, isf, 0, is_vargs);
        MIR_op_t cop;
        const char *cn2 = NULL;
        if (b->is_aot && fnode->op == IC_SHORT_ADDR) {
          // AOT short call: the disp32 is finalized by the HolyC AOT
          // writer (FillInShortCalls) once every function in the module
          // has an address, so the callee value here is only a placeholder
          // that keeps the E8 conversion in int32 range.  An unresolved
          // target must NOT become a NULL-address import (MIR_link aborts
          // on undefined imports); 0x8 is never a valid code address.
          cn2 = short_name(b, (CCodeMisc *)CL_NODE_MISC(fnode));
#if AIWN_ARCH_RISCV64
          // RV64 calls are AUIPC+LD+JALR through a GOT literal; a real JIT
          // address here would be baked into the AOT blob and fault after
          // module relocation.  Patch the literal at load instead.
          void *tgt = (void *)(uintptr_t)0x8;
#else
          void *tgt = cname ? CL_SymValByName(cname) : NULL;
          if (!tgt)
            tgt = (void *)(uintptr_t)0x8;
#endif
          MIR_item_t im = get_import(b, cn2, tgt);
          cop = MIR_new_ref_op(b->ctx, im);
        } else if (callee.known_addr) {
          cn2 = known_call_name(b, (uint64_t)callee.known_addr);
          MIR_item_t im =
              get_import(b, cn2, (void *)(uintptr_t)callee.known_addr);
          cop = MIR_new_ref_op(b->ctx, im);
        } else {
          cop = rop(ensure_bits(b, &callee));
        }
        // cn2 is a per-compile import token (AOT short ref or an
        // address-derived name), never a stable callee identity.  Only the
        // AOT short-call path needs it as a call-site symbol; the inline
        // pass uses the HolyC symbol name in cname.
        MIR_insn_t ci = emit_call(
            b, cname,
#if AIWN_ARCH_RISCV64
            b->is_aot && *cname ? cname : NULL,
#else
            b->is_aot && fnode->op == IC_SHORT_ADDR ? cn2 : NULL,
#endif
            pr, cop, ret, ba, nargs);
        // MIR sets %al to the number of XMM registers used for a
        // vararg call (SysV).  HolyC additionally puts the argument count
        // (the IC_I64 argc node, capped at 256) in %ah.  The frontend
        // always materializes argc as a constant IC_I64; keep a register
        // fallback for hand-built IR.
        if (is_vargs && orig_nargs >= 2) {
          int ai = orig_nargs - 2; // argc is immediately before the argv array
          ci->aiwn_vargc_p = 1;
          if (ai < orig_nargs && pv[ai].origin < (uint32_t)n &&
              (FLAT_AT(pv[ai].origin)->op == IC_I64 ||
               FLAT_AT(pv[ai].origin)->op == IC_F64)) {
            int64_t cnt = (int64_t)FLAT_AT(pv[ai].origin)->integer;
            if (cnt < 0)
              cnt = 0;
            if (cnt > 256)
              cnt = 256;
            ci->aiwn_vargc = cnt;
          } else {
            MIR_reg_t vr = ensure_bits(b, &pv[ai]);
            MIR_reg_t lim = new_i64(b), capped = new_i64(b), gt = new_i64(b);
            movi(b, lim, 256);
            bini(b, MIR_GT, gt, vr, 256);
            capped = select_reg(b, MIR_T_I64, gt, lim, vr);
            ci->aiwn_vargc_reg = capped;
          }
        }
      }
      stack[sp++] = val_r(ret, nd->raw, (uint32_t)r);
      break;
    }
    case __IC_VARGS: {
      int cnt = nd->length > 0 ? nd->length : 0;
      if (sp < cnt)
        FAIL("vargs underflow");
      // varargs reads raw argument words out of the caller's frame.
      fparam_materialize_all(b);
      MIR_reg_t *vals = regbuf(b, cnt > 0 ? cnt : 1);
      for (int i = 0; i < cnt; i++) {
        Val v = stack[--sp];
        vals[cnt - 1 - i] = ensure_bits(b, &v);
      }
      MIR_reg_t slot = new_i64(b);
      emit2(b, MIR_ALLOCA, rop(slot),
            iop((int64_t)align_up((size_t)cnt * 8, 16)));
      for (int i = 0; i < cnt; i++)
        emit2(b, MIR_MOV, MIR_new_mem_op(b->ctx, MIR_T_I64, i * 8, slot, 0, 1),
              rop(vals[i]));
      Val av = val_r(slot, RT_I64i, (uint32_t)r);
      // HolyC varargs callees take (fixed..., argc, argv); remember
      // the extras count so IC_CALL can insert the argc argument.
      av.vargs_n = cnt;
      stack[sp++] = av;
      break;
    }
    case IC_GET_VARGS_PTR: {
      if (sp < 1)
        FAIL("getvargs underflow");
      Val dest = stack[--sp];
      MIR_reg_t v = new_i64(b);
      if (b->argv_reg)
        mov(b, v, b->argv_reg);
      else
        movi(b, v, 0);
      store_lvalue(b, &dest, RT_I64i, v);
      break;
    }
    case IC_GOTO: {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int li = find_label(b, m);
      if (li >= 0)
        emit1(b, MIR_JMP, lop(b, b->labels[li].label));
      break;
    }
    case IC_GOTO_IF: {
      if (sp < 1)
        FAIL("goto_if underflow");
      Val c = stack[--sp];
      MIR_reg_t t = new_i64(b);
      bini(b, MIR_NE, t, ensure_bits(b, &c), 0);
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int li = find_label(b, m);
      if (li < 0)
        FAIL("goto_if target missing");
      MIR_label_t target = b->labels[li].label;
      MIR_label_t nxt = nl(b, "gotoif_nxt");
      MIR_op_t br[3] = {lop(b, target), rop(t), iop(0)};
      emit_arr(b, MIR_BNE, 3, br);
      ap(b, nxt);
      break;
    }
    case IC_BOUNDED_SWITCH:
    case IC_UNBOUNDED_SWITCH: {
      if (sp < 1)
        FAIL("switch underflow");
      Val val = stack[--sp];
      MIR_reg_t bits = ensure_bits(b, &val);
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int64_t cnt = CL_MiscJmpCount(m), lo = CL_MiscLo(m);
      CCodeMisc *dm = CL_MiscDft(m);
      int di = dm ? find_label(b, dm) : -1;
      MIR_label_t dft = di >= 0 ? b->labels[di].label : NULL;
      // an unmatched switch value with no default label traps through
      // a NULL indirect jump (oracle lib.rs:2880-2894).  The trap must live
      // in its own MIR block: MIR treats `jmpi` as a terminator and drops
      // every instruction appended after it in the same block, which used
      // to silently remove the whole case chain.  Jump *around* the trap
      // block here, then emit the cases after the resume label.
      int computed_jump = 0;
      if (!dft && ty == IC_UNBOUNDED_SWITCH && cnt > 0 && !b->is_aot) {
        // TempleOS `switch [x]` is an unconditional computed jump:
        // index a table of case-label addresses with no bounds check and
        // no default fallback.  An out-of-range x reads whatever lies past
        // the table, exactly as stock does.  The table is built here (the
        // HolyC compiler's own table is not available at compile time) and
        // its entries are filled after MIR places the labels.
        MIR_label_t *labs = calloc((size_t)cnt, sizeof *labs);
        if (!labs)
          FAIL("out of memory");
        int have = 0;
        for (int64_t i = 0; i < cnt; i++) {
          CCodeMisc *tm = CL_MiscJmpAt(m, i);
          if (!tm)
            continue;
          int li = find_label(b, tm);
          if (li >= 0) {
            labs[i] = b->labels[li].label;
            have++;
          }
        }
        if (have == cnt) {
          // MIR_LADDR resolves each case label to its final code
          // address during generation; store them in a stack-resident
          // table indexed by the switch value.  No post-gen patching.
          b->jtab_slot = new_i64(b);
          emit2(b, MIR_ALLOCA, rop(b->jtab_slot),
                iop((int64_t)align_up((size_t)cnt * 8, 16)));
          for (int64_t i = 0; i < cnt; i++) {
            MIR_reg_t a = new_i64(b);
            emit2(b, MIR_LADDR, rop(a), lop(b, labs[i]));
            emit2(b, MIR_MOV,
                  MIR_new_mem_op(b->ctx, MIR_T_I64, (int64_t)i * 8, b->jtab_slot,
                                 0, 1),
                  rop(a));
          }
          computed_jump = 1;
          // keep the compare chain below: it makes every case label
          // reachable so MIR keeps their blocks.  The computed jump at the
          // end overrides it at runtime.
        }
        free(labs);
      }
      if (!dft) {
        dft = nl(b, "sw_dft");
        MIR_label_t resume = nl(b, "sw_resume");
        emit1(b, MIR_JMP, lop(b, resume));
        ap(b, dft);
        emit1(b, MIR_JMPI, iop(-1)); // trap: jump through NULL (-1 is not a pc)
        ap(b, resume);
      }
      if (ty == IC_BOUNDED_SWITCH) {
        int64_t hi = CL_MiscHi(m);
        MIR_reg_t below = new_i64(b), above = new_i64(b), oor = new_i64(b);
        bini(b, MIR_LT, below, bits, lo);
        bini(b, MIR_GT, above, bits, hi);
        bin(b, MIR_OR, oor, below, above);
        MIR_op_t br[3] = {lop(b, dft), rop(oor), iop(0)};
        emit_arr(b, MIR_BNE, 3, br);
        MIR_label_t inside = nl(b, "sw_inside");
        ap(b, inside);
      }
      for (int64_t i = 0; i < cnt; i++) {
        CCodeMisc *tm = CL_MiscJmpAt(m, i);
        int li = find_label(b, tm);
        if (li < 0)
          continue;
        MIR_label_t target = b->labels[li].label;
        MIR_reg_t c = new_i64(b);
        bini(b, MIR_EQ, c, bits, lo + i);
        MIR_op_t br[3] = {lop(b, target), rop(c), iop(0)};
        emit_arr(b, MIR_BNE, 3, br);
        ap(b, nl(b, "sw_chain"));
      }
      if (computed_jump) {
        // TempleOS `switch [x]` dispatches unconditionally through
        // the table, with no bounds check and no default fallback.
        MIR_reg_t base = b->jtab_slot;
        MIR_reg_t idx = new_i64(b), slot = new_i64(b), target = new_i64(b);
        bini(b, MIR_SUB, idx, bits, lo);
#if AIWN_WASM_EMIT
        /* On native an out-of-range switch value reads whatever follows the
           table and faults.  In wasm every pc is a valid integer, so reading
           past the table would silently dispatch to another entry; trap
           instead (unsigned compare also rejects negative indices). */
        MIR_label_t sw_oor = nl(b, "sw_oor");
        {
          MIR_reg_t inr = new_i64(b);
          bini(b, MIR_ULT, inr, idx, (int64_t) cnt); // in range?
          MIR_op_t br[3] = {lop(b, sw_oor), rop(inr), iop(0)};
          emit_arr(b, MIR_BEQ, 3, br); // jump to the trap when not in range
        }
#endif
        bini(b, MIR_LSH, idx, idx, 3);
        bin(b, MIR_ADD, slot, base, idx);
        emit2(b, MIR_MOV, rop(target),
              MIR_new_mem_op(b->ctx, MIR_T_I64, 0, slot, 0, 1));
        emit1(b, MIR_JMPI, rop(target));
#if AIWN_WASM_EMIT
        ap(b, sw_oor);
        emit1(b, MIR_JMPI, iop(-1)); // not a pc: the emitter traps
#endif
      } else
        emit1(b, MIR_JMP, lop(b, dft));
      break;
    }
    case IC_SUB_CALL: {
      CCodeMisc *m = (CCodeMisc *)CL_NODE_MISC(nd);
      int li = find_label(b, m);
      if (li < 0)
        FAIL("sub_call target missing");
      MIR_label_t target = b->labels[li].label;
      movi(b, b->sub_ret, b->sub_ids[k]);
      emit1(b, MIR_JMP, lop(b, target));
      ap(b,
         sub_cont_idx[k]); // the dispatch resumes here (oracle pending block)
      break;
    }
    case IC_SUB_RET: {
      for (int j = 0; j < nnodes; j++) {
        int id = b->sub_ids[j];
        if (!id || !sub_cont_idx[j])
          continue;
        MIR_reg_t c = new_i64(b);
        bini(b, MIR_EQ, c, b->sub_ret, id);
        MIR_op_t br[3] = {lop(b, sub_cont_idx[j]), rop(c), iop(0)};
        emit_arr(b, MIR_BNE, 3, br);
      }
      emit1(b, MIR_JMP, lop(b, sub_ret_default));
      if (!sub_ret_default_placed) { // place the trap target exactly once
        ap(b, sub_ret_default);
        sub_ret_default_placed = 1;
      }
      emit1(b, MIR_JMPI, iop(-1)); // trap (-1 is not a pc)
      break;
    }
    case IC_RAW_BYTES: {
      if (nd->integer == 0 || nd->length <= 0)
        FAIL("raw asm: null/empty blob");
      const unsigned char *body = (const unsigned char *)(uintptr_t)nd->integer;
      size_t len = (size_t)nd->length;
      AsmReloc *relocs = NULL;
      int nreloc = collect_asm_relocs(nd, &relocs);
      int inline_ok = !b->is_aot;
      for (int i = 0; i < nreloc; i++)
        if (relocs[i].kind >= AIWN_ASM_RELOC_EXPORT)
          inline_ok = 0;
      uint64_t id = 100 + (uint64_t)r;
      if (inline_ok) {
        // JIT with only ABS/REL records: emit the bytes in the function body
        // with the oracle's AIWN header; MIR reports the patch sites after
        // code placement and the backend resolves them (see below).
        size_t enc_len = 0;
        unsigned char *enc =
            asm_encode_inline(relocs, nreloc, body, len, &enc_len);
        MIR_aiwn_set_raw_bytes(b->ctx, b->func, id, enc, enc_len);
        ap(b, MIR_aiwn_raw_bytes(b->ctx, id));
        free(enc);
      } else {
        // AOT (or blob-relative relocs): call a tiny code blob whose prologue
        // installs the HolyC frame base, exactly as in lib.rs:3066-3102.
#if AIWN_ARCH_RISCV64
        // RV64: the AOT blob is called with the frame base in a0.  Install
        // it in s0 (x8), the HolyC frame pointer, and preserve the caller's
        // s0/ra backchain around the inline-asm body.  These are the bytes
        // riscv64-linux-gnu-as emits for the four instructions below.
        static const unsigned char prologue[8] = {
            0x41, 0x11, // c.addi sp,sp,-16
            0x22, 0xe0, // c.sd s0,0(sp)
            0x06, 0xe4, // c.sd ra,8(sp)
            0x2a, 0x84, // c.mv s0,a0
        };
        static const unsigned char epilogue[8] = {
            0x02, 0x64, // c.ld s0,0(sp)
            0xa2, 0x60, // c.ld ra,8(sp)
            0x41, 0x01, // c.addi sp,sp,16
            0x82, 0x80, // c.ret
        };
        // The RV64 HolyC assembler appends a 4-byte JALR zero,ra,0 (0x8067)
        // to the body; drop it so the wrapper's epilogue restores s0/ra.
        size_t body_len =
            (len >= 4 && body[len - 4] == 0x67 && body[len - 3] == 0x80 &&
             body[len - 2] == 0x00 && body[len - 1] == 0x00)
                ? len - 4
                : len;
#elif AIWN_CAP_FRAME_PTR_FROM_V0
        // the AOT blob is called with the frame base in v0 (F64 bits).
        // Install it in x29 (the AArch64 HolyC frame pointer) around the
        // inline-asm body and preserve the caller's x29/x30 backchain.  The
        // old x86 wrapper bytes were still being emitted on aarch64, so a
        // `PAUSE` inline asm blob jumped straight into x86 instructions.
        static const unsigned char prologue[8] = {
            0xfd, 0x7b, 0xbf, 0xa9, // stp x29,x30,[sp,#-16]!
            0x1d, 0x00, 0x66, 0x9e, // fmov x29,d0
        };
        static const unsigned char epilogue[8] = {
            0xfd, 0x7b, 0xc1, 0xa8, // ldp x29,x30,[sp],#16
            0xc0, 0x03, 0x5f, 0xd6, // ret
        };
        // The assembler appends `ret` to the body; drop it so the wrapper's
        // epilogue restores x29/x30 before returning.
        size_t body_len =
            (len >= 4 && body[len - 4] == 0xc0 && body[len - 3] == 0x03 &&
             body[len - 2] == 0x5f && body[len - 1] == 0xd6)
                ? len - 4
                : len;
#else
        static const unsigned char prologue[6] = {0x55, 0x66, 0x48,
                                                  0x0f, 0x7e, 0xc5};
        size_t body_len = body[len - 1] == 0xc3 ? len - 1 : len;
        static const unsigned char epilogue[2] = {0x5d, 0xc3};
#endif
        int idx = b->ndata;
        // append straight into the data item instead of staging a
        // temporary malloc'd blob and copying it again.
        DataItem *d = data_add(b, DK_BYTES, 16, NULL);
        data_push(b, d, prologue, sizeof prologue);
        data_push(b, d, body, body_len);
        data_push(b, d, epilogue, sizeof epilogue);
        for (int i = 0; i < nreloc; i++) {
          AsmReloc rr = relocs[i];
          rr.off += (uint32_t)sizeof prologue;
          asm_add_reloc(b, idx, &rr);
        }
        MIR_reg_t addr = data_addr(b, idx, 0);
#if AIWN_ARCH_RISCV64
        // RV64 wrapper reads the frame base from a0 as raw i64 bits.
        MIR_reg_t fbits = b->frame_base;
        MIR_item_t pr = get_proto(b, 1, (int[]){0}, 0);
#else
        MIR_reg_t fbits = to_f64(b, b->frame_base);
        MIR_item_t pr = get_proto(b, 1, (int[]){1}, 0);
#endif
        MIR_reg_t aa[1] = {fbits};
        emit_call(b, NULL, NULL, pr, rop(addr), new_i64(b), aa, 1);
      }
      free(relocs);
      break;
    }
    case IC_LOCAL:
    case IC_ARROW:
    case IC_DOT:
    case IC_ARRAY_ACC:
    case IC_PAREN:
    case IC_NAME:
    case __IC_STATICS_SIZE:
      FAIL("unsupported IC node %d", ty);
    default:
      FAIL("unhandled IC node %d", ty);
    }
  }
  AIWN_PROPAGATE(); // last lowering node's helper failed

  free(stack);
  return 1;
aiwn_fail:
  free(stack);
  return 0;
#undef FLAT_AT
}
