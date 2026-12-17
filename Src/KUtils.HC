I64 CallExtStr(U8 *str,...) {
  CHashFun *fun=HashFind(str,Fs->hash_table,HTT_FUN);
  if(!fun) return INVALID_PTR;
  return CallArgs(fun->exe_addr,argc,argv);
}

I64 CallStkGrow(I64 stk_size_threshold,I64 stk_size,I64 (*fp_addr)(...),...) {
  I64 (*f0)();
  I64 (*f1)(I64);
  I64 (*f2)(I64,I64);
  I64 (*f3)(I64,I64,I64);
  I64 (*f4)(I64,I64,I64,I64);
  I64 (*f5)(I64,I64,I64,I64,I64);
  I64 (*f6)(I64,I64,I64,I64,I64,I64);
  if (!fp_addr) return 0;
  switch (argc) {
    case 0: f0=fp_addr; return (*f0)();
    case 1: f1=fp_addr; return (*f1)(argv[0]);
    case 2: f2=fp_addr; return (*f2)(argv[0],argv[1]);
    case 3: f3=fp_addr; return (*f3)(argv[0],argv[1],argv[2]);
    case 4: f4=fp_addr; return (*f4)(argv[0],argv[1],argv[2],argv[3]);
    case 5: f5=fp_addr; return (*f5)(argv[0],argv[1],argv[2],argv[3],argv[4]);
    case 6: f6=fp_addr; return (*f6)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5]);
  }
  return 0;
}
