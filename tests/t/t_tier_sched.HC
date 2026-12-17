// Three-tier JIT (Tier 0 -> Tier 1 -> Tier 2) & e-graph scheduler verification.
// Tests:
//   1. Named functions start at Tier 0, promote to Tier 1, then to Tier 2
//      (with PGO + e-graph saturation + Apter-64 bidirectional scheduling).
//   2. Exact ABI preservation (6 GPR + 6 F64 args) across both T0->T1 and T1->T2.
//   3. High-pressure 12-load reduction, algebraic e-graph rewrites, and loops.

I64 ts_fails = 0;

U0 TsCheck(U8 *name, I64 got, I64 want) {
  if (got != want) {
    ts_fails++;
    "TIER_SCHED_FAIL[%s]: got=%d want=%d\n", name, got, want;
  }
}

I64 HotArith(I64 a, I64 b, I64 c, I64 d, I64 e, I64 f) {
  I64 t0 = a * 8 + b * 8;
  I64 t1 = (c + 10) + 20 + d * 11;
  I64 t2 = e * 13 + f * 17;
  return t0 + t1 + t2 + (a ^ b) + (c ^ d) + (e ^ f);
}

F64 HotFp(F64 x0, F64 x1, F64 x2, F64 x3, F64 x4, F64 x5) {
  F64 s = x0 * 1.5 + x1 * 2.5 + x2 * 3.5 + x3 * 4.5 + x4 * 5.5 + x5 * 6.5;
  return s + (x0 + x5) * (x2 - x1);
}

I64 HotHighPressure(I64 *p) {
  I64 v0 = p[0], v1 = p[1], v2 = p[2], v3 = p[3];
  I64 v4 = p[4], v5 = p[5], v6 = p[6], v7 = p[7];
  I64 v8 = p[8], v9 = p[9], v10 = p[10], v11 = p[11];
  return v0 + v1 * 3 + v2 * 5 + v3 * 7 + v4 * 11 + v5 * 13 +
         v6 * 17 + v7 * 19 + v8 * 23 + v9 * 29 + v10 * 31 + v11 * 37;
}

I64 HotLoop(I64 n) {
  I64 i, acc = 0;
  for (i = 0; i < n; i++)
    acc += (i * 7 + 3) ^ (i >> 1);
  return acc;
}

U0 Main() {
  I64 t1_before = CL_TierGetStats(2);
  I64 t2_before = CL_TierGetStats(3);
  I64 i;

  /* 1. Drive HotArith through Tier 0 -> Tier 1 -> Tier 2 (200 calls). */
  I64 want_arith = 1*8 + 2*8 + (3 + 10) + 20 + 4*11 + 5*13 + 6*17 + (1^2) + (3^4) + (5^6);
  for (i = 0; i < 200; i++)
    TsCheck("HotArith", HotArith(1, 2, 3, 4, 5, 6), want_arith);

  /* 2. Drive 6-F64-arg HotFp through T0 -> T1 -> T2 (verifies XMM0..5). */
  F64 want_fp = 1.0*1.5 + 2.0*2.5 + 3.0*3.5 + 4.0*4.5 + 5.0*5.5 + 6.0*6.5 + (1.0+6.0)*(3.0-2.0);
  for (i = 0; i < 200; i++) {
    F64 got_fp = HotFp(1.0, 2.0, 3.0, 4.0, 5.0, 6.0);
    F64 diff = got_fp - want_fp;
    if (diff < 0.0) diff = -diff;
    if (diff > 1e-12) {
      ts_fails++;
      "TIER_SCHED_FAIL[HotFp]: iter=%d got=%f want=%f\n", i, got_fp, want_fp;
    }
  }

  /* 3. High-pressure 12-load reduction through T0 -> T1 -> T2. */
  I64 arr[12];
  for (i = 0; i < 12; i++) arr[i] = i * 5 + 1;
  I64 want_hp = arr[0] + arr[1]*3 + arr[2]*5 + arr[3]*7 + arr[4]*11 + arr[5]*13 +
                arr[6]*17 + arr[7]*19 + arr[8]*23 + arr[9]*29 + arr[10]*31 + arr[11]*37;
  for (i = 0; i < 200; i++)
    TsCheck("HotHighPressure", HotHighPressure(arr), want_hp);

  /* 4. Loopy function through T0 -> T1 -> T2. */
  I64 want_loop = 0;
  for (i = 0; i < 100; i++) want_loop += (i * 7 + 3) ^ (i >> 1);
  for (i = 0; i < 64; i++)
    TsCheck("HotLoop", HotLoop(100), want_loop);

  I64 t1_ups = CL_TierGetStats(2) - t1_before;
  I64 t2_ups = CL_TierGetStats(3) - t2_before;
  "TIER_SCHED_STATS: t0=%d t1_eager=%d t0_to_t1=%d t1_to_t2=%d reord=%d eg_rw=%d apter=%d csr=%d\n",
    CL_TierGetStats(0), CL_TierGetStats(1), t1_ups, t2_ups,
    CL_TierGetStats(4), CL_TierGetStats(5), CL_TierGetStats(6), CL_TierGetStats(7);

  if (t1_ups < 4) {
    ts_fails++;
    "TIER_SCHED_FAIL[t0_to_t1]: expected >=4, got %d\n", t1_ups;
  }
  if (t2_ups < 4) {
    ts_fails++;
    "TIER_SCHED_FAIL[t1_to_t2]: expected >=4, got %d\n", t2_ups;
  }

  if (ts_fails == 0)
    "TIER_SCHED_PASS\n";
  else
    "TIER_SCHED_FAILED: %d\n", ts_fails;
}

Main;
