// Comprehensive AIR correctness matrix across HolyC types, operators,
// control flow, storage classes, bitfields, varargs, and inline asm.
// Strictly valid HolyC: no ?: ternary operator.

I64 m_checks = 0;
I64 m_fails = 0;

U0 CheckI64(U8 *name, I64 got, I64 want) {
  m_checks++;
  if (got != want) {
    m_fails++;
    "AIR_MATRIX_FAIL[%s]: got=%d want=%d\n", name, got, want;
  }
}

U0 CheckU64(U8 *name, U64 got, U64 want) {
  m_checks++;
  if (got != want) {
    m_fails++;
    "AIR_MATRIX_FAIL[%s]: got=0x%X want=0x%X\n", name, got, want;
  }
}

U0 CheckF64(U8 *name, F64 got, F64 want, F64 tol = 1e-12) {
  F64 diff = got - want;
  m_checks++;
  if (diff < 0.0) diff = -diff;
  if (diff > tol) {
    m_fails++;
    "AIR_MATRIX_FAIL[%s]: got=%f want=%f\n", name, got, want;
  }
}

/* ---- 1. Typed Globals across I8/U8/I16/U16/I32/U32/I64/U64/F64 ---- */
I8  g_i8  = -120;
U8  g_u8  = 250;
I16 g_i16 = -32000;
U16 g_u16 = 65000;
I32 g_i32 = -2000000000;
U32 g_u32 = 4000000000;
I64 g_i64 = -9000000000000000;
U64 g_u64 = 18000000000000000000;
F64 g_f64 = 3.25;

U0 MutateI64(I64 *p, I64 delta) { *p += delta; }
U0 MutateI32(I32 *p, I32 delta) { *p += delta; }
U0 MutateU16(U16 *p, U16 delta) { *p += delta; }
U0 MutateI8(I8 *p, I8 delta)    { *p += delta; }
U0 MutateF64(F64 *p, F64 delta) { *p += delta; }

