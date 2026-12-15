I64 KernelSize(I64 n) {
  switch(n) {
  case 0: return sizeof(sys_semas);
  case 1: return sizeof(sys_macro_head);
  case 2: return sizeof(rev_bits_table);
  case 3: return sizeof(set_bits_table);
  case 4: return sizeof(pow10_I64);
  case 5: return sizeof(scrncast);
  case 6: return sizeof(dev);
  case 7: return sizeof(dbg);
  case 8: return sizeof(keydev);
  case 9: return sizeof(sys_progresses);
  case 10: return sizeof(sys_focus_task);
  case 11: return sizeof(fp_update_ctrls);
  default: return 0;
  }
}
I64 KernelInspect(I64 n) {
  CKeyDevEntry *first=keydev.put_key_head.next,*last=keydev.put_key_head.last;
  switch(n) {
  case 0: return text.cols;
  case 1: return text.rows;
  case 2: return text.font==sys_font_std && text.aux_font==sys_font_cyrillic;
  case 3: return Fs->title_src==TTS_TASK_NAME;
  case 4: return Fs->win_right;
  case 5: return Fs->win_bottom;
  case 6: return Fs->pix_right;
  case 7: return rev_bits_table[1]==128 && rev_bits_table[15]==240 && set_bits_table[15]==4;
  case 8: return sys_focus_task==Fs;
  case 9: return first && last && first!=last && first->next==last &&
    last->last==first && first->last==&keydev.put_key_head && last->next==&keydev.put_key_head &&
    first->priority==0x40000000 && last->priority==0x60000000 &&
    first->put_key && first->put_s && last->put_key && last->put_s;
  case 10: return Bt(&keydev.ctrl_alt_in_irq_flags,'C'-'A') &&
    keydev.fp_ctrl_alt_cbs['C'-'A'] && keydev.fp_ctrl_alt_cbs['X'-'A'];
  case 11: return pow10_I64[309]==1.0 && pow10_I64[310]==10.0 && pow10_I64[308]==0.1;
  case 12: return text.raw_scrn_image!=NULL && text.border_chars[2]==2 && text.border_chars[13]==13;
  case 13: return Fs->cur_dir && *Fs->cur_dir=='/' && !Fs->cur_dir[1];
  case 14: return blkdev.boot_drv_let;
  case 15: return scrncast.snd_head.next==&scrncast.snd_head &&
                 dev.pci_head.next==&dev.pci_head && dbg.fun_seg_cache!=NULL;
  case 16: return HashFind("ST_COLORS",Fs->hash_table,HTT_DEFINE_STR)!=NULL;
  case 17: return pow10_I64[617]>9.99e307 && pow10_I64[1]>9.99e-309 && !pow10_I64[0];
  default: return -1;
  }
}

I64 KernelCallbackExercise() {
  U64 *standard=text.font,*aux=text.aux_font;
  U0 (*toggle)(I64);
  toggle=keydev.fp_ctrl_alt_cbs['F'-'A'];
  if (!toggle || !standard || !aux || standard==aux)
    return 0;
  (*toggle)(0);
  if (text.font!=aux || text.aux_font!=standard)
    return 0;
  CtrlAltF(0);
  return text.font==standard && text.aux_font==aux;
}

I64 KernelCurrentFont() { return text.font; }
