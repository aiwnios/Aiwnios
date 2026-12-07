// HolyC values, frame slots, pinned registers and arithmetic lowering.

static int is_f64(int raw) {
  return raw == RT_F64;
}

// HolyC array indexing on an F64[] emits `+` with an IC_F64 byte-offset
// (8.0, 16.0, ...) and an IC_ADDR_OF pointer.  The result node is tagged
// RT_F64, so the generic mixed-arithmetic rule would do an FP add and use the
// resulting bit pattern (e.g. 0x4020000000000000) as the address -- a guaranteed
// fault (observed in MatrixLookAt/Draw.HC and in local F64[] assignments).
// Convert such a constant offset to its integer value instead.
static int64_t f64_byte_offset(uint64_t bits, int *ok) {
  double d;
  memcpy(&d, &bits, sizeof d);
  *ok = isfinite(d) && d == floor(d) && d >= (double)INT64_MIN &&
        d < 9223372036854775808.0;
  return *ok ? (int64_t)d : 0;
}
static int raw_unsigned(int raw) {
  return raw == RT_U8i || raw == RT_U16i || raw == RT_U32i || raw == RT_U64i ||
         raw == RT_PTR;
}
static Val val_base(int raw, uint32_t origin) {
  Val v;
  memset(&v, 0, sizeof v);
  v.raw = raw;
  v.origin = origin;
  v.vargs_n = -1; // only __IC_VARGS results carry a real count.
  return v;
}
static Val val_r(MIR_reg_t r, int raw, uint32_t origin) {
  Val v = val_base(raw, origin);
  v.kind = VK_RVALUE;
  v.bits = r;
  return v;
}
static Val val_l(MIR_reg_t a, int raw, uint32_t origin) {
  Val v = val_base(raw, origin);
  v.kind = VK_LVALUE;
  v.addr = a;
  return v;
}
static Val val_reg(MIR_reg_t r, int raw, uint32_t origin) {
  Val v = val_base(raw, origin);
  v.kind = VK_REG;
  v.var = r;
  return v;
}
static Val val_pin(MIR_reg_t shadow, int idx, int raw, uint32_t origin) {
  Val v = val_base(raw, origin);
  v.kind = VK_PINNED;
  v.shadow = shadow;
  v.pin_idx = idx;
  return v;
}

static MIR_type_t load_type(int raw) {
  switch (raw) {
  case RT_I8i:
  case RT_U8i:
    return MIR_T_I8;
  case RT_I16i:
  case RT_U16i:
    return MIR_T_I16;
  case RT_I32i:
  case RT_U32i:
    return MIR_T_I32;
  default:
    return MIR_T_I64;
  }
}
static int raw_bytes(int raw) {
  switch (raw) {
  case RT_U0:
    return 0;
  case RT_I8i:
  case RT_U8i:
    return 1;
  case RT_I16i:
  case RT_U16i:
    return 2;
  case RT_I32i:
  case RT_U32i:
    return 4;
  default:
    return 8;
  }
}

static void emit_bounds_check(Be *b, MIR_reg_t addr, int width) {
#if !AIWN_ARCH_WASM
  if (!aiwn_bc_base || b->is_aot || width <= 0)
    return;
  MIR_reg_t off = new_i64(b);
  MIR_reg_t base_r = new_i64(b);
  MIR_reg_t span_r = new_i64(b);
  movi(b, base_r, (int64_t)aiwn_bc_base);
  emit3(b, MIR_SUB, rop(off), rop(addr), rop(base_r));
  movi(b, span_r, (int64_t)aiwn_bc_span);
  MIR_insn_t ok_lbl = MIR_new_label(b->ctx);
  emit3(b, MIR_UBGE, MIR_new_label_op(b->ctx, ok_lbl), rop(off), rop(span_r));
  MIR_reg_t g = new_i64(b);
  emit3(b, MIR_URSH, rop(g), rop(off), iop(3));
  MIR_reg_t sh_base = new_i64(b);
  movi(b, sh_base, (int64_t)(uintptr_t)aiwn_bc_shadow);
  MIR_reg_t sh_byte = new_i64(b);
  emit2(b, MIR_MOV, rop(sh_byte),
        MIR_new_mem_op(b->ctx, MIR_T_I8, 0, sh_base, g, 1));
  MIR_reg_t lane = new_i64(b);
  emit3(b, MIR_AND, rop(lane), rop(off), iop(7));
  emit3(b, MIR_ADD, rop(lane), rop(lane), iop(width));
  emit3(b, MIR_BLE, MIR_new_label_op(b->ctx, ok_lbl), rop(lane), rop(sh_byte));
  if (!b->bc_fail_proto) {
    MIR_var_t args[2] = {{MIR_T_I64, "p", 0}, {MIR_T_I64, "w", 0}};
    b->bc_fail_proto =
        MIR_new_proto_arr(b->ctx, "_aiwn_bc_fail_p", 0, NULL, 2, args);
  }
  MIR_reg_t fn = new_i64(b);
  movi(b, fn, (int64_t)(uintptr_t)&AiwnBoundsFail);
  MIR_op_t ops[4] = {
      MIR_new_ref_op(b->ctx, b->bc_fail_proto),
      rop(fn),
      rop(addr),
      iop(width),
  };
  MIR_append_insn(b->ctx, b->func, MIR_new_insn_arr(b->ctx, MIR_CALL, 4, ops));
  MIR_append_insn(b->ctx, b->func, ok_lbl);
#else
  (void)b;
  (void)addr;
  (void)width;
#endif
}

