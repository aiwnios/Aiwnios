I64 KCFarLeaf(I64 x) {return x+11;}
U0 KCFarInstall() {
 I64 size; I64 *addr=FileRead("KCAddr.bin",&size);
 CHashFun *fun=HashFind("KCFarLeaf",Fs->hash_table,HTT_FUN);
 if(!addr || size!=8 || !fun || *addr<0x100000000) ExitAiwnios(81);
 fun->exe_addr=*addr;
 Free(addr);
} KCFarInstall;
I64 KCFarCaller(I64 x) {return KCFarLeaf(x)+2;}
if(KCFarCaller(9)!=68) ExitAiwnios(82);
FileWrite("far.bin",&KCFarCaller,64);
"FAR_CALL_OK\n"; ExitAiwnios(0);
