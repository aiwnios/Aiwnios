// Comprehensive cross-type, storage-class, bitfield, union, varargs,
// exception-handling (try/catch/throw), and inline-assembly matrix.
// Strictly valid HolyC: NO ?: ternary operator.

I64 ts_checks = 0;
I64 ts_fails  = 0;

U0 CheckI64(U8 *name, I64 got, I64 want) {
  ts_checks++;
  if (got != want) {
    ts_fails++;
    "TYPE_MATRIX_FAIL[%s]: got=%d want=%d\n", name, got, want;
  }
}

U0 CheckU64(U8 *name, U64 got, U64 want) {
  ts_checks++;
  if (got != want) {
    ts_fails++;
    "TYPE_MATRIX_FAIL[%s]: got=0x%X want=0x%X\n", name, got, want;
  }
}

U0 CheckF64(U8 *name, F64 got, F64 want, F64 tol = 1e-12) {
  F64 diff = got - want;
  ts_checks++;
  if (diff < 0.0) diff = -diff;
  if (diff > tol) {
    ts_fails++;
    "TYPE_MATRIX_FAIL[%s]: got=%.12f want=%.12f\n", name, got, want;
  }
}

/* ==== 1. Globals across ALL arithmetic types: I8/U8/I16/U16/I32/U32/I64/U64/F64 ==== */
I8  g_i8  = -120;
U8  g_u8  = 250;
I16 g_i16 = -32000;
U16 g_u16 = 65000;
I32 g_i32 = -2000000000;
U32 g_u32 = 4000000000;
I64 g_i64 = -9000000000000000;
U64 g_u64 = 18000000000000000000;
F64 g_f64 = 3.25;

U0 MutateI8(I8 *p, I8 d)     { *p += d; }
U0 MutateU8(U8 *p, U8 d)     { *p += d; }
U0 MutateI16(I16 *p, I16 d)  { *p += d; }
U0 MutateU16(U16 *p, U16 d)  { *p += d; }
U0 MutateI32(I32 *p, I32 d)  { *p += d; }
U0 MutateU32(U32 *p, U32 d)  { *p += d; }
U0 MutateI64(I64 *p, I64 d)  { *p += d; }
U0 MutateU64(U64 *p, U64 d)  { *p += d; }
U0 MutateF64(F64 *p, F64 d)  { *p += d; }

I64 ClobberRegs(I64 x) {
  I64 a = x + 1, b = x * 3, c = x ^ 0x55;
  return a + b + c;
}

