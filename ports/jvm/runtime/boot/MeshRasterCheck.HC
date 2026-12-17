I64 MeshRasterCheck(CDC *dc)
{
  CD3I32 points[4];
  CMeshTri tris[2];
  I64 n,old_seed=Fs->rand_seed;
  Fs->rand_seed=0x023456789ABCDE;
  DCFill(dc,BLACK);
  points[0].x=7; points[0].y=5; points[0].z=7;
  points[1].x=25; points[1].y=8; points[1].z=8;
  points[2].x=23; points[2].y=25; points[2].z=9;
  points[3].x=10; points[3].y=29; points[3].z=8;
  dc->color=YELLOW;
  n=GrFillPoly3(dc,4,points);
  dc->color=LTCYAN;
  n+=GrRect3(dc,10,31,16,14,9);
  tris[0].color=LTRED;
  tris[0].nums[0]=0; tris[0].nums[1]=1; tris[0].nums[2]=2;
  tris[1].color=LTGREEN;
  tris[1].nums[0]=0; tris[1].nums[1]=2; tris[1].nums[2]=3;
  DCSymmetrySet(dc,29,0,29,1);
  dc->flags|=DCF_SYMMETRY|DCF_TRANSFORMATION;
  dc->x=6;dc->y=4;dc->z=-3;
  n+=Gr3Mesh(dc,4,points,2,tris);
  Fs->rand_seed=old_seed;
  return n;
}
