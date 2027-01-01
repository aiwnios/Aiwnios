// Comprehensive F64 math C-import & AOT/JIT calling-convention regression test.
// Exercises all 17 F64 math C-imports (Sin, Cos, Tan, ASin, ACos, ATan, Exp,
// Ln, Log2, Log10, Pow, Pow10, Sqrt, Arg, Round, Floor, Ceil) with literals,
// variables, back-to-back calls after GPR poisoning, indirect function pointers,
// and both JIT and AOT implementations of Varoom's DipY/Dipe camera pitch math.

I64 math_fail_cnt = 0;

#ifdef TARGET_S390X
#define MATH_F64_TOL 1e-5
#else
#define MATH_F64_TOL 1e-9
#endif

U0 MathCheck(U8 *label, F64 got, F64 want, F64 tol = MATH_F64_TOL) {
  F64 diff = got - want;
  if (diff < 0.0)
    diff = -diff;
  if (!(diff <= tol)) {
    lock math_fail_cnt++;
    "MATH_F64_FAIL [%s]: got=%1.12f want=%1.12f diff=%1.12f\n",
        label, got, want, diff;
  }
}

// Clobber incoming integer argument registers (RDI/RSI/x0/x1/a0/a1/r2/r3)
// immediately before F64 C-import calls so any ABI mismatch that reads GPRs
// instead of passing IEEE-754 bits into the FFI thunk fails immediately.
I64 PoisonGpr2(I64 a, I64 b) {
  return (a ^ b) & 0xFF;
}

// Exact DipY/Dipe formulas from Demo/Games/Varoom.HC (JIT copy).
#define TEST_RADIUS     4000.0
#define TEST_DIPS       10.0
#define TEST_DIP_DEPTH  160.0
#define TEST_CAR_LEN    200.0

I64 JitDipY(I64 x, I64 z) {
  F64 a = Arg(x, z), m = Sqrt(x * x + z * z) - TEST_RADIUS;
  if (m > 0.0)
    m = 0.0;
  return TEST_DIP_DEPTH * m * Cos(TEST_DIPS * a) / TEST_RADIUS;
}

F64 JitDipe(I64 x, I64 z, F64 e) {
  F64 y_front, y_back;
  y_front = JitDipY(x - TEST_CAR_LEN / 2 * Cos(e),
                    z - TEST_CAR_LEN / 2 * Sin(e));
  y_back  = JitDipY(x + TEST_CAR_LEN / 2 * Cos(e),
                    z + TEST_CAR_LEN / 2 * Sin(e));
  return ASin((y_front - y_back) / TEST_CAR_LEN);
}

// HolyC F64 helpers for testing indirect function-pointer calls across
// mixed HolyC-ABI (XMM/FPR) and C-import FFI-thunk (GPR) targets.
F64 MyScale(F64 a, F64 b) {
  return a * 10.0 + b;
}

F64 MyUnaryMix(F64 x) {
  return x * 3.0 + 1.25;
}

// Non-constant function-pointer table so calls cannot be constant-folded.
U8 *g_unary_fns[14];
U8 *g_binary_fns[2];

