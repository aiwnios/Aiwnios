// Is `f(I64)` a bit reinterpretation or a value conversion?
F64 g;
U0 Main() {
  F64 f=3.;
  I64 x;
  g=f;
  "t61: direct=%x\n",g;
  x=f(I64);
  "t61: cast=%x\n",x;
  F64 h=x(F64);
  "t61: roundtrip=%9.6f\n",h;
  I64 y=1234567890123;
  F64 z=y(F64);
  "t61: i2f=%x\n",z;
  "t61: glbl=%x\n",g;
}
Main;
ExitAiwnios(0);
