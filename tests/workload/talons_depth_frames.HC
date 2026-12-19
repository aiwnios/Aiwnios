U0 TalonsFrameBench()
{
  I64 n,k,i,h;
  F64 t0,dt;
  U8 out[2048];
  *out=0;
  UserStartUp;
  WinMax;
  Seed(5801);
  PreInit;
  Init;
  for (n=0;n<28;n++) {
    bench_frame=n+1;
    strip_height=128;
    t0=tS;
    Core0Talons;
    dt=(tS-t0)*1000000;
    if (n>=16) {
      // Read both data planes after timing the real saved frame call.
      h=0x1234ABCD;
      for (k=0;k<main_dc->height;k++)
        for (i=0;i<main_dc->width;i++) {
          h=h*1099511628211^main_dc->body[k*main_dc->width_internal+i];
          h=h*1099511628211^main_dc->depth_buf[k*main_dc->width_internal+i];
        }
      StrPrint(out+StrLen(out),"TALONSFRAME %d %d %X\n", n, ToI64(dt), h);
    }
  }
  FileWrite("TalonsFrameDone",out,StrLen(out));
}
TalonsFrameBench;
