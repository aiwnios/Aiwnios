#include "StrNew.HC"

U0 ShowCopy(U8 *str,CTask *task)
{
  U8 *copy=CopyGuestCString(str,task);
  I64 n=StrLen(copy),i;
  "str-new %d",n;
  for (i=0;i<=n;i++)
    " %d",copy[i];
  "\n";
  Free(copy);
}

U8 buf[8];
buf[0]='x';
buf[1]=0x80;
buf[2]=0xfe;
buf[3]=0;
buf[4]='z';
ShowCopy(NULL,Fs);
ShowCopy("/Home",NULL);
ShowCopy(buf+1,Fs);
ShowCopy(buf+3,Fs);
