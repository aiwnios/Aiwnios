I64 UfNamedGoto(I64 x) {
  I64 n=0;
  if (x<=0) goto TooSmall;
Again:
  if (x&1) goto OddValue;
  n-=x;
  goto Advance;
OddValue:
  n+=x;
Advance:
  x--;
  if (x>0) goto Again;
  return n;
TooSmall:
  return -107;
Gone:
  return -109;
}
if (UfNamedGoto(4)!=-2 || UfNamedGoto(0)!=-107)
  ExitAiwnios(90);

// The public label can precede a private prepared loop entry.
I64 UfSumDo(I64 x) {
  I64 n=0;
  if (x==4) goto RepeatSum;
  if (x<=0) goto Done;
  do {
RepeatSum:
    n+=x;
  } while (--x>0);
Done:
  return n;
DeadAfterReturn:
  return -99;
}
if (UfSumDo(4)!=10 || UfSumDo(5)!=15 || UfSumDo(-8)!=0) ExitAiwnios(84);