U0 TestTypesAndStorage() {
  /* Normals */
  I8  li8  = -100;
  U8  lu8  = 200;
  I16 li16 = -30000;
  U16 lu16 = 60000;
  I32 li32 = -1000000;
  U32 lu32 = 3000000000;
  I64 li64 = -50000000000;
  U64 lu64 = 1000000000000;
  F64 lf64 = 1.5;

  /* Address-taken locals */
  I8  ai8  = 120;
  U16 au16 = 65530;
  I32 ai32 = 2147483640;
  I64 ai64 = 40;
  F64 af64 = 2.25;

  /* Explicit noreg locals */
  I8  noreg ni8  = -5;
  U8  noreg nu8  = 255;
  I16 noreg ni16 = -32760;
  U16 noreg nu16 = 65535;
  I32 noreg ni32 = -200;
  U32 noreg nu32 = 0xFFFFFFFE;
  I64 noreg ni64 = -1234567;
  U64 noreg nu64 = 0xF000000000000001;
  F64 noreg nf64 = 4.5;

  /* Wraparound & arithmetic across widths */
  li8 -= 30;  /* -130 wraps to +126 in signed 8-bit */
  lu8 += 60;  /* 260 wraps to 4 in unsigned 8-bit */
  li16 -= 3000; /* -33000 wraps to 32536 */
  lu16 += 6000; /* 66000 wraps to 464 */
  CheckI64("i8_wrap", li8, 126);
  CheckI64("u8_wrap", lu8, 4);
  CheckI64("i16_wrap", li16, 32536);
  CheckI64("u16_wrap", lu16, 464);

  CheckI64("i32_div", li32 / -7, 142857);
  CheckI64("i32_mod", li32 % -7, -1);
  CheckU64("u32_div", lu32 / 7, 428571428);
  CheckU64("u32_mod", lu32 % 7, 4);
  CheckI64("i64_arith", (li64 / 3) * 3 + (li64 % 3), li64);
  CheckU64("u64_arith", (lu64 / 97) * 97 + (lu64 % 97), lu64);
  CheckF64("f64_arith", (lf64 * 3.0 + g_f64) / 2.0 - 0.375, 3.5);

  /* Address-taken mutations */
  MutateI8(&ai8, 16);   /* 120 + 16 = 136 -> -120 as I8 */
  MutateU16(&au16, 16); /* 65530 + 16 = 65546 -> 10 as U16 */
  MutateI32(&ai32, 16); /* 2147483640 + 16 -> -2147483640 as I32 */
  MutateI64(&ai64, 2);
  MutateF64(&af64, 1.75);
  CheckI64("addr_i8", ai8, -120);
  CheckI64("addr_u16", au16, 10);
  CheckI64("addr_i32", ai32, -2147483640);
  CheckI64("addr_i64", ai64, 42);
  CheckF64("addr_f64", af64, 4.0);

  /* Globals R/W */
  g_i8 -= 10;   /* -130 -> 126 */
  g_u8 += 10;   /* 260 -> 4 */
  g_i16 -= 1000;/* -33000 -> 32536 */
  g_u16 += 1000;/* 66000 -> 464 */
  g_i32 -= 200000000; /* -2200000000 -> 2094967296 */
  g_u32 += 500000000; /* 4500000000 -> 205032704 */
  g_i64 += 9000000000000042;
  g_u64 += 1;
  g_f64 *= 2.0;
  CheckI64("g_i8", g_i8, 126);
  CheckI64("g_u8", g_u8, 4);
  CheckI64("g_i16", g_i16, 32536);
  CheckI64("g_u16", g_u16, 464);
  CheckI64("g_i32", g_i32, 2094967296);
  CheckU64("g_u32", g_u32, 205032704);
  CheckI64("g_i64", g_i64, 42);
  CheckU64("g_u64", g_u64, 18000000000000000001);
  CheckF64("g_f64", g_f64, 6.5);

  /* noreg arithmetic & shifts */
  nu8 += 3;
  ni8 = -ni8;
  ni16 -= 20;
  nu16 += 2;
  nu32 += 5;
  ni32 = (ni32 << 3) + 1;
  ni64 = ni64 >> 2;
  nu64 = nu64 >> 4;
  nf64 = nf64 / 1.5 - 0.5;
  CheckI64("noreg_u8", nu8, 2);
  CheckI64("noreg_i8", ni8, 5);
  CheckI64("noreg_i16", ni16, 32756);
  CheckI64("noreg_u16", nu16, 1);
  CheckU64("noreg_u32", nu32, 3);
  CheckI64("noreg_i32", ni32, -1599);
  CheckI64("noreg_i64", ni64, -308642);
  CheckU64("noreg_u64", nu64, 0x0F00000000000000);
  CheckF64("noreg_f64", nf64, 2.5);
}

/* ---- 2. Shifts, Bitops (Bt/Bts/Btr/Btc/LBts/LBtr), Comparisons, Chained ---- */
I64 g_bitword = 0;

