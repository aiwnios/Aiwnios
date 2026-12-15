class CompatFirstSizeA { U8 payload[13]; } compat_a;
class CompatFirstSizeB { U8 payload[27]; } compat_b;
CompatFirstSizeA *compat_p=&compat_a;
I64 compat_calls=0;
CompatFirstSizeA *CompatOnce() { compat_calls++; return &compat_a; }
I64 CompatSize(U8 *d,I64 size=firstsize) { return size; }
I64 CompatPair(U8 *d,U8 *e,I64 size=firstsize,U8 *name=lastclass)
{
  return size*100+(!StrCmp(name,"I64i"));
}
F64 CompatFloat(U8 *d,F64 size=firstsize) { return size; }
I64 CompatDft(I16 n=9,I64 size=firstsize) { return size; }
if(CompatSize(&compat_a)==13 && CompatSize(&compat_p)==13 &&
   CompatSize(&compat_b,)==27 && CompatSize(CompatOnce())==13 &&
   compat_calls==1 && CompatSize(&compat_b,99)==99 &&
   CompatPair(&compat_a,&compat_b,,)==1301 && CompatFloat(&compat_b)==27.0 &&
   CompatDft()==2)
  "FIRSTSIZE_EDGE_PASS\n";
else
  "FIRSTSIZE_EDGE_FAIL\n";
