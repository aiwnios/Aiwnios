#help_index "Graphics"
public I64 GrFillPoly3(CDC *dc=0,I64 n,CD3I32 *poly)
{//3D. Must be convex.
//Returns cnt of pixs changed
  CD3I32 tri[3];
  if(!dc) dc=gr.dc;
  I64 i,j,x,y,z,res=0;
  if (n<3) return 0;
  if (dc->flags & DCF_SYMMETRY) {
    for (i=1;i<n-1;i++) {
      j=i-1;
      if (i==1) {
	x=poly[j].x; y=poly[j].y; z=poly[j].z;
	if (dc->flags&DCF_TRANSFORMATION)
	  (*dc->transform)(dc,&x,&y,&z);
	DCReflect(dc,&x,&y,&z);
	tri[0].x=x; tri[0].y=y; tri[0].z=z;
      }

      j++;
      if (i==1) {
	x=poly[j].x; y=poly[j].y; z=poly[j].z;
	if (dc->flags&DCF_TRANSFORMATION)
	  (*dc->transform)(dc,&x,&y,&z);
	DCReflect(dc,&x,&y,&z);
      }
      tri[1].x=x; tri[1].y=y; tri[1].z=z;

      j++;
      x=poly[j].x; y=poly[j].y; z=poly[j].z;
      if (dc->flags&DCF_TRANSFORMATION)
	(*dc->transform)(dc,&x,&y,&z);
      DCReflect(dc,&x,&y,&z);
      tri[2].x=x; tri[2].y=y; tri[2].z=z;

      res+=GrFillTri0(dc,&tri[0],&tri[1],&tri[2]);
    }
  }
  if (dc->flags&DCF_JUST_MIRROR)
    return res;
  if (n>=16 && (dc->flags&DCF_TRANSFORMATION) && dc->transform==&DCTransform) {
    CD3I32 *tpoly=MAlloc(sizeof(CD3I32)*n);
    Mat4x4BatchI32(dc->r,dc->x,dc->y,dc->z,n,poly,tpoly);
    for (i=1;i<n-1;i++)
      res+=GrFillTri0(dc,&tpoly[0],&tpoly[i],&tpoly[i+1]);
    Free(tpoly);
    return res;
  }
  for (i=1;i<n-1;i++) {
    j=i-1;
    if (i==1) {
      x=poly[j].x; y=poly[j].y; z=poly[j].z;
      if (dc->flags&DCF_TRANSFORMATION)
	(*dc->transform)(dc,&x,&y,&z);
      tri[0].x=x; tri[0].y=y; tri[0].z=z;
    }

    j++;
    if (i==1) {
      x=poly[j].x; y=poly[j].y; z=poly[j].z;
      if (dc->flags&DCF_TRANSFORMATION)
	(*dc->transform)(dc,&x,&y,&z);
    }
    tri[1].x=x; tri[1].y=y; tri[1].z=z;

    j++;
    x=poly[j].x; y=poly[j].y; z=poly[j].z;
    if (dc->flags&DCF_TRANSFORMATION)
      (*dc->transform)(dc,&x,&y,&z);
    tri[2].x=x; tri[2].y=y; tri[2].z=z;

    res+=GrFillTri0(dc,&tri[0],&tri[1],&tri[2]);
  }
  return res;
}

public I64 GrRectB(CDC *dc=0,I64 x1,I64 y1,I64 x2,I64 y2)
{//2D. Two point. Clipping but not transformation.
  if (x2<x1) SwapI64(&x1,&x2);
  if (y2<y1) SwapI64(&y1,&y2);
  if(!dc) dc=gr.dc;
  return GrRect(dc,x1,y1,x2-x1+1,y2-y1+1);
}

public I64 GrRect3(CDC *dc=0,I64 x,I64 y,I64 z,I64 w,I64 h)
{//3D. Width Height. Clipping and transformation.
  CD3I32 poly[4];
  if(!dc) dc=gr.dc;
  poly[0].x=x;
  poly[0].y=y;
  poly[0].z=z;
  poly[1].x=x+w;
  poly[1].y=y;
  poly[1].z=z;
  poly[2].x=x+w;
  poly[2].y=y+h;
  poly[2].z=z;
  poly[3].x=x;
  poly[3].y=y+h;
  poly[3].z=z;
  return GrFillPoly3(dc,4,poly);
}

