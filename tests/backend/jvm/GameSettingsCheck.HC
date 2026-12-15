I64 GameSettingsCheck()
{
  I64 result=0,left=Fs->win_left,top=Fs->win_top,right=Fs->win_right,
      bottom=Fs->win_bottom,title_src=Fs->title_src,border_src=Fs->border_src,
      scroll=Fs->scroll_x,flags=Fs->display_flags,prior=Fs->next_settings,
      palette=GrPaletteColorGet(RED);
  CTaskSettings *before=SettingsPush;
  if (!before || before->next!=prior) return 0;
  SettingsPush;
  Fs->scroll_x=23;
  SettingsPop;
  if (Fs->next_settings==before && Fs->scroll_x==scroll) result|=1;
  Fs->scroll_x=37;
  Fs->border_src=0;
  Fs->title_src=0;
  GrPaletteColorSet(RED,0x444433332222);
  SettingsPop;
  if (Fs->next_settings==prior && Fs->scroll_x==scroll) result|=2;
  if (Fs->win_left==left && Fs->win_right==right &&
      Fs->win_top==top && Fs->win_bottom==bottom) result|=4;
  if (Fs->title_src==title_src && Fs->border_src==border_src &&
      Fs->display_flags==flags) result|=8;
  if (GrPaletteColorGet(RED)==palette) result|=16;
  return result;
}
