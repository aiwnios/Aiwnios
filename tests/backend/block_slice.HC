I64 SliceA(I64 a,I64 b) { return a-b*3; }
I64 SliceB(I64 a) { if (a&2) return a*17; return a+2; }
"SLICE:%d,%d,%d\n",SliceA(44,13),SliceB(2),SliceB(8);
ExitAiwnios;
