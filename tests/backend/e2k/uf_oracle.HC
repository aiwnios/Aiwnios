// Fixed packets are only read as data. Never execute them.
I64 uf_bytes;
U8 *uf_words=FileRead("Oracle.raw",&uf_bytes);
I64 uf_dec[64],uf_i;
if (!uf_words || uf_bytes<16)
  ExitAiwnios(86);
for (uf_i=0;uf_i<16;uf_i++)
  if (AiwnE2kDecode(uf_words,uf_i,uf_dec))
    ExitAiwnios(85);
if (AiwnE2kDecode(uf_words,16,uf_dec)!=16)
  ExitAiwnios(87);
"BEGIN:oracle\n";
Un(uf_words,uf_bytes);
"BEGIN:short\n";
Un(uf_words,15);
"BEGIN:unknown\n";
// An unsupported arithmetic opcode must not be silently renamed.
uf_words[0](U32)=0x04000001;
uf_words[4](U32)=0x7FC0C080;
uf_words[8](U32)=0;
uf_words[12](U32)=0;
DisasmBuf(DocPut,uf_words,16);
"BEGIN:interior\n";
// PC+8 is inside this packet. Never invent a block there.
uf_words[0](U32)=0x00005012;
uf_words[4](U32)=0x40000000;
uf_words[8](U32)=0x40000001;
Un(uf_words,16);
"BEGIN:legacy\n";
if (DisasOpc(DocPut,uf_words)!=uf_words+16)
  ExitAiwnios(88);
"PASS: oracle e2k Uf\n";
Free(uf_words);
ExitAiwnios(0);