U0 TestShiftsAndBitops() {
  I64 s = -16;
  U64 u = 0x8000000000000000;
  CheckI64("sar_neg", s >> 2, -4);
  CheckU64("shr_u64", u >> 60, 8);
  CheckU64("shl_u64", 1(U64) << 63, u);

  I8 sb = -64;
  U8 ub = 0xF0;
  CheckI64("sar_i8", sb >> 3, -8);
  CheckI64("shr_u8", ub >> 4, 15);

  I64 noreg local_bits = 0;
  CheckI64("bts_0", Bts(&local_bits, 5), 0);
  CheckI64("bt_5",  Bt(&local_bits, 5), 1);
  CheckI64("btc_5", Btc(&local_bits, 5), 1);
  CheckI64("bt_5_after_btc", Bt(&local_bits, 5), 0);
  CheckI64("bts_60", Bts(&local_bits, 60), 0);
  CheckI64("btr_60", Btr(&local_bits, 60), 1);
  CheckI64("local_bits_zero", local_bits, 0);

  /* Global locked bitops */
  g_bitword = 0;
  CheckI64("lbts_1", LBts(&g_bitword, 3), 0);
  CheckI64("lbts_2", LBts(&g_bitword, 3), 1);
  CheckI64("lbtr_1", LBtr(&g_bitword, 3), 1);
  CheckI64("lbtr_2", LBtr(&g_bitword, 3), 0);
  CheckI64("g_bitword_zero", g_bitword, 0);

  /* Multi-word bit index (> 63 and negative offset) */
  U64 arr[3];
  arr[0] = 0; arr[1] = 0; arr[2] = 0;
  Bts(&arr[1], 65); /* sets bit 1 of arr[2] */
  Bts(&arr[1], -1); /* sets bit 63 of arr[0] */
  CheckU64("bit_hi", arr[2], 2);
  CheckU64("bit_lo", arr[0], 0x8000000000000000);
  CheckI64("bt_hi", Bt(&arr[0], 129), 1);
  CheckI64("bt_lo", Bt(&arr[1], -1), 1);
}

U0 TestComparisonsAndCasts() {
  I64 a = 3, b = 7, c = 12;
  I64 noreg na = -5, nb = 0, nc = 5;
  U64 ua = 1, ub = 0xFFFFFFFFFFFFFFF0;
  F64 fa = 1.25, fb = 2.5, fc = 3.75;

  /* Chained comparisons */
  CheckI64("chain_lt_t", (a < b < c), 1);
  CheckI64("chain_lt_f", (a < c < b), 0);
  CheckI64("chain_neg",  (na < nb <= nc), 1);
  CheckI64("chain_u",    (ua < ub), 1);
  CheckI64("chain_f64",  (fa < fb < fc), 1);
  CheckI64("chain_f64_f",(fa < fc < fb), 0);
  CheckI64("chain_eq",   (5 == 5 == 5), 1);
  CheckI64("chain_eq_f", (5 == 5 == 6), 0);

  /* Casts & typed load/store truncation across all integer widths and F64 */
  I64 big = -129;
  I8  ci8_big  = big;
  U8  cu8_big  = big;
  I8  ci8_neg  = -1;
  U8  cu8_ff   = -1;
  I16 ci16_hi  = 0x8001;
  U16 cu16_neg = -2;
  I32 ci32_hi  = 0x80000005;
  U32 cu32_neg = -1;
  CheckI64("cast_i8",  ci8_big, 127);
  CheckI64("cast_u8",  cu8_big, 127);
  CheckI64("cast_i8_neg", ci8_neg, -1);
  CheckI64("cast_u8_ff",  cu8_ff, 255);
  CheckI64("cast_i16", ci16_hi, -32767);
  CheckI64("cast_u16", cu16_neg, 65534);
  CheckI64("cast_i32", ci32_hi, -2147483643);
  CheckU64("cast_u32", cu32_neg, 0xFFFFFFFF);
  CheckI64("reinterp_u8", (-1)(U8), -1);
  CheckI64("to_i64", ToI64(-42.75), -42);
  CheckF64("to_f64", ToF64(-17), -17.0);
  CheckF64("u_to_f64", ToF64(0x8000000000000000(U64)), ToF64(0x4000000000000000) * 2.0, 0.0);
}

/* ---- 3. Bitfields ---- */
class MatBf {
  U64 tag:4;
  I64 delta:7;
  U64 mid:13;
  I64 wide:40;
  U8  b0:3;
  I8  b1:5;
};

