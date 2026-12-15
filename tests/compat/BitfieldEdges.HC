class BfEdge {
  union {
    I64 signed3:3;
    U64 full_raw;
  }
  I8 signed8:8;
  U64 max64:64;
  U8 a:1,b:2;
};
BfEdge d;
d.full_raw=0xE0;
d.signed3=-3;
d.signed8=-128;
d.max64=0xFEDCBA9876543210;
d.a=1;
d.b=3;
if (d.signed3!=-3 || d.full_raw!=0xE5 || d.signed8!=-128 ||
    d.max64!=0xFEDCBA9876543210 || d.a!=1 || d.b!=3 ||
    offset(BfEdge.a)!=offset(BfEdge.b))
  ExitAiwnios(1);
"BF EDGES OK\n";
