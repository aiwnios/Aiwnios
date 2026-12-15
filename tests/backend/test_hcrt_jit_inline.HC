I64 TestLoadedLeaf(I64 x) {
  return SqrI64(x);
}
if (TestLoadedLeaf(12)!=144) ExitAiwnios(81);
I64 SqrI64(I64 x) {
  return x*5;
}
I64 TestReboundLeaf(I64 x) {
  return SqrI64(x);
}
if (TestReboundLeaf(12)!=60) ExitAiwnios(82);
"JIT_INLINE_REBIND_PASS\n";
ExitAiwnios(0);
