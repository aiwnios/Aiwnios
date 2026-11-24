U0 Main() {
  F64 f;
  I64 x;
  f=ToF64(3);
  x=f(I64);
  "tof64=%x\n",x;
  f=1.;
  f=f+2.;
  x=f(I64);
  "computed=%x\n",x;
  x=(3.)(I64);
  "litcast=%x\n",x;
}
Main;
