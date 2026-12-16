I64 UfNamedCallee(I64 a) { return a*7-3; }
I64 UfProbe(I64 x) {
  I64 n=UfNamedCallee(x);
  if (n<0) n=-n; else n+=5;
  return n;
}
I64 UfBranchLoop(I64 x) {
  I64 s=0;
  while (x>0) {
    if (x&1) s+=x;
    else s-=x;
    x--;
  }
  return s;
}
#include "uf_labels.HH"
I64 uf_global=77;
I64 UfExternal(I64 x) { return __GetTicksHP()+x+uf_global; }
U8 *UfPooledText() { return "do not decode data"; }
if (UfProbe(4)!=30 || UfProbe(-1)!=10 || UfBranchLoop(4)!=-2)
  ExitAiwnios(81);
"UF_PROBE=%d\n",UfProbe(4);
"BEGIN:UfProbe\n";
Uf("UfProbe");
"BEGIN:UfBranchLoop\n";
Uf("UfBranchLoop");
"BEGIN:UfExternal\n";
Uf("UfExternal");
"BEGIN:UfPooledText\n";
Uf("UfPooledText");
"BEGIN:SqrI64\n";
Uf("SqrI64");
"BEGIN:tS\n";
Uf("tS");
"BEGIN:__GetTicksHP\n";
Uf("__GetTicksHP");
"BEGIN:Handwritten\n";
Uf("AIWNIOS_SetJmp");
"BEGIN:UfNamedGoto\n";
Uf("UfNamedGoto");
"BEGIN:UfSumDo\n";
Uf("UfSumDo");
"BEGIN:HashFind\n";
Uf("HashFind");
"BEGIN:Missing\n";
Uf("MissingFunctionOfE2k");
"PASS: JIT e2k Uf\n";
ExitAiwnios(0);
