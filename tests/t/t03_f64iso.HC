F64 F64Fun(F64 x) { return x*3.+.25; }
U0 Main() {
  F64 a=3.,b=1.5,c=2.5;
  "A a=%9.6f b=%9.6f c=%9.6f\n",a,b,c;
  "B lit=%9.6f\n",3.;
  "C sum=%9.6f sub=%9.6f mul=%9.6f div=%9.6f\n",a+b,a-b,a*b,a/b;
  "D a=%9.6f a2=%9.6f a3=%9.6f\n",a+1.5,a*2.,a/2.;
  "E t1=%9.6f t2=%9.6f\n",ToF64(3),ToI64(a);
  "F ret=%9.6f\n",F64Fun(2.);
  "G ch=%9.6f\n",Sin(0.);
  "H c=%9.6f\n",c;
  F64 d=a;
  "I cp=%9.6f\n",d;
  I64 i=7; F64 g=i;
  "J i2f=%9.6f\n",g;
  F64 h=3.5; I64 j=h;
  "K f2i=%d\n",j;
}
Main;
ExitAiwnios(0);