static MIR_reg_t load_from(Be *b, MIR_reg_t addr, int raw) {
  // All HolyC values are 64-bit bit patterns; F64 is loaded as I64 and
  // bit-cast at the point of use (exactly like the Cranelift backend).
  MIR_reg_t r = new_i64(b);
  MIR_type_t ty = load_type(raw);
  if (raw == RT_U8i)
    ty = MIR_T_U8;
  if (raw == RT_U16i)
    ty = MIR_T_U16;
  if (raw == RT_U32i)
    ty = MIR_T_U32;
  emit2(b, MIR_MOV, rop(r), MIR_new_mem_op(b->ctx, ty, 0, addr, 0, 1));
  return r;
}
static void store_to(Be *b, MIR_reg_t addr, int raw, MIR_reg_t bits) {
  if (raw == RT_U0)
    return;
  MIR_type_t ty = load_type(raw);
  if (raw == RT_U8i)
    ty = MIR_T_U8;
  if (raw == RT_U16i)
    ty = MIR_T_U16;
  if (raw == RT_U32i)
    ty = MIR_T_U32;
  if (MIR_reg_type(b->ctx, bits, b->mf) == MIR_T_D) {
    MIR_reg_t i = new_i64(b);
    emit_cast(b, i, bits);
    bits = i;
  }
  emit2(b, MIR_MOV, MIR_new_mem_op(b->ctx, ty, 0, addr, 0, 1), rop(bits));
}

// F64 parameter forwarding.  The frontends hand us parameters as frame
// slots, but the host ABI delivers them in XMM registers.  Record the incoming
// D register against its frame offset and let IC_BASE_PTR reads consume it
// directly; only materialize the slot when its address escapes (or a varargs
// call needs the raw argument words).  This keeps F64 values in XMM registers
// end-to-end with no GPR bitcast and no redundant spill/reload.
static int fparam_add(Be *b, int64_t off, MIR_reg_t reg) {
  if (b->nfparams == b->fparamcap) {
    int cap = b->fparamcap ? b->fparamcap * 2 : 8;
    void *p = realloc(b->fparams, (size_t)cap * sizeof *b->fparams);
    if (!p)
      FAIL("out of memory");
    b->fparams = p;
    b->fparamcap = cap;
  }
  int i = b->nfparams++;
  b->fparams[i].off = off;
  b->fparams[i].reg = reg;
  b->fparams[i].live = 1;
  return i + 1;
aiwn_fail:
  return 0;
}
static int fparam_find(Be *b, int64_t off) {
  for (int i = 0; i < b->nfparams; i++)
    if (b->fparams[i].live && b->fparams[i].off == off)
      return i + 1;
  return 0;
}
// only F64 can be forwarded: unlike integer parameters it has no narrow
// variant whose value the frame slot's load_type()/store_to() must truncate.
static int fparam_forwardable_raw(int raw) {
  return raw == RT_F64;
}
static void fparam_drop(Be *b, int fp) {
  if (fp > 0 && fp <= b->nfparams)
    b->fparams[fp - 1].live = 0;
}
static void fparam_materialize(Be *b, int fp) {
  if (fp <= 0 || fp > b->nfparams || !b->fparams[fp - 1].live)
    return;
  MIR_reg_t a = new_i64(b);
  addi(b, a, b->frame_base, -b->fparams[fp - 1].off);
  // direct XMM store of the bit pattern (MIR_DMOV m64, xmm), never a
  // GPR bitcast.
  emit2(b, MIR_DMOV, MIR_new_mem_op(b->ctx, MIR_T_D, 0, a, 0, 1),
        rop(b->fparams[fp - 1].reg));
  fparam_drop(b, fp);
}
static void fparam_materialize_all(Be *b) {
  for (int i = 0; i < b->nfparams; i++)
    fparam_materialize(b, i + 1);
}

