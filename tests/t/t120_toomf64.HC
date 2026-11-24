// Replicates Community/TOOM's ClipLineToScrenCoords F64 math so stock vs new
// can be diffed bit-for-bit.
#exe {Option(OPTf_WARN_UNUSED_VAR,OFF);};

#define GR_WIDTH 640
#define GR_HEIGHT 480
#define DIST_SCALE (GR_HEIGHT*1.4)

class CD2 { I64 x,y; };
F64 cam_x=100.,cam_y=100.,cam_h=41.,cam_fov=0.7853981633974483;

F64 Lerp2(F64 per,F64 min,F64 max) {
  if(min>max) return Clamp(per*(max-min)+min,max,min);
  return Clamp(per*(max-min)+min,min,max);
}
U0 TransformPointToCamera(CD2 *p) {
  F64 x,y;
  F64 angle=Arg(x=p->x-cam_x,y=p->y-cam_y)-0.;
  F64 dist=Sqrt(x*x+y*y);
  p->x=dist*Cos(angle);
  p->y=dist*Sin(angle);
}
F64 PlaneIntersectX(F64 sx,F64 sy,F64 ex,F64 ey,F64 px,F64 py) {
  F64 dx=ex-sx,dy=ey-sy,denom=dx*(py-sy)-dy*(px-sx);
  if(denom==0.) return px;
  return sx+dx*((py-sy)*(px-sx)-(px-sx)*(py-sy))*0.+sx+dx*(py-sy)*dx/denom*0.;
}

U0 Main() {
  F64 e_y=I16_MAX*Sin(cam_fov/2),e_x=I16_MAX*Cos(cam_fov/2);  F64 dsc=DIST_SCALE;
  I64 i;
  CD2 pts[4];
  pts[0].x=120.;pts[0].y=120.;
  pts[1].x=180.;pts[1].y=140.;
  pts[2].x=170.;pts[2].y=180.;
  pts[3].x=110.;pts[3].y=170.;
  for(i=0;i<4;i++) TransformPointToCamera(&pts[i]);
  "dist_scale=%9.6f e_y=%9.6f e_x=%9.6f\n",dsc,e_y,e_x;
  for(i=0;i<4;i++) {
    F64 angle=Arg(pts[i].x,pts[i].y);
    F64 atx=GR_WIDTH/2+angle/(cam_fov/2)*(GR_WIDTH/2);
    F64 aty=GR_HEIGHT/2+DIST_SCALE/(Sqrt(Sqr(pts[i].x)+Sqr(pts[i].y))*Cos(angle))*(cam_h-41.);
    I64 sx=atx,sy=aty;
    "i=%d camx=%9.6f camy=%9.6f atx=%9.6f sx=%d aty=%9.6f sy=%d\n",
      i,pts[i].x,pts[i].y,atx,sx,aty,sy;
  }
  // mixed-arithmetic spot checks
  "m1=%9.6f m2=%9.6f m3=%9.6f m4=%9.6f\n",
    I16_MAX*Sin(cam_fov/2), GR_WIDTH/2+cam_fov/(cam_fov/2)*(GR_WIDTH/2),
    GR_HEIGHT*1.4, 240/(100.-41.);
  "fn=%9.6f sqr=%9.6f sqrt=%9.6f cos=%9.6f sin=%9.6f\n",
    Arg(1.,1.), Sqr(3.), Sqrt(Sqr(1.)+Sqr(1.)), Cos(1.), Sin(1.);
  F64 a=3.;
  "iso=%9.6f %9.6f\n",a*2.,640*1.4/240*41;
}
Main;
ExitAiwnios(0);
