I64 Gcd(I64 a,I64 b) {
  I64 saved;
  while (b>0) {
    saved=a%b;
    a=b;
    b=saved;
  }
  return a;
}

I64 ScoredGcd(I64 a,I64 b,I64 scale) {
  I64 common=Gcd(a,b);
  return common*scale+Gcd(b,scale);
}

I64 WeightedSum(I64 n,I64 weight) {
  I64 sum=0,k;
  for (k=0;k<n;k++) {
    if (k>63)
      break;
    sum+=k*weight;
  }
  return sum;
}

I64 RecursiveCount(I64 n) {
  if (n<1)
    return 1;
  return 1+RecursiveCount(n-1);
}

I64 WindowSize() {
  return 64;
}