public U0 GrBorder(CDC *dc=0,I64 x1,I64 y1,I64 x2,I64 y2,
	I64 step=1,I64 start=0)
{//2D. Transformation with thick.
//Can be used with ROPF_DITHER+WHITE<<16+BLACK for dotted rect.
  if(!dc) dc=gr.dc;
  GrLine3(dc,x1,y1,0,x2,y1,0,step,start);
  GrLine3(dc,x2,y1,0,x2,y2,0,step,start);
  GrLine3(dc,x2,y2,0,x1,y2,0,step,start);
  GrLine3(dc,x1,y2,0,x1,y1,0,step,start);
}

public Bool GrArrow3(CDC *dc=0,I64 x1,I64 y1,I64 z1,
	I64 x2,I64 y2,I64 z2,F64 w=2.75,I64 step=1,I64 start=0)
{//3D. Transformation with thick.
  if(!dc) dc=gr.dc;
  I64 _x1,_y1,_z1,_x2,_y2,_z2,dx,dy;
  F64 d;
  Bool res=FALSE,was_transform=FALSE,was_symmetry=FALSE;
  if (dc->flags & DCF_TRANSFORMATION) {
    (*dc->transform)(dc,&x1,&y1,&z1);
    (*dc->transform)(dc,&x2,&y2,&z2);
    dc->flags&=~DCF_TRANSFORMATION;
    was_transform=TRUE;
  }
  if (dc->flags & DCF_SYMMETRY) {
    _x1=x1; _y1=y1; _z1=z1;
    DCReflect(dc,&_x1,&_y1,&_z1);
    _x2=x2; _y2=y2; _z2=z2;
    DCReflect(dc,&_x2,&_y2,&_z2);
    dc->flags&=~DCF_SYMMETRY;
    res=Line(dc,_x1,_y1,_z1,_x2,_y2,_z2,&GrPlot3,step,start);
    dx=_x2-_x1; dy=_y2-_y1;
    if (d=Sqrt(dx*dx+dy*dy)) {
      d=w*dc->thick/d;
      res|=Line(dc,_x2-dx*d+dy*d+0.5,_y2-dy*d-dx*d+0.5,_z2,
	    _x2,_y2,_z2,&GrPlot3,step);
      res|=Line(dc,_x2-dx*d-dy*d+0.5,_y2-dy*d+dx*d+0.5,_z2,
	    _x2,_y2,_z2,&GrPlot3,step);
    }
    was_symmetry=TRUE;
    if (dc->flags&DCF_JUST_MIRROR)
      goto gr_done;
  }
  res|=Line(dc,x1,y1,z1,x2,y2,z2,&GrPlot3,step,start);
  dx=x2-x1; dy=y2-y1;
  if (d=Sqrt(dx*dx+dy*dy)) {
    d=w*dc->thick/d;
    res|=Line(dc,x2-dx*d+dy*d+0.5,y2-dy*d-dx*d+0.5,z2,
	  x2,y2,z2,&GrPlot3,step);
    res|=Line(dc,x2-dx*d-dy*d+0.5,y2-dy*d+dx*d+0.5,z2,
	  x2,y2,z2,&GrPlot3,step);
  }
gr_done:
  if (was_transform)
    dc->flags|=DCF_TRANSFORMATION;
  if (was_symmetry)
    dc->flags|=DCF_SYMMETRY;
  return res;
}

#help_index "Graphics/Char;Char/Graphics" 
public Bool GrTextBox3(CDC *dc=0,I64 x1,I64 y1,I64 z1,U8 *s,I64 border=2)
{//3D. Transformation. DCF_SYMMETRY is silly.
  U8 *ptr;
  if(!dc) dc=gr.dc;
  I64 ch,res,w,w_max,h;
  if (!s) return FALSE;
  ptr=s;
  w=0;	w_max=0; h=FONT_HEIGHT;

  if (dc->flags & DCF_TRANSFORMATION)
    (*dc->transform)(dc,&x1,&y1,&z1);
  while (ch=*ptr++) {
    if (ch=='\t')
      w=CeilU64(w+FONT_WIDTH,FONT_WIDTH*8);
    else if (ch=='\n') {
      if (w>w_max) w_max=w;
      w=0;
      h+=FONT_HEIGHT;
    } else
      w+=FONT_WIDTH;
  }
  if (w>w_max) w_max=w;
  res=GrPrint(dc,x1,y1,"%s",s);
  res|=GrLine(dc,x1-border	   ,y1-border  ,x1+w_max+border,y1-border);
  res|=GrLine(dc,x1-border	   ,y1+h+border,x1+w_max+border,y1+h+border);
  res|=GrLine(dc,x1-border	   ,y1-border  ,x1-border,y1+h+border);
  res|=GrLine(dc,x1+w_max+border,y1-border  ,x1+w_max+border,y1+h+border);
  return !!(res);
}

