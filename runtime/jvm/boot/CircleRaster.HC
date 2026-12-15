U0 CircleRaster(CDC *dc)
{
  dc->color=RED;
  GrCircle(dc,32,31,16);
  dc->color=YELLOW;
  GrCircle(dc,1,6,9,2,0.5,4.0);
}
