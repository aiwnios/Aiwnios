U0 GraphicsMenuOverlay(CDC *dc) {
  if (winmgr.show_menu) DrawMenu(dc);
  else sys_cur_submenu_entry=NULL;
}

I64 GraphicsMenuFixture(I64 mode,CDC *dc) {
  I64 saved_x,saved_y,selected;
  if (mode==0 || mode==3) {
    MenuDel(Fs->cur_menu);
    Fs->cur_menu=NULL;
    gr.fp_final_scrn_update=NULL;
    if (mode==3) LBts(&Fs->win_inhibit,WIf_FOCUS_TASK_MENU);
  } else if (mode==1) {
    if (Fs->cur_menu || gr.fp_final_scrn_update) return 0;
    Fs->cur_menu=GraphicsMenuLoad(Fs);
    if (!Fs->cur_menu) return 0;
    gr.fp_final_scrn_update=&GraphicsMenuOverlay;
    return LBtr(&Fs->win_inhibit,WIf_FOCUS_TASK_MENU)+1;
  } else if (mode==2) {
    saved_x=ms.pos.x; saved_y=ms.pos.y;
    ms.pos.x=1; ms.pos.y=FONT_HEIGHT+1;
    DrawMenu(dc);
    ms.pos.x=saved_x; ms.pos.y=saved_y;
    selected=sys_cur_submenu_entry && sys_cur_submenu_entry->arg1==CH_CTRLS;
    sys_cur_submenu_entry=NULL;
    if (selected) return dc->body;
  }
  return 0;
}
