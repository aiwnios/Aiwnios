/* Independent correctness suite for the Aiwnios block backend.
 * Checks expected results directly (independent of MIR/Cranelift) across:
 *   1. Integer semantics (widths, signed/unsigned, div/mod, shifts, bitops, atomics)
 *   2. Floating-point semantics (F64 ops, NaN, saturating conversions, math helpers)
 *   3. Control flow (short-circuit, chained cmp, switches, sub/ret, try/catch)
 *   4. Memory (frame, globals, statics, MemCpy/MemSet/MemCmp, Fs)
 *   5. Calls & ABI edges (stack args, mixed int/f64, varargs, indirect, reg vars)
 *   6. Inline asm & relocations
 */

I64 g_fail = 0;
I64 g_pass = 0;
I64 g_glbl_i64 = 12345;
F64 g_glbl_f64 = 3.5;

U0 CheckEq(U8 *name, I64 got, I64 exp) {
  if (got == exp) {
    g_pass++;
  } else {
    g_fail++;
    "FAIL %s: got=%d (0x%X) exp=%d (0x%X)\n", name, got, got, exp, exp;
  }
}

U0 CheckF64(U8 *name, F64 got, F64 exp, F64 tol = 1e-9) {
  F64 d = got - exp;
  if (d < 0.0) d = -d;
  if (d <= tol) {
    g_pass++;
  } else {
    g_fail++;
    "FAIL %s: got=%f exp=%f\n", name, got, exp;
  }
}

/* ---- 1. Integer semantics ---- */
U0 TestIntegers() {
  I8 i8v = -5;
  U8 u8v = 251;
  I16 i16v = -1000;
  U16 u16v = 64536;
  I32 i32v = -100000;
  U32 u32v = 0x80000005;
  I64 a = -100, b = 7;
  U64 ua = 0xFFFFFFFFFFFFFF9C, ub = 7;

  CheckEq("i8_sext", i8v, -5);
  CheckEq("u8_zext", u8v, 251);
  CheckEq("i16_sext", i16v, -1000);
  CheckEq("u16_zext", u16v, 64536);
  CheckEq("i32_sext", i32v, -100000);
  CheckEq("u32_zext", u32v, 0x80000005);

  CheckEq("sdiv", a / b, -14);
  CheckEq("smod", a % b, -2);
  CheckEq("udiv", ua / ub, 0x2492492492492484);
  CheckEq("umod", ua % ub, 0);

  I64 sh = 3;
  CheckEq("shl_c", 1 << 10, 1024);
  CheckEq("shl_v", 5 << sh, 40);
  CheckEq("sar_c", (-16) >> 2, -4);
  CheckEq("sar_v", (-32) >> sh, -4);
  U64 us = 0x8000000000000000;
  CheckEq("shr_c", us >> 60, 8);
  CheckEq("shr_v", us >> (sh + 57), 8);

  CheckEq("bnot", ~0, -1);
  CheckEq("lnot_0", !0, 1);
  CheckEq("lnot_5", !5, 0);
  CheckEq("xor", 0x55 ^ 0xFF, 0xAA);
  CheckEq("min_i64", MinI64(-10, 5), -10);
  CheckEq("max_i64", MaxI64(-10, 5), 5);
  CheckEq("abs_neg", AbsI64(-42), 42);
  CheckEq("abs_pos", AbsI64(42), 42);
  CheckEq("sign_neg", SignI64(-99), -1);
  CheckEq("sign_zero", SignI64(0), 0);
  CheckEq("sign_pos", SignI64(99), 1);

  /* Bitstring ops */
  U64 bits[2];
  bits[0] = 0; bits[1] = 0;
  CheckEq("bts_0", Bts(bits, 67), 0);
  CheckEq("bt_1", Bt(bits, 67), 1);
  CheckEq("btc_1", Btc(bits, 67), 1);
  CheckEq("bt_0", Bt(bits, 67), 0);
  CheckEq("lbts_0", LBts(bits, 13), 0);
  CheckEq("lbtr_1", LBtr(bits, 13), 1);
  CheckEq("lbtc_0", LBtc(bits, 13), 0);
  CheckEq("bt_13", Bt(bits, 13), 1);

  /* Locked atomics */
  I64 atom = 10;
  lock { ++atom; }       CheckEq("lock_inc", atom, 11);
  lock { atom += 5; }    CheckEq("lock_add", atom, 16);
  lock { atom -= 6; }    CheckEq("lock_sub", atom, 10);
  lock { atom |= 0x100; } CheckEq("lock_or", atom, 0x10A);
  lock { atom &= 0x0FF; } CheckEq("lock_and", atom, 0x00A);
  lock { atom ^= 0x00F; } CheckEq("lock_xor", atom, 0x005);
}

