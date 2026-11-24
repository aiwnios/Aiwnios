U0 Main() {
  F64 f;
  I64 r;
  f=1.;
  r=f(I64);
  "one=%x\n",r;
  f=2.;
  r=f(I64);
  "two=%x\n",r;
  f=1.5;
  r=f(I64);
  "onefive=%x\n",r;
}
Main;