// MIR's hard-register names now come from c/aiwn_arch.h: x86 "rax".."r15",
// AArch64 "r0".."r30"/"v0".."v31".  The oracle's get/set_pinned_reg_n are
// modelled by tying a function global register to the matching physical GPR.
#define aiwn_hard_reg_names aiwn_hard_ireg_names

// Val.pin_idx is the PHYSICAL register number, not an index into b.pins
// (which holds only the pinned regs live in this function).
static MIR_reg_t pin_reg(Be *b, int idx) {
  for (int p = 0; p < b->npins; p++)
    if (b->pins[p].idx == idx)
      return b->pins[p].reg;
  FAIL("pinned reg R%d not declared", idx);
aiwn_fail:
  return 0;
}

// MIR has no CLIF dump, but AIWN_CL_DUMP is also used as the diagnostic
// that reg vars really use the indexed pinned accessors (the oracle's
// get_pinned_reg_n / set_pinned_reg_n).  Print the equivalent access at the
// point where the physical GPR is read/written.
static void dump_pin(Be *b, const char *op, int idx) {
  if (!aiwn_env_cl_dump())
    return;
  fprintf(stderr, "%s %d\n", op, idx);
  (void)b;
}
// restore every pinned GPR from its shadow slot before returning
// (oracle set_pinned_reg_n at every IC_RET and at the implicit fallthrough).
static void restore_pins(Be *b) {
  for (int p = 0; p < b->npins; p++) {
    dump_pin(b, "set_pinned_reg_n", b->pins[p].idx);
    emit2(b, MIR_MOV, rop(b->pins[p].reg),
          MIR_new_mem_op(b->ctx, MIR_T_I64, 0, b->pins[p].shadow, 0, 1));
  }
}

static MIR_reg_t ensure_bits(Be *b, Val *v) {
  if (v->kind == VK_RVALUE) {
    MIR_reg_t bits = v->bits;
    if (MIR_reg_type(b->ctx, bits, b->mf) == MIR_T_D) {
      MIR_reg_t i = new_i64(b);
      emit_cast(b, i, bits);
      v->bits = i;
      return i;
    }
    return bits;
  }
  if (v->kind == VK_REG) {
    MIR_reg_t r = new_i64(b);
    if (is_f64(v->raw))
      emit_cast(b, r, v->var);
    else
      mov(b, r, v->var);
    return r;
  }
  // a `reg Rn` value lives in the physical GPR (oracle
  // get_pinned_reg_n), not in its address-taking shadow slot.  inline asm
  // writes to Rn must be visible through the variable.
  if (v->kind == VK_PINNED) {
    MIR_reg_t r = new_i64(b);
    dump_pin(b, "get_pinned_reg_n", v->pin_idx);
    mov(b, r, pin_reg(b, v->pin_idx));
    return r;
  }
  if (!v->is_frame)
    emit_bounds_check(b, v->addr, raw_bytes(v->raw));
  MIR_reg_t r = load_from(b, v->addr, v->raw);
  v->bits = r;
  v->kind = VK_RVALUE;
  return r;
}
static void store_lvalue(Be *b, Val *v, int raw, MIR_reg_t bits) {
  if (v->kind == VK_REG) {
    if (is_f64(raw))
      emit_cast(b, v->var, bits);
    else
      mov(b, v->var, bits);
    // an assignment through a forwarded F64 parameter updates the
    // register itself; the slot stays dirty until its address escapes.
  } else if (v->kind == VK_PINNED) {
    // oracle store_lvalue(): keep the shadow slot current for &var /
    // debug (always a full 64-bit word, lib.rs:703-710), then write the
    // physical register (set_pinned_reg_n).
    store_to(b, v->shadow, RT_I64i, bits);
    dump_pin(b, "set_pinned_reg_n", v->pin_idx);
    mov(b, pin_reg(b, v->pin_idx), bits);
  } else if (v->kind == VK_LVALUE) {
    if (!v->is_frame)
      emit_bounds_check(b, v->addr, raw_bytes(raw));
    if (v->fparam) {
      // a new value of the same register class can keep the forwarding
      // alias; any other write to the slot makes the register stale.
      if (raw == RT_F64 && MIR_reg_type(b->ctx, bits, b->mf) == MIR_T_D)
        b->fparams[v->fparam - 1].reg = bits;
      else
        fparam_drop(b, v->fparam);
    }
    // store in the value's own register class; no cross-class bitcast.
    if (raw == RT_F64 && MIR_reg_type(b->ctx, bits, b->mf) == MIR_T_D)
      emit2(b, MIR_DMOV, MIR_new_mem_op(b->ctx, MIR_T_D, 0, v->addr, 0, 1),
            rop(bits));
    else
      store_to(b, v->addr, raw, bits);
  } else
    FAIL("store to non-lvalue");
aiwn_fail:
  return;
}

