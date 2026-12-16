// The reverse lookup may neither turn an interior address into a symbol
// nor confuse the allocation size class with the emitted text extent.
extern U8 *AiwnE2kNativeName(U8 *address,I64 *len);

I64 bytes=-1,offset=0,packet;
U8 *pc=&__GetTicks,*name=AiwnE2kNativeName(pc,&bytes);
if (!name || StrCmp(name,"__GetTicks") || bytes<16 || bytes>256 || bytes&7)
  ExitAiwnios(81);
while (offset<bytes) {
  packet=8*((*(pc+offset)(U32 *)>>4&7)+1);
  if (packet>bytes-offset)
    ExitAiwnios(82);
  offset+=packet;
}
name=AiwnE2kNativeName(pc+8,&bytes);
if (name || bytes)
  ExitAiwnios(83);
name=AiwnE2kNativeName(&AIWNIOS_SetJmp,&bytes);
if (!name || StrCmp(name,"AIWNIOS_SetJmp") || bytes)
  ExitAiwnios(84);
"E2K_NATIVE_NAMES_PASS\n";
ExitAiwnios(0);
