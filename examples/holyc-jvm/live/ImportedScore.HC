extern I64 Weight(I64 value,I64 multiplier);

I64 WeightedPart(I64 x) {
  return Weight(x,3);
}

I64 Score(I64 x) {
  return WeightedPart(x)-Weight(2,x);
}