// F64 bitcast/conversion rules from the oracle.
static MIR_reg_t to_f64(Be *b, MIR_reg_t bits) {
  MIR_reg_t r = new_d(b);
  emit_cast(b, r, bits);
  return r;
}
static MIR_reg_t from_f64(Be *b, MIR_reg_t d) {
  MIR_reg_t r = new_i64(b);
  emit_cast(b, r, d);
  return r;
}
// the host ABI passes F64 values in XMM registers.  Reuse an existing
// FPR value instead of round-tripping through a GPR; only real bit-pattern /
// integer values need a conversion (or a reinterpretating load).
static MIR_reg_t load_f64(Be *b, MIR_reg_t addr) {
  MIR_reg_t r = new_d(b);
  emit2(b, MIR_DMOV, rop(r), MIR_new_mem_op(b->ctx, MIR_T_D, 0, addr, 0, 1));
  return r;
}
static MIR_reg_t ensure_f64(Be *b, Val *v) {
  if (!is_f64(v->raw))
    return int_to_f64(b, ensure_bits(b, v), v->raw);
  if (v->kind == VK_RVALUE) {
    if (MIR_reg_type(b->ctx, v->bits, b->mf) == MIR_T_D)
      return v->bits;
    return to_f64(b, v->bits);
  }
  if (v->kind == VK_REG) {
    // reuse the register itself when it already holds a double (e.g. an
    // incoming F64 parameter); a DMOV copy would only add a needless move.
    if (MIR_reg_type(b->ctx, v->var, b->mf) == MIR_T_D)
      return v->var;
    MIR_reg_t r = new_d(b);
    emit_cast(b, r, v->var);
    return r;
  }
  if (v->kind == VK_LVALUE) {
    MIR_reg_t r = load_f64(b, v->addr);
    v->bits = r;
    v->kind = VK_RVALUE;
    return r;
  }
  return to_f64(b, ensure_bits(b, v));
}
// MIR lowers MIR_UI2D to a call to the host `mir.ui2d` helper.  Its address
// would be baked into an AOT blob and be stale after HCRT2.BIN is reloaded.
// Convert unsigned 64-bit values with native insns: (v>>1) is always within
// the signed range, so (double)(v>>1)*2 + (v&1) is exact for every u64.
// Convert U64 -> F64 inline as (v >> 1) * 2 + (v & 1) using native insns:
// MIR lowers MIR_UI2D to a host runtime helper call, which would bake a host
// address into every AOT conversion site in HCRT2.BIN.
static MIR_reg_t uint_to_f64(Be *b, MIR_reg_t v) {
  MIR_reg_t one = new_i64(b), half = new_i64(b), low = new_i64(b);
  MIR_reg_t dh = new_d(b), r = new_d(b), dl = new_d(b);
  movi(b, one, 1);
  bini(b, MIR_URSH, half, v, 1);
  emit2(b, MIR_I2D, rop(dh), rop(half));
  bin(b, MIR_DADD, r, dh, dh);
  bin(b, MIR_AND, low, v, one);
  emit2(b, MIR_I2D, rop(dl), rop(low));
  bin(b, MIR_DADD, r, r, dl);
  return r;
}
static MIR_reg_t int_to_f64(Be *b, MIR_reg_t v, int raw) {
  if (raw_unsigned(raw))
    return uint_to_f64(b, v);
  MIR_reg_t r = new_d(b);
  emit2(b, MIR_I2D, rop(r), rop(v));
  return r;
}
static MIR_reg_t f64_to_int(Be *b, MIR_reg_t d, int raw) {
  // saturating conversion matching Cranelift's fcvt_to_{sint,uint}_sat:
  // NaN -> 0; fcvt_to_uint_sat also maps every negative value (including -0.0)
  // to 0 and only saturates positive overflow to UINT64_MAX.  The old code
  // used d <= 0 and returned -1 there, so Round(0.0) stored U64_MAX and
  // StrPrint's %f printed it as 18446744073709.551615 (t03/t120).
  MIR_reg_t r = new_i64(b);
  MIR_label_t hi = nl(b, "f64hi"), lo = nl(b, "f64lo"), nan = nl(b, "f64nan"),
              fin = nl(b, "f64fin");
  MIR_reg_t isnan = new_i64(b);
  bin(b, MIR_DNE, isnan, d, d); // NaN is the only value not equal to itself
  MIR_op_t bn[3] = {lop(b, nan), rop(isnan), iop(0)};
  emit_arr(b, MIR_BNE, 3, bn);
  if (raw_unsigned(raw)) {
    MIR_reg_t z = new_d(b), lim = new_d(b);
    z = dconst(b, 0);
    lim = dconst(b, 0x43F0000000000000ULL); // 2^64
    MIR_reg_t lt = new_i64(b), ge = new_i64(b);
    bin(b, MIR_DLT, lt, d, z); // strict: 0.0 and -0.0 must convert to 0
    bin(b, MIR_DGE, ge, d, lim);
    MIR_op_t b1[3] = {lop(b, hi), rop(ge), iop(0)};
    emit_arr(b, MIR_BNE, 3, b1);
    MIR_op_t b0[3] = {lop(b, lo), rop(lt), iop(0)};
    emit_arr(b, MIR_BNE, 3, b0);
    emit2(b, MIR_D2I, rop(r), rop(d)); // 0 <= d < 2^64 but may exceed 2^63
    MIR_reg_t half = new_d(b), sub = new_d(b), low = new_i64(b),
              half_lt = new_i64(b);
    half = dconst(b, 0x43E0000000000000ULL); // 2^63
    bin(b, MIR_DLT, half_lt, d, half);
    MIR_label_t norm = nl(b, "f64norm");
    MIR_op_t bnorm[3] = {lop(b, norm), rop(half_lt), iop(0)};
    emit_arr(b, MIR_BNE, 3, bnorm);
    bin(b, MIR_DSUB, sub, d, half);
    emit2(b, MIR_D2I, rop(low), rop(sub));
    {
      MIR_reg_t k = new_i64(b);
      movi(b, k, INT64_MIN);
      bin(b, MIR_ADD, r, low, k);
    }
    MIR_append_insn(b->ctx, b->func, norm);
    emit1(b, MIR_JMP, lop(b, fin));
    MIR_append_insn(b->ctx, b->func, lo);
    movi(b, r, 0); // negative (or -0.0) -> 0
    emit1(b, MIR_JMP, lop(b, fin));
    MIR_append_insn(b->ctx, b->func, hi);
    movi(b, r, -1); // UINT64_MAX
    emit1(b, MIR_JMP, lop(b, fin));
  } else {
    MIR_reg_t hl = new_d(b), ll = new_d(b), ge = new_i64(b), le = new_i64(b);
    hl = dconst(b, 0x43E0000000000000ULL); // 2^63
    ll = dconst(b, 0xC3E0000000000000ULL); // -2^63
    bin(b, MIR_DGE, ge, d, hl);
    bin(b, MIR_DLE, le, d, ll);
    MIR_op_t bh[3] = {lop(b, hi), rop(ge), iop(0)};
    emit_arr(b, MIR_BNE, 3, bh);
    MIR_op_t bl[3] = {lop(b, lo), rop(le), iop(0)};
    emit_arr(b, MIR_BNE, 3, bl);
    emit2(b, MIR_D2I, rop(r), rop(d));
    emit1(b, MIR_JMP, lop(b, fin));
    MIR_append_insn(b->ctx, b->func, lo);
    movi(b, r, INT64_MIN);
    emit1(b, MIR_JMP, lop(b, fin));
    MIR_append_insn(b->ctx, b->func, hi);
    movi(b, r, INT64_MAX);
    emit1(b, MIR_JMP, lop(b, fin));
  }
  MIR_append_insn(b->ctx, b->func, nan);
  movi(b, r, 0);
  MIR_append_insn(b->ctx, b->func, fin);
  return r;
}
static MIR_reg_t as_f64(Be *b, MIR_reg_t v, int raw) {
  return is_f64(raw) ? to_f64(b, v) : int_to_f64(b, v, raw);
}
static MIR_reg_t box_float(Be *b, MIR_reg_t v, int dest_raw) {
  return is_f64(dest_raw) ? from_f64(b, v) : f64_to_int(b, v, dest_raw);
}
static MIR_reg_t fmod_inline(Be *b, MIR_reg_t a, MIR_reg_t c, int dest_raw) {
  MIR_reg_t q = new_d(b), qi = new_i64(b), qf = new_d(b), pr = new_d(b),
            rm = new_d(b);
  bin(b, MIR_DDIV, q, a, c);
  // the oracle uses fcvt_to_sint_sat for the quotient (lib.rs:868).
  MIR_reg_t qi_sat = f64_to_int(b, q, RT_I64i);
  emit2(b, MIR_MOV, rop(qi), rop(qi_sat));
  emit2(b, MIR_I2D, rop(qf), rop(qi));
  bin(b, MIR_DMUL, pr, qf, c);
  bin(b, MIR_DSUB, rm, a, pr);
  return box_float(b, rm, dest_raw);
}
static MIR_reg_t boolify(Be *b, Val *v) {
  MIR_reg_t bits = ensure_bits(b, v), r = new_i64(b);
  if (is_f64(v->raw)) {
    MIR_reg_t z = new_d(b), f = to_f64(b, bits);
    z = dconst(b, 0);
    bin(b, MIR_DNE, r, f, z);
  } else
    bini(b, MIR_NE, r, bits, 0);
  return r;
}