U0 TestGlobalsAndStackLocals() {
  /* Stack locals (non-address-taken) */
  I8  si8  = -100;
  U8  su8  = 200;
  I16 si16 = -30000;
  U16 su16 = 60000;
  I32 si32 = -1000000;
  U32 su32 = 3000000000;
  I64 si64 = -50000000000;
  U64 su64 = 1000000000000;
  F64 sf64 = 1.5;

  si8 -= 30;    /* -130 -> +126 */
  su8 += 60;    /* 260 -> 4 */
  si16 -= 3000; /* -33000 -> +32536 */
  su16 += 6000; /* 66000 -> +464 */
  si32 -= 2147000000; /* wraps signed 32-bit: -2148000000 -> +2146967296 */
  su32 += 2000000000; /* 5000000000 -> 705032704 */
  si64 += 50000000042;
  su64 += 7;
  sf64 = sf64 * 2.5 - 0.25;

  CheckI64("stk_i8",  si8,  126);
  CheckI64("stk_u8",  su8,  4);
  CheckI64("stk_i16", si16, 32536);
  CheckI64("stk_u16", su16, 464);
  CheckI64("stk_i32", si32, 2146967296);
  CheckU64("stk_u32", su32, 705032704);
  CheckI64("stk_i64", si64, 42);
  CheckU64("stk_u64", su64, 1000000000007);
  CheckF64("stk_f64", sf64, 3.5);

  /* Address-taken stack locals across ALL 9 arithmetic types */
  I8  ai8  = 120;
  U8  au8  = 250;
  I16 ai16 = 32760;
  U16 au16 = 65530;
  I32 ai32 = 2147483640;
  U32 au32 = 4294967290;
  I64 ai64 = 40;
  U64 au64 = 0xFFFFFFFFFFFFFFF0;
  F64 af64 = 2.25;

  MutateI8(&ai8, 16);   /* 136 -> -120 */
  MutateU8(&au8, 10);   /* 260 -> 4 */
  MutateI16(&ai16, 16); /* 32776 -> -32760 */
  MutateU16(&au16, 16); /* 65546 -> 10 */
  MutateI32(&ai32, 16); /* 2147483656 -> -2147483640 */
  MutateU32(&au32, 10); /* 4294967300 -> 4 */
  MutateI64(&ai64, 2);
  MutateU64(&au64, 20); /* wraps 64-bit -> 4 */
  MutateF64(&af64, 1.75);

  CheckI64("addr_i8",  ai8,  -120);
  CheckI64("addr_u8",  au8,  4);
  CheckI64("addr_i16", ai16, -32760);
  CheckI64("addr_u16", au16, 10);
  CheckI64("addr_i32", ai32, -2147483640);
  CheckU64("addr_u32", au32, 4);
  CheckI64("addr_i64", ai64, 42);
  CheckU64("addr_u64", au64, 4);
  CheckF64("addr_f64", af64, 4.0);

  /* Globals R/W + pointer mutation */
  g_i8 -= 10;   /* -130 -> 126 */
  g_u8 += 10;   /* 260 -> 4 */
  g_i16 -= 1000;/* -33000 -> 32536 */
  g_u16 += 1000;/* 66000 -> 464 */
  g_i32 -= 200000000; /* -2200000000 -> 2094967296 */
  g_u32 += 500000000; /* 4500000000 -> 205032704 */
  g_i64 += 9000000000000042;
  g_u64 += 1;
  g_f64 *= 2.0;

  CheckI64("glbl_i8",  g_i8,  126);
  CheckI64("glbl_u8",  g_u8,  4);
  CheckI64("glbl_i16", g_i16, 32536);
  CheckI64("glbl_u16", g_u16, 464);
  CheckI64("glbl_i32", g_i32, 2094967296);
  CheckU64("glbl_u32", g_u32, 205032704);
  CheckI64("glbl_i64", g_i64, 42);
  CheckU64("glbl_u64", g_u64, 18000000000000000001);
  CheckF64("glbl_f64", g_f64, 6.5);

  MutateI8(&g_i8, 5);   /* 131 -> -125 */
  MutateU32(&g_u32, 100);
  MutateF64(&g_f64, -1.5);
  CheckI64("glbl_ptr_i8",  g_i8,  -125);
  CheckU64("glbl_ptr_u32", g_u32, 205032804);
  CheckF64("glbl_ptr_f64", g_f64, 5.0);
}

/* ==== 2. Explicit `noreg` and `reg` across ALL 9 arithmetic types ==== */
I64 RegArgSum(I64 reg a, U32 reg b, I16 reg c, U8 reg d, F64 reg f) {
  return a + b + c + d + ToI64(f);
}

U0 TestRegAndNoreg() {
  /* noreg across all 9 types */
  I8  noreg ni8  = -5;
  U8  noreg nu8  = 255;
  I16 noreg ni16 = -32760;
  U16 noreg nu16 = 65535;
  I32 noreg ni32 = -200;
  U32 noreg nu32 = 0xFFFFFFFE;
  I64 noreg ni64 = -1234567;
  U64 noreg nu64 = 0xF000000000000001;
  F64 noreg nf64 = 4.5;

  I64 clob = ClobberRegs(7);
  CheckI64("clob_chk", clob, (8 + 21 + (7 ^ 0x55)));

  nu8 += 3;
  ni8 = -ni8;
  ni16 -= 20;
  nu16 += 2;
  nu32 += 5;
  ni32 = (ni32 << 3) + 1;
  ni64 = ni64 >> 2;
  nu64 = nu64 >> 4;
  nf64 = nf64 / 1.5 - 0.5;

  CheckI64("noreg_u8",  nu8,  2);
  CheckI64("noreg_i8",  ni8,  5);
  CheckI64("noreg_i16", ni16, 32756);
  CheckI64("noreg_u16", nu16, 1);
  CheckU64("noreg_u32", nu32, 3);
  CheckI64("noreg_i32", ni32, -1599);
  CheckI64("noreg_i64", ni64, -308642);
  CheckU64("noreg_u64", nu64, 0x0F00000000000000);
  CheckF64("noreg_f64", nf64, 2.5);

  /* reg across all 9 types, live across calls */
  I8  reg ri8  = -10;
  U8  reg ru8  = 250;
  I16 reg ri16 = -32700;
  U16 reg ru16 = 65500;
  I32 reg ri32 = -50000;
  U32 reg ru32 = 4294967200;
  I64 reg ri64 = 100000000000;
  U64 reg ru64 = 0x8000000000000010;
  F64 reg rf64 = 12.75;

  I64 tmp = ClobberRegs(11);
  ri8 += 150;   /* 140 -> -116 */
  ru8 += 10;    /* 260 -> 4 */
  ri16 -= 100;  /* -32800 -> +32736 */
  ru16 += 100;  /* 65600 -> 64 */
  ri32 *= 3;    /* -150000 */
  ru32 += 100;  /* 4294967300 -> 4 */
  ri64 += tmp;
  ru64 >>= 4;
  rf64 = rf64 * 2.0 + 0.5;

  CheckI64("reg_i8",  ri8,  -116);
  CheckI64("reg_u8",  ru8,  4);
  CheckI64("reg_i16", ri16, 32736);
  CheckI64("reg_u16", ru16, 64);
  CheckI64("reg_i32", ri32, -150000);
  CheckU64("reg_u32", ru32, 4);
  CheckI64("reg_i64", ri64, 100000000000 + tmp);
  CheckU64("reg_u64", ru64, 0x0800000000000001);
  CheckF64("reg_f64", rf64, 26.0);
  CheckI64("reg_args", RegArgSum(100, 200, -50, 25, 7.9), 282);
}

