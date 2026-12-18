// Regression test for runtime Cmp() + Load() round-trip across functions,
// globals, data-heap strings/arrays, IET_MAIN init, and missing-file handling.

U0 CmpLoadFail(U8 *msg, I64 got, I64 want) {
  Print("CMP_LOAD_FAIL %s: got=%d want=%d\n", msg, got, want);
  ExitAiwnios(1);
}

U0 RunCmpLoadTests() {
  U8 *src =
    "#include \"Src/KernelA.HH\"\n"
    "I64 aot_glbl = 1234;\n"
    "I64 aot_tbl[4] = {10, 20, 30, 40};\n"
    "U8 *aot_str = \"hello_aot_heap\";\n"
    "public I64 AotGetGlbl() { return aot_glbl; }\n"
    "public I64 AotSumTbl() {\n"
    "  I64 i, s = 0;\n"
    "  for (i = 0; i < 4; i++) s += aot_tbl[i];\n"
    "  return s;\n"
    "}\n"
    "public I64 AotStrLen() { return StrLen(aot_str); }\n"
    "public I64 AotAdd(I64 a, I64 b) { return a + b + aot_glbl; }\n"
    "aot_glbl += 56;\n";

  U8 *src_heap =
    "#exe { Option(OPTf_GLBLS_ON_DATA_HEAP, ON); }\n"
    "#include \"Src/KernelA.HH\"\n"
    "I64 dh_vals[4] = {11, 22, 33, 44};\n"
    "I64 dh_acc = 500;\n"
    "public I64 DhCheck() {\n"
    "  return dh_acc + dh_vals[0] + dh_vals[1] + dh_vals[2] + dh_vals[3];\n"
    "}\n"
    "dh_acc += 7;\n";

  // 1. Missing-file Cmp() must return nonzero and MUST NOT emit a bogus .BIN.Z
  I64 errs = Cmp("no_such_aot_mod_xyz");
  if (!errs) CmpLoadFail("missing_noext_errs", errs, 1);
  if (FileFind("no_such_aot_mod_xyz.BIN.Z"))
    CmpLoadFail("missing_noext_emitted_bin", 1, 0);

  errs = Cmp("no_such_aot_mod_xyz.HC");
  if (!errs) CmpLoadFail("missing_hc_errs", errs, 1);
  if (FileFind("no_such_aot_mod_xyz.BIN.Z"))
    CmpLoadFail("missing_hc_emitted_bin", 1, 0);

  // 2. Write a real module with functions, globals, data-heap string/array,
  //    external import (StrLen), and IET_MAIN initializer, then Cmp + Load!
  FileWrite("t_aot_mod.HC", src, StrLen(src));
  errs = Cmp("t_aot_mod.HC");
  if (errs != 0) CmpLoadFail("Cmp(t_aot_mod.HC)", errs, 0);

  CBinFile *bfh = Load("t_aot_mod");
  if (!bfh) CmpLoadFail("Load(t_aot_mod)", 0, 1);

  // 3. Invoke exported functions from the loaded AOT module
  CHashExport *ex;
  I64 (*fn0)();
  I64 (*fn2)(I64, I64);
  I64 r;

  ex = HashFind("AotGetGlbl", Fs->hash_table, HTT_EXPORT_SYS_SYM);
  if (!ex) CmpLoadFail("HashFind(AotGetGlbl)", 0, 1);
  fn0 = ex->val;
  r = (*fn0)();
  if (r != 1290) CmpLoadFail("AotGetGlbl", r, 1290);

  ex = HashFind("AotSumTbl", Fs->hash_table, HTT_EXPORT_SYS_SYM);
  if (!ex) CmpLoadFail("HashFind(AotSumTbl)", 0, 1);
  fn0 = ex->val;
  r = (*fn0)();
  if (r != 100) CmpLoadFail("AotSumTbl", r, 100);

  ex = HashFind("AotStrLen", Fs->hash_table, HTT_EXPORT_SYS_SYM);
  if (!ex) CmpLoadFail("HashFind(AotStrLen)", 0, 1);
  fn0 = ex->val;
  r = (*fn0)();
  if (r != 14) CmpLoadFail("AotStrLen", r, 14);

  ex = HashFind("AotAdd", Fs->hash_table, HTT_EXPORT_SYS_SYM);
  if (!ex) CmpLoadFail("HashFind(AotAdd)", 0, 1);
  fn2 = ex->val;
  r = (*fn2)(7, 3);
  if (r != 1300) CmpLoadFail("AotAdd", r, 1300);

  // 4. Exercise IET_DATA_HEAP ([I64 size][raw data][cnt * (U32 rip, I32 off)])
  FileWrite("t_aot_dh.HC", src_heap, StrLen(src_heap));
  errs = Cmp("t_aot_dh.HC");
  if (errs != 0) CmpLoadFail("Cmp(t_aot_dh.HC)", errs, 0);
  bfh = Load("t_aot_dh");
  if (!bfh) CmpLoadFail("Load(t_aot_dh)", 0, 1);
  ex = HashFind("DhCheck", Fs->hash_table, HTT_EXPORT_SYS_SYM);
  if (!ex) CmpLoadFail("HashFind(DhCheck)", 0, 1);
  fn0 = ex->val;
  r = (*fn0)();
  if (r != 617) CmpLoadFail("DhCheck", r, 617);

  Print("CMP_LOAD_PASS\n");
}

RunCmpLoadTests;
