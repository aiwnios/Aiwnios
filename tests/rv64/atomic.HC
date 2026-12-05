U8 rv_bytes[4]={41,255,43,44};
U16 rv_halves[2]={91,10};
I32 rv_word=1234;
U0 ProbeNarrow()
{
  lock rv_bytes[1]++;
  lock rv_halves[1]+=5;
  lock rv_word-=34;
  "RV_NARROW:%d,%d,%d,%d,%d,%d\n",
    rv_bytes[0],rv_bytes[1],rv_bytes[2],rv_halves[0],rv_halves[1],rv_word;
}
ProbeNarrow;
ExitAiwnios;