/* ==== 3. Static locals across ALL 9 arithmetic types (init + zero-init + persistence) ==== */
I64 StaticAllTypesStep(I64 k) {
  static I8  s_i8  = 120;
  static U8  s_u8  = 250;
  static I16 s_i16 = -32760;
  static U16 s_u16 = 65530;
  static I32 s_i32 = 2147483640;
  static U32 s_u32 = 4294967290;
  static I64 s_i64 = -10;
  static U64 s_u64 = 0xFFFFFFFFFFFFFFFC;
  static F64 s_f64 = 1.25;
  static I64 s_zero;

  s_i8  += k;
  s_u8  += k;
  s_i16 -= k;
  s_u16 += k;
  s_i32 += k;
  s_u32 += k;
  s_i64 += k * 3;
  s_u64 += k;
  s_f64 += ToF64(k) * 0.5;
  s_zero += 1;

  if (s_zero == 1) {
    CheckI64("st1_i8",  s_i8,  -126); /* 120 + 10 = 130 -> -126 */
    CheckI64("st1_u8",  s_u8,  4);    /* 250 + 10 = 260 -> 4 */
    CheckI64("st1_i16", s_i16, 32766);/* -32760 - 10 = -32770 -> 32766 */
    CheckI64("st1_u16", s_u16, 4);    /* 65530 + 10 = 65540 -> 4 */
    CheckI64("st1_i32", s_i32, -2147483646);
    CheckU64("st1_u32", s_u32, 4);
    CheckI64("st1_i64", s_i64, 20);
    CheckU64("st1_u64", s_u64, 6);
    CheckF64("st1_f64", s_f64, 6.25);
  } else if (s_zero == 2) {
    CheckI64("st2_i8",  s_i8,  -121);
    CheckI64("st2_u8",  s_u8,  9);
    CheckI64("st2_i16", s_i16, 32761);
    CheckI64("st2_u16", s_u16, 9);
    CheckI64("st2_i32", s_i32, -2147483641);
    CheckU64("st2_u32", s_u32, 9);
    CheckI64("st2_i64", s_i64, 35);
    CheckU64("st2_u64", s_u64, 11);
    CheckF64("st2_f64", s_f64, 8.75);
    /* Address-taken static locals */
    MutateI8(&s_i8, 1);
    MutateF64(&s_f64, 1.25);
    CheckI64("st_ptr_i8",  s_i8,  -120);
    CheckF64("st_ptr_f64", s_f64, 10.0);
  }
  return s_zero;
}

U0 TestStatics() {
  CheckI64("static_call1", StaticAllTypesStep(10), 1);
  CheckI64("static_call2", StaticAllTypesStep(5),  2);
}