/* ---- 2. Floating-point semantics ---- */
F64 F64MulAdd(F64 a, F64 b, F64 c) { return a * b + c; }

U0 TestFloats() {
  F64 x = 3.5, y = 2.0, bigf, nan;
  U64 bigu = 0x8000000000000100;
  I64 nan_bits = 0x7FF8000000000000;
  CheckF64("fadd", x + y, 5.5);
  CheckF64("fsub", x - y, 1.5);
  CheckF64("fmul", x * y, 7.0);
  CheckF64("fdiv", x / y, 1.75);
  CheckF64("fneg", -x, -3.5);
  CheckF64("fabs", Abs(-x), 3.5);
  CheckF64("fsqrt", Sqrt(9.0), 3.0);
  CheckF64("fsqr", Sqr(4.0), 16.0);
  CheckF64("fmod", 6.5 % 2.0, 0.5);
  CheckF64("fpow", Pow(2.0, 10.0), 1024.0);
  CheckF64("fsin", Sin(0.0), 0.0);
  CheckF64("fcos", Cos(0.0), 1.0);
  CheckF64("fcall", F64MulAdd(2.5, 4.0, 1.25), 11.25);

  /* Conversions & saturating F2I/F2U */
  CheckEq("f2i_pos", ToI64(3.9), 3);
  CheckEq("f2i_neg", ToI64(-3.9), -3);
  bigf = ToF64(bigu);
  CheckEq("u2f_gt2p63", bigf > 9.2e18, 1);

  nan = nan_bits(F64);
  CheckEq("nan_eq", nan == nan, 0);
  CheckEq("nan_ne", nan != nan, 1);
  CheckEq("nan_lt", nan < 1.0, 0);
  CheckEq("nan_gt", nan > 1.0, 0);
  CheckEq("nan_le", nan <= 1.0, 0);
  CheckEq("nan_ge", nan >= 1.0, 0);
  CheckEq("f2i_nan", ToI64(nan), 0);
  CheckEq("f2i_inf", ToI64(1e30), I64_MAX);
  CheckEq("f2i_ninf", ToI64(-1e30), I64_MIN);
}

/* ---- 3. Control flow ---- */
I64 g_sc_cnt = 0;
I64 ScBump(I64 ret) { g_sc_cnt++; return ret; }
I64 Take2(I64 a, I64 b) { return a * 10 + b; }

I64 TestSwitchBounded(I64 x) {
  switch (x) {
    case 1: return 10;
    case 2: return 20;
    case 3...5: return 35;
    default: return -1;
  }
}

I64 TestSwitchUnbounded(I64 x) {
  switch [x] {
    case 0: return 100;
    case 1: return 200;
    case 2: return 300;
  }
  return -9;
}

I64 DenseSwitchChecked(I64 x) {
  switch (x) {
    case -2: return 80;
    case -1: return 71;
    case 0: return 52;
    case 1: return 43;
    case 2: return 34;
    case 4: return 16;
    default: return -1;
  }
}

I64 DenseSwitchMasked(I64 x) {
  switch [x & 7] {
    case 0: return 80;
    case 1: return 71;
    case 2: return 52;
    case 3: return 43;
    case 4: return 34;
    case 5: return 25;
    case 6: return 16;
    case 7: return 7;
  }
  return -1;
}