// MIR has no select insn: branch around it on native targets, or use Wasm's
// native branchless `select` instruction on WASM.
static MIR_reg_t select_reg(Be *b, MIR_type_t ty, MIR_reg_t cond, MIR_reg_t a,
                            MIR_reg_t c) {
  MIR_reg_t r = new_reg(b, ty);
#if AIWN_WASM_EMIT
  if (AIWN_ARCH_WASM || (AIWN_WASM_HCRT_C && b->is_aot)) {
    MIR_insn_code_t op = ty == MIR_T_D ? MIR_AIWN_WASM_DSELECT
                                       : MIR_AIWN_WASM_SELECT;
    MIR_op_t ops[4] = {rop(r), rop(cond), rop(a), rop(c)};
    emit_arr(b, op, 4, ops);
    return r;
  }
#endif
  MIR_insn_code_t mv = ty == MIR_T_D ? MIR_DMOV : MIR_MOV;
  MIR_label_t then = nl(b, "sel_then"), end = nl(b, "sel_end");
  MIR_reg_t t = new_i64(b);
  bini(b, MIR_NE, t, cond, 0);
  MIR_op_t br[3] = {lop(b, then), rop(t), iop(0)};
  emit_arr(b, MIR_BNE, 3, br);
  emit2(b, mv, rop(r), rop(c));
  emit1(b, MIR_JMP, lop(b, end));
  MIR_append_insn(b->ctx, b->func, then);
  emit2(b, mv, rop(r), rop(a));
  MIR_append_insn(b->ctx, b->func, end);
  return r;
}

