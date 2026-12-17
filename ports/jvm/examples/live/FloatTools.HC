F64 WeightedAverage(I64 n,F64 f,I64 bias) {
  F64 s=0;
  while(n>0) {
    s+=f;
    n--;
  }
  return (s+bias)/3.0;
}

F64 ThroughWeight(F64 v,I64 bias) {
  return -WeightedAverage(4,v,bias)+WeightedAverage(2,2,bias);
}

I64 FloatToWord(F64 v) {
  I64 n=v;
  return n;
}

F64 WordToFloat(I64 n) {
  return n;
}

I64 FloatFlags(F64 x,F64 y) {
  I64 n=0;
  if(x==y) n+=1;
  if(x!=y) n+=2;
  if(x<y) n+=4;
  if(x<=y) n+=8;
  if(x>y) n+=16;
  if(x>=y) n+=32;
  if(x) n+=64;
  if(!x) n+=128;
  return n;
}

F64 NegatedZero() {
  return -0.0;
}
