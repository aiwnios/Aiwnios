// Independent device-space oracle. It enumerates visible coordinates and
// evaluates depth from the original endpoints (no production clipping loop).
I64 DepthLineRef(CDC *r,Bool vert,I64 p,I64 q,I64 cross,I64 z0,I64 z1) {
  I64 n,lo=MinI64(p,q),hi=MaxI64(p,q),dz=0,x,y,idx,d,res=0,c,limit;
  CColorROPU32 pen=r->color;
  if (vert) limit=r->height; else limit=r->width;
  if (cross<0 || (vert && cross>=r->width) || (!vert && cross>=r->height))
    return 0;
  if (q<p) SwapI64(&z0,&z1);
  if (hi>lo) dz=((z1-z0)<<32)/(hi-lo);
  for (n=0;n<limit;n++) {
    if (n<lo || n>hi) goto next_pixel;
    if (vert) { x=cross; y=n; } else { x=n; y=cross; }
    idx=y*r->width_internal+x;
    d=((z0<<32)+(n-lo)*dz)>>32;
    c=pen.c0.color;
    if (pen.c1.rop&ROPBF_PROBABILITY_DITHER) {
      if (RandU16<r->dither_probability_u16) c=pen.c1.color;
    } else if ((pen.c1.rop&ROPBF_DITHER) && ((x^y)&1)) c=pen.c1.color;
    if (d<0 || d>r->depth_buf[idx]) goto next_pixel;
    r->depth_buf[idx]=d;
    switch (pen.c0.rop) {
      case ROPB_EQU:
      case ROPB_MONO: r->body[idx]=c; break;
      case ROPB_XOR: r->body[idx]^=c; break;
      case ROPB_COLLISION:
        if (r->body[idx]!=TRANSPARENT && r->body[idx]!=r->bkcolor.c0.color)
          r->collision_cnt++;
        break;
    }
    res++;
next_pixel:;
  }
  return res;
}
U0 DepthLineCheck() {
  CDC *owner=DCNew(39,31),*ref=DCNew(39,31),*alias=NULL,*dc;
  I64 bytes,mode,which,v,n,p,q,cross,z0,z1,col,got,want,seen=0,saved=Fs->rand_seed;
  CD3I32 tri[3];
  U8 detail[160],*msg="FAIL allocation";
  if (!owner || !ref || !DCDepthBufAlloc(owner) || !DCDepthBufAlloc(ref)) goto done;
  alias=DCAlias(owner);
  if (!alias || alias->body!=owner->body || alias->depth_buf!=owner->depth_buf) goto done;
  bytes=owner->width_internal*owner->height;
  for (which=0;which<2;which++) {
    if (which) dc=alias; else dc=owner;
    for (mode=0;mode<13;mode++) {
      col=6;
      switch (mode) {
        case 1: col=9|ROP_MONO; break;
        case 2: col=13|ROP_XOR; break;
        case 3: col=1|ROP_COLLISION; break;
        case 4: col=12|(4<<16)|ROPF_DITHER; break;
        case 5:
        case 6: col=7|(13<<16)|ROPF_PROBABILITY_DITHER; break;
        case 7: col=3|ROPF_TWO_SIDED; break;
        case 8: col=4|ROPF_HALF_RANGE_COLOR; break;
        case 9: col=TRANSPARENT; break;
        case 10: col=COLOR_INVALID; break;
      }
      dc->bkcolor=ref->bkcolor=2;
      dc->color=ref->color=col;
      dc->collision_cnt=ref->collision_cnt=0;
      dc->dither_probability_u16=ref->dither_probability_u16=(mode==6)*0xFFFF;
      for (n=0;n<bytes;n++) {
        dc->body[n]=ref->body[n]=n%5;
        dc->depth_buf[n]=ref->depth_buf[n]=I32_MAX;
      }
      for (v=0;v<=1;v++)
        for (n=0;n<48;n++) {
          p=(17*n%73)-16; q=(19*n%79)-19; cross=(13*n%57)-14;
          z0=n%9-3; z1=n%13;
          if (n<8) {
            // Hits at equality, behind and in front, plus far/negative extrema.
            p=4; q=15; cross=8;
            switch(n) {
              case 0:
              case 1: z0=z1=I32_MAX; break;
              case 2: z0=z1=7; break;
              case 3: z0=z1=7; break;
              case 4: z0=z1=8; break;
              case 5: z0=z1=-1; break;
              case 6: z0=z1=I32_MIN; break;
              case 7: p=q=8; z0=z1=0; break;
            }
          }
          if (mode==11) { p=-5; q=14; }
          if (mode==12) { p=44; q=-3; }
          Fs->rand_seed=12345+n;
          if (v) got=GrVLine(dc,cross,p,q,z0,z1);
          else got=GrHLine(dc,p,q,cross,z0,z1);
          Fs->rand_seed=12345+n;
          want=DepthLineRef(ref,v,p,q,cross,z0,z1);
          if (got!=want || dc->collision_cnt!=ref->collision_cnt ||
              MemCmp(owner->body,ref->body,bytes) ||
              MemCmp(owner->depth_buf,ref->depth_buf,bytes*sizeof(I32))) {
            StrPrint(detail,"FAIL owner/alias %d mode %d axis %d case %d got %d expected %d",which,mode,v,n,got,want);
            msg=detail;
            goto done;
          }
          seen+=want;
        }
    }
  }
  // Lighting consumes these mesh material flags before scan conversion. Feed
  // its resulting two-color pen into production and the independent oracle.
  MemSet(tri,0,sizeof(CD3I32)*3);
  tri[1].x=16; tri[2].y=16;
  DCLighting(alias,&tri[0],&tri[1],&tri[2],13|ROPF_TWO_SIDED|ROPF_HALF_RANGE_COLOR);
  if (!(alias->color.c1.rop&ROPBF_PROBABILITY_DITHER)) {
    msg="FAIL lighting pen"; goto done;
  }
  ref->color=alias->color;
  ref->dither_probability_u16=alias->dither_probability_u16;
  Fs->rand_seed=843;
  got=GrHLine(alias,2,35,3,0,0);
  Fs->rand_seed=843;
  want=DepthLineRef(ref,FALSE,2,35,3,0,0);
  if (got!=want || MemCmp(owner->body,ref->body,bytes) ||
      MemCmp(owner->depth_buf,ref->depth_buf,bytes*sizeof(I32))) {
    msg="FAIL lit mesh pen"; goto done;
  }
  // Confirm dispatch still records the original endpoints before clipping,
  // and updates nearest distance even when the draw is disabled.
  alias->flags|=DCF_RECORD_EXTENTS|DCF_LOCATE_NEAREST|DCF_DONT_DRAW;
  DCExtentsInit(alias);
  alias->cur_x=4; alias->cur_y=5; alias->nearest_dist=I32_MAX;
  alias->color=1;
  if (GrHLine(alias,-6,9,5,0,0) || alias->min_x!=-6 || alias->max_x!=9 ||
      alias->min_y!=5 || alias->max_y!=5 || alias->nearest_dist) {
    msg="FAIL suppressed extent or nearest"; goto done;
  }
  // A no-depth alias takes the GrRect path, operating on the borrowed body.
  alias->flags=DCF_ALIAS;
  alias->depth_buf=NULL;
  if (GrVLine(alias,2,7,5)!=3 || owner->body[5*owner->width_internal+2]!=1) {
    msg="FAIL no-depth rectangle"; goto done;
  }
  // Screen coordinates are relative to the window. A fully clipped span
  // must not write memory, even with DCF_ON_TOP.
  alias->depth_buf=owner->depth_buf;
  alias->flags|=DCF_SCRN_BITMAP|DCF_ON_TOP;
  if (GrHLine(alias,-30,-20,-10000) || GrVLine(alias,-10000,5,9)) {
    msg="FAIL screen clipping"; goto done;
  }
  if (seen<=0) msg="FAIL no accepted pixels"; else msg="PASS";
done:
  Fs->rand_seed=saved;
  FileWrite("/DepthLineCheck",msg,StrLen(msg));
  if (alias) { alias->depth_buf=NULL; DCDel(alias); }
  DCDel(owner); DCDel(ref);
}
DepthLineCheck;