static MIR_reg_t emit_cmp(Be *b, int ty, MIR_reg_t lb, int lr, MIR_reg_t rb,
                          int rr) {
  MIR_reg_t r = new_i64(b);
  if (is_f64(lr) || is_f64(rr)) {
    MIR_reg_t a = as_f64(b, lb, lr), c = as_f64(b, rb, rr);
    MIR_insn_code_t cc = ty == IC_EQ_EQ ? MIR_DEQ
                         : ty == IC_NE  ? MIR_DNE
                         : ty == IC_LT  ? MIR_DLT
                         : ty == IC_GT  ? MIR_DGT
                         : ty == IC_LE  ? MIR_DLE
                                        : MIR_DGE;
    bin(b, cc, r, a, c);
  } else {
    int uns = raw_unsigned(lr) || raw_unsigned(rr);
    MIR_insn_code_t cc = ty == IC_EQ_EQ ? MIR_EQ
                         : ty == IC_NE  ? MIR_NE
                         : ty == IC_LT  ? (uns ? MIR_ULT : MIR_LT)
                         : ty == IC_GT  ? (uns ? MIR_UGT : MIR_GT)
                         : ty == IC_LE  ? (uns ? MIR_ULE : MIR_LE)
                                        : (uns ? MIR_UGE : MIR_GE);
    bin(b, cc, r, lb, rb);
  }
  return r;
}