#define DIAMOND_SLOPE_MAX	2.75

public Bool GrTextDiamond3(CDC *dc=0,
	I64 x1,I64 y1,I64 z1,U8 *_s,I64 border=2)
{//3D. Transformation. DCF_SYMMETRY is silly.
  Bool first=TRUE;
  if(!dc) dc=gr.dc;
  U8 ch,*ptr,*ptr_end,*st,*s;
  I64 res=0,y,dx,dy,dx_old,dy_old,w,h=FONT_HEIGHT;
  F64 m;
  if (!_s) return FALSE;
  if (dc->flags & DCF_TRANSFORMATION)
    (*dc->transform)(dc,&x1,&y1,&z1);

  ptr=s=StrNew(_s);
  while (ch=*ptr) {
    if (ch=='\r'||ch=='\t')
      *ptr=CH_SPACE;
    if (ch=='\n') {
      *ptr=0;
      h+=FONT_HEIGHT;
    }
    ptr++;
  }
  ptr_end=ptr+1;

  y=y1-h>>1;
  dx=FONT_WIDTH +border;      //Minimum
  dy=FONT_HEIGHT+border+h>>1; //Minimum
  ptr=s;
  while (ptr!=ptr_end) {
    st=ptr;
    while (*ptr++);
    StrUtil(st,SUF_REM_LEADING|SUF_REM_TRAILING);

    w=(StrLen(st)*FONT_WIDTH)>>1;
    if (first) {
      res|=GrPrint(dc,x1-w,y,"%s",st);
      first=FALSE;
    } else
      res|=GrPrint(dc,x1-w,y,"%s",st);
    if (w) {
      w+=border;
      do {
	dx_old=dx; dy_old=dy;
	m=ToF64(dx)/dy;
	if (m<1/DIAMOND_SLOPE_MAX) {
	  dy=MaxI64(dy,Ceil(DIAMOND_SLOPE_MAX*dx));
	  m=1/DIAMOND_SLOPE_MAX;
	} else if (m>DIAMOND_SLOPE_MAX) {
	  dy=MaxI64(dy,Ceil(dx/DIAMOND_SLOPE_MAX));
	  m=DIAMOND_SLOPE_MAX;
	}
	dx=MaxI64(dx,w+Ceil(m*AbsI64(y-y1)));
	dx=MaxI64(dx,w+Ceil(m*AbsI64(y+FONT_HEIGHT-y1)));
      } while (dx!=dx_old || dy!=dy_old);
    }
    y+=FONT_HEIGHT;
  }
  Free(s);

  res|=GrLine(dc,x1,y1-dy,x1+dx,y1);
  res|=GrLine(dc,x1+dx,y1,x1,y1+dy);
  res|=GrLine(dc,x1,y1+dy,x1-dx,y1);
  res|=GrLine(dc,x1-dx,y1,x1,y1-dy);
  return !!(res);
}

