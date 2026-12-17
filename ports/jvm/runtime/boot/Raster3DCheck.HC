U0 RasterTransform(CDC *dc,I64 *x,I64 *y,I64 *z)
{
  *x+=7;
  *y-=3;
  *z+=2;
}

I64 Raster3DCheck(CDC *dc)
{
  I64 n=0;
  I32 *depth=dc->depth_buf;
  dc->depth_buf=NULL;
  DCFill(dc,BLACK);
  dc->color=YELLOW;
  n+=GrLine3(dc,-13,4,0,50,5,0);
  dc->color=LTGREEN;
  dc->thick=7;
  n+=GrLine3(dc,5,9,0,54,30,0);
  dc->color=LTRED;
  dc->thick=5;
  n+=GrLine3(dc,38,53,0,27,17,0);
  n+=GrLineFat3(dc,11,52,0,11,52,0,8,2);
  DCSymmetrySet(dc,31,0,31,1);
  dc->flags|=DCF_SYMMETRY|DCF_TRANSFORMATION;
  dc->color=LTCYAN;
  dc->thick=1;
  n+=GrLine3(dc,4,40,0,19,53,0,2);
  dc->flags&=~(DCF_SYMMETRY|DCF_TRANSFORMATION);
  dc->depth_buf=depth;
  dc->color=LTBLUE;
  dc->thick=3;
  n+=GrLine3(dc,16,34,8,42,38,3);
  dc->color=WHITE;
  dc->thick=1;
  n+=GrLine3(dc,53,39,4,47,45,2,2);
  return n;
}