/* ==== 4. Cross-type conversions, casts, promotion, & edge comparisons ==== */
U0 TestCrossTypeMatrix() {
  I8  a_i8  = -7;
  U8  a_u8  = 250;
  I16 a_i16 = -500;
  U16 a_u16 = 65000;
  I32 a_i32 = -100000;
  U32 a_u32 = 4000000000;
  I64 a_i64 = -1234567890123;
  U64 a_u64 = 0x8000000000000000;
  F64 a_f64 = -42.875;

  /* Mixed-width arithmetic */
  CheckI64("mix_i8_u8",   a_i8 + a_u8, 243);
  CheckI64("mix_i16_u16", a_i16 + a_u16, 64500);
  CheckI64("mix_i32_u32", a_i32 + a_u32, 3999900000);
  CheckI64("mix_i8_i64",  a_i8 * a_i64, 8641975230861);
  CheckF64("mix_u8_f64",  a_u8 + a_f64, 207.125);
  CheckF64("mix_i16_f64", a_i16 * 0.5, -250.0);
  CheckF64("mix_u32_f64", a_u32 / 8.0, 500000000.0);
  CheckF64("mix_u64_f64", ToF64(a_u64), ToF64(0x4000000000000000) * 2.0, 0.0);
  CheckI64("mix_f64_i64", ToI64(a_f64), -42);

  /* Signed vs unsigned comparisons */
  CheckI64("cmp_i8_neg",  a_i8 < 0, 1);
  CheckI64("cmp_u8_pos",  a_u8 > 200, 1);
  CheckI64("cmp_u32_big", a_u32 > 0x80000000, 1);
  CheckI64("cmp_u64_msb", a_u64 > 1000, 1);
  CheckI64("cmp_chain_s", (a_i16 < a_i8 < 250 < 65000), 1);
  CheckI64("cmp_chain_u", (a_u8 < a_u16 < a_u32 < a_u64), 1);

  /* Explicit postfix truncation/sign-extension reinterpretation */
  I64 v = 0x123456789ABCDEF0;
  CheckI64("cast_i8",  v(I8),  -16);
  CheckI64("cast_u8",  v(U8),  0xF0);
  CheckI64("cast_i16", v(I16), -8464);
  CheckI64("cast_u16", v(U16), 0xDEF0);
  CheckI64("cast_i32", v(I32), -1698898192);
  CheckU64("cast_u32", v(U32), 0x9ABCDEF0);

  /* Pre/post ++/-- across narrow types */
  I8  pi8  = 127;
  U8  pu8  = 255;
  I16 pi16 = -32768;
  U16 pu16 = 0;
  CheckI64("post_i8",  pi8++,  127);
  CheckI64("post_i8b", pi8,    -128);
  CheckI64("pre_u8",   ++pu8,  0);
  CheckI64("post_i16", pi16--, -32768);
  CheckI64("post_i16b",pi16,   32767);
  CheckI64("pre_u16",  --pu16, 65535);
  CheckI64("comp_i8",  (pi8 -= 1), 127);
  CheckI64("comp_u8",  (pu8 += 256), 0);
  CheckI64("comp_u16", (pu16 += 1), 0);
  CheckI64("comp_i16", (pi16 += 1), -32768);
}

/* ==== 5. Unions & Bitfields ==== */
class TypeUnion {
  union {
    U64 u64_v;
    I64 i64_v;
    F64 f64_v;
    U32 u32_a[2];
    I32 i32_a[2];
    U16 u16_a[4];
    I16 i16_a[4];
    U8  u8_a[8];
    I8  i8_a[8];
  }
};

class MixedBf {
  union {
    U64 raw;
    U64 tag:4;
    I64 delta:7;
    U64 mid:13;
    I64 wide:40;
  }
  U8  b_lo:3;
  I8  b_hi:5;
  U16 w_a:5;
  I16 w_b:11;
  U32 d_flag:1;
  I32 d_val:31;
};

MixedBf g_bf;

