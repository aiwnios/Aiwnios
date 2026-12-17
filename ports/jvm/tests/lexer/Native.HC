#include "LexState.HC"
U0 Main() {
  CCmpCtrl *cc=CAlloc(sizeof(CCmpCtrl));
  CLexFile *lf=CAlloc(sizeof(CLexFile));
  U8 *src=FileRead("input.txt"),*str;
  I64 n,i,t,len;
  LexPrepare(cc,lf,src,0);
  do {
    t=Lex(cc);
    len=LexLength(cc);
    "token %d %d %d %d",t,LexLine(cc),LexValue(cc),len;
    str=LexText(cc);
    for(i=0;i<len;i++) " %d",str[i];
    "\n";
  } while(t);
}
Main;
ExitAiwnios(0);
