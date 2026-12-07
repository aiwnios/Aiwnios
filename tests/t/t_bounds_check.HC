// Regression test for native `-a` relocatable shadow-memory bounds checker.
// Verifies:
//  1. Valid byte/word accesses including unaligned cross-granule loads/stores
//     produce zero false positives.
//  2. 1-byte tail heap-buffer-overflow is reported (shadow=0x05).
//  3. Multi-byte straddling heap-buffer-overflow is reported (bad_off=+2).
//  4. Heap-use-after-free is reported (shadow=0xfd).

U0 TestClean() {
  U8 *p = MAlloc(5);
  I64 i;
  for (i = 0; i < 5; i++)
    p[i] = i + 1;
  U8 *q = MAlloc(16);
  (q + 6)(U32 *)[0] = 0x12345678;
  "CLEAN_OK:%d,%x\n", p[4], (q + 6)(U32 *)[0];
  Free(p);
  Free(q);
}

U0 TestTailOOB() {
  U8 *p = MAlloc(5);
  p[5] = 99;
  Free(p);
}

U0 TestCrossOOB() {
  U8 *p = MAlloc(5);
  (p + 3)(U32 *)[0] = 0x11223344;
  Free(p);
}

U0 TestUAF() {
  U8 *p = MAlloc(16);
  Free(p);
  p[0] = 77;
}

TestClean;
"---TAIL_OOB---\n";
TestTailOOB;
"---CROSS_OOB---\n";
TestCrossOOB;
"---UAF---\n";
TestUAF;
"BOUNDS_TEST_DONE\n";
ExitAiwnios;
