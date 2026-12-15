extern I64 KCMutable(I64 x);
I64 KCFirst(I64 x) { return x+6; }
I64 KCSecond(I64 x) { return x-6; }
I64 KCThroughExtern(I64 x) { return KCMutable(x); }
U0 SetMutable(I64 target) {
 CHashFun *fun=HashFind("KCMutable",Fs->hash_table,HTT_FUN);
 if(!fun) ExitAiwnios(81); fun->exe_addr=target;
}
SetMutable(&KCFirst);
if(KCThroughExtern(8)!=14) ExitAiwnios(82);
SetMutable(&KCSecond);
if(KCThroughExtern(8)!=2) ExitAiwnios(83);
FileWrite("extern.bin",&KCThroughExtern,64);
"REBIND_OK\n"; ExitAiwnios(0);
