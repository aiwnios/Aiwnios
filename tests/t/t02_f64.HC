F64 f;
F64 F64Fun(F64 x) { return x*3.+.25; }
U0 Main() {
  F64 a=3.;
  f=2.5;
  "t02: a=%9.6f f=%9.6f\n",a,f;
  "t02: add=%9.6f sub=%9.6f mul=%9.6f div=%9.6f\n",
    a+1.5,a-0.5,a*2.,a/2.;
  "t02: i64f=%d f64i=%9.6f\n",ToI64(a),ToF64(7);
  "t02: cmp=%d %d %d %d\n",a==3.,a>2.,a<2.,a!=3.;
  "t02: fn=%9.6f\n",F64Fun(a);
  "t02: global_read=%9.6f\n",f;
}
Main;
Main2;
U0 Main2() { F64 b=f*2.; "t02: global_mul=%9.6f\n",b; }
ExitAiwnios(0);