U0 TestJitMathF64() {
  F64 vx = 0.5, vy = 1.0, v8 = 8.0, v1000 = 1000.0;
  F64 v2 = 2.0, v5 = 5.0, v3 = 3.0, v9 = 9.0, v4 = 4.0;
  F64 v26 = 2.6, vn26 = -2.6, v29 = 2.9, vn21 = -2.1, v21 = 2.1, vn29 = -2.9;
  F64 ve = 2.718281828459045;
  I64 sink = 0;

  // 1. Literals
  MathCheck("lit Sin",   Sin(0.5),   0.479425538604203);
  MathCheck("lit Cos",   Cos(0.5),   0.8775825618903728);
  MathCheck("lit Tan",   Tan(0.5),   0.5463024898437905);
  MathCheck("lit ASin",  ASin(0.5),  0.5235987755982989);
  MathCheck("lit ACos",  ACos(0.5),  1.0471975511965979);
  MathCheck("lit ATan",  ATan(1.0),  0.7853981633974483);
  MathCheck("lit Exp",   Exp(1.0),   2.718281828459045);
  MathCheck("lit Ln",    Ln(2.718281828459045), 1.0);
  MathCheck("lit Log2",  Log2(8.0),  3.0);
  MathCheck("lit Log10", Log10(1000.0), 3.0);
  MathCheck("lit Pow",   Pow(2.0, 5.0), 32.0);
  MathCheck("lit Pow10", Pow10(3.0), 1000.0);
  MathCheck("lit Sqrt",  Sqrt(9.0),  3.0);
  MathCheck("lit Arg",   Arg(3.0, 4.0), 0.9272952180016122);
  MathCheck("lit Round+", Round(2.6), 3.0);
  MathCheck("lit Round-", Round(-2.6), -3.0);
  MathCheck("lit Floor+", Floor(2.9), 2.0);
  MathCheck("lit Floor-", Floor(-2.1), -3.0);
  MathCheck("lit Ceil+",  Ceil(2.1), 3.0);
  MathCheck("lit Ceil-",  Ceil(-2.9), -2.0);

  // 2. Variables + GPR register poisoning right before back-to-back calls
  sink += PoisonGpr2(0x123456789ABCDEF0, 0xCAFEBABEDEADBEEF);
  MathCheck("var Sin",   Sin(vx),   0.479425538604203);
  sink += PoisonGpr2(0x7FF0000000000001, 0xDEADBEEFCAFEBABE);
  MathCheck("var Cos",   Cos(vx),   0.8775825618903728);
  sink += PoisonGpr2(0x1111222233334444, 0x5555666677778888);
  MathCheck("var Tan",   Tan(vx),   0.5463024898437905);
  sink += PoisonGpr2(0x4141414141414141, 0x4242424242424242);
  MathCheck("var ASin",  ASin(vx),  0.5235987755982989);
  sink += PoisonGpr2(0x13579BDF02468ACE, 0xFEDCBA9876543210);
  MathCheck("var ACos",  ACos(vx),  1.0471975511965979);
  sink += PoisonGpr2(0x0102030405060708, 0x1020304050607080);
  MathCheck("var ATan",  ATan(vy),  0.7853981633974483);
  sink += PoisonGpr2(0xABCDEF0123456789, 0x9876543210FEDCBA);
  MathCheck("var Exp",   Exp(vy),   2.718281828459045);
  sink += PoisonGpr2(0x3FF0000000000000, 0xBFF0000000000000);
  MathCheck("var Ln",    Ln(ve),    1.0);
  sink += PoisonGpr2(0x7FFFFFFFFFFFFFFF, 0x8000000000000001);
  MathCheck("var Log2",  Log2(v8),  3.0);
  sink += PoisonGpr2(0x5A5A5A5A5A5A5A5A, 0xA5A5A5A5A5A5A5A5);
  MathCheck("var Log10", Log10(v1000), 3.0);
  sink += PoisonGpr2(0x0F0F0F0F0F0F0F0F, 0xF0F0F0F0F0F0F0F0);
  MathCheck("var Pow",   Pow(v2, v5), 32.0);
  sink += PoisonGpr2(0x1234123412341234, 0x4321432143214321);
  MathCheck("var Pow10", Pow10(v3), 1000.0);
  sink += PoisonGpr2(0x0123456789ABCDEF, 0xFEDCBA9876543210);
  MathCheck("var Sqrt",  Sqrt(v9),  3.0);
  sink += PoisonGpr2(0x1122334455667788, 0x8877665544332211);
  MathCheck("var Arg",   Arg(v3, v4), 0.9272952180016122);
  sink += PoisonGpr2(0x2222222222222222, 0x3333333333333333);
  MathCheck("var Round+", Round(v26), 3.0);
  MathCheck("var Round-", Round(vn26), -3.0);
  sink += PoisonGpr2(0x4444444444444444, 0x5555555555555555);
  MathCheck("var Floor+", Floor(v29), 2.0);
  MathCheck("var Floor-", Floor(vn21), -3.0);
  sink += PoisonGpr2(0x6666666666666666, 0x7777777777777777);
  MathCheck("var Ceil+",  Ceil(v21), 3.0);
  MathCheck("var Ceil-",  Ceil(vn29), -2.0);

  // Back-to-back nested/chained math calls
  MathCheck("chain trig",
            ASin(Sin(0.4)) + ACos(Cos(0.4)) + ATan(Tan(0.4)), 1.2);
  MathCheck("chain log/exp",
            Ln(Exp(2.5)) + Log2(Pow(2.0, 6.0)) + Log10(Pow10(4.0)), 12.5);

  // 3. Function-pointer indirect calls (local & global table)
  F64 (*fp_asin)(F64 x);
  F64 (*fp_acos)(F64 x);
  F64 (*fp_atan)(F64 x);
  F64 (*fp_arg)(F64 x, F64 y);
  F64 (*fp_pow)(F64 x, F64 y);
  fp_asin = &ASin;
  fp_acos = &ACos;
  fp_atan = &ATan;
  fp_arg = &Arg;
  fp_pow = &Pow;
  sink += PoisonGpr2(0x123456789ABCDEF0, 0x0FEDCBA987654321);
  MathCheck("ind local ASin", (*fp_asin)(vx), 0.5235987755982989);
  MathCheck("ind local ACos", (*fp_acos)(vx), 1.0471975511965979);
  MathCheck("ind local ATan", (*fp_atan)(vy), 0.7853981633974483);
  MathCheck("ind local Arg",  (*fp_arg)(v3, v4), 0.9272952180016122);
  MathCheck("ind local Pow",  (*fp_pow)(v2, v5), 32.0);

  // Indirect typed function pointers calling HolyC F64 functions AND
  // dynamically swapping between HolyC functions and C-import FFI thunks.
  F64 (*fp_holyc2)(F64 a, F64 b);
  fp_holyc2 = &MyScale;
  sink += PoisonGpr2(0xCAFE0001DEAD0002, 0xBEEF0003FEED0004);
  MathCheck("ind HolyC MyScale", (*fp_holyc2)(1.5, 2.25), 17.25);
  fp_holyc2 = &Pow;
  sink += PoisonGpr2(0x0101010101010101, 0x0202020202020202);
  MathCheck("ind swap Pow", (*fp_holyc2)(v2, v5), 32.0);
  fp_holyc2 = &MyScale;
  MathCheck("ind swap MyScale", (*fp_holyc2)(3.25, 0.5), 33.0);

  F64 (*fp_holyc1)(F64 x);
  fp_holyc1 = &MyUnaryMix;
  MathCheck("ind HolyC MyUnaryMix", (*fp_holyc1)(2.5), 8.75);
  fp_holyc1 = &ASin;
  MathCheck("ind swap ASin", (*fp_holyc1)(vx), 0.5235987755982989);

  g_unary_fns[0] = &Sin;
  g_unary_fns[1] = &Cos;
  g_unary_fns[2] = &Tan;
  g_unary_fns[3] = &ASin;
  g_unary_fns[4] = &ACos;
  g_unary_fns[5] = &ATan;
  g_unary_fns[6] = &Exp;
  g_unary_fns[7] = &Ln;
  g_unary_fns[8] = &Log2;
  g_unary_fns[9] = &Log10;
  g_unary_fns[10] = &Pow10;
  g_unary_fns[11] = &Round;
  g_unary_fns[12] = &Floor;
  g_unary_fns[13] = &Ceil;
  g_binary_fns[0] = &Pow;
  g_binary_fns[1] = &Arg;

  F64 u_args[14], u_want[14];
  u_args[0] = 0.5; u_want[0] = 0.479425538604203;
  u_args[1] = 0.5; u_want[1] = 0.8775825618903728;
  u_args[2] = 0.5; u_want[2] = 0.5463024898437905;
  u_args[3] = 0.5; u_want[3] = 0.5235987755982989;
  u_args[4] = 0.5; u_want[4] = 1.0471975511965979;
  u_args[5] = 1.0; u_want[5] = 0.7853981633974483;
  u_args[6] = 1.0; u_want[6] = 2.718281828459045;
  u_args[7] = ve;  u_want[7] = 1.0;
  u_args[8] = 8.0; u_want[8] = 3.0;
  u_args[9] = 1000.0; u_want[9] = 3.0;
  u_args[10] = 3.0; u_want[10] = 1000.0;
  u_args[11] = 2.6; u_want[11] = 3.0;
  u_args[12] = 2.9; u_want[12] = 2.0;
  u_args[13] = 2.1; u_want[13] = 3.0;
  I64 idx;
  for (idx = 0; idx < 14; idx++) {
    F64 (*ufn)(F64 x);
    ufn = g_unary_fns[idx];
    sink += PoisonGpr2(0x1111111111111111 * (idx + 1), 0x2222222222222222 * (idx + 1));
    MathCheck("ind table unary", (*ufn)(u_args[idx]), u_want[idx]);
  }
  F64 (*bfn0)(F64 x, F64 y);
  F64 (*bfn1)(F64 x, F64 y);
  bfn0 = g_binary_fns[0];
  bfn1 = g_binary_fns[1];
  sink += PoisonGpr2(0x9999999999999999, 0xAAAAAAAAAAAAAAAA);
  MathCheck("ind table Pow", (*bfn0)(v2, v5), 32.0);
  MathCheck("ind table Arg", (*bfn1)(v3, v4), 0.9272952180016122);

  // 4. Varoom DipY / Dipe camera pitch formula in JIT
  F64 jit_d = JitDipe(2500, 1200, 0.35);
  // Compare against independent direct calculation
  F64 ce = Cos(0.35), se = Sin(0.35);
  F64 yf = JitDipY(2500 - 100 * ce, 1200 - 100 * se);
  F64 yb = JitDipY(2500 + 100 * ce, 1200 + 100 * se);
  F64 want_d = ASin((yf - yb) / 200.0);
  MathCheck("JIT Dipe", jit_d, want_d);
  if (sink == -99999999)
    "unreachable\n";
}

