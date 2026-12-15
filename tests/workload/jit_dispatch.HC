I64 JitDispatchCallee(I64 i)
{
  if (i%7==3)
    throw('JITX');
  Sleep(1);
  return 3*i+2;
}

I64 JitDispatchFlow()
{
  I64 i,score=0,caught=0;
  for (i=0;i<48;i++) {
    if (i&1)
      score+=i;
    else
      score-=i;
    try {
      score+=JitDispatchCallee(i);
    } catch {
      if (Fs->except_ch=='JITX') {
        Fs->catch_except=TRUE;
        caught++;
        score+=90;
      }
    }
    if (i%3==0)
      score+=5;
    else
      score-=2;
    if (i%8!=4)
      score=score^(i<<1);
  }
  if (caught!=7)
    return -1;
  return score;
}

I64 JitDispatchSwitch(I64 i)
{
  I64 v;
  switch [i] {
    case 0: v=9; break;
    case 1: v=-7; break;
    case 2: v=20; break;
    case 3: v=17; break;
  }
  return v;
}

Bool JitDispatchFloatArray(I64 row,I64 col)
{
  F64 matrix[2][3];
  matrix[0][0]=1.25;
  matrix[row][col]=-3.5;
  matrix[1][2]=7.75;
  return matrix[0][0]==1.25 && matrix[row][col]==-3.5 &&
         matrix[1][2]==7.75;
}

U0 JitDispatchCheck()
{
  I64 v=JitDispatchFlow;
  if (v==3788 && JitDispatchSwitch(0)==9 && JitDispatchSwitch(1)==-7 &&
      JitDispatchSwitch(2)==20 && JitDispatchSwitch(3)==17 &&
      JitDispatchFloatArray(1,1))
    FileWrite("JitDispatchResult","PASS",4);
  else
    FileWrite("JitDispatchResult","FAIL",4);
}
JitDispatchCheck;
