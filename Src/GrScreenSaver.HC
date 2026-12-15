// Adapted from Tinkwanios Adam/Gr/GrScrn.HC at
// bbdf1b8c97066ffe209e8e0a47f75a27dbf5f9a1. See LICENSE.Tinkwanios
// for the redistribution terms. Hosted Aiwnios keeps its 16-color palette
// and renders into a separate CDC instead of changing VGA/desktop zoom.
#help_index "Graphics/Screen Saver"

public U0 SetScreenSaverTimeout(I64 new_timeout)
{//Idle timeout in seconds. A timeout below one second disables it.
  if (new_timeout<1)
    gr.scrn_saver_timeout=0;
  else
    gr.scrn_saver_timeout=new_timeout;
}

U0 GrScreenSaverDefault(CDC *dc,I64 frame)
{
  I64 fps=ToI64(WINMGR_FPS),x,y;
  if (!frame || fps>0 && !(frame%fps)) {
    x=RandU16%(GR_WIDTH-100);
    y=RandU16%(GR_HEIGHT-FONT_HEIGHT);
    DCFill(dc,BLACK);
    dc->color=WHITE;
    GrPutS(dc,x,y,"Screen Saver");
  }
}

Bool GrScreenSaverUpdate()
{//The window manager alone owns the transition, palette and presentation.
  if (!gr.scrn_saver_timeout && !gr.scrn_saver && !gr.ss_wait_ticks)
    return FALSE;
  // Keyboard, mouse and the frame clock all use guest jiffies.
  if (gr.scrn_saver_timeout &&
      (cnts.jiffies-KbdMsEvtTime)/JIFFY_FREQ>gr.scrn_saver_timeout)
    gr.ss_wait_ticks++;
  else
    gr.ss_wait_ticks=0;
  if (gr.ss_wait_ticks>5) {
    if (!gr.scrn_saver) {
      // No DCF_SCRN_BITMAP: saver drawings aren't clipped by window order.
      if (!gr.ss) {
        gr.ss=DCNew(GR_WIDTH,GR_HEIGHT,adam_task);
        if (!gr.ss)
          return FALSE;
      }
      DCFill(gr.ss,BLACK);
      GrPaletteGet(gr.ss_saved_palette);
      PaletteSetStd;
      gr.scrn_saver=TRUE;
      gr.scrn_saver_cnts=0;
    } else
      gr.scrn_saver_cnts++;
    if (gr.fp_draw_ss)
      (*gr.fp_draw_ss)(gr.ss,gr.scrn_saver_cnts);
    else
      GrScreenSaverDefault(gr.ss,gr.scrn_saver_cnts);
    return TRUE;
  }
  if (gr.scrn_saver) {
    if (TaskValidate(gr.scrn_saver_task))
      Kill(gr.scrn_saver_task);
    gr.scrn_saver_task=NULL;
    GrPaletteSet(gr.ss_saved_palette);
    gr.scrn_saver=FALSE;
    gr.scrn_saver_cnts=0;
  }
  return FALSE;
}
#help_index ""
