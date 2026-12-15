I64 GameMathCheck(I64 i)
{
  F64 result=0;
  switch(i) {
  case 0: result=Wrap(-13.0); break;
  case 1: result=Wrap(10.0,0.0); break;
  case 2: result=Abs(-0.0); break;
  case 3: result=Abs(-2.5); break;
  }
  return result(I64);
}