#help_index "Graphics/Mesh"
public I64 Gr3Mesh(CDC *dc=0,I64 vertex_cnt,CD3I32 *p,
	I64 tri_cnt,CMeshTri *tri)
{//Returns cnt of pixs changed.
  if(!dc) dc=gr.dc;
  CColorROPU32 old_color=dc->color;
  I64 i,x,y,z,res=0;
  CD3I32 *pt,*pt_sym,*p_sym,*dst;
  CMeshTri *tri_sym=tri;
  Bool fast_ok=!(dc->flags&(DCF_LOCATE_NEAREST|DCF_RECORD_EXTENTS|DCF_DONT_DRAW)) &&
      dc->lighting==&DCLighting &&
      dc->width<4096 && dc->height<4096 && dc->width_internal<4096;
  U8 *fbody=dc->body;
  I32 *fdepth=dc->depth_buf;
  I64 fw=dc->width,fh=dc->height,fsx=0,fsy=0,fsz=0;
  CTask *wt;
  if (fast_ok && (dc->flags & DCF_SCRN_BITMAP)) {
    wt=dc->win_task;
    if (wt && (wt->next_task==sys_winmgr_task || (dc->flags&DCF_ON_TOP))) {
      I64 cl=wt->pix_left,ct=wt->pix_top;
      I64 cr=MinI64(wt->pix_right+1,dc->width);
      I64 cb=MinI64(wt->pix_bottom+1,dc->height);
      if (cl>=0 && ct>=0 && cr>cl && cb>ct) {
        I64 off=ct*dc->width_internal+cl;
        fbody=dc->body+off;
        if (fdepth) fdepth+=off;
        fw=cr-cl; fh=cb-ct;
        fsx=wt->scroll_x; fsy=wt->scroll_y; fsz=wt->scroll_z;
      } else
        fast_ok=FALSE;
    } else
      fast_ok=FALSE;
  }
  if (fast_ok && GrBatchActive && (dc->flags&DCF_TRANSFORMATION) &&
      !(dc->flags&DCF_SYMMETRY) && dc->transform==&DCTransform) {
    I64 bdesc[11];
    bdesc[0]=fbody; bdesc[1]=fdepth; bdesc[2]=dc->r;
    bdesc[3]=dc->x+fsx; bdesc[4]=dc->y+fsy; bdesc[5]=dc->z+fsz;
    bdesc[6]=p; bdesc[7]=tri; bdesc[8]=&dc->ls;
    bdesc[9]=dc->width_internal|(fw<<12)|(fh<<24)|(tri_cnt<<36);
    bdesc[10]=vertex_cnt;
    if (GrBatchSubmitDesc(bdesc)>=0) return 0;
  }
  if (dc->flags&DCF_TRANSFORMATION) {
    dst=pt=MAlloc(sizeof(CD3I32)*vertex_cnt);
    if (vertex_cnt>=16 && dc->transform==&DCTransform) {
      Mat4x4BatchI32(dc->r,dc->x,dc->y,dc->z,vertex_cnt,p,dst);
    } else {
      for (i=0;i<vertex_cnt;i++,p++,dst++) {
        x=p->x; y=p->y; z=p->z;
        (*dc->transform)(dc,&x,&y,&z);
        dst->x=x; dst->y=y; dst->z=z;
      }
    }
    p=pt;
  } else
    pt=NULL;

  if (dc->flags & DCF_SYMMETRY) {
    dst=pt_sym=MAlloc(sizeof(CD3I32)*vertex_cnt);
    p_sym=p;
    for (i=0;i<vertex_cnt;i++,p_sym++,dst++) {
      x=p_sym->x; y=p_sym->y; z=p_sym->z;
      DCReflect(dc,&x,&y,&z);
      dst->x=x; dst->y=y; dst->z=z;
    }
    p_sym=pt_sym;
    for (i=0;i<tri_cnt;i++,tri_sym++) {
      (*dc->lighting)(dc,&p_sym[tri_sym->nums[0]],&p_sym[tri_sym->nums[2]],
	    &p_sym[tri_sym->nums[1]],tri_sym->color);
      res+=GrFillTri0(dc,&p_sym[tri_sym->nums[0]],&p_sym[tri_sym->nums[2]],
	    &p_sym[tri_sym->nums[1]]);
    }
    Free(pt_sym);
    if (dc->flags&DCF_JUST_MIRROR)
      goto mesh_done;
  }
  if (fast_ok && !fsx && !fsy && !fsz) {
    U64 dims_tri=dc->width_internal|(fw<<12)|(fh<<24)|(tri_cnt<<36);
    res+=Gr3MeshFast(fbody,fdepth,dims_tri,p,tri,&dc->ls);
  } else {
    for (i=0;i<tri_cnt;i++,tri++) {
      (*dc->lighting)(dc,&p[tri->nums[0]],&p[tri->nums[1]],
	    &p[tri->nums[2]],tri->color);
      res+=GrFillTri0(dc,&p[tri->nums[0]],&p[tri->nums[1]],&p[tri->nums[2]]);
    }
  }
mesh_done:
  dc->color=old_color;
  Free(pt);
  return res;
}

#help_index "Graphics/Misc;Mouse/Ptr"
public U0 DrawStdMs(CDC *dc,I64 x,I64 y)
{//This is a callback. See $LK,"::/Demo/Graphics/Grid.HC"$.
//Called by $LK,"DrawMs",A="MN:DrawMs"$() which is
  //called by $LK,"WinFinalUpdate",A="MN:WinFinalUpdate"$().
  dc->thick=1;
  dc->flags&=~(DCF_TRANSFORMATION|DCF_SYMMETRY);
  GrArrow3(dc,x+8,y+8,0,x,y,0);
}

gr.fp_draw_ms=&DrawStdMs;