// 5. Compile & load an AOT module exercising all F64 math C-imports, AOT
// helpers, HCRT F64 calls (Sinh, Clamp), and Varoom DipY/Dipe.
I64 aot_did_run = 0;
F64 aot_dipe_res = 0.0;

U0 TestAotMathF64() {
  U8 *src =
      "#include \"Src/KernelA.HH\"\n"
      "extern I64 math_fail_cnt;\n"
      "extern I64 aot_did_run;\n"
      "extern F64 aot_dipe_res;\n"
#ifdef TARGET_S390X
      "extern U0 MathCheck(U8 *label, F64 got, F64 want, F64 tol = 1e-5);\n"
#else
      "extern U0 MathCheck(U8 *label, F64 got, F64 want, F64 tol = 1e-9);\n"
#endif
      "F64 AotHelperAdd(F64 a, F64 b) { return a + b; }\n"
      "I64 AotDipY(I64 x, I64 z) {\n"
      "  F64 a = Arg(x, z), m = Sqrt(x * x + z * z) - 4000.0;\n"
      "  if (m > 0.0) m = 0.0;\n"
      "  return 160.0 * m * Cos(10.0 * a) / 4000.0;\n"
      "}\n"
      "F64 AotDipe(I64 x, I64 z, F64 e) {\n"
      "  F64 yf = AotDipY(x - 100.0 * Cos(e), z - 100.0 * Sin(e));\n"
      "  F64 yb = AotDipY(x + 100.0 * Cos(e), z + 100.0 * Sin(e));\n"
      "  return ASin((yf - yb) / 200.0);\n"
      "}\n"
      "I64 AotMathRun(F64 vx, F64 vy) {\n"
      "  F64 ve = 2.718281828459045;\n"
      "  MathCheck(\"AOT Sin\",   Sin(vx),   0.479425538604203);\n"
      "  MathCheck(\"AOT Cos\",   Cos(vx),   0.8775825618903728);\n"
      "  MathCheck(\"AOT Tan\",   Tan(vx),   0.5463024898437905);\n"
      "  MathCheck(\"AOT ASin\",  ASin(vx),  0.5235987755982989);\n"
      "  MathCheck(\"AOT ACos\",  ACos(vx),  1.0471975511965979);\n"
      "  MathCheck(\"AOT ATan\",  ATan(vy),  0.7853981633974483);\n"
      "  MathCheck(\"AOT Exp\",   Exp(vy),   2.718281828459045);\n"
      "  MathCheck(\"AOT Ln\",    Ln(ve),    1.0);\n"
      "  MathCheck(\"AOT Log2\",  Log2(8.0), 3.0);\n"
      "  MathCheck(\"AOT Log10\", Log10(1000.0), 3.0);\n"
      "  MathCheck(\"AOT Pow\",   Pow(2.0, 5.0), 32.0);\n"
      "  MathCheck(\"AOT Pow10\", Pow10(3.0), 1000.0);\n"
      "  MathCheck(\"AOT Sqrt\",  Sqrt(9.0), 3.0);\n"
      "  MathCheck(\"AOT Arg\",   Arg(3.0, 4.0), 0.9272952180016122);\n"
      "  MathCheck(\"AOT Round\", Round(-2.6), -3.0);\n"
      "  MathCheck(\"AOT Floor\", Floor(-2.1), -3.0);\n"
      "  MathCheck(\"AOT Ceil\",  Ceil(-2.9), -2.0);\n"
      "  MathCheck(\"AOT Helper\", AotHelperAdd(1.25, 2.75), 4.0);\n"
      "  F64 (*afp)(F64 a, F64 b);\n"
      "  afp = &AotHelperAdd;\n"
      "  MathCheck(\"AOT ind Helper\", (*afp)(1.25, 2.75), 4.0);\n"
      "  afp = &Pow;\n"
      "  MathCheck(\"AOT ind Pow\", (*afp)(2.0, 5.0), 32.0);\n"
      "  MathCheck(\"AOT Sinh\",  Sinh(1.0), 1.1752011936438014);\n"
      "  MathCheck(\"AOT Clamp\", Clamp(5.5, 1.0, 4.0), 4.0);\n"
      "  return 1;\n"
      "}\n"
      "aot_did_run = AotMathRun(0.5, 1.0);\n"
      "aot_dipe_res = AotDipe(2500, 1200, 0.35);\n";
  FileWrite("AotMath.HC", src, StrLen(src));
  Cmp("AotMath.HC", NULL, NULL);
  I64 n = 0;
  U8 *buf = FileRead("AotMath.BIN.Z", &n);
  if (!buf || n < 8) {
    lock math_fail_cnt++;
    "MATH_F64_FAIL [AOT compile failed]\n";
    return;
  }
#ifndef TARGET_RISCV
#ifndef TARGET_E2K
#ifndef TARGET_S390X
  // On x86/AArch64, Cmp() writes 'X86'/'ARM' while Load() expects 'TOSB'.
  // RISC-V, E2K, and s390x Load() validate Cmp()'s native ABI signature directly.
  buf[4] = 'T'; buf[5] = 'O'; buf[6] = 'S'; buf[7] = 'B';
  FileWrite("AotMath.BIN.Z", buf, n);
#endif
#endif
#endif
  Free(buf);
  if (!Load("AotMath.BIN.Z")) {
    lock math_fail_cnt++;
    "MATH_F64_FAIL [AOT load failed]\n";
    return;
  }
  if (aot_did_run != 1) {
    lock math_fail_cnt++;
    "MATH_F64_FAIL [AOT main did not run]\n";
  }
  F64 jit_d = JitDipe(2500, 1200, 0.35);
  MathCheck("JIT vs AOT Dipe", aot_dipe_res, jit_d);
  Del("AotMath.HC");
  Del("AotMath.BIN.Z");
}

TestJitMathF64;
TestAotMathF64;
if (math_fail_cnt == 0)
  "MATH_F64_PASS\n";
else
  "MATH_F64_FAIL total=%d\n", math_fail_cnt;
if (math_fail_cnt != 0)
  ExitAiwnios(1);
