// Fixed size/value means this enters the inline fast path (not libc).
U0 RVFillCheck(U8 *p,I64 begin,I64 end,I64 byte)
{
  I64 i, expected;
  for (i=0;i<64;i++) {
    expected=0x37;
    if (begin<=i<end) expected=byte;
    if (p[i]!=expected) {
      "RV_MEMSET_FAIL: byte %d got %02X expected %02X\n",i,p[i],expected;
      ExitAiwnios(1);
    }
  }
}
U0 RVFillTest()
{
  U8 p[64];
  MemSet(p,0x37,64);
  MemSet(p+3,0xBC,47); // check all store widths and guard bytes
  RVFillCheck(p,3,50,0xBC);
  MemSet(p,0x37,64);
  MemSet(p+8,0x80,40);
  RVFillCheck(p,8,48,0x80);
  MemSet(p,0x37,64);
  MemSet(p+1,0xFF,7);
  RVFillCheck(p,1,8,0xFF);
}
RVFillTest;
"RV_MEMSET_PASS\n";
ExitAiwnios(0);
