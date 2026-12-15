/* Compile and run on a booted Aiwnios: aiwnios -c -t BOOT switch_intervals.HC */
I64 IntervalSparse(I64 x) {
  switch (x) {
    case -0x8000000000000000...-0x7FFFFFFFFFFFFFFE: return 1;
    case -0x10000000000...-100: return 2;
    case -8...8: return 3;
    case 11: return 4;
    case 0x10000000000...0x20000000000: return 5;
    case 0x7FFFFFFFFFFFFFFD...0x7FFFFFFFFFFFFFFF: return 6;
    default: return -1;
  }
}

I64 IntervalDense(I64 x) {
  switch (x) {
    case 0...1: return 10;
    case 3...4: return 20;
    case 6...7: return 30;
    case 9...10: return 40;
    case 12...13: return 50;
    default: return -1;
  }
}

I64 IntervalImplicit(I64 x) {
  switch (x) {
    case : return 1;
    case 10...5: return 2;
    case : return 3;
    default: return -1;
  }
}

I64 IntervalFull(I64 x) {
  switch (x) {
    case -0x8000000000000000...0x7FFFFFFFFFFFFFFF: return 4;
    default: return -1;
  }
}

I64 interval_failed=0, interval_passed=0;

U0 IntervalCheck(I64 got,I64 expected) {
  if (got==expected)
    interval_passed++;
  else {
    interval_failed++;
    "SWITCH_INTERVAL_FAIL got=%d expected=%d\n",got,expected;
  }
}

U0 IntervalTest() {
  IntervalCheck(IntervalSparse(-0x8000000000000000),1);
  IntervalCheck(IntervalSparse(-0x7FFFFFFFFFFFFFFE),1);
  IntervalCheck(IntervalSparse(-0x7FFFFFFFFFFFFFFD),-1);
  IntervalCheck(IntervalSparse(-0x10000000001),-1);
  IntervalCheck(IntervalSparse(-0x10000000000),2);
  IntervalCheck(IntervalSparse(-100),2);
  IntervalCheck(IntervalSparse(-99),-1);
  IntervalCheck(IntervalSparse(-8),3);
  IntervalCheck(IntervalSparse(0),3);
  IntervalCheck(IntervalSparse(8),3);
  IntervalCheck(IntervalSparse(9),-1);
  IntervalCheck(IntervalSparse(11),4);
  IntervalCheck(IntervalSparse(0x10000000000),5);
  IntervalCheck(IntervalSparse(0x20000000000),5);
  IntervalCheck(IntervalSparse(0x20000000001),-1);
  IntervalCheck(IntervalSparse(0x7FFFFFFFFFFFFFFF),6);

  I64 i,want;
  for (i=0;i<15;i++) {
    want=-1;
    if (i%3!=2)
      want=(i/3+1)*10;
    IntervalCheck(IntervalDense(i),want);
  }
  IntervalCheck(IntervalDense(0x100000000),-1);
  IntervalCheck(IntervalImplicit(0),1);
  IntervalCheck(IntervalImplicit(5),2);
  IntervalCheck(IntervalImplicit(10),2);
  IntervalCheck(IntervalImplicit(11),3);
  IntervalCheck(IntervalImplicit(12),-1);
  IntervalCheck(IntervalFull(-0x8000000000000000),4);
  IntervalCheck(IntervalFull(0),4);
  IntervalCheck(IntervalFull(0x7FFFFFFFFFFFFFFF),4);
  "SWITCH_INTERVALS pass=%d fail=%d\n",interval_passed,interval_failed;
}
IntervalTest;
