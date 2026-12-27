// Regression test for aiwnios/Aiwnios#33:
// FAT32FilesDel passed buf[cur_dir_entry].name[0] (U8) instead of
// buf[cur_dir_entry].name (U8 *) to FATFromName, faulting on every FAT32
// FileWrite / Del against a directory containing an 8.3 entry.

U0 TestFat32Write() {
  I64 blks = 4096;
  I64 sz = blks << BLK_SIZE_BITS;
  U8 *img = CAlloc(sz);
  CDrv *dv = DrvMakeFreeSlot('A');
  CBlkDev *bd = BlkDevNextFreeSlot('A', BDT_RAM);
  U8 *wbuf1, *wbuf2, *rbuf;
  I64 rsz = 0, i;

  bd->bd_signature = BD_SIGNATURE_VAL;
  bd->RAM_dsk = img;
  bd->max_blk = blks - 1;
  LBts(&bd->flags, BDf_INITIALIZED);
  dv->bd = bd;
  dv->drv_offset = 0;
  dv->size = blks;
  dv->dv_signature = DRV_SIGNATURE_VAL;

  FAT32Fmt('A', TRUE);

  wbuf1 = MAlloc(8192);
  MemSet(wbuf1, 'Q', 8192);
  if (!FileWrite("A:/FSQ1.BIN", wbuf1, 8192)) {
    Print("FAIL: first FAT32 FileWrite\n");
    ExitAiwnios(1);
  }

  // Second write creates/scans an existing 8.3 entry via FAT32FilesDel -> FATFromName.
  wbuf2 = MAlloc(16384);
  for (i = 0; i < 16384; i++) wbuf2[i] = (i * 13 + 7) & 0xFF;
  if (!FileWrite("A:/FSQ1.BIN", wbuf2, 16384)) {
    Print("FAIL: overwrite FAT32 FileWrite\n");
    ExitAiwnios(1);
  }

  rbuf = FileRead("A:/FSQ1.BIN", &rsz);
  if (!rbuf || rsz != 16384) {
    Print("FAIL: FAT32 FileRead size=%d\n", rsz);
    ExitAiwnios(1);
  }
  for (i = 0; i < 16384; i++) {
    if (rbuf[i] != wbuf2[i]) {
      Print("FAIL: FAT32 data mismatch at %d\n", i);
      ExitAiwnios(1);
    }
  }
  Free(rbuf);

  if (Del("A:/FSQ1.BIN") != 1) {
    Print("FAIL: FAT32 Del\n");
    ExitAiwnios(1);
  }
  if (FileFind("A:/FSQ1.BIN")) {
    Print("FAIL: FAT32 file still exists after Del\n");
    ExitAiwnios(1);
  }

  Free(wbuf1);
  Free(wbuf2);
  Print("FAT32_WRITE_ALL_PASS\n");
}

TestFat32Write;
