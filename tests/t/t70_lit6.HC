U0 Main() {
  F64 f;
  I64 *p;
  p=&f;
  f=1.;
  "a=%x\n",f(I64);
  I64 q;
  q=(*p)(I64);
  "b=%x\n",q;
  *p=2.5;
  "c=%x\n",(*p)(I64);
}
Main;
