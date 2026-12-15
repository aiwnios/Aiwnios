I64 DiskLayout(I64 field) {
  switch (field) {
  case 0: return sizeof(CBlkDevGlbls);
  case 1: return sizeof(CBlkDev);
  case 2: return sizeof(CDrv);
  case 3: return BLKDEVS_NUM;
  case 4: return DRVS_NUM;
  case 5: return offset(CBlkDevGlbls.blkdevs);
  case 6: return offset(CBlkDevGlbls.drvs);
  case 7: return offset(CBlkDevGlbls.let_to_drv);
  case 8: return offset(CBlkDevGlbls.boot_drv_let);
  case 9: return offset(CBlkDevGlbls.home_dir);
  case 10: return offset(CTask.cur_dv);
  case 11: return offset(CTask.cur_dir);
  case 12: return offset(CBlkDev.bd_signature);
  case 13: return offset(CBlkDev.type);
  case 14: return offset(CBlkDev.flags);
  case 15: return offset(CBlkDev.first_drv_let);
  case 16: return offset(CBlkDev.blk_size);
  case 17: return offset(CBlkDev.max_blk);
  case 18: return offset(CDrv.dv_signature);
  case 19: return offset(CDrv.drv_let);
  case 20: return offset(CDrv.fs_type);
  case 21: return offset(CDrv.size);
  case 22: return offset(CDrv.bd);
  case 23: return BD_SIGNATURE_VAL;
  case 24: return DRV_SIGNATURE_VAL;
  case 25: return BDT_VIRT;
  case 26: return FSt_VIRT;
  case 27: return BDF_INITIALIZED;
  case 28: return BDF_READ_ONLY;
  case 29: return BLK_SIZE;
  case 30: return sizeof(CTask);
  default: return -1;
  }
}
