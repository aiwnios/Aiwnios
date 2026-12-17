I64 Counter;

I64 Read() { return Counter; }

I64 Add(I64 n) {
  Counter += n;
  return Counter;
}

I64 TwiceThrough(I64 n) {
  Add(n);
  return Add(n);
}
