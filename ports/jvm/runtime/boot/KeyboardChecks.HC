I64 KbdBytes() { return sizeof(CKbdStateGlbls); }
I64 KeyUpFlag() { return SCF_KEY_UP; }
Bool InputPop(I64 *value) { return FifoI64Rem(kbd.scan_code_fifo2,value); }
I64 KeyboardCheck(I64 which) {
  switch(which) {
  case 0: return kbd.cnt;
  case 1: return kbd.last_down_scan_code;
  case 2: return kbd.timestamp;
  case 3: return kbd.irqs_working;
  case 4: return kb_mtx;
  case 5: return kbd.scan_code_fifo && kbd.scan_code_fifo2 &&
    kbd.scan_code_fifo!=kbd.scan_code_fifo2 &&
    kbd.scan_code_fifo->mask==0xfff && kbd.scan_code_fifo2->mask==0xfff;
  default: return -1;
  }
}

I64 *KeyboardJiffies() { return &cnts.jiffies; }
