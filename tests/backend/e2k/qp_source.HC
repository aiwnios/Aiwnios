#include "Src/KernelA.HH"

I64 PackedSourceProbe() {
  I64 a[66], b[66], d[66], i;
  for (i=0;i<65;i++) {
    a[i]=2*i+1;
    b[i]=3*i+11;
  }
  i=0;
  while (i<65) {
    d[i]=a[i]+b[i];
    i++;
  }
  return d[64]+d[0];
}

if (PackedSourceProbe()!=344)
  ExitAiwnios(81);
"PACK_HOLYC_SOURCE_PASS\n";
ExitAiwnios(0);
