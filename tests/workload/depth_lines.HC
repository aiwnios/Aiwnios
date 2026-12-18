// Compare real offscreen span output with the same DC forced down the generic path.
// DCF_ALIAS changes dispatch only here; the test still owns both buffers.
U0 DepthLineCheck() {
  CDC *a=DCNew(39,31),*b=DCNew(39,31);
  if (!a || !b || !DCDepthBufAlloc(a) || !DCDepthBufAlloc(b)) return;
  I64 n,mode,h1,h2,v1,v2,bytes=a->width_internal*a->height;
  I64 x1,x2,y1,y2,k=0,flags,color;
  I32 *da=a->depth_buf,*db=b->depth_buf;
  for (mode=0;mode<9;mode++) {
    MemSet(a->body,0,bytes);
    MemSet(b->body,0,bytes);
    DCDepthBufRst(a);
    DCDepthBufRst(b);
    flags=0;
    color=6;
    switch (mode) {
      case 1: color=9|ROP_MONO; break;
      case 2: color=13|ROP_XOR; break;
      case 3: color=1|ROP_COLLISION; break;
      case 4: color=12|(4<<16)|ROPF_DITHER; break;
      case 5: flags=DCF_DONT_DRAW; break;
      case 6: flags=DCF_RECORD_EXTENTS|DCF_LOCATE_NEAREST; break;
      case 7: a->depth_buf=NULL; b->depth_buf=NULL; break;
      case 8: flags=DCF_SCRN_BITMAP|DCF_ON_TOP; break;
    }
    a->flags=flags;
    b->flags=flags|DCF_ALIAS;
    a->win_task=Fs;
    b->win_task=Fs;
    a->color=color;
    b->color=color;
    a->bkcolor=2;
    b->bkcolor=2;
    a->collision_cnt=0;
    b->collision_cnt=0;
    a->min_x=I32_MAX;
    b->min_x=I32_MAX;
    a->min_y=I32_MAX;
    b->min_y=I32_MAX;
    a->max_x=I32_MIN;
    b->max_x=I32_MIN;
    a->max_y=I32_MIN;
    b->max_y=I32_MIN;
    a->nearest_dist=I32_MAX;
    b->nearest_dist=I32_MAX;
    a->cur_x=17;
    b->cur_x=17;
    a->cur_y=12;
    b->cur_y=12;
    for (n=0;n<61;n++) {
      x1=(17*n%73)-16;
      x2=(19*n%79)-19;
      y1=(13*n%57)-14;
      y2=(23*n%53)-13;
      h1=GrHLine(a,x1,x2,y1,n%9-3,n%13);
      h2=GrHLine(b,x1,x2,y1,n%9-3,n%13);
      v1=GrVLine(a,x1,y1,y2,n%13,n%9-3);
      v2=GrVLine(b,x1,y1,y2,n%13,n%9-3);
      if (h1!=h2 || v1!=v2) {
        FileWrite("/DepthLineCheck","FAIL count",10);
        return;
      }
      k+=h1+v1;
    }
    a->depth_buf=da;
    b->depth_buf=db;
    if (MemCmp(a->body,b->body,bytes) ||
        MemCmp(da,db,bytes*sizeof(I32)) ||
        a->collision_cnt!=b->collision_cnt ||
        a->min_x!=b->min_x || a->min_y!=b->min_y ||
        a->max_x!=b->max_x || a->max_y!=b->max_y ||
        a->nearest_dist!=b->nearest_dist) {
      FileWrite("/DepthLineCheck","FAIL pixel/depth/state",22);
      return;
    }
  }
  if (k>0)
    FileWrite("/DepthLineCheck","PASS",4);
  a->flags=0;
  b->flags=0;
  DCDel(a);
  DCDel(b);
}
DepthLineCheck;
