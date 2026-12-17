I64 MouseSize(I64 n) {
  switch(n) {
  case 0: return sizeof(CMsStateGlbls);
  case 1: return sizeof(CMsHardStateGlbls);
  case 2: return sizeof(CGridGlbls);
  default: return -1;
  }
}
U0 MouseText(I64 cols,I64 rows) {
  text.cols=cols;
  text.rows=rows;
}
I64 MouseRead(I64 n) {
  switch(n) {
  case 0: return ms.pos.x;
  case 1: return ms.pos.y;
  case 2: return ms.pos.z;
  case 3: return ms.pos_text.x;
  case 4: return ms.pos_text.y;
  case 5: return ms.lb;
  case 6: return ms.rb;
  case 7: return ms_hard.pos.x;
  case 8: return ms_hard.pos.y;
  case 9: return ms_hard.pos.z;
  case 10: return ms_hard.bttns[0];
  case 11: return ms_hard.bttns[1];
  case 12: return Bt(&kbd.scan_code,SCf_MS_L_DOWN);
  case 13: return Bt(&kbd.scan_code,SCf_MS_R_DOWN);
  case 14: return ms_mtx;
  case 15: return ms_grid.x_speed;
  case 16: return ms_hard.has_wheel;
  case 17: return text.cols;
  case 18: return text.rows;
  case 19: return ms_hard.timestamp;
  default: return -1;
  }
}
