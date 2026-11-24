#exe {Option(OPTf_WARN_UNUSED_VAR,OFF);};
F64 cam_fov=0.7853981633974483;
F64 cfd=0.7853981633974483;
I64 w=320;
U0 Main() {
  "a i+f=%9.6f\n",w+cam_fov;          // I64 + F64
  "b f+i=%9.6f\n",cam_fov+w;          // F64 + I64
  "c i*f=%9.6f\n",w*cam_fov;          // I64 * F64
  "d f*i=%9.6f\n",cam_fov*w;          // F64 * I64
  "e i/f=%9.6f\n",w/cam_fov;          // I64 / F64
  "f f/i=%9.6f\n",cam_fov/w;          // F64 / I64
  "g i-f=%9.6f\n",w-cam_fov;          // I64 - F64
  "h lit+f=%9.6f\n",320.0+cam_fov;    // F64 + F64 literal
  "i paren=%9.6f\n",320+cam_fov/(cfd/2)*320;
  "j paren2=%9.6f\n",cfd/(cfd/2)*320;
  "k add2=%9.6f\n",320+(cfd/(cfd/2))*320;
  "l mixed=%9.6f\n",640*1.4/240*41;
}
#define GRW 640
Main;
ExitAiwnios(0);
