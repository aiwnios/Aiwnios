import U0 ExitAiwnios(I64i code);
class ThinInner { I64i x; I64i y; };
class ThinOuter { I64i guard; ThinInner inner; };
I64i ThinValue(I64i x) { return (x+3)+7; }
I64i ThinArgs(I64i a,I64i b=2*3,F64 c=4) {return a+b+c;}
I64i ThinABI(I16i a,U8i b) {return a+b;}
I64i ThinShort(I64i n) {
  I64i x=0;
  n && ++x;
  n || ++x;
  return x;
}
I64i ThinStorage() {
  I64i arr[2+3],*p=arr;
  ThinOuter obj;
  (&obj)->guard=4;
  obj.inner.x=11;
  obj.inner.y=24;
  p[0]=2;
  p[4]=7;
  *(p+1)=9;
  return obj.guard+obj.inner.x+obj.inner.y+p[0]+p[4]+*&p[1];
}
if (ThinValue(11)!=21 || ThinArgs(5,,4.0)!=15 ||
    ThinShort(0)!=1 || ThinShort(1)!=1 || ThinStorage()!=57 ||
    ThinABI(-200,93)!=-107) ExitAiwnios(95);
ExitAiwnios(0);