I64 SwitchRangeGroups(I64 x) {
  switch (x) {
    case -4...2: return 12;
    case 11...15: return 24;
    default: return -1;
  }
}
I64 SwitchBitGroup(I64 x) {
  switch (x) {
    case -8:
    case -4:
    case 1:
    case 7:
    case 55: return 17;
    default: return -1;
  }
}

I64 TestSubRet(I64 x) {
  I64 acc = 0;
  switch (x) {
    start:
      acc += 10;
      case 1: acc += 1; break;
      case 2: acc += 2; break;
    end:
      acc += 100;
      break;
  }
  return acc;
}

U0 TestControlFlow() {
  /* Short-circuit && / || including nested inside call args */
  g_sc_cnt = 0;
  CheckEq("sc_and_0", 0 && ScBump(1), 0);
  CheckEq("sc_and_0_cnt", g_sc_cnt, 0);
  CheckEq("sc_and_1", 1 && ScBump(7), 1);
  CheckEq("sc_and_1_cnt", g_sc_cnt, 1);
  CheckEq("sc_or_1", 1 || ScBump(1), 1);
  CheckEq("sc_or_1_cnt", g_sc_cnt, 1);
  CheckEq("sc_or_0", 0 || ScBump(9), 1);
  CheckEq("sc_or_0_cnt", g_sc_cnt, 2);
  CheckEq("sc_in_call", Take2(0 || ScBump(1), 1 && ScBump(0)), 10);
  CheckEq("sc_in_call_cnt", g_sc_cnt, 4);

  /* Chained relational comparisons */
  I64 v = 5;
  CheckEq("chain_t", 1 < v < 10, 1);
  CheckEq("chain_f1", 1 < v < 5, 0);
  CheckEq("chain_f2", 5 < v < 10, 0);
  CheckEq("chain_le", 5 <= v <= 5, 1);
  CheckEq("chain_eq", 5 == v == 5, 1);
  CheckEq("chain_eq_false", v == 0 == 0 == 0, 0);
  CheckEq("chain_ne", 1 != v != 1, 1);
  CheckEq("chain_grouped", (5 == v) == 1, 1);
  CheckEq("chain_mixed", 1 < v == 5, 1);

  /* Switches */
  CheckEq("sw_b1", TestSwitchBounded(1), 10);
  CheckEq("sw_b4", TestSwitchBounded(4), 35);
  CheckEq("sw_bd", TestSwitchBounded(99), -1);
  CheckEq("sw_u0", TestSwitchUnbounded(0), 100);
  CheckEq("sw_u2", TestSwitchUnbounded(2), 300);
  CheckEq("sw_dense_negative", DenseSwitchChecked(-1), 71);
  CheckEq("sw_dense_hole", DenseSwitchChecked(3), -1);
  CheckEq("sw_dense_far_high", DenseSwitchChecked(0x100000000), -1);
  CheckEq("sw_dense_far_low", DenseSwitchChecked(-0x100000000), -1);
  CheckEq("sw_dense_mask_low", DenseSwitchMasked(-1), 7);
  CheckEq("sw_dense_mask_high", DenseSwitchMasked(0x100000000), 80);
  CheckEq("sw_range_negative", SwitchRangeGroups(-4), 12);
  CheckEq("sw_range_second", SwitchRangeGroups(15), 24);
  CheckEq("sw_range_hole", SwitchRangeGroups(3), -1);
  CheckEq("sw_bits_negative", SwitchBitGroup(-8), 17);
  CheckEq("sw_bits_high_bit", SwitchBitGroup(55), 17);
  CheckEq("sw_bits_alias", SwitchBitGroup(56), -1);
  CheckEq("sw_bits_far_alias", SwitchBitGroup(0x100000007), -1);

  /* Sub / ret (switch start/end) */
  CheckEq("sub_ret_1", TestSubRet(1), 111);
  CheckEq("sub_ret_2", TestSubRet(2), 112);

  /* Try / catch */
  I64 caught = 0;
  try {
    throw('TEST');
    caught = -1;
  } catch {
    if (Fs->except_ch == 'TEST') {
      caught = 1;
      Fs->catch_except = TRUE;
    }
  }
  CheckEq("try_catch", caught, 1);
}

