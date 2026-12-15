// Adapted from Tinkwanios Adam/Opt/Gfx/Png.HC at
// bbdf1b8c97066ffe209e8e0a47f75a27dbf5f9a1; see ../LICENSE.
// Aiwnios's renderer maps all pixel bytes through the low-nibble palette.
static U32 tink_png_crc[256];

static U0 TinkPngInit()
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
}
TinkPngInit;

static U0 TinkPngPut32(U8 *p,U32 n)
{
  p[0]=n>>24;
  p[1]=n>>16;
  p[2]=n>>8;
  p[3]=n;
}

static U8 *TinkPngChunk(U8 *p,U8 *kind,U8 *data,I64 n)
{//data can already be in the output, as for the deflate stream.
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
{//Write the visible indexed image, stripping the renderer's ROP bits.
  I64 i,x,width,height,pitch,len,blocks,zlen,n,raw,x1=0,y1=0;
  U32 a=1,b=0;
  U8 ihdr[13],pal[COLORS_NUM*3],sig[8],*out,*p,*z;
  CBGR48 color;
  Bool okay;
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
  ihdr[8]=8;   // Index bits
  ihdr[9]=3;   // Indexed color
  ihdr[10]=0; ihdr[11]=0; ihdr[12]=0;
  for (i=0;i<COLORS_NUM;i++) {
    color=GrPaletteColorGet(i);
    pal[3*i]=color.r/257;
    pal[3*i+1]=color.g/257;
    pal[3*i+2]=color.b/257;
  }
  p=TinkPngChunk(out+8,"IHDR",ihdr,13);
  p=TinkPngChunk(p,"PLTE",pal,sizeof(pal));

  // zlib wrapper with stored deflate blocks. Each row starts with filter 0.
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