U0 TestUnionsAndBitfields() {
  TypeUnion u, *pu = &u;
  u.f64_v = 1.5;
  CheckU64("union_f64_bits", u.u64_v, 0x3FF8000000000000);
  u.u64_v = 0x400921FB54442D18;
  CheckF64("union_bits_f64", u.f64_v, 3.141592653589793, 1e-15);

  pu->u64_v = 0x1122334455667788;
#ifdef TARGET_S390X
  CheckU64("union_be_u32_0", pu->u32_a[0], 0x11223344);
  CheckU64("union_be_u32_1", pu->u32_a[1], 0x55667788);
  CheckU64("union_be_u16_0", pu->u16_a[0], 0x1122);
  CheckU64("union_be_u8_7",  pu->u8_a[7],  0x88);
  pu->i8_a[7] = -5;
  CheckI64("union_be_i8_rw", pu->i8_a[7], -5);
  CheckU64("union_be_u8_w",  pu->u8_a[7], 0xFB);
#else
  CheckU64("union_le_u32_0", pu->u32_a[0], 0x55667788);
  CheckU64("union_le_u32_1", pu->u32_a[1], 0x11223344);
  CheckU64("union_le_u16_0", pu->u16_a[0], 0x7788);
  CheckU64("union_le_u8_7",  pu->u8_a[7],  0x11);
  pu->i8_a[0] = -5;
  CheckI64("union_le_i8_rw", pu->i8_a[0], -5);
  CheckU64("union_le_u8_w",  pu->u8_a[0], 0xFB);
#endif

  /* Bitfields: local, pointer, and global */
  MixedBf bf, *pbf = &bf;
  MemSet(&bf, 0, sizeof(MixedBf));
  bf.tag = 13;
  bf.delta = -37;
  bf.mid = 4097;
  bf.wide = -123456789012;
  bf.b_lo = 5;
  bf.b_hi = -13;
  bf.w_a = 29;
  bf.w_b = -900;
  bf.d_flag = 1;
  bf.d_val = -1000000;

  CheckI64("bf_tag",    bf.tag,    13);
  CheckI64("bf_delta",  bf.delta,  -37);
  CheckI64("bf_mid",    bf.mid,    4097);
  CheckI64("bf_wide",   bf.wide,   -123456789012);
  CheckI64("bf_b_lo",   bf.b_lo,   5);
  CheckI64("bf_b_hi",   bf.b_hi,   -13);
  CheckI64("bf_w_a",    bf.w_a,    29);
  CheckI64("bf_w_b",    bf.w_b,    -900);
  CheckI64("bf_d_flag", bf.d_flag, 1);
  CheckI64("bf_d_val",  bf.d_val,  -1000000);

  /* RMW + truncation */
  pbf->delta = pbf->delta + 10;
  pbf->b_lo = 15; /* 3-bit truncates to 7 */
  pbf->w_b = pbf->w_b + 100;
  CheckI64("bf_delta2", pbf->delta, -27);
  CheckI64("bf_b_lo_t", pbf->b_lo,  7);
  CheckI64("bf_b_hi_k", pbf->b_hi,  -13);
  CheckI64("bf_w_b2",   pbf->w_b,   -800);

  /* Global bitfield */
  MemSet(&g_bf, 0, sizeof(MixedBf));
  g_bf.tag = 9;
  g_bf.b_hi = -7;
  g_bf.d_val = 12345678;
  CheckI64("gbf_tag",   g_bf.tag,   9);
  CheckI64("gbf_b_hi",  g_bf.b_hi,  -7);
  CheckI64("gbf_d_val", g_bf.d_val, 12345678);
}

/* ==== 6. Varargs (0 args, mixed types, >12 spilled args) ==== */
I64 VargCountAndSum(I64 tag, ...) {
  I64 sum = tag * 100, i;
  for (i = 0; i < argc; i++)
    sum += argv[i];
  return sum;
}

F64 VargMixed(I64 count, ...) {
  F64 acc = 0.0;
  I64 i;
  if (argc != count) return -9999.0;
  for (i = 0; i < argc; i++) {
    if (i & 1)
      acc += argv[i](F64);
    else
      acc += ToF64(argv[i]);
  }
  return acc;
}

U0 TestVarargs() {
  I8  vi8  = -5;
  U8  vu8  = 250;
  I16 vi16 = -300;
  U16 vu16 = 600;
  I32 vi32 = -1000;
  U32 vu32 = 2000;
  I64 reg keep_reg = 777;
  I64 noreg keep_noreg = 888;

  CheckI64("varg_zero", VargCountAndSum(5), 500);
  CheckI64("varg_many",
    VargCountAndSum(1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14),
    100 + 105);
  CheckF64("varg_mixed",
    VargMixed(10, vi8, 1.5, vu8, 2.5, vi16, 3.25, vu16, 4.75, vi32, 5.0),
    (-5.0 + 1.5 + 250.0 + 2.5 - 300.0 + 3.25 + 600.0 + 4.75 - 1000.0 + 5.0));
  CheckI64("varg_nar_u32",
    VargCountAndSum(0, vi8, vu8, vi16, vu16, vi32, vu32),
    -5 + 250 - 300 + 600 - 1000 + 2000);
  CheckI64("varg_keep_reg", keep_reg, 777);
  CheckI64("varg_keep_noreg", keep_noreg, 888);
}

/* ==== 7. try / catch / throw (direct, deep unwind, nested, rethrow, storage preservation) ==== */
U0 ThrowDeep(I64 depth, I64 code) {
  if (depth <= 0)
    throw(code);
  ThrowDeep(depth - 1, code);
}

