// Final compositor overlay: stable pixels, independent of desktop/cursor timing.
// This still traverses WinMgr, the 8-bit surface, palette and SDL presentation.
#define WORKLOAD_W 640
#define WORKLOAD_H 480
CDC *workload_tile;
U0 WorkloadRaster(CDC *screen)
{
  I64 n;
  DCFill(screen,DKGRAY);
  for (n=0;n<16;n++) {
    screen->color=n;
    GrRect(screen,n*40,0,40,64);
    GrRect(screen,n*40,64,40,64);
  }
  // Exercise the palette's low-nibble mirroring with raw indexed data.
  for (n=64;n<128;n++)
    MemSet(screen->body+n*screen->width_internal+480,0xBC,40);
  screen->color=YELLOW;
  GrRect(screen,-11,150,29,30);
  screen->color=CYAN;
  GrRect(screen,622,460,30,30);
  screen->color=BLUE;
  GrRect(screen,100,180,180,160);
  GrBlot(screen,116,200,workload_tile);
  screen->color=WHITE;
  GrLine(screen,120,350,380,350);
  // A coordinate-dependent pattern reveals swapped axes, wrong pitch or stale rows.
  for (n=0;n<52;n++) {
    screen->color=1+n%15;
    GrRect(screen,320+n*5,150+n*5,4,3);
  }
}

U0 WorkloadStart()
{
  CDC *tile=DCNew(37,25);
  DCFill(tile,TRANSPARENT);
  tile->color=LTRED;
  GrRect(tile,0,0,10,25);
  tile->color=LTGREEN;
  GrRect(tile,19,3,18,16);
  GRWrite("RasterTile.GR",tile);
  workload_tile=GRRead("RasterTile.GR");
  DCDel(tile);
  if (!workload_tile) return;
  PaletteSetStd;
  gr.fp_final_scrn_update=&WorkloadRaster;
  FileWrite("RasterReady","yes",3);
#ifdef WORKLOAD_WASM
#ifdef WORKLOAD_RECOLOR
  Sleep(500);
  GrPaletteColorSet(LTRED,0xEEEE88882222);
  FileWrite("PaletteReady","yes",3);
#endif
#else
  while (TRUE) {
    if (FileFind("PaletteNext")) {
      GrPaletteColorSet(LTRED,0xEEEE88882222);
      FileWrite("PaletteReady","yes",3);
      while (!FileFind("RasterDone")) Sleep(20);
      ExitAiwnios(0);
    }
    Sleep(20);
  }
#endif
}
WorkloadStart;