U0 TestBitfields() {
  MatBf bf;
  MemSet(&bf, 0, sizeof(MatBf));
  bf.tag = 13;
  bf.delta = -37;
  bf.mid = 4097;
  bf.wide = -123456789012;
  bf.b0 = 5;
  bf.b1 = -13;
  CheckI64("bf_tag", bf.tag, 13);
  CheckI64("bf_delta", bf.delta, -37);
  CheckI64("bf_mid", bf.mid, 4097);
  CheckI64("bf_wide", bf.wide, -123456789012);
  CheckI64("bf_b0", bf.b0, 5);
  CheckI64("bf_b1", bf.b1, -13);
  bf.delta = bf.delta + 10;
  bf.b1 = bf.b1 + 3;
  CheckI64("bf_delta2", bf.delta, -27);
  CheckI64("bf_b1_2", bf.b1, -10);
}

/* ---- 4. Switch (dense, sparse, negative keys, fallthrough, default) ---- */
I64 DenseSwitch(I64 x) {
  I64 r = 0;
  switch (x) {
    case 0: r = 10; break;
    case 1: r = 20; break;
    case 2:
    case 3: r = 35; break;
    case 4: r = 40;
    case 5: r += 5; break;
    default: r = -1; break;
  }
  return r;
}

I64 SparseSwitch(I64 x) {
  switch (x) {
    case -1000: return 11;
    case -5:    return 22;
    case 100:   return 33;
    case 10000: return 44;
    default:    return 99;
  }
}

U0 TestSwitch() {
  CheckI64("sw_d0", DenseSwitch(0), 10);
  CheckI64("sw_d2", DenseSwitch(2), 35);
  CheckI64("sw_d3", DenseSwitch(3), 35);
  CheckI64("sw_d4_fall", DenseSwitch(4), 45);
  CheckI64("sw_d5", DenseSwitch(5), 5);
  CheckI64("sw_ddft", DenseSwitch(99), -1);
  CheckI64("sw_s_neg", SparseSwitch(-1000), 11);
  CheckI64("sw_s_m5",  SparseSwitch(-5), 22);
  CheckI64("sw_s_100", SparseSwitch(100), 33);
  CheckI64("sw_s_10k", SparseSwitch(10000), 44);
  CheckI64("sw_s_dft", SparseSwitch(42), 99);
}

/* ---- 5. Varargs ---- */
I64 VarMixSum(I64 scale, ...) {
  I64 total = 0, i;
  for (i = 0; i < argc; i++) {
    if (i == argc - 1)
      total += ToI64(argv[i](F64));
    else
      total += argv[i];
  }
  return total * scale;
}

U0 TestVarargs() {
  CheckI64("vargs_mix", VarMixSum(2, 10, 20, 30, 4.75), 128);
  CheckI64("vargs_1",   VarMixSum(3, 7.9), 21);
}

/* ---- 6. Register variables (reg) & Inline Assembly (asm {} / DU32 / DU8) ---- */
I64 AddOne(I64 x) { return x + 1; }

U0 TestRegAndAsm() {
  I64 reg rx = 10;
  I64 i;
  for (i = 1; i <= 5; i++)
    rx += AddOne(i);
  CheckI64("reg_hint_call", rx, 30);

#ifdef TARGET_X86
  I64 reg R12 px = 5;
  I64 reg R13 py = 6;
  asm {
    MOV R12, 77
    MOV R13, 88
    DU8 0x90, 0x90;
  };
  CheckI64("x86_pin_asm_12", px, 77);
  CheckI64("x86_pin_asm_13", py, 88);
#endif

#ifdef TARGET_AARCH64
  I64 reg X22 px = 5;
  I64 reg X23 py = 6;
  asm {
    MOVZ X22, 77, 0
    MOVZ X23, 88, 0
    DU32 0xD503201F;
  };
  CheckI64("a64_pin_asm_22", px, 77);
  CheckI64("a64_pin_asm_23", py, 88);
#endif

#ifdef TARGET_RISCV
  I64 reg R18 px = 5;
  I64 reg R19 py = 6;
  asm {
    ADDI s2, zero, 77
    ADDI s3, zero, 88
    DU32 0x00000013;
  };
  CheckI64("rv_pin_asm_18", px, 77);
  CheckI64("rv_pin_asm_19", py, 88);
#endif
}