U0 RethrowHelper() {
  try {
    ThrowDeep(3, 'RETH');
  } catch {
    /* Do not set Fs->catch_except = TRUE: rethrow to outer catch */
  }
}

U0 TestExceptions() {
  I64 reg rv = 111;
  I64 noreg nrv = 222;
  I64 stk = 333;
  static I64 st = 444;
  I64 caught = 0;

  /* Direct throw & catch */
  try {
    throw('DIR1');
    caught = -1;
  } catch {
    if (Fs->except_ch == 'DIR1')
      caught = 1;
    Fs->catch_except = TRUE;
  }
  CheckI64("try_direct", caught, 1);

  /* Deep multi-frame unwind */
  caught = 0;
  try {
    ThrowDeep(5, 'DEEP');
    caught = -1;
  } catch {
    if (Fs->except_ch == 'DEEP')
      caught = 2;
    Fs->catch_except = TRUE;
  }
  CheckI64("try_deep", caught, 2);

  /* Nested try/catch with inner catch throwing a new exception */
  I64 inner_ok = 0, outer_ok = 0;
  try {
    try {
      ThrowDeep(2, 'INN1');
    } catch {
      if (Fs->except_ch == 'INN1')
        inner_ok = 1;
      Fs->catch_except = TRUE;
      throw('OUT2');
    }
  } catch {
    if (Fs->except_ch == 'OUT2')
      outer_ok = 1;
    Fs->catch_except = TRUE;
  }
  CheckI64("try_nested_in",  inner_ok, 1);
  CheckI64("try_nested_out", outer_ok, 1);

  /* Uncaught inner catch propagates to outer catch */
  caught = 0;
  try {
    RethrowHelper;
  } catch {
    if (Fs->except_ch == 'RETH')
      caught = 3;
    Fs->catch_except = TRUE;
  }
  CheckI64("try_rethrow", caught, 3);

  /* Storage classes intact after unwinding */
  CheckI64("try_keep_reg",   rv,  111);
  CheckI64("try_keep_noreg", nrv, 222);
  CheckI64("try_keep_stk",   stk, 333);
  CheckI64("try_keep_stat",  st,  444);
}

/* ==== 8. Inline Assembly on supported architectures ==== */
U0 TestFrameAsm() {
#ifdef TARGET_X86
  I64 frame_v = 40;
  asm {
    MOV RAX, U64 &frame_v[RBP]
    ADD RAX, 2
    MOV U64 &frame_v[RBP], RAX
  };
  CheckI64("asm_x86_frame", frame_v, 42);
#endif
}

U0 TestInlineAsm() {
#ifdef TARGET_X86
  I64 reg R12 px = 5;
  I64 reg R13 py = 6;
  asm {
    MOV R12, 77
    MOV R13, 88
    ADD R12, 3
    DU8 0x90, 0x90;
  };
  CheckI64("asm_x86_r12",   px, 80);
  CheckI64("asm_x86_r13",   py, 88);
#endif

#ifdef TARGET_AARCH64
  I64 reg X22 px = 5;
  I64 reg X23 py = 6;
  asm {
    MOVZ X22, 77, 0
    MOVZ X23, 88, 0
    DU32 0xD503201F;
  };
  CheckI64("asm_a64_x22", px, 77);
  CheckI64("asm_a64_x23", py, 88);
#endif

#ifdef TARGET_RISCV
  I64 reg R18 px = 5;
  I64 reg R19 py = 6;
  asm {
    ADDI s2, zero, 77
    ADDI s3, zero, 88
    DU32 0x00000013;
  };
  CheckI64("asm_rv64_s2", px, 77);
  CheckI64("asm_rv64_s3", py, 88);
#endif

#ifdef TARGET_S390X
  I64 reg R7 px = 5;
  I64 reg R8 py = 6;
  asm {
    LGHI R7, 77
    LGHI R8, 88
    NOPR 0
  };
  CheckI64("asm_s390x_r7", px, 77);
  CheckI64("asm_s390x_r8", py, 88);
#endif
}

TestGlobalsAndStackLocals;
TestRegAndNoreg;
TestStatics;
TestCrossTypeMatrix;
TestUnionsAndBitfields;
TestVarargs;
TestExceptions;
TestInlineAsm;
TestFrameAsm;

"TYPE_STORAGE_MATRIX checks=%d failures=%d\n", ts_checks, ts_fails;
ExitAiwnios(ts_fails != 0);
