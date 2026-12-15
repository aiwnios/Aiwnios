I64 BumpI8(I8 x) { I8 n=x; n++; return n; }
I64 BumpU8(U8 x) { U8 n=x; n+=1; return n; }
I64 BumpI16(I16 x) { I16 n=x; n++; return n; }
I64 BumpU16(U16 x) { U16 n=x; n+=1; return n; }
I64 BumpI32(I32 x) { I32 n=x; n++; return n; }
I64 BumpU32(U32 x) { U32 n=x; n+=1; return n; }

I64 PromoteThenAdd(I8 x,I8 y) { return x+y; }
I8 CarrierReturn(I64 x) { return x; }
I64 BoolWord(Bool x) { Bool y=x; return y; }

I64 StoreI8(I8 *p,I64 v) {*p=v; return *p;}
I64 StoreU8(U8 *p,I64 v) {*p=v; return *p;}
I64 StoreI16(I16 *p,I64 v) {*p=v; return *p;}
I64 StoreU16(U16 *p,I64 v) {*p=v; return *p;}
I64 StoreI32(I32 *p,I64 v) {*p=v; return *p;}
I64 StoreU32(U32 *p,I64 v) {*p=v; return *p;}
I64 StoreBool(Bool *p,I64 v) {*p=v; return *p;}

I64 FixedNarrow(I64 x) {
  I16 a[3];
  U32 b[2];
  a[1]=x;
  b[0]=x;
  a[1]++;
  return a[1]+b[0];
}

I64 UnsignedOps(U32 cur,I64 other) {
  return (cur<other)*1000+(cur/other)*100+(cur%other)*10+(cur>>31);
}
I64 BoolShift(Bool cur) {return cur>>63;}