static MIR_reg_t compound(Be *b, int ty, MIR_reg_t old, int lr, MIR_reg_t rhs,
                          int rr) {
  if (ty == IC_EQ)
    return rhs;
  int f = is_f64(lr) || is_f64(rr);
  MIR_reg_t r = new_i64(b);
  switch (ty) {
  case IC_ADD_EQ:
  case IC_SUB_EQ:
  case IC_MUL_EQ:
  case IC_DIV_EQ: {
    if (f) {
      MIR_insn_code_t op = ty == IC_ADD_EQ   ? MIR_DADD
                           : ty == IC_SUB_EQ ? MIR_DSUB
                           : ty == IC_MUL_EQ ? MIR_DMUL
                                             : MIR_DDIV;
      MIR_reg_t a = as_f64(b, old, lr), c = as_f64(b, rhs, rr), d = new_d(b);
      bin(b, op, d, a, c);
      return box_float(b, d, lr);
    }
    MIR_insn_code_t op = ty == IC_ADD_EQ                          ? MIR_ADD
                         : ty == IC_SUB_EQ                        ? MIR_SUB
                         : ty == IC_MUL_EQ                        ? MIR_MUL
                         : (raw_unsigned(lr) || raw_unsigned(rr)) ? MIR_UDIV
                                                                  : MIR_DIV;
    bin(b, op, r, old, rhs);
    return r;
  }
  case IC_LSH_EQ:
    bin(b, MIR_LSH, r, old, rhs);
    return r;
  case IC_RSH_EQ:
    bin(b, raw_unsigned(lr) ? MIR_URSH : MIR_RSH, r, old, rhs);
    return r;
  case IC_AND_EQ:
    bin(b, MIR_AND, r, old, rhs);
    return r;
  case IC_OR_EQ:
    bin(b, MIR_OR, r, old, rhs);
    return r;
  case IC_XOR_EQ:
    bin(b, MIR_XOR, r, old, rhs);
    return r;
  case IC_MOD_EQ:
    if (f)
      return fmod_inline(b, as_f64(b, old, lr), as_f64(b, rhs, rr), lr);
    bin(b, raw_unsigned(lr) || raw_unsigned(rr) ? MIR_UMOD : MIR_MOD, r, old,
        rhs);
    return r;
  default:
    FAIL("bad compound op");
  }
  return r;
aiwn_fail:
  return 0;
}

