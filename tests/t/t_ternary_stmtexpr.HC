// Comprehensive test for HolyC ternary (?:), GNU Elvis (a ?: b),
// and GNU C statement expressions ({ ... }) with block-local scoping.

I64 g_ts_side = 0;

I64 TsSide(I64 ret) {
  g_ts_side++;
  return ret;
}

I64 TsAdd3(I64 a, I64 b, I64 c) {
  return a + b + c;
}

class CTsPair {
  I64 x;
  I64 y;
};

I64 TsRunAll() {
  I64 a = 10, b = 20, r, i;
  F64 f;
  U8 *s, *pnull = NULL;
  CTsPair p1, p2;
  p1.x = 11; p1.y = 22;
  p2.x = 33; p2.y = 44;

  // 1. Basic & nested ternaries (right-associative)
  if ((1 ? 100 : 200) != 100) return 1;
  if ((0 ? 100 : 200) != 200) return 2;
  if ((0 ? 1 : 0 ? 2 : 3) != 3) return 3;
  if ((0 ? 1 : 1 ? 2 : 3) != 2) return 4;
  if ((1 ? 0 ? 10 : 20 : 30) != 20) return 5;
  r = a < b ? a + 5 : b + 5;
  if (r != 15) return 6;

  // 2. Short-circuit side effects in ternary
  g_ts_side = 0;
  r = 1 ? TsSide(7) : TsSide(8);
  if (r != 7 || g_ts_side != 1) return 7;
  g_ts_side = 0;
  r = 0 ? TsSide(7) : TsSide(8);
  if (r != 8 || g_ts_side != 1) return 8;

  // 3. Mixed I64 / F64 promotion & F64 conditions (incl. -0.0)
  f = 1 ? 3 : 2.5;
  if (f != 3.0) return 9;
  f = 0 ? 3 : 2.5;
  if (f != 2.5) return 10;
  f = -0.0;
  if ((f ? 1 : 2) != 2) return 11;
  f = 0.25;
  if ((f ? 1 : 2) != 1) return 12;

  // 4. Pointer & struct member deref through ternary
  if ((1 ? &p1 : &p2)->y != 22) return 13;
  if ((0 ? &p1 : &p2)->x != 33) return 14;
  s = 0 ? pnull : "temple";
  if (StrCmp(s, "temple")) return 15;

  // 5. GNU Elvis (a ?: b): single evaluation guarantee + chaining + F64 + ptr
  g_ts_side = 0;
  r = TsSide(42) ?: TsSide(99);
  if (r != 42 || g_ts_side != 1) return 16;
  g_ts_side = 0;
  r = TsSide(0) ?: TsSide(99);
  if (r != 99 || g_ts_side != 2) return 17;
  if ((0 ?: 0 ?: 55) != 55) return 18;
  if ((0 ?: 17 ?: 55) != 17) return 19;
  s = pnull ?: "elvis";
  if (StrCmp(s, "elvis")) return 20;
  s = "king" ?: "elvis";
  if (StrCmp(s, "king")) return 21;
  f = 0.0 ?: 3.5;
  if (f != 3.5) return 22;
  f = 4 ?: 2.5;
  if (f != 4.0) return 23;
  f = 0 ?: 2.5;
  if (f != 2.5) return 24;

  // 6. Short-circuit && / || over ternary, Elvis, and statement expressions
  g_ts_side = 0;
  r = 0 && (TsSide(1) ? TsSide(2) : TsSide(3));
  if (r != 0 || g_ts_side != 0) return 25;
  r = 1 || (TsSide(1) ?: TsSide(2));
  if (r != 1 || g_ts_side != 0) return 26;
  r = 1 || ({ TsSide(1); 1; });
  if (r != 1 || g_ts_side != 0) return 27;

  // 7. GNU C Statement Expressions ({ ... }): loops, locals, nesting, F64, ptr, void
  r = ({
    I64 sum = 0;
    for (i = 1; i <= 5; i++) sum += i;
    sum * 2;
  });
  if (r != 30) return 28;

  // Nested statement expressions + ternary inside + outer operand stack preserved
  r = TsAdd3(
    100,
    a < b ? ({ I64 k = 4; ({ I64 m = 5; k * m; }) + 1; }) : 0,
    ({ I64 z = 7; z ?: 99; })
  );
  if (r != 128) return 29;

  // Sibling statement expressions reusing the same block-local name (MLF_HIDDEN)
  r = ({ I64 scoped = 11; scoped; }) + ({ I64 scoped = 22; scoped; });
  if (r != 33) return 30;

  // F64 & pointer-returning statement expressions
  f = ({ F64 x = 1.5; x * 4.0; });
  if (f != 6.0) return 31;
  if (({ CTsPair *pp = &p2; pp; })->y != 44) return 32;

  // Void statement expression (trailing declaration / control statement)
  g_ts_side = 0;
  ({ I64 unused_v = 5; if (unused_v == 5) g_ts_side = 77; });
  if (g_ts_side != 77) return 33;

  return 0;
}

I64 g_ts_leak_reached = 0;

U0 RunTernaryStmtExprTests() {
  I64 rc = TsRunAll;
  if (rc != 0) {
    "FAIL TERNARY_STMTEXPR rc=%d\n", rc;
    ExitAiwnios(1);
  }

  // Verify locals declared inside ({ ... }) cannot leak outside (must fail compile)
  g_ts_leak_reached = 0;
  Silent(ON);
  ExePrint("I64 _BadLeak() { ({ I64 leaked_x = 1; leaked_x; }); return leaked_x; }\ng_ts_leak_reached = 1;\n");
  Silent(OFF);
  if (g_ts_leak_reached != 0) {
    "FAIL STMTEXPR_LOCAL_LEAKED\n";
    ExitAiwnios(1);
  }

  // Top-level (non-function) ternary, Elvis, and statement expression
  if ((1 ? 42 : 99) != 42) { "FAIL TOP_TERN\n"; ExitAiwnios(1); }
  if ((0 ?: 88) != 88) { "FAIL TOP_ELVIS\n"; ExitAiwnios(1); }
  if (({ I64 _top_s = 6; _top_s * 7; }) != 42) { "FAIL TOP_STMTEXPR\n"; ExitAiwnios(1); }

  "TERNARY_STMTEXPR_ALL_PASS\n";
}

RunTernaryStmtExprTests;
