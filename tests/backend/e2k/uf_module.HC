#include "Src/KernelA.HH"
I64 UfAotCallee(I64 a) { return a*7-3; }
I64 UfAotProbe(I64 x) {
  I64 n=UfAotCallee(x);
  if (n<0) n=-n; else n+=5;
  return n;
}
I64 UfAotImport(I64 x) { return __GetTicksHP()+x; }
U8 *UfAotPool() { return "opaque AOT constants"; }
#include "uf_labels.HH"
if (UfAotProbe(4)!=30)
  ExitAiwnios(82);
"UF_AOT_PROBE=%d\n",UfAotProbe(4);