public U0 DrawWaitMs(CDC *dc,I64 x,I64 y)
{//This is a callback. See $LK,"::/Demo/Graphics/Grid.HC"$.
  I64 old_pen_width=dc->thick;
  CColorROPU32 old_color=dc->color;
  dc->thick=3;
  dc->color=LTRED;
  GrCircle3(dc,x,y,0,7);
  GrLine3(dc,x-6,y+6,0,x+6,y-6,0);
  dc->color=RED;
  GrCircle(dc,x,y,7);
  GrLine(dc,x-6,y+6,x+6,y-6);
  dc->thick=old_pen_width;
  dc->color=old_color;
}

#help_index "Graphics/GR Files;Graphics/Scrn"
public Bool GRScrnCaptureRead(U8 *filename,CDC *dc=0,I64 x=0,I64 y=0)
{//GrBlot TempleOS GR File to dc,x,y.
  CDC *dc2;
  if(!dc) dc=gr.dc;
  if (dc2=GRRead(filename)) {
    dc->color=ROP_EQU;
    GrBlot(dc,x,y,dc2);
    DCDel(dc2);
    return TRUE;
  }
  return FALSE;
}

public I64 GRScrnCaptureWrite(U8 *filename,Bool include_zoom=TRUE)
{//Capture scrn to a TempleOS GR File.
  I64 size;
  CDC *dc=DCScrnCapture(include_zoom);
  size=GRWrite(filename,dc,DCSF_COMPRESSED|DCSF_PALETTE_GET);
  DCDel(dc);
  return size;
}

// Tinkwanios Adam/Gr/GrComposites.HC & Adam/Opt/Gfx/Png.HC at bbdf1b8c; see LICENSE.Tinkwanios.
#define GRFANCY_DEFAULT_SCALE 1.0

U0 GrFancyPutSBitwise(CDC *dc,I64 x,I64 y,U8 *s,I64 color,I64 cell)
{
  I64 ch,row,col,cx=x,cy=y;
  U64 bits;
  dc->color=color;
  while (ch=*s++) {
    if (ch=='\n') {
      cx=x;
      cy+=FONT_HEIGHT*cell;
      goto next_ch;
    }
    bits=text.font[ch];
    for (row=0;row<FONT_HEIGHT;row++)
      for (col=0;col<FONT_WIDTH;col++)
	if (Bt(&bits,row*FONT_WIDTH+col))
	  GrRect(dc,cx+col*cell,cy+row*cell,cell,cell);
    cx+=FONT_WIDTH*cell;
next_ch:
  }
}

public U0 GrFancyPutS(CDC *dc=0,I64 x,I64 y,U8 *s,
    I64 fg=YELLOW,I64 inner_border=DKGRAY,I64 outer_border=BLACK,
    F64 scale=GRFANCY_DEFAULT_SCALE)
{//Draw str with the standard font, bordered to look pseudo-3D.
  I64 dx,dy,cell,outer_r,inner_r;
  F64 ratio;
  if (!dc) dc=gr.dc;
  if (scale==1) {
    for (dy=-2;dy<=2;dy++)
      for (dx=-2;dx<=2;dx++)
	if (dx==-2 || dx==2 || dy==-2 || dy==2) {
	  dc->color=outer_border;
	  GrPrint(dc,x+dx,y+dy,"%s",s);
	}
    for (dy=-1;dy<=1;dy++)
      for (dx=-1;dx<=1;dx++)
	if (dx || dy) {
	  dc->color=inner_border;
	  GrPrint(dc,x+dx,y+dy,"%s",s);
	}
    dc->color=fg;
    GrPrint(dc,x,y,"%s",s);
    return;
  }
  cell=Max(1,ToI64(2*scale+0.5));
  ratio=scale/GRFANCY_DEFAULT_SCALE;
  outer_r=Max(1,ToI64(2*ratio+0.5));
  inner_r=Max(1,ToI64(1*ratio+0.5));
  for (dy=-outer_r;dy<=outer_r;dy++)
    for (dx=-outer_r;dx<=outer_r;dx++)
      if (Max(Abs(dx),Abs(dy))==outer_r)
	GrFancyPutSBitwise(dc,x+dx,y+dy,s,outer_border,cell);
  for (dy=-inner_r;dy<=inner_r;dy++)
    for (dx=-inner_r;dx<=inner_r;dx++)
      if (dx || dy)
	GrFancyPutSBitwise(dc,x+dx,y+dy,s,inner_border,cell);
  GrFancyPutSBitwise(dc,x,y,s,fg,cell);
}

