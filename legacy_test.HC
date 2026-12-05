U0 Main() {
  I64 i, s = 0;
  for (i = 0; i < 100; i++) {
    s += i * 2;
    if (s > 1000) break;
  }
  "s=%d\n", s;
}
