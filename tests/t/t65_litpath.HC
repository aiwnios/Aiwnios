U0 Main() {
  F64 f;
  I64 x;
  f=1.;
  "lit1=%x\n",(f)(I64);
  f=2.;
  "lit2=%x\n",(f)(I64);
  f=f+2.;
  "computed=%x\n",(f)(I64);
  f=3.;
  "lit3=%x\n",(f)(I64);
  x=3;
  "i64=%x\n",(x)(I64);
}
Main;
