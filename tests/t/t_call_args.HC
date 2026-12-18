// Regression test for Call(), CallArgs(), CallExtStr(), CExcept (512B pad),
// and x86_64 UAsmX64 NOP / JMP [r11] disassembly.

I64 Fn0() { return 777; }
I64 Fn1(I64 a) { return a * 3 + 1; }
I64 Fn2(I64 a, I64 b) { return a * 10 + b; }
I64 Fn6(I64 a, I64 b, I64 c, I64 d, I64 e, I64 f) {
  return a + 2*b + 3*c + 4*d + 5*e + 6*f;
}
I64 Fn7(I64 a, I64 b, I64 c, I64 d, I64 e, I64 f, I64 g) {
  return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g;
}
I64 Fn8(I64 a, I64 b, I64 c, I64 d, I64 e, I64 f, I64 g, I64 h) {
  return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h;
}
I64 Fn9(I64 a, I64 b, I64 c, I64 d, I64 e, I64 f, I64 g, I64 h, I64 i) {
  return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h + 9*i;
}
I64 Fn10(I64 a, I64 b, I64 c, I64 d, I64 e, I64 f, I64 g, I64 h, I64 i, I64 j) {
  return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h + 9*i + 10*j;
}
I64 Fn12(I64 a, I64 b, I64 c, I64 d, I64 e, I64 f,
         I64 g, I64 h, I64 i, I64 j, I64 k, I64 l) {
  return a + 2*b + 3*c + 4*d + 5*e + 6*f +
         7*g + 8*h + 9*i + 10*j + 11*k + 12*l;
}

I64 ExpectedWeighted(I64 n) {
  I64 s = 0, i;
  for (i = 0; i < n; i++)
    s += (i + 1) * (100 + i);
  return s;
}

U0 Fail(U8 *msg, I64 got, I64 want) {
  Print("CALL_ARGS_FAIL %s: got=%d want=%d\n", msg, got, want);
  ExitAiwnios(1);
}

I64 NestedTry(I64 depth) {
  I64 caught = 0;
  try {
    if (depth > 0)
      caught = NestedTry(depth - 1);
    else
      throw('Nest');
  } catch {
    if (Fs->except_ch == 'Nest') {
      Fs->catch_except = TRUE;
      caught = 100 + depth;
    }
  }
  return caught;
}

U0 RunCallArgsTests() {
  I64 r, i;
  I64 *args;

  // Call(NULL) and Call(&Fn0)
  r = Call(NULL);
  if (r != 0) Fail("Call(NULL)", r, 0);
  r = Call(&Fn0);
  if (r != 777) Fail("Call(&Fn0)", r, 777);

  // CallArgs with argc == 0 and NULL argv (proves zero OOB loads)
  r = CallArgs(&Fn0, 0, NULL);
  if (r != 777) Fail("CallArgs0", r, 777);

  // Exact-sized allocations for each arity to catch any OOB reads under ASan/guards
  args = MAlloc(1 * sizeof(I64));
  args[0] = 14;
  r = CallArgs(&Fn1, 1, args);
  Free(args);
  if (r != 43) Fail("CallArgs1", r, 43);

  args = MAlloc(2 * sizeof(I64));
  args[0] = 4; args[1] = 2;
  r = CallArgs(&Fn2, 2, args);
  Free(args);
  if (r != 42) Fail("CallArgs2", r, 42);

  // 6, 7, 8, 9, 10, 12 arguments (register boundary + odd/even stack args)
  args = MAlloc(6 * sizeof(I64));
  for (i = 0; i < 6; i++) args[i] = 100 + i;
  r = CallArgs(&Fn6, 6, args);
  Free(args);
  if (r != ExpectedWeighted(6)) Fail("CallArgs6", r, ExpectedWeighted(6));

  args = MAlloc(7 * sizeof(I64));
  for (i = 0; i < 7; i++) args[i] = 100 + i;
  r = CallArgs(&Fn7, 7, args);
  Free(args);
  if (r != ExpectedWeighted(7)) Fail("CallArgs7", r, ExpectedWeighted(7));

  args = MAlloc(8 * sizeof(I64));
  for (i = 0; i < 8; i++) args[i] = 100 + i;
  r = CallArgs(&Fn8, 8, args);
  Free(args);
  if (r != ExpectedWeighted(8)) Fail("CallArgs8", r, ExpectedWeighted(8));

  args = MAlloc(9 * sizeof(I64));
  for (i = 0; i < 9; i++) args[i] = 100 + i;
  r = CallArgs(&Fn9, 9, args);
  Free(args);
  if (r != ExpectedWeighted(9)) Fail("CallArgs9", r, ExpectedWeighted(9));

  args = MAlloc(10 * sizeof(I64));
  for (i = 0; i < 10; i++) args[i] = 100 + i;
  r = CallArgs(&Fn10, 10, args);
  Free(args);
  if (r != ExpectedWeighted(10)) Fail("CallArgs10", r, ExpectedWeighted(10));

  args = MAlloc(12 * sizeof(I64));
  for (i = 0; i < 12; i++) args[i] = 100 + i;
  r = CallArgs(&Fn12, 12, args);
  Free(args);
  if (r != ExpectedWeighted(12)) Fail("CallArgs12", r, ExpectedWeighted(12));

  // CallExtStr through CallArgs (both <=6 and >6 args)
  r = CallExtStr("Fn2", 9, 5);
  if (r != 95) Fail("CallExtStr2", r, 95);
  r = CallExtStr("Fn9", 100, 101, 102, 103, 104, 105, 106, 107, 108);
  if (r != ExpectedWeighted(9)) Fail("CallExtStr9", r, ExpectedWeighted(9));

  // Verify nested try/catch/throw with shrunk 512B CExcept.AARCH64_except_pad
  r = NestedTry(4);
  if (r != 100) Fail("NestedTry", r, 100);

  // Verify x86_64 UAsmX64 fixes: 0x90 -> NOP and 41 FF 23 -> JMP U64 [r11]
#ifdef TARGET_X86
  CDoc *doc = DocNew;
  U8 nop_code[1];
  U8 jmp_r11_code[3];
  U8 *txt;
  nop_code[0] = 0x90;
  jmp_r11_code[0] = 0x41;
  jmp_r11_code[1] = 0xFF;
  jmp_r11_code[2] = 0x23;
  DisasOpc(doc, nop_code);
  txt = DocSave(doc);
  if (!StrFind("NOP", txt) || StrFind("XCHG", txt)) {
    Print("CALL_ARGS_FAIL UAsmX64 NOP: %s\n", txt);
    ExitAiwnios(1);
  }
  Free(txt);
  DocDel(doc);

  doc = DocNew;
  DisasOpc(doc, jmp_r11_code);
  txt = DocSave(doc);
  if (!StrFind("JMP", txt) || !StrFind("U64", txt) || StrFind("U32", txt)) {
    Print("CALL_ARGS_FAIL UAsmX64 JMP [r11]: %s\n", txt);
    ExitAiwnios(1);
  }
  Free(txt);
  DocDel(doc);
#endif

  Print("CALL_ARGS_PASS\n");
}

RunCallArgsTests;