public U0 GrFancyPrint(CDC *dc=0,I64 x,I64 y,
    I64 fg=YELLOW,I64 inner_border=DKGRAY,I64 outer_border=BLACK,
    U8 *fmt,...)
{//Formatted version of GrFancyPutS().
  U8 *buf=StrPrintJoin(NULL,fmt,argc,argv);
  if (!dc) dc=gr.dc;
  GrFancyPutS(dc,x,y,buf,fg,inner_border,outer_border);
  Free(buf);
}

U32 tink_png_crc[256];
Bool tink_png_crc_inited;

U0 TinkPngInit()
{
  U32 c;
  I64 n,k;
  for (n=0;n<256;n++) {
    c=n;
    for (k=0;k<8;k++)
      if (c&1)
	c=0xEDB88320^(c>>1);
      else
	c>>=1;
    tink_png_crc[n]=c;
  }
  tink_png_crc_inited=TRUE;
}

U0 TinkPngPut32(U8 *p,U32 n)
{
  p[0]=n>>24;
  p[1]=n>>16;
  p[2]=n>>8;
  p[3]=n;
}

U8 *TinkPngChunk(U8 *p,U8 *kind,U8 *data,I64 n)
{
  I64 i;
  U32 crc=0xFFFFFFFF;
  TinkPngPut32(p,n);
  MemCpy(p+4,kind,4);
  if (data && data!=p+8)
    MemCpy(p+8,data,n);
  for (i=4;i<8+n;i++)
    crc=tink_png_crc[(crc^p[i])&255]^(crc>>8);
  TinkPngPut32(p+8+n,crc^0xFFFFFFFF);
  return p+12+n;
}

public Bool DC2Png(CDC *dc,U8 *filename)
{//Write visible indexed image as uncompressed-deflate PNG, masking ROP bits.
  I64 i,x,width,height,pitch,len,blocks,zlen,n,raw,x1=0,y1=0;
  U32 a=1,b=0;
  U8 ihdr[13],pal[COLORS_NUM*3],sig[8],*out,*p,*z;
  CBGR48 color;
  Bool okay;
  if (!tink_png_crc_inited) TinkPngInit;
  if (!dc || !dc->body || !filename) return FALSE;
  width=dc->width;
  height=dc->height;
  pitch=dc->width_internal;
  if (width<1 || height<1 || width>4096 || height>4096 ||
      pitch<width || pitch>4096)
    return FALSE;
  len=(width+1)*height;
  blocks=(len+65534)/65535;
  zlen=2+5*blocks+len+4;
  out=MAlloc(8+25+(12+sizeof(pal))+(12+zlen)+12);
  if (!out) return FALSE;
  sig[0]=137; sig[1]='P'; sig[2]='N'; sig[3]='G';
  sig[4]=13; sig[5]=10; sig[6]=26; sig[7]=10;
  MemCpy(out,sig,8);
  TinkPngPut32(ihdr,width);
  TinkPngPut32(ihdr+4,height);
  ihdr[8]=8;
  ihdr[9]=3;
  ihdr[10]=0; ihdr[11]=0; ihdr[12]=0;
  for (i=0;i<COLORS_NUM;i++) {
    color=GrPaletteColorGet(i);
    pal[3*i]=color.r/257;
    pal[3*i+1]=color.g/257;
    pal[3*i+2]=color.b/257;
  }
  p=TinkPngChunk(out+8,"IHDR",ihdr,13);
  p=TinkPngChunk(p,"PLTE",pal,sizeof(pal));
  z=p+8;
  *z++=0x78; *z++=0x01;
  for (raw=len;raw;) {
    n=MinI64(raw,65535);
    *z++=(n==raw);
    *z++=n; *z++=n>>8;
    *z++=~n; *z++=(~n)>>8;
    raw-=n;
    for (i=0;i<n;i++) {
      if (!x1)
	x=0;
      else
	x=dc->body[y1*pitch+x1-1]&15;
      *z++=x;
      a=(a+x)%65521;
      b=(b+a)%65521;
      x1++;
      if (x1>width) {
	x1=0;
	y1++;
      }
    }
  }
  TinkPngPut32(z,(b<<16)|a);
  p=TinkPngChunk(p,"IDAT",p+8,zlen);
  p=TinkPngChunk(p,"IEND",NULL,0);
  okay=FileWrite(filename,out,p-out)!=0;
  Free(out);
  return okay;
}