// Atomic helpers.  The MIR AIWN ops pack (op | flag << 8) into one INT operand;
// op codes are the MIR integer op codes, flag is lock (0/1) or width in bytes.
static int atomic_width(int raw) {
  switch (raw) {
  case RT_I8i:
  case RT_U8i:
    return 1;
  case RT_I16i:
  case RT_U16i:
    return 2;
  case RT_I32i:
  case RT_U32i:
    return 4;
  default:
    return 8;
  }
}
static MIR_insn_code_t atomic_op(int ty) {
  switch (ty) {
  case IC_ADD_EQ:
  case IC_POST_INC:
  case IC_PRE_INC:
    return MIR_ADD;
  case IC_SUB_EQ:
  case IC_POST_DEC:
  case IC_PRE_DEC:
    return MIR_SUB;
  case IC_AND_EQ:
    return MIR_AND;
  case IC_OR_EQ:
    return MIR_OR;
  case IC_XOR_EQ:
    return MIR_XOR;
  default:
    return MIR_OR;
  }
}
static int rmw_kind(MIR_insn_code_t op) {
  return op == MIR_ADD   ? 0
         : op == MIR_SUB ? 1
         : op == MIR_AND ? 2
         : op == MIR_OR  ? 3
                         : 4;
}
static MIR_reg_t atomic_rmw(Be *b, int raw, MIR_reg_t addr, MIR_insn_code_t op,
                            MIR_reg_t val) {
  MIR_reg_t r = new_i64(b), e;
  int w = atomic_width(raw);
  emit_insn(b, MIR_aiwn_atomic_rmw(b->ctx, rop(r), rop(addr), rop(val),
                                   rmw_kind(op), w));
  if (w == 8)
    return r;
  int sgn = raw == RT_I8i || raw == RT_I16i || raw == RT_I32i;
  MIR_insn_code_t ex = w == 1   ? (sgn ? MIR_EXT8 : MIR_UEXT8)
                       : w == 2 ? (sgn ? MIR_EXT16 : MIR_UEXT16)
                                : (sgn ? MIR_EXT32 : MIR_UEXT32);
  e = new_i64(b);
  emit2(b, ex, rop(e), rop(r));
  return e;
}
static MIR_reg_t emit_bitstring(Be *b, MIR_reg_t addr, MIR_reg_t bit, int ty) {
  int op = (ty == IC_BTS || ty == IC_LBTS)   ? 1
           : (ty == IC_BTR || ty == IC_LBTR) ? 2
           : (ty == IC_BTC || ty == IC_LBTC) ? 3
                                             : 0;
  int lock = ty == IC_LBTC || ty == IC_LBTS || ty == IC_LBTR;
#if AIWN_CAP_BITSTRING_LLSC
  // AArch64 bitstring semantics are BYTE based (asm/miscAARCH64.s):
  // byte = bit>>3, mask = 1<<(bit&7), old bit in x0, acquire/release LL/SC
  // for the L variants.  Do the whole operation in one vendored MIR custom
  // insn so RA sees a single op and the generator emits ldaxrb/stlxrb.
  MIR_reg_t res = new_i64(b);
  emit_insn(b, MIR_aiwn_atomic_bit(b->ctx, rop(res), rop(addr), rop(bit), op,
                                   lock));
  return res;
#else
  MIR_reg_t six = new_i64(b), three = new_i64(b), sixty3 = new_i64(b),
            one = new_i64(b);
  movi(b, six, 6);
  movi(b, three, 3);
  movi(b, sixty3, 63);
  movi(b, one, 1);
  MIR_reg_t q = new_i64(b), bo = new_i64(b), a2 = new_i64(b);
  MIR_reg_t bp = new_i64(b), mask = new_i64(b), zero = new_i64(b),
            res = new_i64(b);
  movi(b, zero, 0);
  bin(b, MIR_URSH, q, bit, six);
  bin(b, MIR_LSH, bo, q, three);
  bin(b, MIR_ADD, a2, addr, bo);
  bin(b, MIR_AND, bp, bit, sixty3);
  bin(b, MIR_LSH, mask, one, bp);
  if (lock) {
    /* MIR_AIWN_ATOMIC_BIT's raw emitter implements x86
       `lock bts/btr/btc r/m64, r64`: its third operand is the bit INDEX within
       the qword (a2 already includes bit>>6*8), not the bit mask used by the
       non-locked path. */
    emit_insn(b,
              MIR_aiwn_atomic_bit(b->ctx, rop(res), rop(a2), rop(bp), op, 1));
    return res;
  }
  MIR_reg_t word = new_i64(b), masked = new_i64(b);
  emit2(b, MIR_MOV, rop(word), MIR_new_mem_op(b->ctx, MIR_T_I64, 0, a2, 0, 1));
  bin(b, MIR_AND, masked, word, mask);
  bin(b, MIR_NE, res, masked, zero);
  if (op == 1) {
    MIR_reg_t nv = new_i64(b);
    bin(b, MIR_OR, nv, word, mask);
    emit2(b, MIR_MOV, MIR_new_mem_op(b->ctx, MIR_T_I64, 0, a2, 0, 1), rop(nv));
  } else if (op == 2) {
    MIR_reg_t nm = new_i64(b), nv = new_i64(b);
    bini(b, MIR_XOR, nm, mask, -1);
    bin(b, MIR_AND, nv, word, nm);
    emit2(b, MIR_MOV, MIR_new_mem_op(b->ctx, MIR_T_I64, 0, a2, 0, 1), rop(nv));
  } else if (op == 3) {
    MIR_reg_t nv = new_i64(b);
    bin(b, MIR_XOR, nv, word, mask);
    emit2(b, MIR_MOV, MIR_new_mem_op(b->ctx, MIR_T_I64, 0, a2, 0, 1), rop(nv));
  }
  return res;
#endif
}
