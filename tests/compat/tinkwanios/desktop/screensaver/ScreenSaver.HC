// The real window manager drives this fixture, not a direct state-machine call.
I64 ss_probe_calls=0, ss_probe_first=-1;
Bool ss_probe_std=FALSE;
CTask *ss_probe_task;
#define PROBE_PALETTE 0x444433332222
#define SAVER_PALETTE 0x0000FFFF0000

U0 SSProbeWorker(I64) {
  while (TRUE)
    Sleep(200);
}

U0 SSProbeDraw(CDC *dc,I64 frame) {
  if (!ss_probe_calls) {
    ss_probe_first=frame;
    ss_probe_std=GrPaletteColorGet(RED)==gr_palette_std[RED];
    ss_probe_task=gr.scrn_saver_task=Spawn(&SSProbeWorker,NULL,"Saver regression worker");
    GrPaletteColorSet(RED,SAVER_PALETTE);
  }
  DCFill(dc,RED);
  ss_probe_calls++;
}

Bool SSProbeAwait(Bool active) {
  I64 started=cnts.jiffies;
  while (cnts.jiffies-started<9000) {
    if (active) {
      if (gr.scrn_saver && ss_probe_calls>1 && gr.scrn_image->body[0]==RED)
        return TRUE;
    } else if (!gr.scrn_saver && gr.scrn_image->body[0]!=RED)
      return TRUE;
    Sleep(20);
  }
  return FALSE;
}

I64 SSProbe() {
  I64 saved_zoom=gr.scrn_zoom;
  gr.scrn_zoom=2;
  KBCb('x',Char2ScanCode('x'));
  SetScreenSaverTimeout(-1);
  if (gr.scrn_saver_timeout || gr.scrn_saver) return 1;
  GrPaletteColorSet(RED,PROBE_PALETTE);
  gr.fp_draw_ss=&SSProbeDraw;
  SetScreenSaverTimeout(1);
  Sleep(300);
  if (gr.scrn_saver || ss_probe_calls) return 2;
  if (!SSProbeAwait(TRUE)) return 3;
  if (!ss_probe_std || ss_probe_first || !gr.ss || gr.ss==gr.dc2 ||
      gr.ss->flags&DCF_SCRN_BITMAP || !TaskValidate(ss_probe_task) ||
      GrPaletteColorGet(RED)!=SAVER_PALETTE) return 4;
  KBCb('x',Char2ScanCode('x'));
  if (!SSProbeAwait(FALSE)) return 5;
  if (gr.scrn_saver_cnts || gr.scrn_saver_task || TaskValidate(ss_probe_task) ||
      GrPaletteColorGet(RED)!=PROBE_PALETTE || gr.scrn_zoom!=2) return 6;
  ss_probe_calls=0;
  if (!SSProbeAwait(TRUE)) return 7;
  MsHardSet(37,54,0,FALSE,FALSE);
  if (!SSProbeAwait(FALSE) || GrPaletteColorGet(RED)!=PROBE_PALETTE) return 8;
  ss_probe_calls=0;
  if (!SSProbeAwait(TRUE)) return 9;
  SetScreenSaverTimeout(0);
  if (!SSProbeAwait(FALSE) || gr.scrn_saver_timeout ||
      GrPaletteColorGet(RED)!=PROBE_PALETTE) return 10;
  gr.fp_draw_ss=NULL;
  gr.scrn_zoom=saved_zoom;
  PaletteSetStd;
  return 0;
}

I64 ss_status=SSProbe;
U8 *ss_text;
if (ss_status) {
  ss_text=MStrPrint("FAIL %d",ss_status);
  FileWrite("/ScreenSaverResult",ss_text,StrLen(ss_text));
  Free(ss_text);
} else
  FileWrite("/ScreenSaverResult","PASS",4);
