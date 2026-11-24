// F64 `%` boundary cases in the supported range (|a/b| <= 2^63).
// Values printed as scaled integers because %f prints integer part only.
U0 Main() {
  F64 a, b;
  b = 2*pi;
  a = 6.5;    "m1=%d\n", ToI64((a % b) * 1000000);
  a = -6.5;   "m2=%d\n", ToI64((a % b) * 1000000);
  a = 0.05;   "m3=%d\n", ToI64((a % b) * 1000000);
  a = 1e12;   "m4=%d\n", ToI64((a % 3.0) * 1000000);
  a = -1e12;  "m5=%d\n", ToI64((a % 3.0) * 1000000);
}
Main;
