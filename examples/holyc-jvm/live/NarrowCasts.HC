I64 CastParts(I64 x) {
  return x(U8)+x(I8)*1000+(x+0)(U8)*1000000;
}

I64 PutLow(I64 x,I64 lo) {
  x(U16)=lo;
  return x;
}

I64 PutMemoryLow(I64 *p,I64 lo) {
  (*p)(I16)=lo;
  return *p;
}

I64 ReinterpretPointer(U8 *p) {
  return *(p(I32 *));
}

I64 UByteFromFloat(F64 v) {U8 x=v; return x;}
I64 IByteFromFloat(F64 v) {I8 x=v; return x;}
F64 BoolToFloat(Bool v) {return v;}
F64 LargeNarrowFloat(U32 v) {return v;}
I64 WideFromFloat(F64 v) {Bool x=v; return x;}
