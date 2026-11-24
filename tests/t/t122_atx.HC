#exe {Option(OPTf_WARN_UNUSED_VAR,OFF);};
#define GR_WIDTH 640
#define GR_HEIGHT 480
F64 cam_fov=0.7853981633974483;
U0 Main() {
  F64 angle=0.5;
  F64 d=angle/(cam_fov/2);
  "d=%9.6f\n",d;
  "d_lit=%9.6f\n",d*320;
  "d_div=%9.6f\n",d*(640/2);
  "full_lit=%9.6f\n",angle/(cam_fov/2)*320;
  "full_div=%9.6f\n",angle/(cam_fov/2)*(640/2);
  "i64div=%d\n",640/2;
  "i64div2=%d\n",GR_WIDTH/2;
  F64 d2=angle/(cam_fov/2)*(GR_WIDTH/2);
  "d2=%9.6f\n",d2;
  "inner2=%9.6f\n",angle/(cam_fov/2)*(GR_WIDTH/2);
  "add=%9.6f\n",GR_WIDTH/2+angle/(cam_fov/2)*(GR_WIDTH/2);
  "sub=%9.6f\n",GR_HEIGHT/2+d*41;
}
Main;
ExitAiwnios(0);
