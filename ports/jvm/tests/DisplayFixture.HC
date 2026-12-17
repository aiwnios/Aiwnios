extern U0 DrawWindowNew();
extern U0 UpdateScreen(U8 *,I64,I64,I64);
extern I64 ScreenUpdateInProgress();
extern U0 __GrPaletteColorSet(I64,CBGR48);

U0 DisplayOpen() { DrawWindowNew; }
I64 DisplayBusy() { return ScreenUpdateInProgress; }

U0 DisplayPaint(U8 *buffer,I64 which) {
  I64 x,y,pitch=659;
  switch(which) {
  case 0:
    for(x=0;x<16;x++)
      __GrPaletteColorSet(x,(x*3691&65535)|(x*10103&65535)<<16|(x*257&65535)<<32);
    for(y=0;y<480;y++)
      for(x=0;x<pitch;x++)
        buffer[y*pitch+x]=(x*11+y*37+((x*y)>>3))&255;
    UpdateScreen(buffer,640,480,pitch);
    break;
  case 1:
    for(y=0;y<37;y++)
      for(x=0;x<pitch;x++)
        buffer[y*pitch+x]=(x*23+y*19+15)&255;
    UpdateScreen(buffer,91,37,pitch);
    break;
  case 2:
    __GrPaletteColorSet(15,0x0000f00f60200803);
    UpdateScreen(buffer,0,0,pitch);
    break;
  case 3:
    UpdateScreen(buffer,700,501,pitch);
    break;
  case 4:
    UpdateScreen(buffer,-1,-1,pitch);
    break;
  default:
    UpdateScreen(buffer,20,20,19);
  }
}