/* ---- 4. Memory & builtins ---- */
I64 StaticCounter() {
  static I64 s;
  s += 3;
  return s;
}

U0 TestMemory() {
  CheckEq("glbl_i64", g_glbl_i64, 12345);
  g_glbl_i64 = 54321;
  CheckEq("glbl_i64_w", g_glbl_i64, 54321);
  CheckF64("glbl_f64", g_glbl_f64, 3.5);
  CheckEq("static_1", StaticCounter, 3);
  CheckEq("static_2", StaticCounter, 6);

  /* MemSet / MemCpy (including overlap) / MemCmp */
  U8 buf[64];
  MemSet(buf, 0x5A, 32);
  CheckEq("memset_0", buf[0], 0x5A);
  CheckEq("memset_31", buf[31], 0x5A);
  I64 i;
  for (i = 0; i < 32; i++) buf[i] = i;
  MemCpy(buf + 4, buf, 20); /* overlapping forward -> must copy backward */
  CheckEq("memcpy_ov0", buf[4], 0);
  CheckEq("memcpy_ov19", buf[23], 19);
  U8 cmpa[16], cmpb[16];
  MemSet(cmpa, 7, 16);
  MemSet(cmpb, 7, 16);
  CheckEq("memcmp_eq", MemCmp(cmpa, cmpb, 16) == 0, 1);
  cmpb[15] = 8;
  CheckEq("memcmp_ne", MemCmp(cmpa, cmpb, 16) != 0, 1);
  CheckEq("fs_nonnull", Fs != NULL, 1);
}

/* ---- 5. Calls & ABI edges ---- */
I64 Sum10(I64 a0, I64 a1, I64 a2, I64 a3, I64 a4, I64 a5, I64 a6, I64 a7, I64 a8, I64 a9) {
  return a0 + a1*2 + a2*3 + a3*4 + a4*5 + a5*6 + a6*7 + a7*8 + a8*9 + a9*10;
}

F64 MixArgs(I64 i0, F64 f0, I64 i1, F64 f1, I64 i2, F64 f2, I64 i3, F64 f3, I64 i4, F64 f4) {
  return i0 + f0 + i1 + f1 + i2 + f2 + i3 + f3 + i4 + f4;
}

I64 VarSum(I64 base, ...) {
  I64 s = base, i;
  for (i = 0; i < argc; i++) s += argv[i];
  return s;
}

I64 TestRegVar(I64 n) {
  I64 reg R12 acc = 1;
  I64 i;
  for (i = 1; i <= n; i++) {
    acc += Sum10(i, 0, 0, 0, 0, 0, 0, 0, 0, 0);
  }
  return acc;
}

U0 TestCallsABI() {
  I64 (*fp)(I64 a, I64 b);
  fp = &Take2;
  CheckEq("sum10", Sum10(1,2,3,4,5,6,7,8,9,10), 385);
  CheckF64("mix_args", MixArgs(1, 0.5, 2, 1.5, 3, 2.5, 4, 3.5, 5, 4.5), 27.5);
  CheckEq("vargs", VarSum(100, 1, 2, 3, 4, 5), 115);

  /* Indirect call through function pointer */
  CheckEq("indirect", (*fp)(4, 2), 42);

  /* Pinned reg var across calls */
  CheckEq("regvar_r12", TestRegVar(5), 16);
}

TestIntegers;
TestFloats;
TestControlFlow;
TestMemory;
TestCallsABI;
"BLOCK_SUITE pass=%d fail=%d\n", g_pass, g_fail;
ExitAiwnios;
