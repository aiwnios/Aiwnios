I64i Add(I64i a,I64i b) { return a+b; }
U0 Main() {
  "t01: add=%d sub=%d mul=%d div=%d mod=%d\n",
    Add(2,3),10-4,6*7,100/7,100%7;
  "t01: neg=%d shl=%d shr=%d and=%d or=%d xor=%d\n",
    -5,1<<4,256>>3,0xF0&0x3C,0xF0|0x0F,0xFF^0x0F;
  "t01: lt=%d le=%d gt=%d ge=%d eq=%d ne=%d\n",
    1<2,2<=2,3>4,4>=4,5==5,5!=6;
  "t01: lnot=%d bnot=%d andand=%d oror=%d\n",
    !0,~0,1&&0,0||1;
  "t01: min=%d max=%d\n",MinI64(3,9),MaxI64(3,9);
}
Main;
ExitAiwnios(0);
