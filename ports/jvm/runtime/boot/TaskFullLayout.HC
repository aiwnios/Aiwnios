I64 Layout(I64 n) {
  switch(n) {
  case 0: return sizeof(CTask);
  case 1: return sizeof(CTextGlbls);
  case 2: return sizeof(CBlkDevGlbls);
  case 3: return offset(CTextGlbls.cols);
  case 4: return offset(CTextGlbls.rows);
  case 5: return offset(CBlkDevGlbls.boot_drv_let);
  case 6: return offset(CTask.rand_seed);
  case 7: return offset(CTask.task_flags);
  case 8: return offset(CTask.stk);
  case 9: return offset(CTask.border_attr);
  case 10: return offset(CTask.win_right);
  case 11: return offset(CTask.win_bottom);
  case 12: return offset(CTask.cur_dir);
  case 13: return offset(CTask.cur_dv);
  case 14: return offset(CBlkDevGlbls.home_dir);
  case 15: return offset(CBlkDevGlbls.let_to_drv);
  case 16: return MEM_DFT_STK;
  case 17: return TASKf_NONTIMER_RAND;
  case 18: return sizeof(CCntsGlbls);
  case 19: return offset(CCntsGlbls.jiffies);
  case 20: return TASKf_BREAK_LOCKED;
  case 21: return TASKf_PENDING_BREAK;
  case 22: return 1<<JOBf_ADD_TO_QUE;
  default: return -1;
  }
}