U0 TestFrameAsm() {
#ifdef TARGET_X86
  I64 local_v = 40;
  asm {
    MOV RAX, U64 &local_v[RBP]
    ADD RAX, 2
    MOV U64 &local_v[RBP], RAX
  };
  CheckI64("x86_frame_asm", local_v, 42);
#endif
}

I64 MatStaticCounter(I64 step) {
  static I64 acc = 10;
  acc += step;
  return acc;
}

I64 MatFpAdd(I64 a, I64 b) { return a + b; }
I64 MatFpMul(I64 a, I64 b) { return a * b; }

U0 MatThrower(I64 do_throw) {
  if (do_throw)
    throw('MTEX');
}

U0 TestEdgeCases() {
  /* F64 NaN, +/-Inf, -0.0, unordered comparisons */
  F64 z = 0.0, one = 1.0, nz = -0.0;
  F64 pinf = one / z;
  F64 ninf = -one / z;
  F64 nanv = z / z;
  CheckI64("f64_nz_eq_z", nz == z, 1);
  CheckI64("f64_pinf_gt", pinf > 1e300, 1);
  CheckI64("f64_ninf_lt", ninf < -1e300, 1);
  CheckI64("f64_nan_eq", nanv == nanv, 0);
  CheckI64("f64_nan_ne", nanv != nanv, 1);
  CheckI64("f64_nan_lt", nanv < one, 0);
  CheckI64("f64_nan_le", nanv <= one, 0);
  CheckI64("f64_nan_gt", nanv > one, 0);
  CheckI64("f64_nan_ge", nanv >= one, 0);

  /* Shift boundary counts: 0 and 63 */
  I64 sh0 = 0, sh63 = 63;
  I64 sone = 1, sneg = -1;
  U64 umsb = 0x8000000000000000(U64);
  CheckI64("shl_0", sone << sh0, 1);
  CheckU64("shl_63", sone << sh63, 0x8000000000000000(U64));
  CheckI64("sar_0", sneg >> sh0, -1);
  CheckI64("sar_63", sneg >> sh63, -1);
  CheckU64("shr_63", umsb >> sh63, 1);

  /* Static local persistence */
  CheckI64("static_1", MatStaticCounter(5), 15);
  CheckI64("static_2", MatStaticCounter(7), 22);

  /* Indirect function-pointer calls */
  I64 (*fp)(I64, I64);
  fp = &MatFpAdd;
  CheckI64("fp_add", (*fp)(19, 23), 42);
  fp = &MatFpMul;
  CheckI64("fp_mul", (*fp)(6, 7), 42);

  /* try / catch / throw */
  I64 caught = 0;
  try {
    MatThrower(1);
    caught = -1;
  } catch {
    if (Fs->except_ch == 'MTEX')
      caught = 1;
    Fs->catch_except = TRUE;
  }
  CheckI64("try_catch_throw", caught, 1);

  /* Misaligned loads & stores */
  U8 unal[24];
  MemSet(unal, 0, sizeof(unal));
  (unal + 1)(I64 *)[0] = 0x1122334455667788;
  (unal + 11)(U32 *)[0] = 0xAABBCCDD;
  CheckU64("unal_i64", (unal + 1)(I64 *)[0], 0x1122334455667788);
  CheckU64("unal_u32", (unal + 11)(U32 *)[0], 0xAABBCCDD);
}

TestTypesAndStorage;
TestShiftsAndBitops;
TestComparisonsAndCasts;
TestBitfields;
TestSwitch;
TestVarargs;
TestRegAndAsm;
TestFrameAsm;
TestEdgeCases;

"AIR_MATRIX checks=%d failures=%d\n", m_checks, m_fails;
ExitAiwnios(m_fails != 0);
